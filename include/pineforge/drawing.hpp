#pragma once
//
// PineForge drawing-objects-as-data runtime.
//
// Spec: docs/drawing-objects-as-data.md §3 ("C++ Runtime").
//
// This is a HEADLESS backtester: drawing objects (line/box/label/linefill) are
// pure DATA the strategy can create, mutate and read back into trading logic.
// There is NO rendering, NO graphics — only geometry. Functions are inline;
// coded errors require the matching PineForge runtime at link time. Codegen emits
// calls to the `pf_*` free functions below. Nothing here is exported via the C
// ABI — these are codegen-emitted in-process calls, not `c_abi.cpp` symbols.
//
// The header is gated into the generated include block behind `self._uses_drawing`
// exactly like `matrix.hpp` is gated behind `_uses_matrix`. The arenas are members
// of the generated strategy subclass, so reset-per-run is automatic (a fresh
// strategy instance is constructed per backtest).
//
// The arenas are also part of the generated script state that calc_on_order_fills
// checkpoints by value -- a fill recalculation's drawing edits roll
// back with the script's variables. Legacy arenas spill their shared blocks
// when they outgrow the cache; those made with StandingDrawings keep only
// what the script has not removed. Explicitly configured slot arenas share a
// complete occupied value and stage mutations before publication. Both
// restore logical IDs together with the arena value.
//
#include <array>
#include <atomic>
#include <vector>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <cmath>
#include <type_traits>
#include <utility>
#include <pineforge/na.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/run_failure.hpp>

namespace pineforge {

// ---- enums (spec §3.2) -----------------------------------------------------
enum class XLoc : int { bar_index = 0, bar_time = 1 };           // default bar_index
enum class YLoc : int { price = 0, abovebar = 1, belowbar = 2 }; // default price

// ---- value-view handles (spec §3.2) ----------------------------------------
// Stored in vars / array<T> / UDT fields. id < 0 == na.
struct Line     { int32_t id = -1; };
struct Box      { int32_t id = -1; };
struct Label    { int32_t id = -1; };
struct Linefill { int32_t id = -1; };

inline bool is_na(const Line& h)     { return h.id < 0; }
inline bool is_na(const Box& h)      { return h.id < 0; }
inline bool is_na(const Label& h)    { return h.id < 0; }
inline bool is_na(const Linefill& h) { return h.id < 0; }

// ---- pure value type: chart.point (spec §3.2) ------------------------------
// No arena, no identity, no delete. Lowered inline as aggregate literals by
// codegen; the engine only needs the struct + its is_na overload.
struct ChartPoint {
    int64_t index = na<int64_t>();   // x-coord as bar index (na sentinel INT64_MIN)
    int64_t time  = na<int64_t>();   // x-coord as UNIX ms
    double  price = na<double>();    // y-coord (NaN sentinel)
};
inline bool is_na(const ChartPoint& p) {
    return is_na(p.index) && is_na(p.time) && is_na(p.price);
}

// ---- arena records (spec §3.3) ---------------------------------------------
// Geometry only — every visual field (color/style/width/...) is dropped at
// lowering. x-coords are int64_t (xloc.bar_time stores UNIX-ms, overflows
// int32; na sentinel INT64_MIN); y-coords/prices are double (NaN sentinel).
// NOTE: BoxRec has NO extend and NO text fields (unlike LineRec / LabelRec).
struct LineRec     { int64_t x1, x2; double y1, y2; XLoc xloc; bool ext_l, ext_r; bool alive; };
struct BoxRec      { int64_t left, right; double top, bottom; XLoc xloc; bool alive; };
struct LabelRec    { int64_t x; double y; XLoc xloc; YLoc yloc; std::string text; bool alive; };
struct LinefillRec { int32_t line1, line2; bool alive; };

enum class DrawingKind : std::uint8_t { line, box, label, linefill };
enum class DrawingAccessStatus : std::uint8_t { invalid, stale, present };

// Allocation outcomes are diagnostic state.  In particular,
// drawing_slot_bound_exceeded is an internal invariant outcome: it is never
// thrown as a script-visible drawing error.
enum class DrawingAllocationStatus : std::uint8_t {
    ok,
    drawing_slot_bound_exceeded,
    pine_drawing_id_exhausted,
};

struct DrawingAllocationDiagnostic {
    DrawingAllocationStatus status = DrawingAllocationStatus::ok;
    DrawingKind kind = DrawingKind::line;
    std::int32_t configured_bound = 0;
    std::uint64_t required_slots = 0;
    std::uint32_t pending_creation_slots = 0;
};

// A failed creation has no issued ID.  This result is for engine diagnostics;
// it has no implicit handle or integer conversion and is not a script value.
struct DrawingAllocationResult {
    DrawingAllocationDiagnostic diagnostic;
    std::optional<std::int32_t> id;
};

// ---- error type (spec §3.7) ------------------------------------------------
// Derives from std::runtime_error so BacktestEngine::run()'s existing
// `catch (const std::exception& e)` (src/engine_run.cpp) halts the backtest
// when a drawing op touches a na handle.
// Invalid script drawing accesses retain the existing typed drawing errors.
struct pine_drawing_error : std::runtime_error {
    explicit pine_drawing_error(const std::string& msg) : std::runtime_error(msg) {}
};

struct pine_drawing_id_exhausted : pine_drawing_error {
    explicit pine_drawing_id_exhausted(const char* object)
        : pine_drawing_error(std::string(object) + " drawing ID domain exhausted") {}
};

namespace detail {

struct DrawingBuiltinAccess;
struct DrawingArenaTestAccess;

template <class Rec> struct drawing_record_traits {
    static constexpr bool builtin = false;
};
template <> struct drawing_record_traits<LineRec> {
    static constexpr bool builtin = true;
    static constexpr DrawingKind kind = DrawingKind::line;
};
template <> struct drawing_record_traits<BoxRec> {
    static constexpr bool builtin = true;
    static constexpr DrawingKind kind = DrawingKind::box;
};
template <> struct drawing_record_traits<LabelRec> {
    static constexpr bool builtin = true;
    static constexpr DrawingKind kind = DrawingKind::label;
};
template <> struct drawing_record_traits<LinefillRec> {
    static constexpr bool builtin = true;
    static constexpr DrawingKind kind = DrawingKind::linefill;
};

template <class Rec>
inline constexpr bool is_builtin_drawing_record_v = drawing_record_traits<Rec>::builtin;

template <class Rec>
constexpr DrawingKind drawing_kind_of() noexcept {
    static_assert(is_builtin_drawing_record_v<Rec>, "name the drawing kind of this record");
    return drawing_record_traits<Rec>::kind;
}

template <class Rec>
inline Rec drawing_missing_value() noexcept {
    if constexpr (std::is_same_v<Rec, LineRec>) {
        return {na<int64_t>(), na<int64_t>(), na<double>(), na<double>(),
                static_cast<XLoc>(-1), false, false, false};
    } else if constexpr (std::is_same_v<Rec, BoxRec>) {
        return {na<int64_t>(), na<int64_t>(), na<double>(), na<double>(),
                static_cast<XLoc>(-1), false};
    } else if constexpr (std::is_same_v<Rec, LabelRec>) {
        return {na<int64_t>(), na<double>(), static_cast<XLoc>(-1),
                static_cast<YLoc>(-1), std::string{}, false};
    } else if constexpr (std::is_same_v<Rec, LinefillRec>) {
        return {-1, -1, false};
    } else {
        static_assert(is_builtin_drawing_record_v<Rec>, "missing value is only for drawing records");
    }
}

// One immutable object per builtin kind across translation units. It is never
// exposed by a mutable accessor and owns no out-of-line text.
template <class Rec>
inline const Rec& drawing_missing_record() noexcept {
    static const Rec missing = drawing_missing_value<Rec>();
    return missing;
}

// The one edit that gives a label another text. Every other edit leaves the
// text alone, so it needs neither the text nor room for one.
struct DrawingTextEdit {
    std::string& text;
    void operator()(LabelRec& rec) const noexcept { rec.text = std::move(text); }
};
template <class Edit>
inline constexpr bool is_drawing_text_edit_v = std::is_same_v<std::decay_t<Edit>, DrawingTextEdit>;
template <class Field>
inline constexpr bool is_drawing_text_field_v = std::is_same_v<Field, std::string LabelRec::*>;

// A label without its text.
inline LabelRec drawing_numbers(const LabelRec& rec) {
    return {rec.x, rec.y, rec.xloc, rec.yloc, {}, rec.alive};
}

// The object code comes from the record type, never from the script.
template <class Rec>
constexpr DiagnosticCode drawing_object_code() noexcept {
    if constexpr (std::is_same_v<Rec, LineRec>) return DiagnosticCode::segment_object;
    else if constexpr (std::is_same_v<Rec, BoxRec>) return DiagnosticCode::rectangle;
    else if constexpr (std::is_same_v<Rec, LabelRec>) return DiagnosticCode::annotation;
    else if constexpr (std::is_same_v<Rec, LinefillRec>) return DiagnosticCode::region;
    else static_assert(!std::is_same_v<Rec, Rec>, "name the drawing kind of this record");
}

// A drawing call the script got wrong, raised as the pine_drawing_error it
// always was (the same English): a na handle is pine_na_reference, a bad
// argument pine_invalid_argument. Out of line and cold, so the accessors that
// check stay as small as they were.
[[noreturn, gnu::noinline, gnu::cold]] inline void drawing_na_error(DiagnosticCode object,
                                                                   const char* what) {
    throw coded<pine_drawing_error>(RunFailureCode::pine_na_reference,
                                    {{"object", object}}, what);
}
[[noreturn, gnu::noinline, gnu::cold]] inline void drawing_argument_error(
        const char* function, const char* argument, DiagnosticCode rule, const char* what) {
    throw coded<pine_drawing_error>(
        RunFailureCode::pine_invalid_argument,
        {{"function", function}, {"argument", argument}, {"rule", rule}}, what);
}

// The logical drawing id domain: ids are issued in [0, kDrawingIdExclusive).
inline constexpr std::int64_t kDrawingIdExclusive =
    static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max());

// The strategy() field that declares the arena count of a drawing kind, the
// value strategy_settings_rejected names; exactly the three kinds the
// declared-count default accepts.
template <class Rec>
constexpr const char* drawing_count_field() noexcept {
    if constexpr (std::is_same_v<Rec, LineRec>) return "max_lines_count";
    else if constexpr (std::is_same_v<Rec, BoxRec>) return "max_boxes_count";
    else if constexpr (std::is_same_v<Rec, LabelRec>) return "max_labels_count";
    else static_assert(!std::is_same_v<Rec, Rec>, "name the declared-count field of this record");
}

// The logical drawing id domain is exhausted: a limit a script can reach, so
// pine_runtime_limit (limit drawing_ids, max the id bound), raised as the
// pine_drawing_id_exhausted it always was.  The coded exception copies that
// typed object, so its type and its English ("<object> drawing ID domain
// exhausted") are unchanged.
[[noreturn, gnu::noinline, gnu::cold]] inline void drawing_id_exhausted_error(const char* object) {
    throw coded<pine_drawing_id_exhausted>(
        RunFailureCode::pine_runtime_limit,
        {{"limit", "drawing_ids"}, {"max", kDrawingIdExclusive}},
        pine_drawing_id_exhausted(object));
}

template <class Rec, bool Builtin = is_builtin_drawing_record_v<Rec>>
struct DrawingStaleSink {
    DrawingStaleSink() noexcept = default;
    DrawingStaleSink(const DrawingStaleSink&) noexcept = default;
    DrawingStaleSink& operator=(const DrawingStaleSink&) noexcept = default;
    DrawingStaleSink(DrawingStaleSink&&) noexcept = default;
    DrawingStaleSink& operator=(DrawingStaleSink&&) noexcept = default;
    void reset() const noexcept {}
};

template <class Rec>
struct DrawingStaleSink<Rec, true> {
    mutable Rec value;
    mutable std::atomic_flag resetting = ATOMIC_FLAG_INIT;

    DrawingStaleSink() : value(drawing_missing_value<Rec>()) {}
    DrawingStaleSink(const DrawingStaleSink& other) : value(drawing_missing_value<Rec>()) {
        other.reset();
    }
    DrawingStaleSink& operator=(const DrawingStaleSink& other) {
        reset();
        if (this != &other) other.reset();
        return *this;
    }
    DrawingStaleSink(DrawingStaleSink&& other) noexcept
        : value(drawing_missing_value<Rec>()) {
        other.reset();
    }
    DrawingStaleSink& operator=(DrawingStaleSink&& other) noexcept {
        reset();
        if (this != &other) other.reset();
        return *this;
    }

