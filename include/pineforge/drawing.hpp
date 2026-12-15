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
// checkpoints by value -- TradingView rolls a fill recalculation's drawing edits
// back with the script's variables. Unbound arenas retain the vector/shared-
// block representation below. Explicitly configured slot arenas share a
// complete occupied value and stage mutations before publication. Both
// restore logical IDs together with the arena value.
//
#include <array>
#include <atomic>
#include <vector>
#include <deque>
#include <exception>
#include <memory>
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
// exactly like TradingView when a drawing op touches a na handle.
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
        DiagnosticCode function, const char* argument, DiagnosticCode rule, const char* what) {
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

} // namespace detail

struct DrawingBoundConfig {
    // Storage can be configured without a line declaration.
    std::int32_t slot_bound = 0;
    std::uint32_t pending_creation_slots = 1;
    std::optional<std::uint32_t> line_limit = std::nullopt;
};

inline DrawingBoundConfig drawing_bound(std::int32_t slot_bound,
                                        std::uint32_t pending_creation_slots = 1) {
    if (slot_bound < 0)
        throw coded<std::invalid_argument>(RunFailureCode::engine_invariant, {},
                                           "drawing slot bound must be nonnegative");
    return {slot_bound, pending_creation_slots};
}

namespace detail {

// Recorded on TradingView (DRW2 reading): 16 lines were created on one
// bar. With max_lines_count = 3, line.all grew to 8, kept 7–9 at creation
// 9 and 13–15 at 15. With max_lines_count = 7, it grew to 12 and kept
// 7–13 at creation 13. Five extra lines fit before the oldest six go.
// With the box count omitted, the first collection was at creation 56.
inline constexpr std::int32_t kDrawingCollectionBatch = 6;
inline constexpr std::int32_t kDrawingObservedSlack = kDrawingCollectionBatch - 1;
inline constexpr std::int32_t kDrawingDefaultCount = 56 - kDrawingCollectionBatch;
inline constexpr std::int32_t kDrawingLinefillObservedBound = 10;

// The sampled storage peaks are 15 labels at a declaration of 10
// and 10 lines and boxes at 5.
// The settled peak excludes the pending creation that triggers collection.
template <class Rec>
inline DrawingBoundConfig drawing_bound_from_declared_count(
        std::int32_t declared_count = kDrawingDefaultCount,
        std::uint32_t pending_creation_slots = 1) {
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

// The supplied TradingView measurement has no declaration for this kind.  Its
// only qualified sample reached 10 while the line sample used declared 5; the
// measurement is silent about any other relation.  Keep that observed value
// as a caller-settable parameter rather than deriving a new rule.
inline DrawingBoundConfig drawing_bound_from_linefill_sample(
        std::int32_t sampled_bound = kDrawingLinefillObservedBound,
        std::uint32_t pending_creation_slots = 1) {
    return drawing_bound(sampled_bound, pending_creation_slots);
}

template <class Rec>
struct BoundDrawingState {
    struct Slot {
        std::int32_t logical_id = -1;
        std::optional<Rec> value;
    };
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
        directory.reserve(count);
        for (std::size_t i = 0; i < count; ++i) slots.push_back(Slot{});
    }

    // A copy of the state is what a checkpoint of an arena pays once per script
    // execution that writes it.  It shares the slots' blocks (O(1) once they are
    // blocks; the first copy of the vector a fresh state starts as builds them)
    // and copies the directory and the order, one entry per occupant.  The
    // directory gets the room it can ever need, so a creation never reallocates it.
    BoundDrawingState(const BoundDrawingState& other)
        : slots(other.slots), order(other.order), next_id(other.next_id),
          slot_bound(other.slot_bound),
          pending_creation_slots(other.pending_creation_slots),
          free_from(other.free_from) {
        directory.reserve(static_cast<std::size_t>(other.slots.size()));
        directory.assign(other.directory.begin(), other.directory.end());
    }

    // The slots live in blocks of 32 that copies of the state share, like the
    // records of an unbound arena: a write copies the one block it reaches, and
    // only while another copy still holds it.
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

    // Directory and order both follow creation order, regardless of slot
    // reuse. Removing an ID makes all saved handles to it stale.
    void trim_oldest(std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            const auto slot = directory[i].slot;
            slots.write(slot) = Slot{};
            free_from = std::min(free_from, slot);
        }
        directory.erase(directory.begin(), directory.begin() + count);
        order.erase(order.begin(), order.begin() + count);
    }

