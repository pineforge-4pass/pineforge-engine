#pragma once

#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/id_table_read_cache.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace pineforge::detail {

// An AVL tree of byte-string keys and fixed-size values in positional scratch.
// A node is 56 + sizeof(Value) bytes followed by the key bytes. Parent links
// allow rotations and sorted walks with O(1) RAM, including adversarial ids.
// The independent next link preserves first insertion order. Updating a value
// overwrites its slot: repeated ids cost no additional disk or resident heap.
// File offsets/tree links are storage metadata; callers fold logical values.
template<class Value>
class DiskIdTable {
    static_assert(std::is_trivially_copyable_v<Value>, "disk id values are fixed records");
    struct Links {
        std::uint64_t left = 0, right = 0, parent = 0, next = 0;
        std::uint64_t key_size = 0, height = 1, reserved = 0;
    };
    static_assert(sizeof(Links) == 56, "scratch id node layout");
    // Bounded routing hints only. A conclusive prefix comparison can select
    // a local interval without speculative backing reads. An inconclusive
    // comparison selects root descent. Neither case answers a lookup: the
    // selected path still reads and compares current complete stored keys.
    struct KeyHint {
        std::array<char, 64> bytes{};
        std::size_t size = 0;
        KeyHint() = default;
        explicit KeyHint(const std::string& key) noexcept : size(key.size()) {
            std::copy_n(key.data(), std::min(size, bytes.size()), bytes.data());
        }
        std::optional<int> compare(const std::string& key) const noexcept {
            const auto length = std::min({key.size(), size, bytes.size()});
            const int order = std::char_traits<char>::compare(key.data(), bytes.data(), length);
            if (order != 0) return order;
            if (key.size() < size && key.size() <= bytes.size()) return -1;
            if (size <= bytes.size()) return key.size() == size ? 0 : 1;
            return std::nullopt;
        }
    };

public:
    using Offset = std::uint64_t;
    DiskIdTable() = default;
    explicit DiskIdTable(std::size_t cache_bytes) : read_cache_(cache_bytes) {}
    explicit DiskIdTable(IdTableReadCache::Policy cache) : read_cache_(cache) {}
    explicit DiskIdTable(CacheCapacity capacity)
        : DiskIdTable(IdTableReadCache::policy_for_capacity(capacity)) {}
    void set_cache_capacity(CacheCapacity capacity) {
        read_cache_.set_cache_capacity(capacity);
    }
    DiskIdTable(const DiskIdTable&) = delete;
    DiskIdTable& operator=(const DiskIdTable&) = delete;
    DiskIdTable(DiskIdTable&& other) noexcept { *this = std::move(other); }
    DiskIdTable& operator=(DiskIdTable&& other) noexcept {
        if (this != &other) {
            read_cache_ = std::move(other.read_cache_); // Both owners lose every valid line.
            file_ = std::move(other.file_);
            root_ = std::exchange(other.root_, 0);
            stride_ = std::exchange(other.stride_, 0);
            last_ = std::exchange(other.last_, 0);
            last_lower_ = std::exchange(other.last_lower_, 0);
            last_upper_ = std::exchange(other.last_upper_, 0);
            last_key_ = std::exchange(other.last_key_, {});
            last_lower_key_ = std::exchange(other.last_lower_key_, {});
            last_upper_key_ = std::exchange(other.last_upper_key_, {});
            end_ = std::exchange(other.end_, 1);
            size_ = std::exchange(other.size_, 0);
            gap_ = {};
            other.gap_ = {};
        }
        return *this;
    }
    void set_store(ScratchStore store) noexcept { file_.set_store(store); }
    bool arena_backed() const noexcept { return file_.arena_backed(); }
    bool bounded_cohorts() const noexcept {
        return file_.scratch_owner() && file_.scratch_resource() == ScratchResource::cohort;
    }
    std::uint64_t live_order_ids_limit() const noexcept {
        return bounded_cohorts() ? file_.scratch_owner()->live_order_ids_limit() : 0;
    }
    void set_directory(const std::string& directory) { file_.set_directory(directory); }
    void open_for_insert() { file_.open("pineforge-ids"); }
    void bind_scratch(const std::shared_ptr<ScratchSlab>& slab, ScratchResource resource) {
        if (size_ != 0)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                         "scratch id backend changed after use");
        if (slab && resource != ScratchResource::cohort && resource != ScratchResource::exit_rank)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                         "scratch id table requires a tree region");
        read_cache_.release();
        gap_ = {};
        file_.bind_scratch(slab, resource);
    }
    void clear() noexcept {
        read_cache_.release();
        file_.clear();
        root_ = stride_ = last_ = size_ = 0;
        last_lower_ = last_upper_ = 0;
        last_key_ = last_lower_key_ = last_upper_key_ = {};
        gap_ = {};
        end_ = 1; // offset zero is the null link
    }
    std::uint64_t size() const noexcept { return size_; }
    std::uint64_t file_bytes() const noexcept { return size_ == 0 ? 0 : end_; }
    Offset first_inserted() const noexcept { return size_ ? 1 : 0; }
    Offset next_inserted(Offset at) const { return links(at).next; }
    std::string key(Offset at) const { return read_key(at, links(at)); }
    template<class Emit>
    void visit_key(Offset at, Emit&& emit,
                   std::size_t bytes = CacheDefaults::TextWindows::chunk_bytes) const {
        key_chunks(at, links(at), nullptr, bytes, emit);
    }
    Offset first_sorted() const { return leftmost(root_); }
    Offset next_sorted(Offset at) const {
        auto row = links(at);
        if (row.right != 0) return leftmost(row.right);
        Offset child = at;
        at = row.parent;
        while (at != 0) {
            row = links(at);
            if (row.left == child) break;
            child = at;
            at = row.parent;
        }
        return at;
    }

    std::optional<Offset> find(const std::string& key) const {
        const auto result = search(key);
        return result.found != 0 ? std::optional<Offset>(result.found) : std::nullopt;
    }
    // Read-only whole-node ticket, also used before a caller spills resident
    // facts or accepts a kernel command. Duplicates need no count/byte growth.
    void require_insert(const std::string& key) const {
        if (!file_.scratch_owner() || find(key)) return;
        require_new_key(key.size());
    }
    // enumerate(visit) replays a stable, borrowed workset. Count each absent
    // key once without a growing side index: O(workset^2) comparisons, O(1)
    // retained scratch. No caller may mutate the workset during this ticket.
    template<class Enumerate> void require_inserts(Enumerate&& enumerate) const {
        if (!file_.scratch_owner()) return;
        std::uint64_t ordinal = 0, extra_rows = 0, extra_bytes = 0;
        enumerate([&](const std::string& key) {
            require_id_size(key.size());
            const auto current = ordinal++;
            if (find(key)) return;
            bool repeated = false;
            std::uint64_t prior = 0;
            enumerate([&](const std::string& other) {
                if (prior++ < current && other == key) repeated = true;
            });
            if (repeated) return;
            const auto maximum = std::numeric_limits<std::uint64_t>::max();
            if (extra_rows == maximum || key.size() > maximum - extra_bytes) {
                const auto resource = file_.scratch_resource();
                const auto& manifest = file_.scratch_owner()->manifest();
                throw ScratchCapacityError(ids_total_label(resource), extra_rows == maximum
                    ? scratch_count_limit_message(resource,
                        resource == ScratchResource::cohort ? manifest.U : manifest.V)
                    : scratch_byte_limit_message(resource,
                        resource == ScratchResource::cohort ? manifest.B_U : manifest.B_V));
            }
            ++extra_rows;
            extra_bytes += key.size();
            require_growth(extra_rows, extra_bytes);
        });
    }
    Value get(Offset at) const {
        validate(at);
        Value value{};
        read(at + sizeof(Links), &value, sizeof value);
        return value;
    }
    void set(Offset at, const Value& value) {
        validate(at);
        write(at + sizeof(Links), &value, sizeof value);
    }
    std::pair<Offset, bool> insert(const std::string& key, const Value& value) {
        return insert_with(key, [&]() -> const Value& { return value; });
    }
    // Build the value only on a miss, before publishing the new node. The
    // builder must not mutate this table while the search position is held.
    template<class MakeValue>
    std::pair<Offset, bool> insert_with(const std::string& key, MakeValue&& make_value) {
        InsertWindow window;
        const auto position = search(key, &window);
        if (position.found != 0) return {position.found, false};
        const Value& value = make_value();
        const auto parent = position.parent;
        require_new_key(key.size());
        constexpr std::size_t header = sizeof(Links) + sizeof(Value);
        const bool arena = file_.opened() ? file_.arena_backed() : ScratchArena::attached() != nullptr;
        ScratchFile::check_extent(end_, header, arena, ScratchFile::IoRaiser::auxiliary);
        ScratchFile::check_extent(end_ + header, key.size(), arena, ScratchFile::IoRaiser::auxiliary);
        if (size_ == std::numeric_limits<std::uint64_t>::max())
            throw AuxiliaryScratchIoError(EFBIG, "scratch id count exhausted");
        // The next structural write can split the searched interval. Drop
        // its cursor before any write, including one that can fail partially.
        gap_ = {};
        file_.open("pineforge-ids");
        const auto at = end_;
        Links row;
        row.parent = parent;
        row.key_size = key.size();
        put_links(at, row, &window);
        write(at + sizeof(Links), &value, sizeof value);
        write(at + header, key.data(), key.size());
        // All data bytes exist before linking the row into the logical table.
        // Any partial link/rotation I/O error fails the run; it is never
        // converted to a successful absent lookup or retried as another id.
        end_ += header + key.size();
        Links parent_row;
        if (parent != 0) {
            parent_row = load_links(parent, &window);
            (position.left ? parent_row.left : parent_row.right) = at;
            // Merge both links when the parent is also the insertion tail.
            if (parent == last_) parent_row.next = at;
            put_links(parent, parent_row, &window);
        } else root_ = at;
        if (last_ != 0 && last_ != parent) {
            auto previous = load_links(last_, &window);
            previous.next = at;
            put_links(last_, previous, &window);
        }
        // A fixed-width, increasing run has an implicit right spine. Once
        // the run breaks, all links are still valid for ordinary AVL edits.
        if (!last_) stride_ = end_ - at;
        else if (position.upper || parent != last_ || end_ - at != stride_) stride_ = 0;
        last_ = at;
        last_lower_ = position.lower;
        last_upper_ = position.upper;
        last_key_ = KeyHint(key);
        last_lower_key_ = position.lower_key;
        last_upper_key_ = position.upper_key;
        ++size_;
        if (stride_) balance_append();
        else rebalance(parent, parent_row, at, row.height, &window);
        return {at, true};
    }
    template<class F> void for_each_sorted(F&& visit) const {
        for (Offset at = first_sorted(); at != 0; at = next_sorted(at))
            visit(key(at), get(at));
    }
    template<class F> void for_each_inserted(F&& visit) const {
        for (Offset at = first_inserted(); at != 0;) {
            const auto row = links(at);
            visit(read_key(at, row), get(at));
            at = row.next;
        }
    }