    void reset() const noexcept {
        // Stable-source const copies may reset the same source sink at once.
        // Caller writes through escaped references must have ended first.
        while (resetting.test_and_set(std::memory_order_acquire)) {}
        if constexpr (std::is_same_v<Rec, LineRec>) {
            value.x1 = na<int64_t>();
            value.x2 = na<int64_t>();
            value.y1 = na<double>();
            value.y2 = na<double>();
            value.xloc = static_cast<XLoc>(-1);
            value.ext_l = false;
            value.ext_r = false;
            value.alive = false;
        } else if constexpr (std::is_same_v<Rec, BoxRec>) {
            value.left = na<int64_t>();
            value.right = na<int64_t>();
            value.top = na<double>();
            value.bottom = na<double>();
            value.xloc = static_cast<XLoc>(-1);
            value.alive = false;
        } else if constexpr (std::is_same_v<Rec, LabelRec>) {
            value.x = na<int64_t>();
            value.y = na<double>();
            value.xloc = static_cast<XLoc>(-1);
            value.yloc = static_cast<YLoc>(-1);
            std::string{}.swap(value.text);
            value.alive = false;
        } else {
            value.line1 = -1;
            value.line2 = -1;
            value.alive = false;
        }
        resetting.clear(std::memory_order_release);
    }
};

// ---- record store: a vector, or blocks shared between copies ----------------
// The records of one DrawingArena, indexed by id. A store starts as a vector,
// exactly as the arena always was, and nothing in it is ever shared: a copy of
// it is built from its records (O(records)). That copy holds them in blocks of
// 32 -- the newest block, the one alloc appends to, beside a radix tree (a
// 32-way trie over the id) that holds every earlier block -- and a copy of a
// block store shares every block, as does a store assigned from one. A write
// first gives the writing store its own copy of every block and tree node on
// the way to the record that another copy still shares, then writes in place,
// so a copy of a block store costs O(1) and a write after it one root-to-block
// path (at most six nodes and a block for 2^31 ids). Every copy stays an
// independent value: a shared block or node is never written.
//
// Under the scheduler's sequence (snapshot, restore, execute, commit) the first
// snapshot copies the vector and the restore assigns the copy back, so from
// the first bar on an arena and its checkpoint share blocks. An arena that is
// never copied stays a vector.
template <class Rec>
class DrawingRecordStore {
    static_assert(std::is_copy_constructible_v<Rec> && std::is_nothrow_move_constructible_v<Rec>,
                  "a drawing record must be copyable and nothrow move-constructible");
    static constexpr unsigned kBits = 5;
    static constexpr std::uint32_t kWidth = std::uint32_t{1} << kBits;
    static constexpr std::uint32_t kMask = kWidth - 1;

    // Up to 32 records, constructed in place in slots [0, used) like a vector's
    // elements; the other slots hold no object. Every block in the tree is full.
    struct Block {
        union Slot {
            Rec rec;
            Slot() noexcept {}
            ~Slot() {}
        };
        std::uint32_t used = 0;
        Slot slots[kWidth];

        Block() noexcept {}
        Block(const Block& other) {
            try {
                for (; used < other.used; ++used) ::new (&slots[used].rec) Rec(other.slots[used].rec);
            } catch (...) {
                clear();
                throw;
            }
        }
        Block& operator=(const Block&) = delete;
        ~Block() { clear(); }

        void clear() noexcept {
            while (used > 0) slots[--used].rec.~Rec();
        }
        void append(Rec&& rec) noexcept {
            ::new (&slots[used].rec) Rec(std::move(rec));
            ++used;
        }
    };
    struct Node { std::array<std::shared_ptr<void>, kWidth> kids{}; };  // a Node below kBits, else a Block

    std::vector<Rec> flat_;         // the records unless blocks_
    std::shared_ptr<Node> root_;    // the blocks before the tail; null until the first block fills
    std::shared_ptr<Block> tail_;   // records tail_first_ .. size_ - 1; null while empty
    std::uint32_t size_ = 0;
    std::uint32_t tail_first_ = 0;  // a multiple of 32
    unsigned shift_ = kBits;        // the root's level: its kids are blocks when shift_ == kBits
    bool blocks_ = false;           // the records are in root_ and tail_, flat_ is empty
    // Blocks only: a copy was taken of this store, or it was copied from one,
    // so its blocks may be shared. Set on both sides by the copy; atomic
    // because copying reads a const store, which threads may do at once.
    mutable std::atomic<bool> shared_{false};

    // The pointee of `slot`, for writing: itself when this store holds its only
    // reference, else a private copy put in its place. The acquire fence pairs
    // with the release decrement of a copy that dropped its reference on another
    // thread, so its reads of the block happen before this store's writes
    // (libstdc++ and libc++ read use_count() as an atomic load of that count).
    template <class T>
    T* own(std::shared_ptr<T>& slot) {
        if (!shared_.load(std::memory_order_relaxed)) return slot.get();
        if (slot.use_count() != 1) slot = std::make_shared<T>(*slot);
        else std::atomic_thread_fence(std::memory_order_acquire);
        return slot.get();
    }
    template <class T>
    T* own_as(std::shared_ptr<void>& slot) {
        if (!shared_.load(std::memory_order_relaxed)) return static_cast<T*>(slot.get());
        if (slot.use_count() != 1) slot = std::make_shared<T>(*static_cast<const T*>(slot.get()));
        else std::atomic_thread_fence(std::memory_order_acquire);
        return static_cast<T*>(slot.get());
    }

    // A chain of nodes `level / kBits` high whose leftmost block is `block`.
    static std::shared_ptr<void> path_to(unsigned level, const std::shared_ptr<Block>& block) {
        std::shared_ptr<void> node = block;
        for (; level > 0; level -= kBits) {
            auto parent = std::make_shared<Node>();
            parent->kids[0] = std::move(node);
            node = std::move(parent);
        }
        return node;
    }

    // A read from blocks: the tail, or the walk from the root. Out of line and
    // cold, like every block path below: what read(), write() and push_back()
    // inline is the vector, the arena's own code before blocks existed.
    [[gnu::noinline, gnu::cold]] const Rec& read_blocks(std::uint32_t id) const {
        if (id >= tail_first_) return tail_->slots[id & kMask].rec;
        const void* node = root_.get();
        for (unsigned level = shift_; level > 0; level -= kBits)
            node = static_cast<const Node*>(node)->kids[(id >> level) & kMask].get();
        return static_cast<const Block*>(node)->slots[id & kMask].rec;
    }

    [[gnu::noinline, gnu::cold]] Rec& write_blocks(std::uint32_t id) {
        if (!shared_.load(std::memory_order_relaxed)) return const_cast<Rec&>(read_blocks(id));
        if (id >= tail_first_) return own(tail_)->slots[id & kMask].rec;
        Node* node = own(root_);
        for (unsigned level = shift_; level > kBits; level -= kBits)
            node = own_as<Node>(node->kids[(id >> level) & kMask]);
        return own_as<Block>(node->kids[(id >> kBits) & kMask])->slots[id & kMask].rec;
    }

    // Appends to blocks: through a tail another copy may share, or when the
    // tail is full or absent, to a new tail block, the full one handed to the
    // tree first.
    [[gnu::noinline, gnu::cold]] void push_block(Rec&& rec) {
        if (size_ != 0 && size_ - tail_first_ < kWidth) {
            own(tail_)->append(std::move(rec));
            ++size_;
            return;
        }
        auto block = std::make_shared<Block>();
        block->append(std::move(rec));
        if (size_ != 0) push_tail();
        tail_ = std::move(block);
        tail_first_ = size_;
        ++size_;
    }
    // Hands the full tail (records size_ - 32 .. size_ - 1) to the tree, growing
    // the tree by a level when it is full. Every allocation precedes the one
    // link that publishes the block, so a throw leaves every record as it was.
    void push_tail() {
        const std::uint32_t last = size_ - 1;
        if (!root_) {
            auto root = std::make_shared<Node>();
            root->kids[0] = tail_;
            root_ = std::move(root);
            shift_ = kBits;
            return;
        }
        if ((std::uint64_t{size_} >> kBits) > (std::uint64_t{1} << shift_)) {
            auto root = std::make_shared<Node>();
            root->kids[1] = path_to(shift_, tail_);
            root->kids[0] = std::move(root_);
            root_ = std::move(root);
            shift_ += kBits;
            return;
        }
        Node* node = own(root_);
        for (unsigned level = shift_; level > kBits; level -= kBits) {
            std::shared_ptr<void>& kid = node->kids[(last >> level) & kMask];
            if (!kid) {
                kid = path_to(level - kBits, tail_);
                return;
            }
            node = own_as<Node>(kid);
        }
        node->kids[(last >> kBits) & kMask] = tail_;
    }

public:
    DrawingRecordStore() = default;
    // A copy of a vector store is built as blocks of its own; a copy of a block
    // store shares its blocks.
    DrawingRecordStore(const DrawingRecordStore& other) : blocks_(true) {
        if (!other.blocks_) {
            for (const Rec& rec : other.flat_) push_block(Rec(rec));
            return;
        }
        other.shared_.store(true, std::memory_order_relaxed);
        root_ = other.root_;
        tail_ = other.tail_;
        size_ = other.size_;
        tail_first_ = other.tail_first_;
        shift_ = other.shift_;
        shared_.store(true, std::memory_order_relaxed);
    }
    DrawingRecordStore& operator=(const DrawingRecordStore& other) {
        if (this != &other) *this = DrawingRecordStore(other);
        return *this;
    }
    // A moved-from store is empty, like the vector it replaced.
    DrawingRecordStore(DrawingRecordStore&& other) noexcept
        : flat_(std::move(other.flat_)), root_(std::move(other.root_)),
          tail_(std::move(other.tail_)), size_(std::exchange(other.size_, 0)),
          tail_first_(std::exchange(other.tail_first_, 0)),
          shift_(std::exchange(other.shift_, kBits)), blocks_(std::exchange(other.blocks_, false)),
          shared_(other.shared_.exchange(false, std::memory_order_relaxed)) {
        other.flat_.clear();
    }
    DrawingRecordStore& operator=(DrawingRecordStore&& other) noexcept {
        if (this != &other) {
            flat_ = std::move(other.flat_);
            other.flat_.clear();
            root_ = std::move(other.root_);
            tail_ = std::move(other.tail_);
            size_ = std::exchange(other.size_, 0);
            tail_first_ = std::exchange(other.tail_first_, 0);
            shift_ = std::exchange(other.shift_, kBits);
            blocks_ = std::exchange(other.blocks_, false);
            shared_.store(other.shared_.exchange(false, std::memory_order_relaxed),
                          std::memory_order_relaxed);
        }
        return *this;
    }

    int32_t size() const { return static_cast<int32_t>(size_); }

    // Both take an id in [0, size()).
    const Rec& read(std::uint32_t id) const {
        if (!blocks_) return flat_[id];
        return read_blocks(id);
    }
    Rec& write(std::uint32_t id) {
        if (!blocks_) return flat_[id];
        return write_blocks(id);
    }

    void push_back(Rec&& rec) {
        if (!blocks_) {
            flat_.push_back(std::move(rec));
            ++size_;
            return;
        }
        push_block(std::move(rec));
    }
};

// A run of consecutive logical offsets. Zero denotes an absent child.
struct DrawingFile {
    ScratchFile file;
    std::uint64_t begin = 1;
    std::uint64_t end = 1;
    std::shared_ptr<DrawingFile> prefix;

    DrawingFile() = default;
    explicit DrawingFile(std::shared_ptr<DrawingFile> saved)
        : begin(saved->end), end(begin),
          prefix(saved->begin == begin ? saved->prefix : std::move(saved)) {}

    std::uint64_t append(const void* data, std::size_t size) {
        const auto start = end;
        if (size) {
            ScratchFile::check_extent(end, size);
            file.open("pineforge-drawing");
            file.write_positional(end - begin, data, size);
        }
        end += size;
        return start;
    }
    // Only for its one owner, and only from `begin` on.
    void rewrite(std::uint64_t offset, const void* data, std::size_t size) {
        file.write_positional(offset - begin, data, size);
    }

    // A record, its text and an index node are each written as whole
    // spans. None of the corresponding reads straddles a checkpoint.
    void read(std::uint64_t offset, void* data, std::size_t size) const {
        auto part = this;
        while (offset < part->begin) part = part->prefix.get();
        part->file.read(offset - part->begin, data, size);
    }

    // When no reader ends at the previous boundary, fold the committed
    // suffix into that extent. Logical offsets stay fixed. Publish only
    // after all transfers succeed; I/O errors propagate.
    void fold_prefix() {
        std::array<unsigned char, 16384> buffer;
        for (auto pos = begin; pos < end;) {
            const auto n = static_cast<std::size_t>(
                std::min<std::uint64_t>(buffer.size(), end - pos));
            file.read(pos - begin, buffer.data(), n);
            prefix->file.write_positional(pos - prefix->begin, buffer.data(), n);
            pos += n;
        }
        file = std::move(prefix->file);
        begin = prefix->begin;
        auto previous = std::move(prefix->prefix);
        prefix = std::move(previous);
    }

    std::uint64_t storage_bytes() const {
        std::uint64_t result = 0;
        for (auto part = this; part; part = part->prefix.get())
            result += part->file.storage_bytes();
        return result;
    }
};

// A checkpoint shares a sealed prefix and one radix root. Fork only on
// write: restoring a checkpoint releases the discarded suffix with its
// last owner, even when other branches still need the prefix. What lies
// behind the prefix belongs to one version, which changes it in its place.
template<class Rec>
class DrawingPages {
    static constexpr bool label = std::is_same_v<Rec, LabelRec>;
    struct LabelFields {
        std::int64_t x;
        double y;
        XLoc xloc;
        YLoc yloc;
        std::uint64_t text, length;
        bool alive;
    };
    using Fields = std::conditional_t<label, LabelFields, Rec>;
    static_assert(std::is_trivially_copyable_v<Fields>);
    using Node = std::array<std::uint64_t, 16>;
    std::shared_ptr<std::mutex> mutex_ = std::make_shared<std::mutex>();
    std::shared_ptr<DrawingFile> file_ = std::make_shared<DrawingFile>();
    static constexpr std::uint64_t kStep = 8, kSmallFile = 64 * 1024;
    struct Index {
        std::uint64_t root = 0;
        unsigned levels = 0;
        std::uint32_t gone = 0;  // what this version no longer reads in the file, in steps
    };
    Index index_;