    // The lowest slot with no occupant, or slot_count() when there is none.
    std::size_t free_slot() const noexcept {
        const std::size_t count = slot_count();
        for (std::size_t i = free_from; i < count; ++i)
            if (!slots.read(static_cast<std::uint32_t>(i)).value) return i;
        return count;
    }
};

} // namespace detail

template <class Rec>
inline DrawingBoundConfig drawing_bound_from_declared_count(
        std::int32_t declared_count = detail::kDrawingDefaultCount,
        std::uint32_t pending_creation_slots = 1) {
    // Kept at the earlier value: no TradingView reading yet.
    // Label and box declarations specify storage. Only line.all was measured.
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

inline DrawingBoundConfig drawing_bound_from_linefill_sample(
        std::int32_t sampled_bound = detail::kDrawingLinefillObservedBound,
        std::uint32_t pending_creation_slots = 1) {
    return detail::drawing_bound_from_linefill_sample(
        sampled_bound, pending_creation_slots);
}

// ---- arena template (spec §3.4) --------------------------------------------
// The default constructor retains the legacy resident COW arena.  A
// DrawingBoundConfig selects the bounded path: logical IDs remain monotonic,
// only occupied IDs are in the sorted directory, and physical slots are
// reclaimed on delete.  The two paths are deliberately separate so generic
// records and unbound callers keep their old direct-reference behavior.
template <class Rec>
class DrawingArena {
    friend struct detail::DrawingBuiltinAccess;
    friend struct detail::DrawingArenaTestAccess;
    detail::DrawingRecordStore<Rec> recs_;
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

    // Gives this arena a state of its own when a checkpoint or another arena
    // still shares it.  The copy shares the slots' blocks, so it costs O(1) in the
    // records (plus the directory and the order: an integer per occupant), and a
    // refusal to allocate it leaves bound_ as it was.
    void ensure_bound_unique() {
        if (bound_ && !bound_.unique())
            bound_ = std::make_shared<detail::BoundDrawingState<Rec>>(*bound_);
    }

    const Rec& bound_read(int32_t id) const {
        if (id < 0 || !bound_ || static_cast<std::int64_t>(id) >= bound_->next_id)
            detail::drawing_na_error(detail::drawing_object_code<Rec>(),
                                     "drawing access on na handle");
        const std::int32_t slot = bound_->slot_for(id);
        if (slot < 0) return detail::drawing_missing_record<Rec>();
        return *bound_->slots.read(static_cast<std::uint32_t>(slot)).value;
    }

    // The three writes of a bounded arena -- creation, deletion and an edit --
    // change the arena's own state in place, after ensure_bound_unique().  Each
    // does every step that can allocate or throw (the private copy of the state,
    // the copy of the block the slot is in, the order's growth) before its first
    // change, and only steps that cannot throw after it, so a refused allocation
    // leaves the arena equal to what it was and the checkpoint it was copied from
    // untouched (tests/test_drawing_slot_atomicity.cpp).
    //
    // `edit` is a scalar or a string move assignment, as every builtin setter's is,
    // and cannot throw: the record is written where it is.
    template <class Edit>
    void bound_edit(int32_t id, Edit&& edit) {
        if (id < 0 || !bound_ || static_cast<std::int64_t>(id) >= bound_->next_id)
            detail::drawing_na_error(detail::drawing_object_code<Rec>(),
                                     "drawing access on na handle");
        const std::int32_t slot = bound_->slot_for(id);
        if (slot < 0) return; // stale builtins are typed no-ops
        if (!bound_->slots.read(static_cast<std::uint32_t>(slot)).value->alive) return;

        // A private copy of the state has the same slots and directory, so `slot`
        // is the same record in it.
        ensure_bound_unique();
        auto& target = bound_->slots.write(static_cast<std::uint32_t>(slot));
        std::forward<Edit>(edit)(*target.value);
        stale_sink_.reset();
    }

public:
    explicit DrawingArena(int cap = detail::kDrawingDefaultCount) : cap_(cap) {}
    explicit DrawingArena(DrawingBoundConfig config)
        : cap_(detail::kDrawingDefaultCount), bound_config_(config) {
        static_assert(detail::is_builtin_drawing_record_v<Rec>,
                      "bounded arenas are only available for drawing records");
        static_assert(!std::is_same_v<Rec, LinefillRec>,
                      "bounded linefill deletion lifetime is not yet specified");
        if (config.slot_bound < 0)
            throw coded<std::invalid_argument>(RunFailureCode::engine_invariant, {},
                                               "drawing slot bound must be nonnegative");
        bound_ = std::make_shared<detail::BoundDrawingState<Rec>>(config);
    }

    DrawingArena(const DrawingArena& other)
        : recs_(other.recs_), order_(other.order_), cap_(other.cap_),
          bound_(other.bound_), bound_config_(other.bound_config_),
          stale_sink_(), last_allocation_diagnostic_(other.last_allocation_diagnostic_) {
        other.stale_sink_.reset();
    }

    DrawingArena& operator=(const DrawingArena& other) {
        if (this != &other) {
            // All fallible work precedes publication and either sink reset.
            detail::DrawingRecordStore<Rec> records(other.recs_);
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

    DrawingArena& operator=(DrawingArena&& other) noexcept {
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
        const auto live = bound_ ? bound_->directory.size() : 0u;
        std::uint64_t required = live + 1u;
        diagnostic.required_slots = required;
        using State = detail::BoundDrawingState<Rec>;
        std::shared_ptr<State> collected;
        const auto peak = static_cast<std::uint64_t>(bound_config_->slot_bound);
        if (bound_config_->line_limit && required > peak) {
            const auto excess = required - *bound_config_->line_limit;
            // Kept at the earlier value: no TradingView reading yet.
            // Only older lines can leave. If the prefix would include the
            // incoming line, its creation still uses ordinary storage.
            if (excess <= live) {
                collected = std::make_shared<State>(*bound_);
                collected->trim_oldest(static_cast<std::size_t>(excess));
                required -= excess;
            }
        }
        const auto available = peak + bound_config_->pending_creation_slots;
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
        state.directory.reserve(state.directory.size() + 1);
        state.order.push_back(id);
        // Nothing below can throw.
        r.alive = true;
        target.logical_id = id;
        target.value.emplace(std::move(r));
        state.directory.push_back({id, static_cast<std::uint32_t>(slot)});
        state.next_id = next_id + 1;
        state.free_from = static_cast<std::uint32_t>(slot) + 1;
        if (collected) bound_.swap(collected);
        stale_sink_.reset();
        last_allocation_diagnostic_ = diagnostic;
        return {diagnostic, id};
    }

    int32_t alloc(Rec r) {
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

        // Resident IDs are unpinned. Collect a full batch as soon as doing
        // so would leave the declared count, including the incoming record.
        constexpr std::size_t batch = detail::kDrawingCollectionBatch;
        const std::size_t live = order_.size() + 1;
        const std::size_t retire =
            live >= batch && static_cast<std::int32_t>(live - batch) >= cap_ ? batch : 0;

        // Unshare every affected block before retiring any record. The new
        // record can itself be in the batch; append it before taking victims.
        for (std::size_t i = 0; i < std::min(retire, order_.size()); ++i)
            (void)recs_.write(static_cast<std::uint32_t>(order_[i]));
        const std::int32_t id = recs_.size();
        r.alive = true;
        order_.push_back(id);
        try {
            recs_.push_back(std::move(r));
        } catch (...) {
            order_.pop_back();
            throw;
        }
        for (std::size_t i = 0; i < retire; ++i) {
            recs_.write(static_cast<std::uint32_t>(order_.front())).alive = false;
            order_.pop_front();
        }
        return id;
    }

    void erase(int32_t id) {
        if (bound_) {
            if (id < 0 || static_cast<std::int64_t>(id) >= bound_->next_id) return;
            const std::int32_t slot = bound_->slot_for(id);
            if (slot < 0) return; // stale delete is a no-op
            if (!bound_->slots.read(static_cast<std::uint32_t>(slot)).value->alive) return;

            // The state of its own and the block of the slot first, then only
            // steps that cannot throw (see bound_edit).  A private copy of the
            // state has the same slots and directory, so `slot` is the same record.
            ensure_bound_unique();
            detail::BoundDrawingState<Rec>& state = *bound_;
            auto& target = state.slots.write(static_cast<std::uint32_t>(slot));
            const auto dir = std::lower_bound(
                state.directory.begin(), state.directory.end(), id,
                [](const auto& entry, std::int32_t value) {
                    return entry.logical_id < value;
                });
            if (dir == state.directory.end() || dir->logical_id != id) std::terminate();
            const auto it = std::find(state.order.begin(), state.order.end(), id);
            state.directory.erase(dir);
            if (it != state.order.end()) state.order.erase(it);
            target.logical_id = -1;
            target.value.reset();
            state.free_from = std::min(state.free_from, static_cast<std::uint32_t>(slot));
            stale_sink_.reset();
            return;
        }

        if (!alive(id)) return;
        recs_.write(static_cast<std::uint32_t>(id)).alive = false;
        const auto it = std::find(order_.begin(), order_.end(), id);
        if (it != order_.end()) order_.erase(it);
    }

    bool alive(int32_t id) const {
        if (bound_) {
            const std::int32_t slot = (id >= 0) ? bound_->slot_for(id) : -1;
            return slot >= 0
                && bound_->slots.read(static_cast<std::uint32_t>(slot)).value->alive;
        }
        return id >= 0 && id < recs_.size() && recs_.read(static_cast<std::uint32_t>(id)).alive;
    }

    // In the unbound path this is the issued record count.  In the bound path
    // it is the next logical ID, so a reclaimed slot never changes old IDs.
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
        return bound_ ? bound_->directory.size() : order_.size();
    }
    DrawingAllocationDiagnostic last_allocation_diagnostic() const noexcept {
        return last_allocation_diagnostic_;
    }

    // Bound direct borrows classify stale IDs before returning the immutable
    // NA record or this arena object's reset sink.  Unbound raw access keeps
    // its historical unchecked reference representation.
    Rec& at(int32_t id) {
        if constexpr (detail::is_builtin_drawing_record_v<Rec>) {
            if (bound_config_) {
                if (id < 0 || !bound_ || static_cast<std::int64_t>(id) >= bound_->next_id)
                    detail::drawing_na_error(detail::drawing_object_code<Rec>(),
                                             "drawing access on na handle");
                if (bound_->slot_for(id) < 0) {
                    stale_sink_.reset();
                    return stale_sink_.value;
                }
                ensure_bound_unique();
                stale_sink_.reset();
                const std::int32_t slot = bound_->slot_for(id);
                return *bound_->slots.write(static_cast<std::uint32_t>(slot)).value;
            }
        }
        return recs_.write(static_cast<std::uint32_t>(id));
    }

    const Rec& at(int32_t id) const {
        if constexpr (detail::is_builtin_drawing_record_v<Rec>) {
            if (bound_config_) return bound_read(id);
        }
        return recs_.read(static_cast<std::uint32_t>(id));
    }

    const std::deque<int32_t>& order() const {
        return bound_ ? bound_->order : order_;
    }
};

// ---- shared helpers --------------------------------------------------------
// Direct C++ borrow compatibility: checked invalid handles throw; an unbound
// resident dead record is returned as-is. Builtins use separate value access.
template <class Rec, class Handle>
inline Rec& pf_require_live(DrawingArena<Rec>& a, Handle h) {
    if (h.id < 0 || h.id >= a.size())
        detail::drawing_na_error(detail::drawing_object_code<Rec>(), "drawing access on na handle");
    return a.at(h.id);
}
template <class Rec, class Handle>
inline const Rec& pf_require_live(const DrawingArena<Rec>& a, Handle h) {
    if (h.id < 0 || h.id >= a.size())
        detail::drawing_na_error(detail::drawing_object_code<Rec>(), "drawing access on na handle");
    return a.at(h.id);
}

namespace detail {

// Builtins use the bound directory directly and never acquire a public
// mutable borrow or write a discard sink.
struct DrawingBuiltinAccess {
    template <class Rec, class Handle>
    static bool missing(const DrawingArena<Rec>& a, Handle h) noexcept {
        if (a.bound_config_) {
            if (!a.bound_) return false; // no issued IDs in a moved-from arena
            const auto slot = a.bound_->slot_for(h.id);
            return slot < 0
                || !a.bound_->slots.read(static_cast<std::uint32_t>(slot)).value->alive;
        }
        // Recorded on TradingView (drawing reading).
        if constexpr (std::is_same_v<Rec, LinefillRec>) return false;
        else return !a.alive(h.id);
    }

    template <class Rec, class Handle>
    static const Rec& read(const DrawingArena<Rec>& a, Handle h) {
        if (h.id < 0 || h.id >= a.size())
            drawing_na_error(drawing_object_code<Rec>(), "drawing access on na handle");
        // Recorded on TradingView (drawing reading).
        if (missing(a, h)) return drawing_missing_record<Rec>();
        if (a.bound_config_) return a.bound_read(h.id);
        const Rec& r = a.recs_.read(static_cast<std::uint32_t>(h.id));
        return r;
    }

    template <class Rec, class Handle, class Edit>
    static void edit(DrawingArena<Rec>& a, Handle h, Edit&& apply) {
        if (h.id < 0 || h.id >= a.size())
            drawing_na_error(drawing_object_code<Rec>(), "drawing access on na handle");
        // Recorded on TradingView (drawing reading).
        if (missing(a, h)) return;
        if (a.bound_config_) {
            a.bound_edit(h.id, std::forward<Edit>(apply));
            return;
        }
        apply(a.recs_.write(static_cast<std::uint32_t>(h.id)));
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

// Copy the value exposed by the getters before allocation can evict a record.
// Only an ID the arena never issued has no value to copy.
// Recorded on TradingView (drawing reading).
template <class Rec, class Handle>
inline Handle drawing_builtin_copy(DrawingArena<Rec>& arena, Handle source) {
    if (arena.access_status(source.id) == DrawingAccessStatus::invalid) return Handle{};
    Rec value = DrawingBuiltinAccess::read(arena, source);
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

inline int64_t pf_line_get_x1(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::read(a, h).x1; }
inline int64_t pf_line_get_x2(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::read(a, h).x2; }
inline double  pf_line_get_y1(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::read(a, h).y1; }
inline double  pf_line_get_y2(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::read(a, h).y2; }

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
    // REINTERPRET: stores new numbers + flag; does NOT convert coord spaces (TV-faithful, spec §3.9).
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x1 = x1; r.x2 = x2; r.xloc = xloc; });
}

// real computation: infinite line, ignores extend; valid for xloc.bar_index (spec §3.6).
inline double pf_line_get_price(DrawingArena<LineRec>& a, Line h, int64_t x) {
    const LineRec& r = detail::DrawingBuiltinAccess::read(a, h);
    // Recorded on TradingView (drawing reading).
    if (detail::DrawingBuiltinAccess::missing(a, h)) return na<double>();
    if (r.xloc == XLoc::bar_time)                 // TV errors on bar_time lines
        detail::drawing_argument_error(DiagnosticCode::interpolate, "xloc",
                                       DiagnosticCode::index_required,
                                       "line interpolation requires index coordinates");
    if (r.x1 == r.x2) return na<double>();              // degenerate vertical -> na (matches TV)
    return r.y1 + (r.y2 - r.y1) / (double)(r.x2 - r.x1) * (double)(x - r.x1); // infinite line, ignores extend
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

inline int64_t pf_box_get_left  (DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::read(a, h).left; }
inline int64_t pf_box_get_right (DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::read(a, h).right; }
inline double  pf_box_get_top   (DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::read(a, h).top; }
inline double  pf_box_get_bottom(DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::read(a, h).bottom; }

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
    // Recorded on TradingView (drawing reading).
    return pf_label_new(a, point.index, point.price, std::move(text), XLoc::bar_index, yloc);
}

inline int64_t     pf_label_get_x(DrawingArena<LabelRec>& a, Label h)    { return detail::DrawingBuiltinAccess::read(a, h).x; }
inline double      pf_label_get_y(DrawingArena<LabelRec>& a, Label h)    { return detail::DrawingBuiltinAccess::read(a, h).y; }
inline std::string pf_label_get_text(DrawingArena<LabelRec>& a, Label h) { return detail::DrawingBuiltinAccess::read(a, h).text; }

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
    detail::DrawingBuiltinAccess::edit(a, h, [&](LabelRec& r) { r.text = std::move(text); });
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
    return Line{ detail::DrawingBuiltinAccess::read(a, h).line1 };
}
inline Line pf_linefill_get_line2(DrawingArena<LinefillRec>& a, Linefill h) {
    return Line{ detail::DrawingBuiltinAccess::read(a, h).line2 };
}
inline void pf_linefill_delete(DrawingArena<LinefillRec>& a, Linefill h) { a.erase(h.id); }

// ============================ visual no-op sink (spec §3.6) ==================
// Evaluates + discards args (so side effects/typechecking still happen), returns void.
// Backs every VISUAL setter/ctor-kwarg: line/box/label set_color/set_style/...
template <class... A> inline void pf_noop(A&&...) {}

} // namespace pineforge