private:
    // One insertion only. At an ordered end the search, parent link and
    // rotation usually need adjacent records. Read that suffix together,
    // leaving room for the incoming links. No bytes survive the operation.
    struct InsertWindow {
        static constexpr std::size_t capacity = IdTableReadCache::kPageBytes;
        std::array<unsigned char, capacity + sizeof(Links)> bytes;
        Offset begin = 0, end = 0;

        bool contains(Offset at, std::size_t length) const noexcept {
            return at >= begin && at < end && length <= end - at;
        }
    };

    void read_insert_window(InsertWindow& window) const {
        // Estimate locality only. For successive ordered inserts the lowest
        // rotation spans the last three records; each further AVL level
        // doubles the span. Mixed keys and variable widths can miss this
        // estimate: actual offsets always come from the stored links.
        const auto width = end_ - last_;
        if (!file_.disk_backed() || read_cache_.enabled() || width > InsertWindow::capacity) return;
        if (stride_) {
            window.begin = last_;
            read(last_, window.bytes.data(), static_cast<std::size_t>(width));
            window.end = end_;
            return;
        }
        auto span = 3 * width;
        for (auto n = size_ + 1; !(n & 1) && span < InsertWindow::capacity; n >>= 1)
            span *= 2;
        span = std::min<Offset>({span, InsertWindow::capacity, end_ - 1});
        window.begin = end_ - span;
        read(window.begin, window.bytes.data(), static_cast<std::size_t>(span));
        window.end = end_;
    }

    struct Search {
        Offset found = 0, parent = 0, lower = 0, upper = 0;
        bool left = false;
        KeyHint lower_key{}, upper_key{};
        bool covers(const std::string& key) const noexcept {
            const auto lo = lower == 0 ? std::optional<int>(1) : lower_key.compare(key);
            const auto hi = upper == 0 ? std::optional<int>(-1) : upper_key.compare(key);
            return lo && hi && *lo >= 0 && *hi <= 0;
        }
    };
    Search search(const std::string& key, InsertWindow* window = nullptr) const {
        if (gap_.parent != 0 && gap_.covers(key)) {
            // A completed miss found two adjacent sorted rows. Until an
            // insertion changes the tree, their open interval still names
            // the same empty child. Re-read both complete keys: this is a
            // search cursor, not a saved probe or a cached absence result.
            // In particular a repeated admission query must still expose
            // backing EIO and distinguish a prefix from its binary extension.
            KeyHint hint;
            const int lower = gap_.lower == 0 ? 1 : compare_key(key, gap_.lower, links(gap_.lower), hint);
            if (lower == 0) return {gap_.lower, 0, 0, 0, false};
            if (lower > 0) {
                const int upper = gap_.upper == 0 ? -1 : compare_key(key, gap_.upper, links(gap_.upper), hint);
                if (upper == 0) return {gap_.upper, 0, 0, 0, false};
                if (upper < 0) return gap_;
            }
        }
        const auto result = search_from_last(key, window);
        if (result.found == 0) gap_ = result;
        return result;
    }
    bool near_last(const std::string& key) const noexcept {
        const auto order = last_key_.compare(key);
        if (!order) return false;
        if (*order == 0) return true;
        const bool left = *order < 0;
        const auto bound = left ? last_lower_ : last_upper_;
        if (bound == 0) return true;
        const auto edge = (left ? last_lower_key_ : last_upper_key_).compare(key);
        return edge && (left ? *edge >= 0 : *edge <= 0);
    }
    Search search_from_last(const std::string& key, InsertWindow* window) const {
        if (last_ != 0 && near_last(key)) {
            if (window) {
                const auto order = last_key_.compare(key);
                if (order && ((*order > 0 && !last_upper_) || (*order < 0 && !last_lower_)))
                    read_insert_window(*window);
            }
            const auto row = load_links(last_, window);
            KeyHint last_hint;
            const int order = compare_key(key, last_, row, last_hint, window);
            if (order == 0) return {last_, 0, 0, 0, false};
            const bool left = order < 0;
            const auto bound = left ? last_lower_ : last_upper_;
            int edge = 0;
            KeyHint bound_hint;
            if (bound != 0) {
                edge = compare_key(key, bound, links(bound), bound_hint);
            }
            if (bound != 0 && edge == 0) return {bound, 0, 0, 0, false};
            if (bound == 0 || (left ? edge > 0 : edge < 0)) {
                // The key is strictly between the last inserted row and its
                // immediate sorted neighbour (or the open end of the tree).
                // Rotations preserve that gap. Its empty link belongs to
                // last_ unless a rotation gave it a subtree on this side;
                // then it belongs to the neighbour, on the opposite side.
                const bool empty = (left ? row.left : row.right) == 0;
                if (empty || bound != 0) {
                    return {0, empty ? last_ : bound,
                            left ? bound : last_, left ? last_ : bound,
                            empty ? left : !left,
                            left ? bound_hint : last_hint,
                            left ? last_hint : bound_hint};
                }
            }
        }
        // A key outside the known adjacent interval (including a prefix we
        // cannot classify in bounded memory) takes ordinary root descent
        // immediately. Do not climb a finger and then repeat that work from
        // the root. No I/O/comparison exception is caught or retried here.
        Search result;
        for (Offset at = root_; at != 0;) {
            const auto row = links(at);
            KeyHint hint;
            const int order = compare_key(key, at, row, hint);
            if (order == 0) {
                result.found = at;
                return result;
            }
            result.parent = at;
            result.left = order < 0;
            (result.left ? result.upper : result.lower) = at;
            (result.left ? result.upper_key : result.lower_key) = hint;
            at = result.left ? row.left : row.right;
        }
        return result;
    }

    static constexpr ScratchResource ids_total_label(ScratchResource resource) noexcept {
        return resource == ScratchResource::cohort ? ScratchResource::cohort_ids_total : resource;
    }

    void read(Offset offset, void* data, std::size_t length,
              const InsertWindow* window = nullptr) const {
        if (window && window->contains(offset, length)) {
            std::memcpy(data, window->bytes.data() + (offset - window->begin), length);
            return;
        }
        // disk_backed() is false for any arena, even an unjailed file arena,
        // and for a slab. Never use the attached arena's inherited fd here.
        read_cache_.read(file_, file_.disk_backed(), end_, 0, offset, data, length);
    }
    void write(Offset offset, const void* data, std::size_t length) {
        if (file_.disk_backed()) read_cache_.before_write(0, end_, offset, length);
        file_.write_positional(offset, data, length); // Always immediate, including errors.
    }
    void require_id_size(std::size_t key_size) const {
        if (file_.scratch_owner() && file_.scratch_resource() == ScratchResource::cohort
            && key_size > 64)
            throw ScratchCapacityError(ScratchResource::cohort, "id longer than 64 bytes");
    }
    void require_new_key(std::size_t key_size) const {
        require_id_size(key_size);
        require_growth(1, key_size);
    }
    void require_growth(std::uint64_t extra_rows, std::uint64_t extra_bytes) const {
        const auto& slab = file_.scratch_owner();
        if (!slab) return;
        const auto resource = file_.scratch_resource();
        const auto& manifest = slab->manifest();
        const auto rows = resource == ScratchResource::cohort ? manifest.U : manifest.V;
        const auto bytes = resource == ScratchResource::cohort ? manifest.B_U : manifest.B_V;
        constexpr std::uint64_t header = sizeof(Links) + sizeof(Value);
        // Packed nodes have no inter-row alignment: the append cursor minus
        // the null byte and fixed headers is exactly aggregate stored key bytes.
        const auto key_bytes = end_ - 1 - header * size_;
        if (size_ > rows || extra_rows > rows - size_)
            throw ScratchCapacityError(ids_total_label(resource),
                                       scratch_count_limit_message(resource, rows));
        if (key_bytes > bytes || extra_bytes > bytes - key_bytes)
            throw ScratchCapacityError(ids_total_label(resource),
                                       scratch_byte_limit_message(resource, bytes));
        const auto capacity = slab->region(resource).capacity;
        if (end_ > capacity || extra_rows > (capacity - end_) / header)
            throw ScratchCapacityError(ids_total_label(resource),
                                       scratch_byte_limit_message(resource, bytes));
        const auto fixed_bytes = header * extra_rows;
        if (extra_bytes > capacity - end_ - fixed_bytes)
            throw ScratchCapacityError(ids_total_label(resource),
                                       scratch_byte_limit_message(resource, bytes));
        slab->require_extend(resource, end_ + fixed_bytes + extra_bytes);
    }
    [[noreturn]] void io_error(int error, const char* operation) const {
        throw AuxiliaryScratchIoError(error, operation);
    }
    Offset leftmost(Offset at) const {
        while (at != 0) {
            const auto row = links(at);
            if (row.left == 0) break;
            at = row.left;
        }
        return at;
    }
    void validate(Offset at) const {
        if (at == 0 || at >= end_ || end_ - at < sizeof(Links) + sizeof(Value))
            io_error(EIO, "scratch id invalid offset");
    }
    Links links(Offset at) const { return load_links(at, nullptr); }
    Links load_links(Offset at, const InsertWindow* window) const {
        validate(at);
        Links row{};
        read(at, &row, sizeof row, window);
        if (row.height == 0 || row.height > 128
            || row.key_size > end_ - at - sizeof(Links) - sizeof(Value))
            io_error(EIO, "scratch id invalid node");
        return row;
    }
    void put_links(Offset at, const Links& row, InsertWindow* window = nullptr) {
        write(at, &row, sizeof row);
        if (!window || !window->end) return;
        if (at == window->end && at - window->begin <= window->capacity)
            window->end += sizeof row;
        if (window->contains(at, sizeof row))
            std::memcpy(window->bytes.data() + (at - window->begin), &row, sizeof row);
    }
    template<class Emit>
    void key_chunks(Offset at, const Links& row, const InsertWindow* window,
                    std::size_t bytes, Emit&& emit) const {
        if (!bytes) throw std::invalid_argument("empty key window");
        if (row.key_size > std::string{}.max_size())
            io_error(EFBIG, "scratch id key too long");
        char buffer[CacheDefaults::TextWindows::chunk_bytes];
        const auto size = static_cast<std::size_t>(row.key_size);
        for (std::size_t offset = 0; offset < size;) {
            const auto n = std::min({bytes, sizeof buffer, size - offset});
            read(at + sizeof(Links) + sizeof(Value) + offset, buffer, n, window);
            emit(std::string_view(buffer, n));
            offset += n;
        }
    }
    int compare_key(std::string_view key, Offset at, const Links& row, KeyHint& hint,
                    const InsertWindow* window = nullptr) const {
        int order = 0;
        hint = {};
        hint.size = static_cast<std::size_t>(row.key_size);
        std::size_t position = 0;
        // Finish every read even after the first unequal byte: a later
        // backing failure must not be converted to a successful lookup.
        key_chunks(at, row, window, CacheDefaults::TextWindows::chunk_bytes,
                   [&](std::string_view part) {
            if (position < hint.bytes.size())
                std::copy_n(part.data(), std::min(part.size(), hint.bytes.size() - position),
                            hint.bytes.data() + position);
            if (!order) order = key.substr(position, part.size()).compare(part);
            position += part.size();
        });
        return order ? order : key.size() > position ? 1 : 0;
    }
    std::string read_key(Offset at, const Links& row) const {
        if (row.key_size > std::string{}.max_size())
            io_error(EFBIG, "scratch id key too long");
        std::string key(static_cast<std::size_t>(row.key_size), '\0');
        read(at + sizeof(Links) + sizeof(Value), key.data(), key.size(), nullptr);
        return key;
    }
    std::uint64_t height(Offset at, const InsertWindow* window = nullptr) const {
        return at == 0 ? 0 : load_links(at, window).height;
    }
    void refresh(Links& row) const { row.height = 1 + std::max(height(row.left), height(row.right)); }
    Offset rotate(Offset at, bool left) {
        auto old = links(at);
        const Offset top_at = left ? old.right : old.left;
        auto top = links(top_at);
        const Offset middle_at = left ? top.left : top.right;
        const Offset parent_at = old.parent;
        if (parent_at != 0) {
            auto parent = links(parent_at);
            (parent.left == at ? parent.left : parent.right) = top_at;
            put_links(parent_at, parent);
        } else root_ = top_at;
        top.parent = parent_at;
        old.parent = top_at;
        (left ? old.right : old.left) = middle_at;
        if (middle_at != 0) {
            auto middle = links(middle_at);
            middle.parent = at;
            put_links(middle_at, middle);
        }
        refresh(old);
        put_links(at, old);
        (left ? top.left : top.right) = at;
        refresh(top);
        put_links(top_at, top);
        return top_at;
    }
    // Only for frames/heights read without an intervening topology write.
    // Rotation ends the insertion, so no later lookup uses the window.
    Offset rotate_single(Offset at, bool left, Links old, Links top,
                         std::uint64_t opposite_height, std::uint64_t middle_height,
                         std::uint64_t outer_height, const InsertWindow* window) {
        const Offset top_at = left ? old.right : old.left;
        const Offset middle_at = left ? top.left : top.right;
        const Offset parent_at = old.parent;
        if (parent_at != 0) {
            auto parent = load_links(parent_at, window);
            (parent.left == at ? parent.left : parent.right) = top_at;
            put_links(parent_at, parent);
        } else root_ = top_at;
        top.parent = parent_at;
        old.parent = top_at;
        (left ? old.right : old.left) = middle_at;
        if (middle_at != 0) {
            auto middle = load_links(middle_at, window);
            middle.parent = at;
            put_links(middle_at, middle);
        }
        old.height = 1 + std::max(opposite_height, middle_height);
        put_links(at, old);
        (left ? top.left : top.right) = at;
        // refresh(top) would validate this newly written height on readback.
        if (old.height == 0 || old.height > 128) io_error(EIO, "scratch id invalid node");
        top.height = 1 + std::max(old.height, outer_height);
        put_links(top_at, top);
        return top_at;
    }
    void balance_append() {
        const auto offset = [&](Offset rank) { return 1 + (rank - 1) * stride_; };
        const auto patch = [&](Offset rank, std::size_t field, Offset value) {
            write(offset(rank) + field, &value, sizeof value);
        };
        // Appending n grows the perfect suffixes rooted at n-1, n-2,
        // n-4, ... through n-s/2, where s is the lowest set bit of n.
        // At a power of two that walk ends at the root.
        const auto n = size_;
        Offset s = 1, height = 1;
        while (!(n & s)) {
            patch(n - s, offsetof(Links, height), ++height);
            s *= 2;
        }
        if (s == n) return;
        // Otherwise n-2s leans right by two. Rotate once, as rotate_single
        // does: equal-height children under the pivot, then under the top.
        const auto pivot = n - 2 * s, top = n - s, parent = n - 3 * s;
        const auto half = s / 2;
        const auto middle = half ? offset(top - half) : 0;
        if (parent) patch(parent, offsetof(Links, right), offset(top));
        else root_ = offset(top);
        if (middle) patch(top - half, offsetof(Links, parent), offset(pivot));
        const auto key_bytes = stride_ - sizeof(Links) - sizeof(Value);
        put_links(offset(pivot), {half ? offset(pivot - half) : 0, middle, offset(top),
                                  offset(pivot + 1), key_bytes, height});
        put_links(offset(top), {offset(pivot), half ? offset(top + half) : offset(n),
                                parent ? offset(parent) : 0, offset(top + 1), key_bytes, height + 1});
    }
    void rebalance(Offset at, const Links& first_row,
                   Offset child_at, std::uint64_t child_height, InsertWindow* window) {
        bool first_frame = true;
        while (at != 0) {
            auto row = first_frame ? first_row : load_links(at, window);
            const auto previous_height = row.height;
            if ((row.left == child_at || row.right == child_at)
                && (child_height == 0 || child_height > 128))
                io_error(EIO, "scratch id invalid node");
            const auto left_height = row.left == child_at ? child_height : height(row.left, window);
            const auto right_height = row.right == child_at ? child_height : height(row.right, window);
            first_frame = false;
            row.height = 1 + std::max(left_height, right_height);
            const int lean = static_cast<int>(left_height) - static_cast<int>(right_height);
            if (lean > 1) {
                const auto child = load_links(row.left, window);
                const auto child_left_height = height(child.left, window);
                const auto child_right_height = height(child.right, window);
                if (child_left_height < child_right_height) {
                    (void)rotate(row.left, true);
                    (void)rotate(at, false); // Re-read after the inner mutation.
                } else {
                    (void)rotate_single(at, false, row, child, right_height,
                                        child_right_height, child_left_height, window);
                }
                return; // Insertion's rotation restores the old subtree height.
            } else if (lean < -1) {
                const auto child = load_links(row.right, window);
                const auto child_left_height = height(child.left, window);
                const auto child_right_height = height(child.right, window);
                if (child_left_height > child_right_height) {
                    (void)rotate(row.right, false);
                    (void)rotate(at, true);
                } else {
                    (void)rotate_single(at, true, row, child, left_height,
                                        child_left_height, child_right_height, window);
                }
                return;
            }
            // An unchanged subtree height cannot affect any ancestor.
            // Avoid rewriting it and invalidating otherwise reusable pages.
            if (row.height == previous_height) return;
            put_links(at, row, window);
            child_at = at;
            child_height = row.height;
            at = row.parent;
        }
    }

    ScratchFile file_{ScratchFile::IoRaiser::auxiliary};
    IdTableReadCache read_cache_;
    Offset root_ = 0, stride_ = 0, last_ = 0, end_ = 1;
    // Immediate sorted neighbours of last_, independent of AVL rotations.
    // Fixed prefixes select routes; complete keys always come from backing.
    Offset last_lower_ = 0, last_upper_ = 0;
    KeyHint last_key_{}, last_lower_key_{}, last_upper_key_{};
    // Disposable interval from the latest absent search. Value writes preserve
    // the interval; insertion, clear, backend binding and move discard it.
    mutable Search gap_{};
    std::uint64_t size_ = 0;
};
} // namespace pineforge::detail