    static unsigned digit(std::uint32_t id, unsigned level) {
        return (id >> (4 * level)) & 15u;
    }
    void leave(std::uint64_t bytes) {
        index_.gone += static_cast<std::uint32_t>((bytes + kStep - 1) / kStep);
    }
    void prepare_write() {
        // Once most of the file is gone, the rest moves to a new one.
        const auto gone = index_.gone * kStep;
        if (gone > kSmallFile && gone > file_->end / 2) {
            auto next = std::make_shared<DrawingFile>();
            index_ = {copied(index_.root, index_.levels, *next), index_.levels, 0};
            file_ = std::move(next);
        }
        // Checkpoints can expire out of order. Only an edge with no
        // other owner can disappear. All roots share the same lock.
        for (auto part = file_.get(); part; part = part->prefix.get())
            while (part->prefix && part->prefix.unique()) part->fold_prefix();
        if (!file_.unique()) file_ = std::make_shared<DrawingFile>(file_);
    }
    std::uint64_t offset_at(std::uint64_t place) const {
        std::uint64_t offset;
        file_->read(place, &offset, sizeof(offset));
        return offset;
    }
    std::uint64_t find(std::uint32_t id) const {
        auto offset = std::uint64_t{id} >> (4 * index_.levels) ? 0 : index_.root;
        for (unsigned level = index_.levels; offset && level-- > 0;)
            offset = offset_at(offset + digit(id, level) * sizeof(offset));
        return offset;
    }
    Fields row(std::uint64_t offset) const {
        Fields fields{};
        // An ID without a row reads as a drawing that is not alive.
        if (offset) file_->read(offset, &fields, sizeof(fields));
        return fields;
    }
    // All that can be read from a node or a row on. A node without a row stays behind.
    std::uint64_t copied(std::uint64_t from, unsigned level, DrawingFile& to) const {
        if (!from) return 0;
        if (level == 0) {
            auto fields = row(from);
            if constexpr (label) {
                std::string text(fields.length, '\0');
                if (fields.length) file_->read(fields.text, text.data(), text.size());
                fields.text = to.append(text.data(), text.size());
            }
            return to.append(&fields, sizeof(fields));
        }
        Node node;
        file_->read(from, &node, sizeof(node));
        for (auto& child : node) child = copied(child, level - 1, to);
        return node == Node{} ? 0 : to.append(&node, sizeof(node));
    }
    // Where the offset of a row stands, in nodes that only this version reads:
    // one that a checkpoint reads too is copied first. After each step the tree
    // reads as before, so a failure changes no drawing.
    std::uint64_t own_place(std::uint32_t id) {
        // Slots can be released in any ID order. Wrap the old tree in
        // zero-prefix nodes when a sparse insertion skips whole levels.
        while (index_.levels == 0 || std::uint64_t{id} >> (4 * index_.levels)) {
            if (index_.root) {
                const Node parent{index_.root};
                index_.root = file_->append(&parent, sizeof(parent));
            }
            ++index_.levels;
        }
        std::uint64_t place = 0;
        for (auto level = index_.levels; level-- > 0;) {
            auto at = place ? offset_at(place) : index_.root;
            if (at < file_->begin) {
                Node node{};
                if (at) {
                    file_->read(at, &node, sizeof(node));
                    leave(sizeof(node));
                }
                at = file_->append(&node, sizeof(node));
                if (place) file_->rewrite(place, &at, sizeof(at));
                else index_.root = at;
            }
            place = at + digit(id, level) * sizeof(at);
        }
        return place;
    }
    // Writes over the old row, or behind everything else when there is none
    // or a checkpoint reads it too.
    void put(std::uint64_t place, std::uint64_t offset, const Fields& fields) {
        if (offset >= file_->begin) return file_->rewrite(offset, &fields, sizeof(fields));
        if (offset) leave(sizeof(fields));
        offset = file_->append(&fields, sizeof(fields));
        file_->rewrite(place, &offset, sizeof(offset));
    }
    void store(std::uint32_t id, const Rec& value) {
        const auto place = own_place(id);
        const auto offset = offset_at(place);
        if constexpr (label) {
            const auto old = row(offset);
            const auto size = value.text.size();
            auto text = old.text;
            if (size <= old.length && text >= file_->begin) {
                file_->rewrite(text, value.text.data(), size);
                leave(old.length - size);
            } else {
                text = file_->append(value.text.data(), size);
                leave(old.length);
            }
            put(place, offset, {value.x, value.y, value.xloc, value.yloc, text, size, value.alive});
        } else {
            put(place, offset, value);
        }
    }
    // Makes a row this version's own. It can end its life, not begin it again.
    void own_row(std::uint32_t id, bool alive) {
        const auto place = own_place(id);
        const auto offset = offset_at(place);
        if (!offset) return;
        auto fields = row(offset);
        fields.alive = fields.alive && alive;
        put(place, offset, fields);
    }
public:
    std::uint64_t storage_bytes() const {
        std::lock_guard<std::mutex> lock(*mutex_);
        return file_->storage_bytes();
    }

    bool alive(std::uint32_t id) const {
        std::lock_guard<std::mutex> lock(*mutex_);
        return row(find(id)).alive;
    }
    // The row stays for a copy of the drawing, unless nobody can ask for it again.
    void retire(std::uint32_t id, bool forget) {
        std::lock_guard<std::mutex> lock(*mutex_);
        prepare_write();
        if (!forget) return own_row(id, false);
        const auto place = own_place(id);
        const auto offset = offset_at(place);
        if (!offset) return;
        if constexpr (label) leave(row(offset).length);
        leave(sizeof(Fields) + sizeof(offset));
        const std::uint64_t none = 0;
        file_->rewrite(place, &none, sizeof(none));
    }
    // A drawing, a label without its text.
    Rec numbers(std::uint32_t id) const {
        std::lock_guard<std::mutex> lock(*mutex_);
        const auto fields = row(find(id));
        if constexpr (label) return {fields.x, fields.y, fields.xloc, fields.yloc, {}, fields.alive};
        else return fields;
    }
    Rec read(std::uint32_t id, ScriptCacheCharge& pin,
             const std::shared_ptr<ScriptCacheBudget>& budget) const {
        std::lock_guard<std::mutex> lock(*mutex_);
        const auto fields = row(find(id));
        if constexpr (label) {
            pin.pin(budget, sizeof(Rec) + fields.length);
            Rec value{fields.x, fields.y, fields.xloc, fields.yloc, {}, fields.alive};
            value.text.resize(fields.length);
            if (fields.length)
                file_->read(fields.text, value.text.data(), value.text.size());
            return value;
        } else {
            pin.pin(budget, sizeof(Rec));
            return fields;
        }
    }
    void write(std::uint32_t id, const Rec& value) {
        std::lock_guard<std::mutex> lock(*mutex_);
        prepare_write();
        store(id, value);
    }
    // All that needs new room comes first. A batch that gets none leaves
    // every drawing of the caller as it was.
    void append(std::uint32_t id, const Rec& value,
                const std::deque<std::int32_t>& order, std::size_t count) {
        std::lock_guard<std::mutex> lock(*mutex_);
        prepare_write();
        if (file_->prefix)
            for (std::size_t i = 0; i < count; ++i) own_row(order[i], true);
        store(id, value);
        for (std::size_t i = 0; i < count; ++i) own_row(order[i], false);
    }
};

} // namespace detail

struct DrawingBoundConfig {
    // Storage can be configured without a line declaration.
    std::int32_t slot_bound = 0;
    // Reserve one pending creation in addition to the settled occupants.
    std::uint32_t pending_creation_slots = 1;
    std::optional<std::uint32_t> line_limit = std::nullopt;
};

inline DrawingBoundConfig drawing_bound(
        std::int32_t slot_bound,
        std::uint32_t pending_creation_slots = DrawingBoundConfig{}.pending_creation_slots) {
    if (slot_bound < 0)
        throw coded<std::invalid_argument>(RunFailureCode::engine_invariant, {},
                                           "drawing slot bound must be nonnegative");
    return {slot_bound, pending_creation_slots};
}

// Makes an arena that keeps only the drawings that stand, however many:
// `DrawingArena<LineRec> lines{StandingDrawings{}}`. IDs, order and getters are
// those of the other arenas, but nothing is left of a removed drawing. So this
// is for a program that never copies a removed drawing and never asks a
// removed linefill for its lines. A copy of a removed drawing ends with an
// error here, and the lines of a removed linefill are na.
#define PINEFORGE_HAS_STANDING_DRAWINGS_V1 1
struct StandingDrawings {
    explicit StandingDrawings() = default;
};

namespace detail {

// Drawings are collected in batches. Up to kDrawingObservedSlack objects
// beyond the declared count fit; the creation after that makes the oldest
// kDrawingCollectionBatch go. With the declared count omitted, the first
// collection comes at creation kDrawingDefaultCount +
// kDrawingCollectionBatch.
inline constexpr std::int32_t kDrawingCollectionBatch = 6;
inline constexpr std::int32_t kDrawingObservedSlack = kDrawingCollectionBatch - 1;
inline constexpr std::int32_t kDrawingDefaultCount = 56 - kDrawingCollectionBatch;
inline constexpr std::int32_t kDrawingLinefillObservedBound = 10;

// The drawings that stand, by ID. A removed one leaves at once, and a block of
// 32 goes with its last one: a script that draws anew on every bar of a long
// run needs room for what stands, not for all it ever drew. The newest blocks
// lie in a ring, because a script touches them most. An older block with a
// drawing left waits in a 32-way tree over the block numbers. Copies share
// blocks and nodes, and a write makes its own ones first, as in
// DrawingRecordStore. Each block and node pays for itself in the script's
// budget, so what copies share is paid for once.
template<class Rec>
class StandingDrawingRecords {
    static_assert(std::is_nothrow_move_constructible_v<Rec>);
    static constexpr unsigned kBits = 5;
    static constexpr std::uint32_t kWidth = std::uint32_t{1} << kBits;
    static constexpr std::uint32_t kMask = kWidth - 1;
    static constexpr std::uint32_t kRing = 8;      // blocks
    static constexpr unsigned kLevels = 6;         // of the tree, for every ID
    static constexpr std::size_t kTextStep = 512;  // texts are paid for in steps
    static constexpr std::size_t kShared = 2 * sizeof(void*);  // a shared object's counts
    using Budget = std::shared_ptr<ScriptCacheBudget>;

    static std::uint32_t bit(std::uint32_t at) noexcept { return std::uint32_t{1} << at; }
    static std::uint32_t digit(std::uint32_t number, unsigned level) noexcept {
        return (number >> (level * kBits)) & kMask;
    }
    static std::size_t steps(std::size_t bytes) noexcept {
        return (bytes + kTextStep - 1) / kTextStep * kTextStep;
    }
    // What a record keeps outside of itself.
    static std::size_t text_bytes(const Rec& rec) noexcept {
        if constexpr (std::is_same_v<Rec, LabelRec>) {
            const auto room = rec.text.capacity();
            return room > std::string{}.capacity() ? room + 1 : 0;
        } else return 0;
    }

    struct Block {
        union Slot {
            Rec rec;
            Slot() noexcept {}
            ~Slot() {}
        };
        ScriptCacheCharge charge;
        std::size_t text = 0;        // text_bytes() of its records
        std::uint32_t standing = 0;  // a bit for each slot that holds a record
        std::uint32_t number = 0;    // the IDs of its drawings, divided by kWidth
        Slot slots[kWidth];

        Block() noexcept {}
        // The destructor clears a copy that ends halfway.
        Block(const Block& other, const Budget& budget) : Block() {
            charge.pin(budget, other.charge.bytes());
            number = other.number;
            for (std::uint32_t at = 0; at < kWidth; ++at) {
                if (!other.stands(at)) continue;
                ::new (&slots[at].rec) Rec(other.slots[at].rec);
                standing |= bit(at);
                text += text_bytes(slots[at].rec);
            }
        }
        Block(const Block&) = delete;
        Block& operator=(const Block&) = delete;
        ~Block() {
            if constexpr (!std::is_trivially_destructible_v<Rec>)
                for (std::uint32_t at = 0; at < kWidth; ++at)
                    if (stands(at)) slots[at].rec.~Rec();
        }
        bool stands(std::uint32_t at) const noexcept { return standing & bit(at); }
    };
    struct Node {
        ScriptCacheCharge charge;
        std::array<std::shared_ptr<void>, kWidth> kids{};  // Nodes, and Blocks at the lowest level

        explicit Node(const Budget& budget) noexcept { charge.pin(budget, kNodeBytes); }
        Node(const Node& other, const Budget& budget) noexcept : kids(other.kids) {
            charge.pin(budget, kNodeBytes);
        }
        bool empty() const noexcept {
            for (const auto& kid : kids)
                if (kid) return false;
            return true;
        }
    };
    // A block pays for its drawings' places in the arena's order too.
    static constexpr std::size_t kBlockBytes =
        sizeof(Block) + kShared + kWidth * sizeof(std::int32_t);
    static constexpr std::size_t kNodeBytes = sizeof(Node) + kShared;

    Budget budget_;
    std::array<std::shared_ptr<void>, kRing> ring_;  // Blocks, at their number modulo kRing
    std::shared_ptr<void> root_;  // a Node, or null while no older block has a drawing left
    unsigned levels_ = 0;         // nodes on the way from root_ to a block
    std::uint32_t size_ = 0;      // IDs issued
    // A copy may share blocks and nodes with this store, as in DrawingRecordStore.
    mutable std::atomic<bool> shared_{false};
    // The block found last, because a script mostly goes on in the same one. It
    // is always a block that this store holds, or null. Several threads may read
    // a finished store and set this at once. Each block that they can meet here
    // was complete before they got the store, and it knows its own number, so
    // the pointer needs no order with anything else.
    mutable std::atomic<Block*> last_{nullptr};

    // What `place` holds, for writing: itself while nothing else holds it, else
    // a copy in its place. For the fence see DrawingRecordStore::own().
    template<class T>
    T& own(std::shared_ptr<void>& place) {
        if (shared_.load(std::memory_order_relaxed)) {
            if (place.use_count() != 1)
                place = std::make_shared<T>(*static_cast<const T*>(place.get()), budget_);
            else std::atomic_thread_fence(std::memory_order_acquire);
        }
        return *static_cast<T*>(place.get());
    }
    std::uint32_t newest() const noexcept { return (size_ - 1) >> kBits; }
    bool in_ring(std::uint32_t number) const noexcept { return newest() - number < kRing; }
    // Null when nothing stands in it any more.
    Block* block_at(std::uint32_t number) const noexcept {
        if (in_ring(number)) return static_cast<Block*>(ring_[number % kRing].get());
        if (number >> (levels_ * kBits)) return nullptr;
        void* at = root_.get();
        for (auto level = levels_; at && level-- > 0;)
            at = static_cast<const Node*>(at)->kids[digit(number, level)].get();
        return static_cast<Block*>(at);
    }
    // A test counts here how often a call looks for its drawing, and how often
    // that goes through the ring or the tree.
    static void count_lookup([[maybe_unused]] bool walks) noexcept {
#ifdef PINEFORGE_TEST_DRAWING_LOOKUP
        PINEFORGE_TEST_DRAWING_LOOKUP(walks);
#endif
    }
    [[gnu::noinline]] Block* find_block(std::uint32_t number) const noexcept {
        auto* block = block_at(number);
        if (block) last_.store(block, std::memory_order_relaxed);
        return block;
    }
    // The block in which a drawing stands. Null when it does not stand.
    Block* block_of(std::uint32_t id) const noexcept {
        if (id >= size_) return nullptr;
        auto* block = last_.load(std::memory_order_relaxed);
        const bool walks = !block || block->number != id >> kBits;
        count_lookup(walks);
        if (walks) block = find_block(id >> kBits);
        return block && block->stands(id & kMask) ? block : nullptr;
    }
    // The same for writing. Where no copy can hold the block too, that is all.
    Block* own_block_of(std::uint32_t id) {
        auto* block = block_of(id);
        if (!block || !shared_.load(std::memory_order_relaxed)) return block;
        block = &own_block(id >> kBits);
        last_.store(block, std::memory_order_relaxed);
        return block;
    }
    // The block of a drawing that stands, made this store's own.
    Block& own_block(std::uint32_t number) {
        count_lookup(true);
        if (in_ring(number)) return own<Block>(ring_[number % kRing]);
        auto* place = &root_;
        for (auto level = levels_; level-- > 0;)
            place = &own<Node>(*place).kids[digit(number, level)];
        return own<Block>(*place);
    }
    // Takes a block that leaves the ring. A refused allocation can leave an
    // empty node behind, but every drawing stays where it was.
    void keep(std::uint32_t number, std::shared_ptr<void>& block) {
        while (levels_ == 0 || number >> (levels_ * kBits)) {
            if (root_) {
                auto above = std::make_shared<Node>(budget_);
                above->kids[0] = std::move(root_);
                root_ = std::move(above);
            }
            ++levels_;
        }
        auto* place = &root_;
        for (auto level = levels_; level-- > 0;) {
            if (!*place) *place = std::make_shared<Node>(budget_);
            place = &own<Node>(*place).kids[digit(number, level)];
        }
        *place = std::move(block);
    }
    // Takes a block out of the tree, and every node that this leaves empty.
    // The whole way to it is this store's own, own_block_of() has seen to that.
    void drop(std::uint32_t number) noexcept {
        std::array<Node*, kLevels> way{};
        auto* node = static_cast<Node*>(root_.get());
        for (auto level = levels_; level-- > 0;) {
            way[level] = node;
            if (level) node = static_cast<Node*>(node->kids[digit(number, level)].get());
        }
        for (unsigned level = 0; level < levels_; ++level) {
            way[level]->kids[digit(number, level)].reset();
            if (!way[level]->empty()) return;
        }
        root_.reset();
        levels_ = 0;
    }
    // Pays for all texts of a block. False: the budget has no room for them.
    bool pay(Block& block, std::size_t text) {
        if constexpr (std::is_same_v<Rec, LabelRec>) {  // no other kind has any
            const auto paid = block.charge.bytes() - kBlockBytes;
            if (text > paid && !block.charge.acquire(budget_, steps(text - paid))) return false;
            block.text = text;
            const auto needed = kBlockBytes + steps(text);
            if (block.charge.bytes() >= needed + 4096) block.charge.pin(budget_, needed);
        }
        return true;
    }
    template<class Visit>
    static void visit(const Block& block, std::uint32_t number, Visit& apply) {
        for (std::uint32_t at = 0; at < kWidth; ++at)
            if (block.stands(at)) apply((number << kBits) | at, block.slots[at].rec);
    }
    template<class Visit>
    static void walk(const void* place, unsigned levels, std::uint32_t number, Visit& apply) {
        if (levels == 0) return visit(*static_cast<const Block*>(place), number, apply);
        const auto& kids = static_cast<const Node*>(place)->kids;
        for (std::uint32_t at = 0; at < kWidth; ++at)
            if (kids[at]) walk(kids[at].get(), levels - 1, (number << kBits) | at, apply);
    }

public:
    explicit StandingDrawingRecords(const Budget& budget) noexcept : budget_(budget) {}
    StandingDrawingRecords(const StandingDrawingRecords& other) noexcept
        : budget_(other.budget_), ring_(other.ring_), root_(other.root_),
          levels_(other.levels_), size_(other.size_), shared_(true) {
        other.shared_.store(true, std::memory_order_relaxed);
    }
    StandingDrawingRecords& operator=(const StandingDrawingRecords&) = delete;
    // A moved-from store is empty and keeps its budget.
    StandingDrawingRecords(StandingDrawingRecords&& other) noexcept
        : budget_(other.budget_), ring_(std::move(other.ring_)), root_(std::move(other.root_)),
          levels_(std::exchange(other.levels_, 0)), size_(std::exchange(other.size_, 0)),
          shared_(other.shared_.exchange(false, std::memory_order_relaxed)),
          last_(other.last_.exchange(nullptr, std::memory_order_relaxed)) {}
    StandingDrawingRecords& operator=(StandingDrawingRecords&& other) noexcept {
        if (this != &other) {
            budget_ = other.budget_;
            ring_ = std::move(other.ring_);
            root_ = std::move(other.root_);
            levels_ = std::exchange(other.levels_, 0);
            size_ = std::exchange(other.size_, 0);
            shared_.store(other.shared_.exchange(false, std::memory_order_relaxed),
                          std::memory_order_relaxed);
            last_.store(other.last_.exchange(nullptr, std::memory_order_relaxed),
                        std::memory_order_relaxed);
        }
        return *this;
    }

    // Null when the drawing does not stand.
    const Rec* find(std::uint32_t id) const noexcept {
        const auto* block = block_of(id);
        return block ? &block->slots[id & kMask].rec : nullptr;
    }
    // Gives `rec` the next ID. False when the budget has no room for it. Then
    // nothing has changed, and `rec` still has its value.
    bool push(Rec& rec) {
        const auto number = size_ >> kBits, at = size_ & kMask;
        const auto more = text_bytes(rec);
        auto& place = ring_[number % kRing];
        if (at == 0) {
            ScriptCacheCharge charge;
            if (!charge.acquire(budget_, kBlockBytes + steps(more))) return false;
            auto fresh = std::make_shared<Block>();
            fresh->charge = std::move(charge);
            fresh->number = number;
            // The ring comes around: what still stands here goes into the tree.
            if (place && static_cast<const Block*>(place.get())->standing)
                keep(number - kRing, place);
            place = std::move(fresh);
        }
        auto& block = own<Block>(place);
        last_.store(&block, std::memory_order_relaxed);
        if (!pay(block, block.text + more)) return false;
        ::new (&block.slots[at].rec) Rec(std::move(rec));
        block.standing |= bit(at);
        ++size_;
        return true;
    }
    void forget(std::uint32_t id) {
        auto* block = own_block_of(id);
        if (!block) return;
        const auto number = id >> kBits;
        auto& rec = block->slots[id & kMask].rec;
        (void)pay(*block, block->text - text_bytes(rec));
        rec.~Rec();
        block->standing &= ~bit(id & kMask);
        if (block->standing || number == newest()) return;  // the newest one takes the next drawing
        last_.store(nullptr, std::memory_order_relaxed);
        if (in_ring(number)) ring_[number % kRing].reset();
        else drop(number);
    }
    // Changes a drawing where it lies, if it stands. False when the budget has
    // no room for its new text: it has changed all the same, and this store has
    // to be given up.
    template<class Edit>
    bool edit(std::uint32_t id, Edit&& apply) {
        auto* block = own_block_of(id);
        if (!block) return true;
        auto& rec = block->slots[id & kMask].rec;
        if constexpr (std::is_same_v<Rec, LabelRec>) {
            const auto length = rec.text.size(), room = text_bytes(rec);
            apply(rec);
            if (rec.text.size() == length && text_bytes(rec) == room) return true;
            // A short text would keep a long one's buffer.
            if (rec.text.size() <= std::string{}.capacity()) rec.text.shrink_to_fit();
            return pay(*block, block->text - room + text_bytes(rec));
        } else {
            apply(rec);
            return true;
        }
    }
    // Every drawing that stands, in the order of the IDs.
    template<class Visit>
    void each(Visit apply) const {
        if (size_ == 0) return;
        if (root_) walk(root_.get(), levels_, 0, apply);
        for (std::uint32_t number = newest() < kRing ? 0 : newest() - kRing + 1;
             number <= newest(); ++number)
            if (const auto* block = block_at(number)) visit(*block, number, apply);
    }
};

// Resident records keep the original block sharing and allocation guarantees.
// Once the window fills, the logical IDs and the existing collection order
// continue unchanged over a shared, versioned scratch image. With
// StandingDrawings neither of them holds a removed drawing for the script.
template<class Rec>
class LegacyDrawingRecords {
    static std::size_t bytes(const Rec& value) noexcept {
        if constexpr (std::is_same_v<Rec, LabelRec>) return sizeof(Rec) + value.text.capacity();
        else return sizeof(Rec);
    }
    struct Pin {
        ScriptCacheCharge charge;
        Rec value{};
        std::size_t borrowers = 0;
        bool writable = false;

        void account(const std::shared_ptr<ScriptCacheBudget>& budget) noexcept {
            const auto current = bytes(value);
            if (current != charge.bytes()) charge.pin(budget, current);
        }
    };
    struct Pins {
        explicit Pins(const std::shared_ptr<ScriptCacheBudget>& owner) : budget(owner) {}
        std::shared_ptr<ScriptCacheBudget> budget;
        std::mutex mutex;
        std::map<std::uint32_t, std::shared_ptr<Pin>> records;
        bool pending = false;
    };
    // Each at() owns one lease; copies of its holder share that lease.
    // Keep just the pin alive if the arena drops or replaces its table.
    struct Lease {
        std::weak_ptr<Pins> owner;
        std::shared_ptr<Pin> pin;
        std::uint32_t id;

        Lease(const std::shared_ptr<Pins>& table, std::uint32_t key)
            : owner(table), id(key) {}
        ~Lease() noexcept {
            if (!pin) return;
            if (auto table = owner.lock()) {
                std::lock_guard<std::mutex> lock(table->mutex);
                if (--pin->borrowers != 0) return;
                if (pin->writable) {
                    pin->account(table->budget);
                    table->pending = true;
                } else table->records.erase(id);
            }
        }
    };
    std::shared_ptr<ScriptCacheBudget> budget_ = script_cache_slot();
    ScriptCacheCharge charge_;
    DrawingRecordStore<Rec> memory_;
    // In the place of memory_ with StandingDrawings, until the budget is full.
    std::optional<StandingDrawingRecords<Rec>> standing_;
    std::optional<DrawingPages<Rec>> pages_;
    std::int32_t count_ = 0;
    bool forgets_ = false;  // made with StandingDrawings
    // Only a direct C++ borrow creates a table. Const callers may race to
    // create it; it stays put until an exclusive move or replacement, so its
    // readers need no lock.
    mutable std::mutex pins_mutex_;
    mutable std::shared_ptr<Pins> pins_;
    mutable std::atomic<Pins*> table_{nullptr};

    Pins* table() const noexcept {
        return table_.load(std::memory_order_acquire);
    }
    void spill(const DrawingRecordStore<Rec>& source) {
        DrawingPages<Rec> next;
        for (std::int32_t i = 0; i < count_; ++i) next.write(i, source.read(i));
        pages_.emplace(std::move(next));
        memory_ = DrawingRecordStore<Rec>();
        charge_.reset();
    }
    // Every drawing that stands goes to the versioned file, under its own ID.
    void spill_standing() {
        DrawingPages<Rec> next;
        standing_->each([&](std::uint32_t id, const Rec& value) { next.write(id, value); });
        pages_.emplace(std::move(next));
        standing_.reset();
    }
    // What a move leaves behind.
    void start_over() noexcept {
        pages_.reset();
        if (forgets_ && !standing_) standing_.emplace(budget_);
    }
    // False where a borrow outlived all that was kept of its drawing. There
    // is nothing to write it back to.
    bool remains(std::uint32_t id) const {
        if (standing_) return standing_->find(id) != nullptr;
        return !forgets_ || pages_->alive(id);
    }
    // A linefill keeps its lines when it has gone, as long as something is left
    // of it. A drawing of another kind has to be alive.
    bool present(const Rec& rec) const noexcept {
        if constexpr (std::is_same_v<Rec, LinefillRec>) return !forgets_ || rec.alive;
        else return rec.alive;
    }
    // The caller still has the value when a file fails.
    void save(std::uint32_t id, Rec&& value) {
        if (standing_) {
            Rec next(value);
            if (!standing_->edit(id, [&](Rec& rec) { rec = std::move(next); })) spill_standing();
            return;
        }
        if (!pages_) {
            auto& target = memory_.write(id);
            const auto before = bytes(target), after = bytes(value);
            if (after <= before || charge_.acquire(budget_, after - before)) {
                std::swap(target, value);  // moved in, a short text would keep a long one's buffer
                if (after < before) charge_.pin(budget_, charge_.bytes() - (before - after));
                return;
            }
            spill(memory_);
        }
        pages_->write(id, value);
    }
    Rec load_unpinned(std::uint32_t id, ScriptCacheCharge& pin) const {
        if (standing_) {
            if (const auto* record = standing_->find(id)) return *record;
            return drawing_missing_value<Rec>();
        }
        if (pages_) {
            auto record = pages_->read(id, pin, budget_);
            if (forgets_ && !record.alive) return drawing_missing_value<Rec>();
            return record;
        }
        const auto& record = memory_.read(id);
        pin.pin(budget_, bytes(record));
        return record;
    }
    std::shared_ptr<Rec> borrow(std::uint32_t id, bool writable) const {
        {
            std::lock_guard<std::mutex> lock(pins_mutex_);
            if (!pins_) {
                pins_ = std::make_shared<Pins>(budget_);
                table_.store(pins_.get(), std::memory_order_release);
            }
        }
        auto lease = std::make_shared<Lease>(pins_, id);
        std::lock_guard<std::mutex> lock(pins_->mutex);
        auto found = pins_->records.find(id);
        if (found == pins_->records.end()) {
            auto pin = std::make_shared<Pin>();
            pin->value = load_unpinned(id, pin->charge);
            found = pins_->records.emplace(id, std::move(pin)).first;
        }
        lease->pin = found->second;
        auto& pin = *lease->pin;
        pin.account(budget_);
        pin.writable |= writable;
        ++pin.borrowers;
        return std::shared_ptr<Rec>(lease, &pin.value);
    }
    void retire_pin(std::uint32_t id) {
        if (!pins_) return;
        std::lock_guard<std::mutex> lock(pins_->mutex);
        const auto found = pins_->records.find(id);
        if (found != pins_->records.end()) found->second->value.alive = false;
    }
public:
    LegacyDrawingRecords() = default;
    explicit LegacyDrawingRecords(StandingDrawings) : forgets_(true) {
        static_assert(is_builtin_drawing_record_v<Rec>,
                      "arenas of standing drawings are only available for drawing records");
        standing_.emplace(budget_);
    }
    LegacyDrawingRecords(const LegacyDrawingRecords& other)
        : budget_(other.budget_), standing_(other.standing_), pages_(other.pages_),
          count_(other.count_), forgets_(other.forgets_) {
        if (count_ && !pages_ && !standing_) {
            if (charge_.acquire(budget_, other.charge_.bytes())) memory_ = other.memory_;
            else spill(other.memory_);
        }
        // Snapshot both active writers and writes awaiting publication.
        auto* source = other.table();
        if (!source) return;
        std::lock_guard<std::mutex> lock(source->mutex);
        for (auto& [id, pin] : source->records) {
            if (!pin->writable || !remains(id)) continue;
            pin->account(budget_);
            if (pages_) pages_->write(id, pin->value);
            else {
                ScriptCacheCharge copy;
                copy.pin(budget_, bytes(pin->value));
                save(id, Rec(pin->value));
            }
        }
    }
    LegacyDrawingRecords(LegacyDrawingRecords&& other) noexcept
        : budget_(other.budget_), charge_(std::move(other.charge_)),
          memory_(std::move(other.memory_)), standing_(std::move(other.standing_)),
          pages_(std::move(other.pages_)), count_(std::exchange(other.count_, 0)),
          forgets_(other.forgets_), pins_(std::move(other.pins_)), table_(pins_.get()) {
        other.table_.store(nullptr, std::memory_order_relaxed);
        other.start_over();
    }
    LegacyDrawingRecords& operator=(LegacyDrawingRecords&& other) noexcept {
        if (this != &other) {
            budget_ = other.budget_;
            charge_ = std::move(other.charge_);
            memory_ = std::move(other.memory_);
            standing_ = std::move(other.standing_);
            pages_ = std::move(other.pages_);
            count_ = std::exchange(other.count_, 0);
            forgets_ = other.forgets_;
            pins_ = std::move(other.pins_);
            table_.store(pins_.get(), std::memory_order_relaxed);
            other.table_.store(nullptr, std::memory_order_relaxed);
            other.start_over();
        }
        return *this;
    }
    bool forgets() const noexcept { return forgets_; }
    // Not even a direct C++ borrow is left of a removed drawing.
    bool holds_only_standing() const noexcept { return forgets_ && !table(); }
    std::int32_t size() const noexcept { return count_; }
    std::size_t spilled() const noexcept { return pages_ ? count_ : 0; }
    std::uint64_t archive_bytes() const { return pages_ ? pages_->storage_bytes() : 0; }
    // Only the last release schedules work. A const borrow may have picked
    // the pin up again in the meantime. save() consumes the value only on
    // success; an exception leaves both the pin and the pending flag set.
    void flush() {
        if (!pins_) return;
        std::lock_guard<std::mutex> lock(pins_->mutex);
        if (!pins_->pending) return;
        auto& records = pins_->records;
        for (auto it = records.begin(); it != records.end();) {
            auto& pin = *it->second;
            if (pin.borrowers) {
                ++it;
                continue;
            }
            if (remains(it->first)) save(it->first, std::move(pin.value));
            it = records.erase(it);
        }
        pins_->pending = false;
    }
    bool alive(std::uint32_t id) const {
        if (auto* pins = table()) {
            std::lock_guard<std::mutex> lock(pins->mutex);
            const auto it = pins->records.find(id);
            if (it != pins->records.end()) {
                it->second->account(budget_);
                return it->second->value.alive;
            }
        }
        if (standing_) {
            const auto* record = standing_->find(id);
            return record && record->alive;
        }
        return pages_ ? pages_->alive(id) : memory_.read(id).alive;
    }
    Rec load(std::uint32_t id, ScriptCacheCharge& pin) const {
        if (auto* pins = table()) {
            std::lock_guard<std::mutex> lock(pins->mutex);
            const auto found = pins->records.find(id);
            if (found != pins->records.end()) {
                found->second->account(budget_);
                const auto& record = found->second->value;
                pin.pin(budget_, bytes(record));
                return record;
            }
        }
        return load_unpinned(id, pin);
    }
    // One field of a drawing, read where the drawing lies. Nothing else is
    // copied. A missing drawing answers with the na record's field.
    template<class Field>
    auto get(std::uint32_t id, Field field) const {
        const auto of = [&](const Rec& rec) {
            return std::invoke(field, present(rec) ? rec : drawing_missing_record<Rec>());
        };
        if (auto* pins = table()) {
            std::lock_guard<std::mutex> lock(pins->mutex);
            const auto found = pins->records.find(id);
            if (found != pins->records.end()) {
                found->second->account(budget_);
                return of(found->second->value);
            }
        }
        if (standing_) {
            const auto* rec = standing_->find(id);
            return of(rec ? *rec : drawing_missing_record<Rec>());
        }
        if (!pages_) return of(memory_.read(id));
        if constexpr (is_drawing_text_field_v<Field>) {
            ScriptCacheCharge pin;
            auto rec = pages_->read(id, pin, budget_);
            return present(rec) ? std::move(rec.text) : std::string{};
        } else return of(pages_->numbers(id));
    }
    std::shared_ptr<const Rec> read(std::uint32_t id) const { return borrow(id, false); }
    std::shared_ptr<Rec> write(std::uint32_t id) { return borrow(id, true); }
    // Changes a drawing where it lies. A missing one stays as it is.
    template<class Edit>
    void edit(std::uint32_t id, Edit&& apply) {
        if (pins_) {
            std::lock_guard<std::mutex> lock(pins_->mutex);
            const auto found = pins_->records.find(id);
            if (found != pins_->records.end()) {
                auto& pin = *found->second;
                if (present(pin.value)) {
                    if (pin.writable) {
                        apply(pin.value);
                    } else {
                        // A reader must see the edit but its release must not
                        // leave a delayed write. Publish before updating its view.
                        ScriptCacheCharge copy;
                        copy.pin(budget_, bytes(pin.value));
                        Rec next = pin.value;
                        apply(next);
                        if (pages_) pages_->write(id, next);
                        else save(id, Rec(next));
                        pin.value = std::move(next);
                    }
                }
                pin.account(budget_);
                return;
            }
        }
        if (standing_) {
            const auto change = [&](Rec& rec) { if (present(rec)) apply(rec); };
            if (!standing_->edit(id, change)) spill_standing();
            return;
        }
        constexpr bool new_text = is_drawing_text_edit_v<Edit>;
        if (!pages_) {
            const auto& rec = memory_.read(id);
            if (!present(rec)) return;
            if constexpr (new_text) {
                Rec next = drawing_numbers(rec);
                apply(next);
                save(id, std::move(next));
            } else apply(memory_.write(id));
            return;
        }
        Rec next = pages_->numbers(id);
        if (!present(next)) return;
        ScriptCacheCharge pin;
        if constexpr (std::is_same_v<Rec, LabelRec> && !new_text)
            next = pages_->read(id, pin, budget_);  // the file gets the record anew, with its text
        apply(next);
        pages_->write(id, next);
    }
    void erase(std::uint32_t id) {
        if (standing_) standing_->forget(id);
        else if (pages_) pages_->retire(id, forgets_);
        else memory_.write(id).alive = false;
        retire_pin(id);
    }
    // A released slot has no resident record here. Save only its final
    // fields, keyed by logical ID; the slot arena owns the ID sequence.
    void archive(std::uint32_t id, Rec value) {
        value.alive = false;
        if (!pages_) pages_.emplace();
        pages_->write(id, value);
    }
    void append(Rec&& value, const std::deque<std::int32_t>& order,
                std::size_t retire, int declared) {
        if (standing_) {
            // Such an arena has no count, so a new drawing retires none.
            if (standing_->push(value)) {
                ++count_;
                return;
            }
            spill_standing();
        }
        // Linefills have no count of their own to declare: the arena's stands for it.
        const auto limit = std::int64_t{std::max(0, declared)} + kDrawingCollectionBatch;
        const auto previous = charge_.bytes();
        if (!pages_ && (count_ >= limit || !charge_.acquire(budget_, bytes(value))))
            spill(memory_);
        if (pages_) {
            pages_->append(count_, value, order, retire);
        } else {
            try {
                // Unshare all victim blocks before changing a record.
                for (std::size_t i = 0; i < retire; ++i)
                    (void)memory_.write(order[i]);
                memory_.push_back(std::move(value));
            } catch (...) {
                charge_.pin(budget_, previous);
                throw;
            }
            for (std::size_t i = 0; i < retire; ++i) memory_.write(order[i]).alive = false;
        }
        ++count_;
        for (std::size_t i = 0; i < retire; ++i) retire_pin(order[i]);
    }
};

// The settled storage peak of a declaration is its count plus
// kDrawingObservedSlack, for lines, boxes and labels alike.
// The settled peak excludes the pending creation that triggers collection.
template <class Rec>
inline DrawingBoundConfig drawing_bound_from_declared_count(
        std::int32_t declared_count = kDrawingDefaultCount,
        std::uint32_t pending_creation_slots = DrawingBoundConfig{}.pending_creation_slots) {
    static_assert(std::is_same_v<Rec, LineRec> || std::is_same_v<Rec, BoxRec>
                      || std::is_same_v<Rec, LabelRec>,
                  "this default requires a declared count for line, box, or label");
    // A strategy() header count a script wrote: strategy_settings_rejected,
    // naming the field of this kind, raised as the std::invalid_argument it
    // always was (the same English).
    if (declared_count < 0
        || declared_count > std::numeric_limits<std::int32_t>::max() - kDrawingObservedSlack)
        throw coded<std::invalid_argument>(RunFailureCode::strategy_settings_rejected,
                                           {{"field", drawing_count_field<Rec>()}},
                                           "drawing declared count is outside the int32 domain");
    return {static_cast<std::int32_t>(declared_count + kDrawingObservedSlack),
            pending_creation_slots};
}

// Linefill has no declared-count field.  Its default bound is
// kDrawingLinefillObservedBound, kept as a caller-settable parameter
// rather than derived from the count of another kind.
inline DrawingBoundConfig drawing_bound_from_linefill_sample(
        std::int32_t sampled_bound = kDrawingLinefillObservedBound,
        std::uint32_t pending_creation_slots = DrawingBoundConfig{}.pending_creation_slots) {
    return drawing_bound(sampled_bound, pending_creation_slots);
}

struct DrawingLabelSource {
    std::mutex mutex;
    std::shared_ptr<ScriptCacheBudget> budget = script_cache_slot();

    // The slot, not the arena's shared budget, owns spilled text. Copies of
    // that slot share its bytes until the last slot is replaced or released.
    static std::shared_ptr<ScratchFile> spill(const std::string& text) {
        auto file = std::make_shared<ScratchFile>();
        file->open("pineforge-drawing");
        file->write(0, text.data(), text.size());
        return file;
    }
};

template<class Rec>
struct DrawingSlot {
    std::int32_t logical_id = -1;
    std::optional<Rec> value;
    Rec load(ScriptCacheCharge&) const { return *value; }
    const Rec& borrow() const { return *value; }
    Rec& borrow() { return *value; }
    template<class Edit>
    void edit(Edit&& apply) { apply(*value); }
};

// The explicit-slot path reuses deleted slots. Its geometry is already
// bounded by the declaration; only the variable-size text needs paging.
template<>
struct DrawingSlot<LabelRec> {
    std::int32_t logical_id = -1;
    mutable std::optional<LabelRec> value;
    std::shared_ptr<DrawingLabelSource> source;
    mutable ScriptCacheCharge charge;
    mutable std::shared_ptr<ScratchFile> text_file;
    std::size_t length = 0;
    mutable bool escaped = false;

    DrawingSlot() = default;
    DrawingSlot(DrawingSlot&&) noexcept = default;
    DrawingSlot& operator=(DrawingSlot&&) noexcept = default;
    DrawingSlot(const DrawingSlot& other)
        : logical_id(other.logical_id), source(other.source) {
        if (!other.value) return;
        std::lock_guard<std::mutex> lock(source->mutex);
        const auto& r = *other.value;
        value.emplace(LabelRec{r.x, r.y, r.xloc, r.yloc, {}, r.alive});
        if (other.text_file) {
            text_file = other.text_file;
            length = other.length;
        } else if (charge.acquire(source->budget, r.text.size())) {
            value->text = r.text;
        } else {
            text_file = source->spill(r.text);
            length = r.text.size();
        }
    }
    DrawingSlot(std::int32_t id, LabelRec&& record, std::shared_ptr<DrawingLabelSource> owner)
        : logical_id(id), value(std::move(record)), source(std::move(owner)) {
        auto& text = value->text;
        if (!text.empty() && !charge.acquire(source->budget, text.capacity())) {
            std::lock_guard<std::mutex> lock(source->mutex);
            text_file = source->spill(text);
            length = text.size();
            std::string{}.swap(text);
        }
    }
    LabelRec load(ScriptCacheCharge& pin) const {
        std::lock_guard<std::mutex> lock(source->mutex);
        pin.pin(source->budget, text_file ? length : value->text.size());
        auto result = *value;
        if (text_file) {
            result.text.resize(length);
            if (length) text_file->read(0, result.text.data(), length);
        }
        return result;
    }
    const LabelRec& borrow() const {
        std::lock_guard<std::mutex> lock(source->mutex);
        if (text_file) {
            ScriptCacheCharge pin;
            pin.pin(source->budget, length);
            std::string text(length, '\0');
            if (length) text_file->read(0, text.data(), length);
            value->text.swap(text);
            charge = std::move(pin);
            text_file.reset();
        }
        escaped = true;
        charge.pin(source->budget, value->text.capacity());
        return *value;
    }
    LabelRec& borrow() {
        (void)std::as_const(*this).borrow();
        return *value;
    }
    template<class Edit>
    void edit(Edit&& apply) {
        if (escaped) {
            apply(*value);
            charge.pin(source->budget, value->text.capacity());
            return;
        }
        if constexpr (is_drawing_text_edit_v<Edit>) {
            auto record = drawing_numbers(*value);
            apply(record);
            *this = DrawingSlot(logical_id, std::move(record), source);
        } else apply(*value);  // its text stays where it is, in memory or in a file
    }
};

template <class Rec>
struct BoundDrawingState {
    using Slot = DrawingSlot<Rec>;
    struct DirectoryEntry {
        std::int32_t logical_id;
        std::uint32_t slot;
    };

    static std::size_t storage_slots(DrawingBoundConfig config) {
        if (config.slot_bound < 0)
            throw coded<std::invalid_argument>(RunFailureCode::engine_invariant, {},
                                               "drawing slot bound must be nonnegative");
        const std::uint64_t total = std::min(
            static_cast<std::uint64_t>(config.slot_bound) + config.pending_creation_slots,
            static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()));
        if (total > std::numeric_limits<std::size_t>::max())
            throw coded<std::length_error>(RunFailureCode::engine_invariant, {},
                                           "drawing slot storage size overflow");
        return static_cast<std::size_t>(total);
    }

    explicit BoundDrawingState(DrawingBoundConfig config)
        : slot_bound(config.slot_bound),
          pending_creation_slots(config.pending_creation_slots) {
        const std::size_t count = storage_slots(config);
        if constexpr (std::is_same_v<Rec, LabelRec>) labels = std::make_shared<DrawingLabelSource>();
        directory.reserve(count);
        for (std::size_t i = 0; i < count; ++i) slots.push_back(Slot{});
    }

    // A copy of the state is what a checkpoint of an arena pays once per script
    // execution that writes it.  It shares the slots' blocks (O(1) once they are
    // blocks; the first copy of the vector a fresh state starts as builds them)
    // and copies the directory and the order, one entry per occupant.  The
    // directory gets the room it can ever need, so a creation never reallocates it.
    BoundDrawingState(const BoundDrawingState& other)
        : labels(other.labels), slots(other.slots), order(other.order), next_id(other.next_id),
          slot_bound(other.slot_bound),
          pending_creation_slots(other.pending_creation_slots),
          free_from(other.free_from) {
        directory.reserve(static_cast<std::size_t>(other.slots.size()));
        directory.assign(other.directory.begin(), other.directory.end());
    }

    // The slots live in blocks of 32 that copies of the state share, like the
    // records of an unbound arena: a write copies the one block it reaches, and
    // only while another copy still holds it.
    std::shared_ptr<DrawingLabelSource> labels;
    DrawingRecordStore<Slot> slots;
    std::vector<DirectoryEntry> directory; // sorted; contains occupied IDs only
    std::deque<std::int32_t> order;
    std::int64_t next_id = 0;
    std::int32_t slot_bound = 0;
    std::uint32_t pending_creation_slots = 0;
    // Every slot below this index has an occupant; a creation's search for the
    // lowest free slot starts here, and a deletion lowers it to the slot it frees.
    std::uint32_t free_from = 0;

    std::size_t slot_count() const noexcept { return static_cast<std::size_t>(slots.size()); }

    std::int32_t slot_for(std::int32_t id) const noexcept {
        const auto it = std::lower_bound(
            directory.begin(), directory.end(), id,
            [](const DirectoryEntry& entry, std::int32_t value) {
                return entry.logical_id < value;
            });
        if (it == directory.end() || it->logical_id != id) return -1;
        // A directory hit with no matching occupant is internal corruption,
        // never a stale drawing.  It cannot be produced by public operations.
        if (it->slot >= slot_count()) std::terminate();
        const Slot& candidate = slots.read(it->slot);
        if (!candidate.value || candidate.logical_id != id) std::terminate();
        return static_cast<std::int32_t>(it->slot);
    }

    // Directory and order have the same creation order. A deletion retires
    // one entry in place; a batch runs on a staged state and history.
    void retire(std::size_t first, std::size_t count, LegacyDrawingRecords<Rec>& history) {
        for (std::size_t i = first; i < first + count; ++i) {
            const auto slot = directory[i].slot;
            auto& target = slots.write(slot);
            ScriptCacheCharge pin;
            history.archive(target.logical_id, target.load(pin));
            target = Slot{};
            free_from = std::min(free_from, slot);
        }
        directory.erase(directory.begin() + first, directory.begin() + first + count);
        order.erase(order.begin() + first, order.begin() + first + count);
    }

    // The lowest slot with no occupant, or slot_count() when there is none.
    std::size_t free_slot() const noexcept {
        const std::size_t count = slot_count();
        for (std::size_t i = free_from; i < count; ++i)
            if (!slots.read(static_cast<std::uint32_t>(i)).value) return i;
        return count;
    }
};

// True once this program has made an arena that also keeps the drawings that
// its script removed. Only arenas of StandingDrawings do not. No plan of a
// run's memory can count them before the run, so it names them.
inline std::atomic<bool> keeps_removed_drawings{false};

} // namespace detail

template <class Rec>
inline DrawingBoundConfig drawing_bound_from_declared_count(
        std::int32_t declared_count = detail::kDrawingDefaultCount,
        std::uint32_t pending_creation_slots = DrawingBoundConfig{}.pending_creation_slots) {
    // Kept at the earlier value.
    // Label and box declarations specify storage. Only a line declaration sets a limit.
    return detail::drawing_bound_from_declared_count<Rec>(
        declared_count, pending_creation_slots);
}

template <>
inline DrawingBoundConfig drawing_bound_from_declared_count<LineRec>(
        std::int32_t declared_count, std::uint32_t pending_creation_slots) {
    auto config = detail::drawing_bound_from_declared_count<LineRec>(
        declared_count, pending_creation_slots);
    config.line_limit = static_cast<std::uint32_t>(declared_count);
    return config;
}

using detail::drawing_bound_from_linefill_sample;

// ---- arena template (spec §3.4) --------------------------------------------
// The default constructor retains legacy ID and collection semantics. A
// DrawingBoundConfig selects the bounded path: logical IDs remain monotonic,
// only occupied IDs are in the sorted directory, and physical slots are
// reclaimed on delete. Generic records keep their direct references.
template <class Rec>
class DrawingArena {
    friend struct detail::DrawingBuiltinAccess;
    friend struct detail::DrawingArenaTestAccess;
    using Records = std::conditional_t<detail::is_builtin_drawing_record_v<Rec>,
                                       detail::LegacyDrawingRecords<Rec>,
                                       detail::DrawingRecordStore<Rec>>;
    Records recs_;
    std::deque<int32_t> order_;
    int cap_;
    std::shared_ptr<detail::BoundDrawingState<Rec>> bound_;
    std::optional<DrawingBoundConfig> bound_config_;
    detail::DrawingStaleSink<Rec> stale_sink_;
    // The last typed allocation outcome is part of the arena value.  A
    // failed bound admission records its diagnostic without changing the
    // logical image; ordinary reads and edits leave it unchanged.  A later
    // successful typed allocation records status `ok`.  ID exhaustion throws
    // before this value is changed.
    DrawingAllocationDiagnostic last_allocation_diagnostic_{};

    static constexpr std::int64_t kIdExclusive = detail::kDrawingIdExclusive;

    // Count the incoming drawing toward the peak, but only retire older
    // drawings. Even a zero declaration must leave the new handle live.
    static std::size_t retirement_count(std::size_t live, std::size_t peak,
                                        std::size_t declared) noexcept {
        const auto required = live + 1;
        if (required <= peak || required <= declared) return 0;
        return std::min(live, required - declared);
    }

    void flush_borrows() {
        if constexpr (detail::is_builtin_drawing_record_v<Rec>) recs_.flush();
    }

    void check_id(int32_t id) const {
        if (id >= 0 && id < size()) return;
        if constexpr (detail::is_builtin_drawing_record_v<Rec>)
            detail::drawing_na_error(detail::drawing_object_code<Rec>(),
                                     "drawing access on na handle");
        else
            throw coded<pine_drawing_error>(RunFailureCode::engine_invariant, {},
                                            "drawing access on na handle");
    }

    // Gives this arena a state of its own when a checkpoint or another arena
    // still shares it.  The copy shares the slots' blocks, so it costs O(1) in the
    // records (plus the directory and the order: an integer per occupant), and a
    // refusal to allocate it leaves bound_ as it was.
    void ensure_bound_unique() {
        if (bound_ && !bound_.unique())
            bound_ = std::make_shared<detail::BoundDrawingState<Rec>>(*bound_);
    }

    const Rec& bound_read(int32_t id) const {
        const std::int32_t slot = bound_->slot_for(id);
        if (slot < 0) return detail::drawing_missing_record<Rec>();
        return bound_->slots.read(static_cast<std::uint32_t>(slot)).borrow();
    }

    Rec& bound_write(int32_t id) {
        const std::int32_t slot = bound_->slot_for(id);
        if (slot < 0) {
            stale_sink_.reset();
            return stale_sink_.value;
        }
        ensure_bound_unique();  // a copy of the state has the same slots
        stale_sink_.reset();
        return bound_->slots.write(static_cast<std::uint32_t>(slot)).borrow();
    }

    // The part of alive() that is too long for a script's loop.
    [[gnu::noinline]] bool find_alive(int32_t id) const {
        if (!bound_) return id >= 0 && id < recs_.size() && recs_.alive(id);
        const std::int32_t slot = (id >= 0) ? bound_->slot_for(id) : -1;
        return slot >= 0
            && bound_->slots.read(static_cast<std::uint32_t>(slot)).value->alive;
    }

    // The three writes of a bounded arena -- creation, deletion and an edit --
    // change the arena's own state in place, after ensure_bound_unique().  Each
    // does every step that can allocate or throw (the private copy of the state,
    // the copy of the block the slot is in, the order's growth) before its first
    // change, and only steps that cannot throw after it, so a refused allocation
    // leaves the arena equal to what it was and the checkpoint it was copied from
    // untouched (tests/test_drawing_slot_atomicity.cpp).
public:
    explicit DrawingArena(int cap = detail::kDrawingDefaultCount) : cap_(cap) {
        detail::keeps_removed_drawings = true;
    }
    explicit DrawingArena(StandingDrawings tag)
        : recs_(tag), cap_(std::numeric_limits<int>::max()) {}
    explicit DrawingArena(DrawingBoundConfig config)
        : cap_(config.slot_bound), bound_config_(config) {
        static_assert(detail::is_builtin_drawing_record_v<Rec>,
                      "bounded arenas are only available for drawing records");
        static_assert(!std::is_same_v<Rec, LinefillRec>,
                      "bounded linefill deletion lifetime is not yet specified");
        if (config.slot_bound < 0)
            throw coded<std::invalid_argument>(RunFailureCode::engine_invariant, {},
                                               "drawing slot bound must be nonnegative");
        bound_ = std::make_shared<detail::BoundDrawingState<Rec>>(config);
        detail::keeps_removed_drawings = true;
    }

    DrawingArena(const DrawingArena& other)
        : recs_(other.recs_), order_(other.order_), cap_(other.cap_),
          bound_(other.bound_), bound_config_(other.bound_config_),
          stale_sink_(), last_allocation_diagnostic_(other.last_allocation_diagnostic_) {
        other.stale_sink_.reset();
    }

    DrawingArena& operator=(const DrawingArena& other) {
        flush_borrows();
        if (this != &other) {
            // All fallible work precedes publication and either sink reset.
            Records records(other.recs_);
            auto order = other.order_;
            auto state = other.bound_;
            recs_ = std::move(records);
            order_.swap(order);
            cap_ = other.cap_;
            bound_.swap(state);
            bound_config_ = other.bound_config_;
            last_allocation_diagnostic_ = other.last_allocation_diagnostic_;
            other.stale_sink_.reset();
        }
        stale_sink_.reset();
        return *this;
    }

    // A moved-from arena is empty and keeps its legacy cap.  Bound state is
    // transferred as one value; its source is left with no issued IDs.
    DrawingArena(DrawingArena&& other)
        : recs_(std::move(other.recs_)), order_(std::move(other.order_)),
          cap_(other.cap_), bound_(std::move(other.bound_)),
          bound_config_(other.bound_config_),
          stale_sink_(std::move(other.stale_sink_)),
          last_allocation_diagnostic_(other.last_allocation_diagnostic_) {
        other.order_.clear();
        other.last_allocation_diagnostic_ = {};
    }

    DrawingArena& operator=(DrawingArena&& other) noexcept(!detail::is_builtin_drawing_record_v<Rec>) {
        flush_borrows();
        if (this != &other) {
            recs_ = std::move(other.recs_);
            order_ = std::move(other.order_);
            bound_ = std::move(other.bound_);
            bound_config_ = other.bound_config_;
            stale_sink_ = std::move(other.stale_sink_);
            last_allocation_diagnostic_ = other.last_allocation_diagnostic_;
            other.order_.clear();
            cap_ = other.cap_;
            other.last_allocation_diagnostic_ = {};
        }
        stale_sink_.reset();
        return *this;
    }

    // Stage a trim and the incoming drawing together so a failed allocation
    // cannot leave a checkpoint or the live arena with a partial edit.
    [[nodiscard]] DrawingAllocationResult try_alloc(Rec r) {
        static_assert(detail::is_builtin_drawing_record_v<Rec>,
                      "slot allocation requires a builtin drawing record");
        flush_borrows();
        if (!bound_config_)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "typed drawing allocation requires a slot arena");
        DrawingAllocationDiagnostic diagnostic{};
        diagnostic.kind = detail::drawing_kind_of<Rec>();
        diagnostic.configured_bound = bound_config_->slot_bound;
        diagnostic.pending_creation_slots = bound_config_->pending_creation_slots;
        const std::int64_t next_id = bound_ ? bound_->next_id : 0;
        if (next_id >= kIdExclusive) {
            diagnostic.status = DrawingAllocationStatus::pine_drawing_id_exhausted;
            return {diagnostic, std::nullopt};
        }
        const auto live = occupied_slots();
        std::uint64_t required = live + 1u;
        diagnostic.required_slots = required;
        using State = detail::BoundDrawingState<Rec>;
        std::shared_ptr<State> collected;
        std::optional<Records> history;
        const auto retire = retirement_count(live, bound_config_->slot_bound,
                                             bound_config_->line_limit.value_or(kIdExclusive));
        if (retire) {
            collected = std::make_shared<State>(*bound_);
            collected->retire(0, retire, history.emplace(recs_));
            required -= retire;
        }
        const auto available = detail::BoundDrawingState<Rec>::storage_slots(*bound_config_);
        if (required > available) {
            diagnostic.status = DrawingAllocationStatus::drawing_slot_bound_exceeded;
            last_allocation_diagnostic_ = diagnostic;
            return {diagnostic, std::nullopt};
        }
        if (!collected) {
            if (bound_) ensure_bound_unique();
            else bound_ = std::make_shared<State>(*bound_config_);
        }
        State& state = collected ? *collected : *bound_;
        const std::size_t slot = state.free_slot();
        if (slot >= state.slot_count()) std::terminate(); // corrupt occupied count
        const std::int32_t id = static_cast<std::int32_t>(next_id);
        auto& target = state.slots.write(static_cast<std::uint32_t>(slot));
        r.alive = true;
        typename State::Slot pending;
        if constexpr (std::is_same_v<Rec, LabelRec>)
            pending = detail::DrawingSlot<LabelRec>(id, std::move(r), state.labels);
        else {
            pending.logical_id = id;
            pending.value.emplace(std::move(r));
        }
        state.directory.reserve(state.directory.size() + 1);
        state.order.push_back(id);
        // Nothing below can throw.
        target = std::move(pending);
        state.directory.push_back({id, static_cast<std::uint32_t>(slot)});
        state.next_id = next_id + 1;
        state.free_from = static_cast<std::uint32_t>(slot) + 1;
        if (collected) {
            bound_.swap(collected);
            recs_ = std::move(*history);
        }
        stale_sink_.reset();
        last_allocation_diagnostic_ = diagnostic;
        return {diagnostic, id};
    }

    int32_t alloc(Rec r) {
        flush_borrows();
        // The legacy integer-only entry has no status channel.  Binding the
        // new path requires its typed creation lowering first; do not convert
        // a slot invariant into an NA handle or a script drawing error.
        if (bound_config_)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "slot drawing creation requires try_alloc");
        if (static_cast<std::int64_t>(recs_.size()) >= kIdExclusive) {
            if constexpr (detail::is_builtin_drawing_record_v<Rec>)
                detail::drawing_id_exhausted_error(detail::reference_name(detail::drawing_object_code<Rec>()));
            else
                detail::drawing_id_exhausted_error("generic");
        }

        const auto declared = static_cast<std::size_t>(std::max(0, cap_));
        const auto retire = retirement_count(occupied_slots(),
                                             declared + detail::kDrawingObservedSlack, declared);

        // Unshare every affected block before retiring any record.
        if constexpr (!detail::is_builtin_drawing_record_v<Rec>) {
            for (std::size_t i = 0; i < retire; ++i)
                (void)recs_.write(static_cast<std::uint32_t>(order_[i]));
        }
        const std::int32_t id = recs_.size();
        r.alive = true;
        order_.push_back(id);
        try {
            if constexpr (detail::is_builtin_drawing_record_v<Rec>)
                recs_.append(std::move(r), order_, retire, cap_);
            else recs_.push_back(std::move(r));
        } catch (...) {
            order_.pop_back();
            throw;
        }
        for (std::size_t i = 0; i < retire; ++i) {
            if constexpr (!detail::is_builtin_drawing_record_v<Rec>)
                recs_.write(static_cast<std::uint32_t>(order_.front())).alive = false;
            order_.pop_front();
        }
        return id;
    }

    void erase(int32_t id) {
        flush_borrows();
        if (!alive(id)) return;
        if constexpr (detail::is_builtin_drawing_record_v<Rec>) {
            if (bound_) {
                ensure_bound_unique();
                const auto& ids = bound_->order;
                const auto it = std::lower_bound(ids.begin(), ids.end(), id);
                if (it == ids.end() || *it != id) std::terminate();
                bound_->retire(static_cast<std::size_t>(it - ids.begin()), 1, recs_);
                stale_sink_.reset();
                return;
            }
            recs_.erase(id);
        } else recs_.write(static_cast<std::uint32_t>(id)).alive = false;
        // IDs rise in the order, and a script mostly removes its oldest or its
        // newest drawing.
        if (order_.empty()) return;
        if (order_.front() == id) order_.pop_front();
        else if (order_.back() == id) order_.pop_back();
        else {
            const auto it = std::lower_bound(order_.begin(), order_.end(), id);
            if (it != order_.end() && *it == id) order_.erase(it);
        }
    }

    bool alive(int32_t id) const {
        if constexpr (detail::is_builtin_drawing_record_v<Rec>) {
            // A script may ask on every bar about all that it ever drew. The order holds what
            // stands, the oldest first: what went before that needs neither a look nor a call.
            if (recs_.holds_only_standing() && (order_.empty() || id < order_.front())) return false;
            return find_alive(id);
        } else {
            return id >= 0 && id < recs_.size()
                && recs_.read(static_cast<std::uint32_t>(id)).alive;
        }
    }

    std::size_t spilled_records() const noexcept {
        if constexpr (detail::is_builtin_drawing_record_v<Rec>) return recs_.spilled();
        else return 0;
    }

    // Backing extents reachable from this version, including paged text
    // and index nodes. A shared prefix is counted once.
    std::uint64_t archive_bytes() const { return recs_.archive_bytes(); }

    // Exclusive ID bound for handle validation, including retired IDs.
    // Script counts and both allocation paths use the live order instead.
    int32_t size() const {
        if (bound_) return static_cast<int32_t>(bound_->next_id);
        return recs_.size();
    }

    DrawingAccessStatus access_status(int32_t id) const noexcept {
        if (id < 0) return DrawingAccessStatus::invalid;
        if (bound_) {
            if (static_cast<std::int64_t>(id) >= bound_->next_id)
                return DrawingAccessStatus::invalid;
            return bound_->slot_for(id) < 0 ? DrawingAccessStatus::stale
                                            : DrawingAccessStatus::present;
        }
        return id >= recs_.size() ? DrawingAccessStatus::invalid
                                   : DrawingAccessStatus::present;
    }

    bool is_bound() const noexcept { return bound_config_.has_value(); }
    std::int32_t slot_bound() const noexcept {
        return bound_config_ ? bound_config_->slot_bound : 0;
    }
    std::uint32_t pending_creation_slots() const noexcept {
        return bound_config_ ? bound_config_->pending_creation_slots : 0;
    }
    std::size_t occupied_slots() const noexcept {
        return order().size();
    }
    DrawingAllocationDiagnostic last_allocation_diagnostic() const noexcept {
        return last_allocation_diagnostic_;
    }

    // Keep the holder while using *held or held->field. A declared-count
    // drawing lives through its last holder, even across deletion or arena
    // replacement. A released writer is saved on the next non-const call.
    // Empty owners alias explicit slots (until replacement or deletion),
    // the immutable missing record or the discard sink (until reset).
    decltype(auto) at(int32_t id) {
        flush_borrows();
        check_id(id);
        if constexpr (detail::is_builtin_drawing_record_v<Rec>) {
            if (bound_config_) return std::shared_ptr<Rec>(std::shared_ptr<Rec>{}, &bound_write(id));
        }
        return recs_.write(static_cast<std::uint32_t>(id));
    }

    decltype(auto) at(int32_t id) const {
        check_id(id);
        if constexpr (detail::is_builtin_drawing_record_v<Rec>) {
            if (bound_config_)
                return std::shared_ptr<const Rec>(std::shared_ptr<const Rec>{}, &bound_read(id));
        }
        return recs_.read(static_cast<std::uint32_t>(id));
    }

    const std::deque<int32_t>& order() const noexcept {
        return bound_ ? bound_->order : order_;
    }
};

// ---- shared helpers --------------------------------------------------------
// Same holder and lifetime as at(): keep it while using * or ->. Invalid
// handles throw; deleted declared-count drawings retain their fields.
template <class Rec, class Handle>
inline decltype(auto) pf_require_live(DrawingArena<Rec>& a, Handle h) {
    return a.at(h.id);
}
template <class Rec, class Handle>
inline decltype(auto) pf_require_live(const DrawingArena<Rec>& a, Handle h) {
    return a.at(h.id);
}

namespace detail {

// Bound setters use the same checked destination as mutable borrows.
// Resident records outlive deletion, so their getters and setters check liveness.
struct DrawingBuiltinAccess {
    template <class Rec, class Handle>
    static bool missing(const DrawingArena<Rec>& a, Handle h) {
        if (a.bound_config_) {
            if (!a.bound_) return false; // no issued IDs in a moved-from arena
            const auto slot = a.bound_->slot_for(h.id);
            return slot < 0
                || !a.bound_->slots.read(static_cast<std::uint32_t>(slot)).value->alive;
        }
        // A resident linefill is missing only where nothing is left of it;
        // another kind is once not alive.
        if constexpr (std::is_same_v<Rec, LinefillRec>)
            if (!a.recs_.forgets()) return false;
        return !a.alive(h.id);
    }

    template <class Rec, class Handle>
    static std::shared_ptr<const Rec> read(const DrawingArena<Rec>& a, Handle h) {
        a.check_id(h.id);
        // A missing record reads as the na record.
        if (missing(a, h))
            return std::shared_ptr<const Rec>(std::shared_ptr<const Rec>{}, &drawing_missing_record<Rec>());
        return a.at(h.id);
    }

    // A normal getter reads its one field where the drawing lies. It copies
    // nothing else, and no reference into the record store escapes.
    template <class Rec, class Handle, class Field>
    static auto get(const DrawingArena<Rec>& a, Handle h, Field field) {
        if (h.id < 0 || h.id >= a.size())
            drawing_na_error(drawing_object_code<Rec>(), "drawing access on na handle");
        if (!a.bound_) return a.recs_.get(static_cast<std::uint32_t>(h.id), field);
        const auto found = a.bound_->slot_for(h.id);
        const auto* slot = found < 0 ? nullptr
            : &a.bound_->slots.read(static_cast<std::uint32_t>(found));
        if constexpr (is_drawing_text_field_v<Field>) {
            ScriptCacheCharge pin;
            return slot && slot->value->alive ? slot->load(pin).text : std::string{};
        } else {
            return std::invoke(field, slot && slot->value->alive ? *slot->value
                                                                 : drawing_missing_record<Rec>());
        }
    }

    template <class Rec, class Handle>
    static bool can_copy(DrawingArena<Rec>& a, Handle h) {
        a.flush_borrows();
        if (a.access_status(h.id) == DrawingAccessStatus::invalid) return false;
        if (a.recs_.forgets() && !a.alive(h.id))
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "nothing is left of a removed drawing to copy in an arena "
                                          "of standing drawings");
        return true;
    }

    // An issued ID names its fields even when it no longer occupies a slot.
    // Only getters substitute a missing value for a dead drawing.
    template <class Rec, class Handle>
    static Rec copy_source(const DrawingArena<Rec>& a, Handle h) {
        ScriptCacheCharge pin;
        const auto slot = a.bound_ ? a.bound_->slot_for(h.id) : -1;
        if (slot >= 0) return a.bound_->slots.read(slot).load(pin);
        return a.recs_.load(h.id, pin);
    }

    template <class Rec, class Handle, class Edit>
    static void edit(DrawingArena<Rec>& a, Handle h, Edit&& apply) {
        a.flush_borrows();
        a.check_id(h.id);
        if (a.bound_config_) {
            const auto slot = a.bound_->slot_for(h.id);
            if (slot >= 0) {
                a.ensure_bound_unique();  // a copy of the state has the same slots
                a.stale_sink_.reset();
                a.bound_->slots.write(slot).edit(std::forward<Edit>(apply));
                return;
            }
            a.stale_sink_.reset();
            apply(a.stale_sink_.value);
            // Release any text moved into the discard destination.
            a.stale_sink_.reset();
            return;
        }
        // An edit of a missing resident record changes nothing.
        a.recs_.edit(h.id, std::forward<Edit>(apply));
    }
};

// The resident arena collects in batches. Bound allocation consumes the
// typed result: a slot-bound outcome is the script-visible NA handle,
// while ID exhaustion remains a typed C++ error.
template <class Handle, class Rec>
inline Handle drawing_builtin_allocate(DrawingArena<Rec>& arena, Rec&& record) {
    if (!arena.is_bound())
        return Handle{arena.alloc(std::forward<Rec>(record))};

    const DrawingAllocationResult result = arena.try_alloc(std::forward<Rec>(record));
    switch (result.diagnostic.status) {
    case DrawingAllocationStatus::ok:
        if (!result.id) std::terminate();
        return Handle{*result.id};
    case DrawingAllocationStatus::drawing_slot_bound_exceeded:
        return Handle{};
    case DrawingAllocationStatus::pine_drawing_id_exhausted:
        drawing_id_exhausted_error(reference_name(drawing_object_code<Rec>()));
    }
    std::terminate();
}

// Snapshot the source before allocating the new drawing can retire a batch.
template <class Rec, class Handle>
inline Handle drawing_builtin_copy(DrawingArena<Rec>& arena, Handle source) {
    if (!DrawingBuiltinAccess::can_copy(arena, source)) return Handle{};
    Rec value = DrawingBuiltinAccess::copy_source(arena, source);
    return drawing_builtin_allocate<Handle>(arena, std::move(value));
}

} // namespace detail

// Selects the x-coordinate a ChartPoint contributes for a given xloc.
inline int64_t pf_point_x(const ChartPoint& p, XLoc xloc) {
    return (xloc == XLoc::bar_time) ? p.time : p.index;
}

// ============================ line ==========================================
inline Line pf_line_new(DrawingArena<LineRec>& a, int64_t x1, double y1, int64_t x2, double y2,
                        XLoc xloc = XLoc::bar_index, bool el = false, bool er = false) {
    // *_new(na,na,na,na) allocates a LIVE record with na coords (NOT a na handle).
    return detail::drawing_builtin_allocate<Line>(
        a, LineRec{ x1, x2, y1, y2, xloc, el, er, true });
}
inline Line pf_line_new_pts(DrawingArena<LineRec>& a, ChartPoint p1, ChartPoint p2,
                            XLoc xloc = XLoc::bar_index) {
    return detail::drawing_builtin_allocate<Line>(
        a, LineRec{ pf_point_x(p1, xloc), pf_point_x(p2, xloc),
                    p1.price, p2.price, xloc, false, false, true });
}

inline int64_t pf_line_get_x1(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::get(a, h, &LineRec::x1); }
inline int64_t pf_line_get_x2(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::get(a, h, &LineRec::x2); }
inline double  pf_line_get_y1(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::get(a, h, &LineRec::y1); }
inline double  pf_line_get_y2(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::get(a, h, &LineRec::y2); }

inline void pf_line_set_x1(DrawingArena<LineRec>& a, Line h, int64_t v) { detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x1 = v; }); }
inline void pf_line_set_x2(DrawingArena<LineRec>& a, Line h, int64_t v) { detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x2 = v; }); }
inline void pf_line_set_y1(DrawingArena<LineRec>& a, Line h, double v)  { detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.y1 = v; }); }
inline void pf_line_set_y2(DrawingArena<LineRec>& a, Line h, double v)  { detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.y2 = v; }); }
inline void pf_line_set_xy1(DrawingArena<LineRec>& a, Line h, int64_t x, double y) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x1 = x; r.y1 = y; });
}
inline void pf_line_set_xy2(DrawingArena<LineRec>& a, Line h, int64_t x, double y) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x2 = x; r.y2 = y; });
}
inline void pf_line_set_first_point(DrawingArena<LineRec>& a, Line h, ChartPoint p) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x1 = pf_point_x(p, r.xloc); r.y1 = p.price; });
}
inline void pf_line_set_second_point(DrawingArena<LineRec>& a, Line h, ChartPoint p) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x2 = pf_point_x(p, r.xloc); r.y2 = p.price; });
}
inline void pf_line_set_xloc(DrawingArena<LineRec>& a, Line h, int64_t x1, int64_t x2, XLoc xloc) {
    // REINTERPRET: stores new numbers + flag; does NOT convert coord spaces (spec §3.9).
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x1 = x1; r.x2 = x2; r.xloc = xloc; });
}

// real computation: infinite line, ignores extend; valid for xloc.bar_index (spec §3.6).
inline double pf_line_get_price(DrawingArena<LineRec>& a, Line h, int64_t x) {
    // A missing line reads as the na record, so its price is na.
    return detail::DrawingBuiltinAccess::get(a, h, [x](const LineRec& r) {
        if (r.xloc == XLoc::bar_time)                 // bar_time lines are an argument error
            detail::drawing_argument_error("line.get_price", "xloc",
                                           DiagnosticCode::index_required,
                                           "line.get_price requires xloc.bar_index");
        if (r.x1 == r.x2) return na<double>();              // degenerate vertical -> na
        return r.y1 + (r.y2 - r.y1) / (double)(r.x2 - r.x1) * (double)(x - r.x1); // infinite line, ignores extend
    });
}

inline Line pf_line_copy(DrawingArena<LineRec>& a, Line h) {
    return detail::drawing_builtin_copy(a, h);
}
inline void pf_line_delete(DrawingArena<LineRec>& a, Line h) { a.erase(h.id); } // silent no-op on na/dead

// ============================ box ===========================================
inline Box pf_box_new(DrawingArena<BoxRec>& a, int64_t left, double top, int64_t right, double bottom,
                      XLoc xloc = XLoc::bar_index) {
    return detail::drawing_builtin_allocate<Box>(
        a, BoxRec{ left, right, top, bottom, xloc, true });
}
inline Box pf_box_new_pts(DrawingArena<BoxRec>& a, ChartPoint top_left, ChartPoint bottom_right,
                          XLoc xloc = XLoc::bar_index) {
    return detail::drawing_builtin_allocate<Box>(
        a, BoxRec{ pf_point_x(top_left, xloc), pf_point_x(bottom_right, xloc),
                   top_left.price, bottom_right.price, xloc, true });
}

inline int64_t pf_box_get_left  (DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::get(a, h, &BoxRec::left); }
inline int64_t pf_box_get_right (DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::get(a, h, &BoxRec::right); }
inline double  pf_box_get_top   (DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::get(a, h, &BoxRec::top); }
inline double  pf_box_get_bottom(DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::get(a, h, &BoxRec::bottom); }

inline void pf_box_set_left  (DrawingArena<BoxRec>& a, Box h, int64_t v) { detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.left = v; }); }
inline void pf_box_set_right (DrawingArena<BoxRec>& a, Box h, int64_t v) { detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.right = v; }); }
inline void pf_box_set_top   (DrawingArena<BoxRec>& a, Box h, double v)  { detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.top = v; }); }
inline void pf_box_set_bottom(DrawingArena<BoxRec>& a, Box h, double v)  { detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.bottom = v; }); }
inline void pf_box_set_lefttop(DrawingArena<BoxRec>& a, Box h, int64_t left, double top) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.left = left; r.top = top; });
}
inline void pf_box_set_rightbottom(DrawingArena<BoxRec>& a, Box h, int64_t right, double bottom) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.right = right; r.bottom = bottom; });
}
inline void pf_box_set_top_left_point(DrawingArena<BoxRec>& a, Box h, ChartPoint p) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.left = pf_point_x(p, r.xloc); r.top = p.price; });
}
inline void pf_box_set_bottom_right_point(DrawingArena<BoxRec>& a, Box h, ChartPoint p) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.right = pf_point_x(p, r.xloc); r.bottom = p.price; });
}
inline void pf_box_set_xloc(DrawingArena<BoxRec>& a, Box h, int64_t left, int64_t right, XLoc xloc) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.left = left; r.right = right; r.xloc = xloc; });
}

inline Box pf_box_copy(DrawingArena<BoxRec>& a, Box h) {
    return detail::drawing_builtin_copy(a, h);
}
inline void pf_box_delete(DrawingArena<BoxRec>& a, Box h) { a.erase(h.id); }

// ============================ label =========================================
// NOTE: yloc.abovebar / yloc.belowbar should auto-place y at the bar high/low
// (spec §3.9). The spec's pf_label_new signature is intentionally decoupled from
// the engine and does NOT receive bar high/low, so y is stored AS-IS and yloc is
// store-only here. yloc abovebar/belowbar auto-place needs bar high/low at the
// call site — codegen would pass close()/high()/low() if ever required. Inert:
// no corpus label reads get_y back (spec note 4), so no parity claim.
inline Label pf_label_new(DrawingArena<LabelRec>& a, int64_t x, double y, std::string text,
                          XLoc xloc = XLoc::bar_index, YLoc yloc = YLoc::price) {
    return detail::drawing_builtin_allocate<Label>(
        a, LabelRec{ x, y, xloc, yloc, std::move(text), true });
}
inline Label pf_label_new_pt(DrawingArena<LabelRec>& a, ChartPoint point, std::string text,
                             YLoc yloc = YLoc::price) {
    // A point label takes the point's bar index and price, with xloc.bar_index.
    return pf_label_new(a, point.index, point.price, std::move(text), XLoc::bar_index, yloc);
}

inline int64_t     pf_label_get_x(DrawingArena<LabelRec>& a, Label h)    { return detail::DrawingBuiltinAccess::get(a, h, &LabelRec::x); }
inline double      pf_label_get_y(DrawingArena<LabelRec>& a, Label h)    { return detail::DrawingBuiltinAccess::get(a, h, &LabelRec::y); }
inline std::string pf_label_get_text(DrawingArena<LabelRec>& a, Label h) { return detail::DrawingBuiltinAccess::get(a, h, &LabelRec::text); }

inline void pf_label_set_x(DrawingArena<LabelRec>& a, Label h, int64_t v) { detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.x = v; }); }
inline void pf_label_set_y(DrawingArena<LabelRec>& a, Label h, double v)  { detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.y = v; }); }
inline void pf_label_set_xy(DrawingArena<LabelRec>& a, Label h, int64_t x, double y) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.x = x; r.y = y; });
}
inline void pf_label_set_point(DrawingArena<LabelRec>& a, Label h, ChartPoint p) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.x = pf_point_x(p, r.xloc); r.y = p.price; });
}
inline void pf_label_set_xloc(DrawingArena<LabelRec>& a, Label h, int64_t x, XLoc xloc) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.x = x; r.xloc = xloc; });
}
inline void pf_label_set_yloc(DrawingArena<LabelRec>& a, Label h, YLoc yloc) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.yloc = yloc; });
}
inline void pf_label_set_text(DrawingArena<LabelRec>& a, Label h, std::string text) {
    detail::DrawingBuiltinAccess::edit(a, h, detail::DrawingTextEdit{text});
}

inline Label pf_label_copy(DrawingArena<LabelRec>& a, Label h) {
    return detail::drawing_builtin_copy(a, h);
}
inline void pf_label_delete(DrawingArena<LabelRec>& a, Label h) { a.erase(h.id); }

// ============================ linefill ======================================
inline Linefill pf_linefill_new(DrawingArena<LinefillRec>& a, Line l1, Line l2) {
    // Stores the two Line handle ids inertly (color dropped). linefill.new(na,na,na)
    // is legal -> a LIVE record over na line ids (spec note 1).
    return Linefill{ a.alloc(LinefillRec{ l1.id, l2.id, true }) };
}
inline Line pf_linefill_get_line1(DrawingArena<LinefillRec>& a, Linefill h) {
    return Line{ detail::DrawingBuiltinAccess::get(a, h, &LinefillRec::line1) };
}
inline Line pf_linefill_get_line2(DrawingArena<LinefillRec>& a, Linefill h) {
    return Line{ detail::DrawingBuiltinAccess::get(a, h, &LinefillRec::line2) };
}
inline void pf_linefill_delete(DrawingArena<LinefillRec>& a, Linefill h) { a.erase(h.id); }

// A linefill goes with either of its lines. An arena of lines knows no
// linefills, so a program that has both calls this whenever lines have gone,
// deleted or collected. A linefill made over na lines has none to lose. One
// made over a line that has already gone stays until the next line goes.
#define PINEFORGE_HAS_LINEFILLS_FOLLOW_V1 1
inline void pf_linefills_follow(DrawingArena<LinefillRec>& fills, const DrawingArena<LineRec>& lines) {
    const auto gone = [&](std::int32_t line) { return line >= 0 && !lines.alive(line); };
    std::vector<std::int32_t> without;
    for (const auto id : fills.order()) {
        const auto fill = detail::DrawingBuiltinAccess::read(fills, Linefill{id});
        if (gone(fill->line1) || gone(fill->line2)) without.push_back(id);
    }
    for (const auto id : without) fills.erase(id);
}

// ============================ visual no-op sink (spec §3.6) ==================
// Evaluates + discards args (so side effects/typechecking still happen), returns void.
// Backs every VISUAL setter/ctor-kwarg: line/box/label set_color/set_style/...
template <class... A> inline void pf_noop(A&&...) {}

} // namespace pineforge
