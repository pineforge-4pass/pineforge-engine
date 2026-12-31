#pragma once

#include <pineforge/order_action.hpp>
#include <pineforge/order_values.hpp>
#include <pineforge/execution.hpp>
#include <pineforge/detail/borrowed.hpp>
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/live_rows.hpp>
#include <pineforge/detail/row_list.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/price_grid.hpp>
#include <pineforge/quantity_intent.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iosfwd>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace pineforge {
class NativeOrderLink;
}

namespace pineforge::order_machine {

using Steps = std::int64_t;   // whole counts of the book's quantity unit
using Ticket = std::uint64_t; // a queue place or the number of a lot or an exit

class Machine;

namespace storage {

struct Usage {
    std::size_t resident_bytes = 0;
    bool spilled = false;
};

// Settlement storage is local to the call. A scoped observer can sample
// its high water before the tables go away, without retaining the trades.
struct SettlementUsage {
    std::size_t stage_bytes = 0;
    std::size_t ledger_bytes = 0;
    std::size_t closes = 0;
    std::size_t file_questions = 0; // stages that asked the run where its files go
    inline static thread_local SettlementUsage* active = nullptr;
    SettlementUsage() : previous(std::exchange(active, this)) {}
    ~SettlementUsage() { active = previous; }
    SettlementUsage(const SettlementUsage&) = delete;
    SettlementUsage& operator=(const SettlementUsage&) = delete;
private:
    SettlementUsage* previous;
};

// Offsets, never addresses, survive a spill. A single prefix pays for all
// tables, including their directories and text. The suffix uses the same
// checked positional file as the trade ledger. Nothing maps the file.
struct Text {
    std::uint64_t offset = 0;
    std::size_t size = 0;
};

class Pool {
    template<class, template<class> class> friend class Rows;
    template<class> friend struct Pieces;
    template<class> friend class NameRows;
    friend struct NameReads;
    bool resident(std::uint64_t offset, std::size_t bytes) const noexcept {
        return offset <= resident_prefix() && bytes <= resident_prefix() - offset;
    }
public:
    explicit Pool(std::size_t bytes, detail::Store id = detail::Store::orders)
        : window_(bytes), limit_(bytes), id_(id) { file_.bound_cache(); }
    void configure(std::size_t bytes, detail::Store id = detail::Store::orders) {
        if (end_ || held_ || file_.opened()) throw std::logic_error("order cache changed after use");
        window_ = limit_ = bytes;
        id_ = id;
    }
    // Once all ranges have expired, reuse the prefix and file from byte zero.
    void rewind() noexcept { end_ = written_ = line_end_ = front_ = 0; }
    bool used() const noexcept { return end_ != 0; }
    std::uint64_t end() const noexcept { return end_; }
    // The rows from here to there, once nobody needs them any more. They stay if somebody has
    // written behind them.
    void give_back(std::uint64_t from, std::uint64_t to) noexcept {
        if (to != end_ || from > to) return;
        end_ = from;
        front_ = std::min(front_, from);
    }
    // Rows are only added, so what has ended keeps its room until the rows that stand are written
    // anew (see renew). That is due once the pool has grown to twice what stood there the last
    // time and by its window more: the work stays in proportion to what was added since.
    bool due() const noexcept {
        return end_ / 2 > kept_ && end_ - 2 * kept_ > std::max<std::uint64_t>(window_, least_growth);
    }
    void settle() noexcept { kept_ = end_; }
    // As rewind(), and the file gives its room back too.
    void clear() noexcept {
        rewind();
        file_.clear();
        if (limit_ == window_) return;
        // It got less than its window, perhaps only because another pool stood beside it.
        while (pieces_) memory_[--pieces_].reset();
        held_ = 0;
        lease_.resize(id_, 0);
        limit_ = window_;
    }
    // An empty one with the same window and the same place for its file.
    std::shared_ptr<Pool> fresh() const {
        auto pool = std::make_shared<Pool>(window_, id_);
        pool->set_scratch(file_.directory(), file_.scratch_io_policy());
        pool->spilled_ = spilled_;
        return pool;
    }
    void set_scratch(const std::string& directory, const ScratchIoPolicy& io) {
        file_.set_directory(directory);
        file_.set_scratch_io_policy(io);
    }
    Usage usage() const noexcept { return {held_, spilled_}; }
    std::uint64_t allocate(std::size_t bytes) {
        detail::ScratchFile::check_extent(end_, bytes);
        const auto offset = end_;
        if (bytes && limit_ && !held_)
            shared_ = static_cast<bool>(detail::ScratchRun::current());
        const auto end = offset + bytes;
        // Retain each piece across rewinds. Growing never needs a second
        // copy of the prefix, even when the next step reaches the limit.
        while (held_ < limit_ && end > (held_ ? held_ - line_bytes() : 0)) {
            const auto remaining = limit_ - held_;
            auto size = std::min(remaining, held_ ? held_ : first_piece);
            // Keep the standalone read line in one piece, including when
            // allocation fails and the previous piece becomes the last.
            if (remaining - size < line_bytes()) size = remaining;
            // Once a suffix goes to disk its origin cannot change. Keep
            // the prefix already granted even if another owner later exits.
            const auto granted = lease_.resize(id_, held_ + size);
            if (granted < held_ + size) {
                limit_ = granted;
                size = granted - held_;
                if (!size) break;
            }
            auto& next = memory_[pieces_];
            next.reset(new (std::nothrow) unsigned char[size]);
            if (!next) {
                lease_.resize(id_, held_);
                limit_ = held_;
                break;
            }
            ++pieces_;
            held_ += size;
        }
        if (end > resident_prefix()) {
            file_.open("order");
            file_.attribute(id_);
            spilled_ = true;
        }
        end_ = end;
        front_ = pieces_ ? std::min<std::uint64_t>({end, resident_prefix(), pieces_ > 1 ? first_piece : held_}) : 0;
        return offset;
    }
    // Mostly a row lies in the first piece of the memory, and whoever asks knows its length.
    void write(std::uint64_t offset, const void* data, std::size_t bytes) {
        if (auto* const at = in_front(offset, bytes)) std::memcpy(at, data, bytes);
        else write_apart(offset, data, bytes);
    }
    void read(std::uint64_t offset, void* data, std::size_t bytes) const {
        if (const auto* const at = in_front(offset, bytes)) std::memcpy(data, at, bytes);
        else read_apart(offset, data, bytes);
    }
    [[gnu::noinline]] void write_apart(std::uint64_t offset, const void* data, std::size_t bytes) {
        const auto n = prefix(offset, bytes);
        if (n) transfer(offset, n, [&](auto* dest, auto at, auto count) {
            std::memcpy(dest, static_cast<const unsigned char*>(data) + at, count);
        });
        if (n == bytes) return;
        const auto start = offset + n - resident_prefix();
        const auto end = start + (bytes - n);
        const auto* source = static_cast<const unsigned char*>(data) + n;
        if (names_) {
            auto* row = name_line(start, bytes - n);
            if (row) std::memset(row, 0, sizeof(Text));
            file_.write_positional(start, source, bytes - n);
            ++file_writes_;
            if (row) cache(row, {start, bytes - n}, source);
            return;
        }
        const auto first = std::max(start, line_start_);
        const auto last = std::min(end, line_end_);
        const auto previous_end = line_end_;
        if (first < last) line_end_ = 0; // a partial write cannot leave a valid line
        file_.write_positional(start, source, bytes - n);
        written_ = std::max(written_, end);
        if (first < last) {
            std::memcpy(line() + (first - line_start_), source + (first - start), last - first);
            line_end_ = previous_end;
        }
    }
    [[gnu::noinline]] void read_apart(std::uint64_t offset, void* data, std::size_t bytes) const {
        const auto n = prefix(offset, bytes);
        if (n) transfer(offset, n, [&](const auto* src, auto at, auto count) {
            std::memcpy(static_cast<unsigned char*>(data) + at, src, count);
        });
        if (n == bytes) return;
        auto* out = static_cast<unsigned char*>(data) + n;
        auto start = offset + n - resident_prefix();
        auto left = bytes - n;
        if (names_) {
            auto* row = name_line(start, left);
            if (row) {
                Text tag;
                std::memcpy(&tag, row, sizeof(tag));
                if (tag.offset == start && tag.size == left) {
                    std::memcpy(out, row + sizeof(tag), left);
                    return;
                }
            }
            file_.read(start, out, left);
            if (row) cache(row, {start, left}, out);
            return;
        }
        // Reserved capacity can extend past the last actual write. Never
        // prefetch beyond that boundary or mask a short requested read.
        if (left >= line_bytes() || start + left > written_) {
            file_.read(start, out, left);
            return;
        }
        while (left) {
            if (start < line_start_ || start >= line_end_) {
                // A random probe needs only its row. Read ahead once a
                // walk continues from the end of the preceding read.
                const auto wanted = line_end_ && start == line_end_ ? line_bytes() : left;
                line_end_ = 0;
                line_start_ = start;
                const auto length = std::min<std::uint64_t>(wanted, written_ - start);
                file_.read(line_start_, line(), length);
                line_end_ = line_start_ + length;
            }
            const auto take = std::min<std::uint64_t>(left, line_end_ - start);
            std::memcpy(out, line() + (start - line_start_), take);
            start += take;
            out += take;
            left -= take;
        }
    }
    void copy(std::uint64_t to, std::uint64_t from, std::size_t bytes) { copy(to, *this, from, bytes); }
    void copy(std::uint64_t to, const Pool& source, std::uint64_t from, std::size_t bytes) {
        // An earlier copy can have kept several rows as one record. Writing
        // one of them since then leaves that record out of date.
        if (names_) line_end_ = 0;
        std::array<unsigned char, 4096> block;
        for (std::size_t i = 0; i < bytes;) {
            const auto n = std::min(block.size(), bytes - i);
            source.read(from + i, block.data(), n);
            write(to + i, block.data(), n);
            i += n;
        }
    }
    Text save(std::string_view value) {
        if (value.empty()) return {}; // mostly the name beside a key that is a number
        const auto offset = allocate(value.size());
        write(offset, value.data(), value.size());
        return {offset, value.size()};
    }
    std::string load(Text text) const {
        std::string value(text.size, '\0');
        read(text.offset, value.data(), text.size);
        return value;
    }
    bool equal(Text text, std::string_view value) const {
        if (text.size != value.size()) return false;
        std::array<char, 256> block;
        for (std::size_t i = 0; i < text.size;) {
            const auto n = std::min(block.size(), text.size - i);
            read(text.offset + i, block.data(), n);
            if (std::memcmp(block.data(), value.data() + i, n)) return false;
            i += n;
        }
        return true;
    }

private:
    // Power-of-two extents are indexed by the top set bit. Locating a
    // later row must not walk all the smaller extents on every access.
    static std::size_t top_bit(std::size_t value) noexcept {
#if defined(__GNUC__) || defined(__clang__)
        return std::numeric_limits<unsigned long long>::digits - 1 - __builtin_clzll(value | 1);
#else
        std::size_t bit = 0;
        for (auto shift = std::numeric_limits<std::size_t>::digits / 2; shift; shift /= 2) {
            if (value >> shift) {
                value >>= shift;
                bit += shift;
            }
        }
        return bit;
#endif
    }
    static constexpr std::size_t first_piece = std::size_t{1} << 20;
    static constexpr std::size_t piece_start(std::size_t i) noexcept {
        return i ? first_piece << (i - 1) : 0;
    }
    template<class Step>
    std::size_t resident_piece(std::size_t offset, Step step) const {
        // Piece zero starts at zero, then at 1, 2, 4, ... first pieces.
        // The last piece can include a short remainder from the next one.
        step();
        const auto units = offset / first_piece;
        return units ? std::min(pieces_ - 1, top_bit(units) + 1) : 0;
    }
    // Where so many bytes lie in the first piece. Null if there are none or not all lie there.
    unsigned char* in_front(std::uint64_t offset, std::size_t bytes) const noexcept {
        return bytes && offset < front_ && bytes <= front_ - offset ? memory_[0].get() + offset : nullptr;
    }
    template<class Copy>
    void transfer(std::size_t offset, std::size_t bytes, Copy copy) const {
        auto i = resident_piece(offset, [] {});
        for (std::size_t done = 0; done < bytes; ++i) {
            const auto end = i + 1 == pieces_ ? held_ : piece_start(i + 1);
            const auto n = std::min(bytes - done, end - offset);
            copy(memory_[i].get() + (offset - piece_start(i)), done, n);
            offset += n;
            done += n;
        }
    }

    // Share one read line across the pool's tables, within their allowance.
    std::size_t line_bytes() const {
        return shared_ ? 0 : std::min<std::size_t>(4096, limit_ / 4);
    }
    std::size_t resident_prefix() const { return limit_ - line_bytes(); }
    unsigned char* line() const {
        return memory_[pieces_ - 1].get() + (resident_prefix() - piece_start(pieces_ - 1));
    }
    // Name rows are replaced whole; text and copied extents are immutable
    // or fresh. Use the standalone read line for exact records instead of
    // prefetching a page whenever two probes happen to be adjacent.
    unsigned char* name_line(std::uint64_t start, std::size_t bytes) const {
        constexpr std::size_t stride = 128;
        const auto count = line_bytes() / stride;
        if (!count || bytes > stride - sizeof(Text)) return nullptr;
        if (!line_end_) {
            std::memset(line(), 0, line_bytes());
            line_end_ = line_bytes();
        }
        return line() + ((start ^ (start >> 4) ^ (start >> 9)) % count) * stride;
    }
    static void cache(unsigned char* row, Text tag, const unsigned char* data) {
        std::memcpy(row, &tag, sizeof(tag));
        std::memcpy(row + sizeof(tag), data, tag.size);
    }
    std::size_t prefix(std::uint64_t offset, std::size_t bytes) const {
        if (offset > end_ || bytes > end_ - offset) throw std::out_of_range("order cache offset");
        return offset < resident_prefix()
            ? std::min(bytes, resident_prefix() - static_cast<std::size_t>(offset)) : 0;
    }
    static constexpr std::uint64_t least_growth = 64 * 1024;
    std::size_t window_; // as it was set
    std::size_t limit_;  // what was granted of it
    detail::Store id_;
    detail::StoreLease lease_;
    bool shared_ = false;
    bool names_ = false;
    bool spilled_ = false; // stays set after the file has given its room back
    std::uint64_t kept_ = 0; // so much stood here when the rows were last written anew
    std::uint64_t end_ = 0;
    std::uint64_t front_ = 0; // so many bytes lie one behind the other in the first piece
    std::uint64_t written_ = 0;
    std::uint64_t file_writes_ = 0;
    mutable std::uint64_t line_start_ = 0, line_end_ = 0;
    std::size_t held_ = 0, pieces_ = 0;
    std::array<std::unique_ptr<unsigned char[]>, std::numeric_limits<std::size_t>::digits - 20 + 1> memory_;
    detail::ScratchFile file_{detail::ScratchFile::IoRaiser::auxiliary};
};

using Shared = std::shared_ptr<Pool>;

inline Shared make_pool(std::size_t bytes = CacheDefaults::default_order_bytes,
                        detail::Store id = detail::Store::orders) {
    return std::make_shared<Pool>(bytes, id);
}

// The same rows in another pool, in their owner's place.
template<class Table, class... Carry>
void move_to(Table& table, const Shared& pool, Carry... carry) {
    table = Table(table, pool, carry...);
}

// Writes the rows of a pool anew, so that what has ended leaves nothing. `move` puts every table
// into the pool that it is given. They go by way of a workspace: a store has one window of memory,
// and a second pool beside the first would lie whole in a file. Whoever still reads the old rows,
// as a saved state does, keeps their pool, and the tables get a new one.
template<class Move>
void renew(Shared pool, const Shared& workspace, Move move) {
    move(workspace);
    if (pool.use_count() == 1) pool->clear();
    else pool = pool->fresh();
    move(pool);
    pool->settle();
    if (workspace.use_count() == 1) workspace->rewind();
}

// A range header can itself live in another scratch record. Grow by
// copying in bounded pieces, never by building an in-memory page list.
template<class T>
struct Range {
    static_assert(std::is_trivially_copyable_v<T>);
    std::uint64_t offset = 0;
    std::size_t count = 0, capacity = 0;

    T get(const Pool& pool, std::size_t i) const {
        if (i >= count) throw std::out_of_range("order row");
        T value{};
        pool.read(offset + i * sizeof(T), &value, sizeof(T));
        return value;
    }
    void set(Pool& pool, std::size_t i, const T& value) {
        if (i >= count) throw std::out_of_range("order row");
        pool.write(offset + i * sizeof(T), &value, sizeof(T));
    }
    void reserve(Pool& pool, std::size_t n) {
        if (n <= capacity) return;
        if (n > std::numeric_limits<std::size_t>::max() / sizeof(T))
            throw std::length_error("order row capacity exhausted");
        const auto next = pool.allocate(n * sizeof(T));
        pool.copy(next, offset, count * sizeof(T));
        offset = next;
        capacity = n;
    }
    void append(Pool& pool, const T& value) {
        if (count == capacity) {
            if (count > std::numeric_limits<std::size_t>::max() / 2)
                throw std::length_error("order row count exhausted");
            reserve(pool, count ? count * 2 : 1);
        }
        pool.write(offset + count * sizeof(T), &value, sizeof(T));
        ++count;
    }
    void copy(Pool& pool, const Pool& source, const Range& other) {
        reserve(pool, other.count);
        pool.copy(offset, source, other.offset, other.count * sizeof(T));
        count = other.count;
    }
};

// The rows of a list. They lie in pieces of 1, 1, 2, 4, ... rows and stay where
// they are when it grows, so it takes less than twice what it holds. A list with
// a reserved length ends in a short piece. Only that one moves when it grows on.
template<class T>
struct Pieces {
    static_assert(std::is_trivially_copyable_v<T>);
    std::size_t count = 0, capacity = 0;
    std::array<std::uint64_t, std::numeric_limits<std::size_t>::digits> offsets; // one for each piece in use

    Pieces() = default;
    Pieces(const Pieces& other) noexcept { *this = other; }
    Pieces& operator=(const Pieces& other) noexcept {
        count = other.count;
        capacity = other.capacity;
        for (std::size_t p = 0; first(p) < capacity; ++p) offsets[p] = other.offsets[p];
        return *this;
    }

    static std::size_t piece(std::size_t i) noexcept { return i ? Pool::top_bit(i) + 1 : 0; }
    static std::size_t first(std::size_t p) noexcept { return p ? std::size_t{1} << (p - 1) : 0; }
    std::uint64_t address(std::size_t i) const noexcept {
        const auto p = piece(i);
        return offsets[p] + (i - first(p)) * sizeof(T);
    }
    // Any row that has room, also behind the last one.
    T row(const Pool& pool, std::size_t i) const {
        T value{};
        pool.read(address(i), &value, sizeof(T));
        return value;
    }
    T get(const Pool& pool, std::size_t i) const {
        if (i >= count) throw std::out_of_range("order row");
        return row(pool, i);
    }
    void set(Pool& pool, std::size_t i, const T& value) {
        if (i >= count) throw std::out_of_range("order row");
        pool.write(address(i), &value, sizeof(T));
    }
    // `blank`: write each new row before the list has room for it.
    void reserve(Pool& pool, std::size_t n, bool blank = false) {
        if (n > std::numeric_limits<std::size_t>::max() / sizeof(T))
            throw std::length_error("order row capacity exhausted");
        while (capacity < n) {
            const auto p = piece(capacity), start = first(p), end = std::min(n, first(p + 1));
            const auto offset = pool.allocate((end - start) * sizeof(T));
            if (count > start) pool.copy(offset, offsets[p], (count - start) * sizeof(T));
            const T value{};
            for (auto i = capacity; blank && i < end; ++i)
                pool.write(offset + (i - start) * sizeof(T), &value, sizeof(T));
            offsets[p] = offset;
            capacity = end;
        }
    }
    void grow(Pool& pool, bool blank = false) { reserve(pool, first(piece(capacity) + 1), blank); }
    void append(Pool& pool, const T& value) {
        if (count == capacity) grow(pool);
        pool.write(address(count), &value, sizeof(T));
        ++count;
    }
    void copy(Pool& pool, const Pool& source, const Pieces& other) {
        reserve(pool, other.count);
        for (std::size_t p = 0; first(p) < other.count; ++p) {
            const auto n = std::min(other.count, first(p + 1)) - first(p);
            pool.copy(offsets[p], source, other.offsets[p], n * sizeof(T));
        }
        count = other.count;
    }
};

template<class Owner, class T>
struct Reader {
    using iterator_category = std::input_iterator_tag;
    using value_type = T;
    using difference_type = std::ptrdiff_t;
    using reference = T;
    struct pointer {
        T value;
        const T* operator->() const { return &value; }
    };
    const Owner* owner = nullptr;
    std::size_t index = 0;
    T operator*() const { return (*owner)[index]; }
    pointer operator->() const { return {**this}; }
    Reader& operator++() { ++index; return *this; }
    Reader operator++(int) { auto old = *this; ++*this; return old; }
    bool operator==(const Reader& rhs) const { return owner == rhs.owner && index == rhs.index; }
    bool operator!=(const Reader& rhs) const { return !(*this == rhs); }
};

// An index keeps its slots in one Range. It writes all of them anew when it grows.
template<class T, template<class> class Place = Pieces>
class Rows {
    template<class> friend class Index;
    bool resident() const noexcept { return pool_->resident(rows_.offset, rows_.count * sizeof(T)); }
public:
    using const_iterator = Reader<Rows, T>;
    explicit Rows(Shared pool) : pool_(std::move(pool)) {}
    Rows(const Rows& other) : Rows(other, other.pool_) {}
    Rows(const Rows& other, Shared pool) : Rows(std::move(pool)) {
        reserve(other.room_in(pool_, other.size()));
        rows_.copy(*pool_, *other.pool_, other.rows_);
    }
    // The room of a copy in this pool that holds so many rows. In another pool the list lives on
    // and keeps room for as many again: a full one would double with its next row, and that alone
    // would make the pool due once more.
    std::size_t room_in(const Shared& pool, std::size_t held) const {
        return pool == pool_ ? held : std::min(capacity(), 2 * held);
    }
    Rows(Rows&&) noexcept = default;
    Rows& operator=(Rows&&) noexcept = default;
    Rows& operator=(const Rows& other) {
        if (this != &other) *this = Rows(other);
        return *this;
    }
    const Shared& pool() const { return pool_; }
    std::size_t size() const { return rows_.count; }
    std::size_t capacity() const { return rows_.capacity; }
    bool empty() const { return !size(); }
    void clear() { rows_.count = 0; }
    void pop_back() { --rows_.count; }
    void reserve(std::size_t n) { rows_.reserve(*pool_, n); }
    void resize(std::size_t n) {
        reserve(n);
        while (size() < n) push_back(T{});
        rows_.count = n;
    }
    T operator[](std::size_t i) const { return rows_.get(*pool_, i); }
    T front() const { return (*this)[0]; }
    T back() const { return (*this)[size() - 1]; }
    void set(std::size_t i, const T& value) { rows_.set(*pool_, i, value); }
    void push_back(const T& value) { rows_.append(*pool_, value); }
    // For owners that recycle the payload of popped rows. Initialize every
    // spare slot on growth, before making the new capacity visible.
    T recycled_slot() {
        if (size() < capacity()) return rows_.row(*pool_, size());
        rows_.grow(*pool_, true);
        return {};
    }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }

    // Bottom-up merge. Taking the left row on ties keeps encounter order
    // even when both runs and the destination are entirely on disk.
    template<class Before>
    void stable_sort(Before before) {
        if (size() < 2) return;
        Rows other(pool_);
        other.reserve(size());
        for (std::size_t width = 1; width < size();) {
            other.clear();
            for (std::size_t start = 0; start < size();) {
                const auto mid = start + std::min(width, size() - start);
                const auto stop = mid + std::min(width, size() - mid);
                auto i = start, j = mid;
                while (i < mid || j < stop) {
                    if (j == stop || (i < mid && !before((*this)[j], (*this)[i])))
                        other.push_back((*this)[i++]);
                    else
                        other.push_back((*this)[j++]);
                }
                start = stop;
            }
            std::swap(rows_, other.rows_);
            if (width > size() / 2) break;
            width *= 2;
        }
    }
private:
    Shared pool_;
    Place<T> rows_;
};

// First-appearance numbers never move. Add a new power-of-two extent
// instead of copying the entire prefix on the bar which fills it.
template<class T>
class NameRows {
    friend struct NameReads;
    static_assert(std::is_trivially_copyable_v<T>);
    Shared pool_;
    std::size_t size_ = 0;
    // Store offset + 1: zero means this extent was not reserved.
    std::array<std::uint64_t, std::numeric_limits<std::size_t>::digits> offsets_{};

    template<class Step>
    static std::size_t piece(std::size_t i, Step step) {
        step();
        return Pool::top_bit(i + 1);
    }
    static std::size_t width(std::size_t p) { return std::size_t{1} << p; }
    std::uint64_t address(std::size_t i) const {
        if (i >= size_) throw std::out_of_range("order row");
        const auto p = piece(i, [] {});
        return offsets_[p] - 1 + (i + 1 - width(p)) * sizeof(T);
    }
    void allocate(std::size_t p) {
        if (offsets_[p]) return;
        if (width(p) > std::numeric_limits<std::size_t>::max() / sizeof(T))
            throw std::length_error("order row capacity exhausted");
        offsets_[p] = pool_->allocate(width(p) * sizeof(T)) + 1;
    }
public:
    explicit NameRows(Shared pool) : pool_(std::move(pool)) {}
    NameRows(const NameRows& other) : pool_(other.pool_), size_(other.size_) {
        for (std::size_t p = 0, copied = 0; copied < size_; ++p) {
            allocate(p);
            const auto n = std::min(width(p), size_ - copied);
            pool_->copy(offsets_[p] - 1, other.offsets_[p] - 1, n * sizeof(T));
            copied += n;
        }
    }
    NameRows(NameRows&&) noexcept = default;
    NameRows& operator=(NameRows&&) noexcept = default;
    NameRows& operator=(const NameRows& other) { return *this = NameRows(other); }
    const Shared& pool() const { return pool_; }
    std::size_t size() const { return size_; }
    bool empty() const { return !size_; }
    // Give the frequently walked rows first use of the resident prefix.
    // Don't open scratch for a reservation, even with a tiny allowance.
    void prefer(std::size_t bytes) {
        if (!std::exchange(pool_->names_, true)) pool_->line_end_ = 0;
        for (std::size_t p = 0; width(p) <= bytes / sizeof(T); ++p) {
            const auto n = width(p) * sizeof(T);
            if (!pool_->resident(pool_->end_, n)) break;
            allocate(p);
            bytes -= n;
        }
    }
    T operator[](std::size_t i) const {
        T value;
        pool_->read(address(i), &value, sizeof(T));
        return value;
    }
    void set(std::size_t i, const T& value) { pool_->write(address(i), &value, sizeof(T)); }
    void push_back(const T& value) {
        const auto p = piece(size_, [] {});
        if (size_ + 1 == width(p)) allocate(p);
        pool_->write(offsets_[p] - 1 + (size_ + 1 - width(p)) * sizeof(T), &value, sizeof(T));
        ++size_;
    }
    void pop_back() { --size_; }
};

class Strings {
    friend class ::pineforge::order_machine::Machine;
public:
    using const_iterator = Reader<Strings, std::string>;
    explicit Strings(Shared pool) : rows_(std::move(pool)) {}
    Strings& operator=(const std::vector<std::string>& values) {
        rows_ = NameRows<Text>(pool());
        for (const auto& value : values) push_back(value);
        return *this;
    }
    std::size_t size() const { return rows_.size(); }
    bool empty() const { return !size(); }
    void push_back(std::string_view value) { rows_.push_back(pool()->save(value)); }
    void pop_back() { rows_.pop_back(); }
    std::string operator[](std::size_t i) const { return pool()->load(rows_[i]); }
    std::string back() const { return (*this)[size() - 1]; }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
    template<class Sequence> bool operator==(const Sequence& rhs) const {
        return size() == rhs.size() && std::equal(begin(), end(), rhs.begin());
    }
    template<class Sequence> bool operator!=(const Sequence& rhs) const { return !(*this == rhs); }
    const Shared& pool() const { return rows_.pool(); }
private:
    NameRows<Text> rows_;
};

// A ticket alone, a ticket and a kind, or a ticket and an exact name.
// The hash only selects the first probe. Always compare the full key.
struct Key {
    Ticket number;
    std::string_view name;
    Ticket part = 0;
    Key(Ticket number, std::string_view name = {}) : number(number), name(name) {}
    Key(Ticket number, Ticket part) : number(number), part(part) {}
    Key(const std::string& name) : number(0), name(name) {}
};

template<class T = bool>
class Index {
    struct Slot {
        std::size_t hash = 0;
        enum { Free, Used, Deleted } status = Free;
        T value{};
        Ticket number = 0;
        Ticket part = 0;
        Text text;
    };
    Rows<Slot, Range> slots_;
    // Keep the old range for the next rebuild. Its count stays zero so a
    // copy of the index never copies or shares writable workspace.
    Rows<Slot, Range> spare_{slots_.pool()};
    std::size_t size_ = 0, deleted_ = 0;

    static std::size_t hash(Key key) {
        static const auto unnamed = std::hash<std::string_view>{}(std::string_view{});
        const auto h = key.name.empty() ? unnamed : std::hash<std::string_view>{}(key.name);
        return h ^ (key.number * 0x9e3779b97f4a7c15ULL) ^ key.part;
    }
    // Comparing the key can displace the slot from the read window.
    // Return the slot with its address so the caller need not fetch it again.
    std::pair<std::size_t, Slot> locate(Key key, std::size_t h) const {
        const auto mask = slots_.size() - 1;
        auto vacant = slots_.size();
        Slot slot{};
        constexpr auto prefix = sizeof(slot.hash) + sizeof(slot.status);
        auto* bytes = reinterpret_cast<unsigned char*>(&slot);
        for (auto i = h & mask;; i = (i + 1) & mask) {
            const auto offset = slots_.rows_.offset + i * sizeof(Slot);
            pool()->read(offset, bytes, prefix);
            if (slot.status == Slot::Free) {
                if (vacant == slots_.size()) return {i, slot};
                slot.status = Slot::Deleted;
                return {vacant, slot};
            }
            if (slot.status == Slot::Deleted) {
                if (vacant == slots_.size()) vacant = i;
            } else if (slot.hash == h) {
                pool()->read(offset + prefix, bytes + prefix, sizeof(Slot) - prefix);
                if (slot.number == key.number && slot.part == key.part
                    && pool()->equal(slot.text, key.name)) return {i, slot};
            }
        }
    }
    void rebuild() {
        const auto n = slots_.size();
        // A free slot ends a probe chain. Walk from there so each live
        // key can only move into a hole already visited, even across slot
        // zero. A spilled table still needs a separate destination so a
        // failed write cannot destroy the old table.
        if (size_ < n / 2 && slots_.resident()) {
            const auto mask = n - 1;
            std::size_t start = 0;
            while (slots_[start].status != Slot::Free) ++start;
            for (std::size_t step = 1; step < n; ++step) {
                const auto i = (start + step) & mask;
                const auto slot = slots_[i];
                if (slot.status == Slot::Free) continue;
                slots_.set(i, {});
                if (slot.status == Slot::Deleted) continue;
                auto j = slot.hash & mask;
                while (slots_[j].status == Slot::Used) j = (j + 1) & mask;
                slots_.set(j, slot);
            }
            deleted_ = 0;
            return;
        }
        if (n > std::numeric_limits<std::size_t>::max() / 2)
            throw std::length_error("order index capacity exhausted");
        // Only the local view has a count until all writes succeed.
        const auto count = size_ < n / 2 ? n : n * 2;
        spare_.reserve(count);
        Rows<Slot, Range> next(pool());
        next.rows_ = spare_.rows_;
        next.resize(count);
        const auto mask = next.size() - 1;
        for (const auto& slot : slots_) {
            if (slot.status != Slot::Used) continue;
            auto i = slot.hash & mask;
            while (next[i].status == Slot::Used) i = (i + 1) & mask;
            next.set(i, slot);
        }
        spare_.rows_ = slots_.rows_;
        spare_.clear();
        slots_.rows_ = next.rows_;
        deleted_ = 0;
    }
    // Answers with the value that the key had before, if it had one.
    std::optional<T> put(Key key, const T& value, bool replace) {
        if (slots_.empty()) slots_.resize(8);
        if (size_ + deleted_ >= slots_.size() - slots_.size() / 4) rebuild();
        const auto h = hash(key);
        auto [i, slot] = locate(key, h);
        if (slot.status == Slot::Used) {
            const T old = slot.value;
            if (replace) {
                slot.value = value;
                slots_.set(i, slot);
            }
            return old;
        }
        slots_.set(i, {h, Slot::Used, value, key.number, key.part, pool()->save(key.name)});
        if (slot.status == Slot::Deleted) --deleted_;
        ++size_;
        return std::nullopt;
    }
    void remove(std::size_t i, Slot slot) {
        // With a free slot right behind it no probe chain goes on past this one. Then it is
        // free as well, and no rebuild has to clear it. A spilled table isn't read for that.
        const bool last = slots_.resident()
            && slots_[(i + 1) & (slots_.size() - 1)].status == Slot::Free;
        slot.status = last ? Slot::Free : Slot::Deleted;
        slots_.set(i, slot);
        deleted_ += !last;
        --size_;
    }
public:
    explicit Index(Shared pool) : slots_(std::move(pool)) {}
    // The same entries in another pool, without the letters and the slots of those that have
    // left. A value that names rows of the pool itself is written there by `carry`.
    template<class Carry>
    Index(const Index& other, Shared pool, Carry carry) : Index(std::move(pool)) {
        if (other.empty()) return;
        // It keeps its slots while a quarter of them is in use, so it has room as a list has.
        auto places = other.slots_.size();
        while (places > 8 && other.size_ < places / 4) places /= 2;
        slots_.resize(places);
        for (auto slot : other.slots_) {
            if (slot.status != Slot::Used) continue;
            auto i = slot.hash & (places - 1);
            while (slots_[i].status == Slot::Used) i = (i + 1) & (places - 1);
            slot.text = slots_.pool()->save(other.pool()->load(slot.text));
            slot.value = carry(*other.pool(), *slots_.pool(), slot.value);
            slots_.set(i, slot);
        }
        size_ = other.size_;
    }
    Index(const Index& other, Shared pool)
        : Index(other, std::move(pool), [](const Pool&, Pool&, const T& value) { return value; }) {}
    static constexpr std::size_t slot_bytes = sizeof(Slot);
    const Shared& pool() const { return slots_.pool(); }
    std::size_t bucket_count() const { return slots_.size(); }
    std::size_t size() const { return size_; }
    bool empty() const { return !size_; }
    void clear() {
        // Drop the logical table, retaining its range for the next round.
        // resize writes fresh empty slots before the first lookup.
        slots_.clear();
        size_ = deleted_ = 0;
    }
    std::optional<T> find(Key key) const {
        if (!size_) return {};
        const auto slot = locate(key, hash(key)).second;
        if (slot.status != Slot::Used) return {};
        return slot.value;
    }
    T at(Key key) const {
        const auto value = find(key);
        if (!value) throw std::out_of_range("order index key");
        return *value;
    }
    bool count(Key key) const { return find(key).has_value(); }
    // The smallest and the largest number among the keys. Without a key
    // no number lies between the two.
    std::pair<Ticket, Ticket> span() const {
        std::pair<Ticket, Ticket> range{std::numeric_limits<Ticket>::max(), 0};
        for (const auto& slot : slots_) {
            if (slot.status != Slot::Used) continue;
            range.first = std::min(range.first, slot.number);
            range.second = std::max(range.second, slot.number);
        }
        return range;
    }
    // Every value, in no order that means anything.
    template<class Visit> void each(Visit visit) const {
        for (const auto& slot : slots_)
            if (slot.status == Slot::Used) visit(slot.value);
    }
    bool insert(Key key, const T& value = T{}) { return !put(key, value, false).has_value(); }
    // The value of the key, which is this one if it had none.
    T claim(Key key, const T& value) { return put(key, value, false).value_or(value); }
    void set(Key key, const T& value) { put(key, value, true); }
    // Editing an existing value needs neither a vacant slot nor a rehash.
    bool update(Key key, const T& value) {
        if (!size_) return false;
        auto [i, slot] = locate(key, hash(key));
        if (slot.status != Slot::Used) return false;
        slot.value = value;
        slots_.set(i, slot);
        return true;
    }
    bool erase(Key key) {
        if (!size_) return false;
        const auto [i, slot] = locate(key, hash(key));
        if (slot.status != Slot::Used) return false;
        remove(i, slot);
        return true;
    }
    template<class Predicate> void erase_if(Predicate drop) {
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            const auto slot = slots_[i];
            if (slot.status == Slot::Used && drop(slot.number)) remove(i, slot);
        }
    }
};

// Once published, a range is immutable. A copy may append only after
// reserving a new suffix, so a posting or a saved book sees its old length.
template<class T>
struct Plain {
    using Record = T;
    static Record save(Pool&, const T& value) { return value; }
    static T read(const Pool&, const Record& value) { return value; }
};

template<class T, class Codec = Plain<T>>
class Slice {
    using Record = typename Codec::Record;
    Shared pool_;
    Range<Record> range_;
public:
    using const_iterator = Reader<Slice, T>;
    Slice() = default;
    explicit Slice(Shared pool) : pool_(std::move(pool)) {}
    Slice(Shared pool, Range<Record> range) : pool_(std::move(pool)), range_(range) {
        range_.capacity = range_.count;
    }
    Slice(const Slice& other) : Slice(other.pool_, other.range_) {}
    // The same values in another pool. One that never had a pool still has none.
    Slice(const Slice& other, const Shared& pool) : pool_(other.pool_ ? pool : Shared{}) {
        if (other.empty()) return;
        range_.reserve(*pool_, other.size());
        for (const auto& value : other) push_back(value);
    }
    // Do both read the very same rows?
    bool shares(const Slice& other) const {
        return pool_ == other.pool_ && range_.offset == other.range_.offset && size() == other.size();
    }
    Slice(Slice&&) noexcept = default;
    Slice& operator=(const Slice& other) { return *this = Slice(other); }
    Slice& operator=(Slice&&) noexcept = default;
    Slice(std::initializer_list<T> values) {
        for (const auto& value : values) push_back(value);
    }
    Slice(const std::vector<T>& values, Shared pool = {}) : pool_(std::move(pool)) {
        if (!values.empty()) {
            if (!pool_) pool_ = make_pool();
            range_.reserve(*pool_, values.size());
            for (const auto& value : values) push_back(value);
        }
    }
    Range<Record> range() const { return range_; }
    std::size_t size() const { return range_.count; }
    bool empty() const { return !size(); }
    T at(std::size_t i) const {
        if (i >= size()) throw std::out_of_range("order slice");
        return Codec::read(*pool_, range_.get(*pool_, i));
    }
    T operator[](std::size_t i) const { return at(i); }
    T front() const { return at(0); }
    T back() const { return at(size() - 1); }
    void push_back(const T& value) {
        if (!pool_) pool_ = make_pool();
        range_.append(*pool_, Codec::save(*pool_, value));
    }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
};

// A few rows in memory that go with the last order holding them. One or two
// stand in the order itself, more in a list that copies share. What a copy
// shows stays when another is written over. A list counts for the run like the
// table that its order stands in.
template<class T>
class Held {
    using List = std::vector<T, detail::Live<T>>;
    std::array<T, 2> near_{};
    std::size_t count_ = 0; // of near_, while there is no list
    std::shared_ptr<List> list_;

    template<class... From>
    static std::shared_ptr<List> make_list(const From&... from) {
        return std::allocate_shared<List>(detail::Live<List>{}, from...);
    }
    List& own_list() {
        if (list_.use_count() != 1) list_ = make_list(*list_);
        return *list_;
    }
public:
    // The rows of one order alone, to write over.
    struct Own {
        T* first;
        T* last;
        T* begin() const { return first; }
        T* end() const { return last; }
        T& operator[](std::size_t i) const { return first[i]; }
    };
    Held() = default;
    Held(std::initializer_list<T> values) { assign(values.begin(), values.end()); }
    Held(const std::vector<T>& values) { assign(values.data(), values.data() + values.size()); }
    std::size_t size() const { return list_ ? list_->size() : count_; }
    bool empty() const { return !size(); }
    const T& at(std::size_t i) const {
        if (i >= size()) throw std::out_of_range("order rows");
        return begin()[i];
    }
    const T& operator[](std::size_t i) const { return at(i); }
    const T& front() const { return at(0); }
    const T& back() const { return at(size() - 1); }
    const T* begin() const { return list_ ? list_->data() : near_.data(); }
    const T* end() const { return begin() + size(); }
    void push_back(const T& value) {
        if (!list_ && count_ < near_.size()) {
            near_[count_++] = value;
            return;
        }
        if (!list_) list_ = make_list(begin(), end());
        own_list().push_back(value);
    }
    void assign(const T* first, const T* last) {
        const auto count = static_cast<std::size_t>(last - first);
        if (count > near_.size()) {
            list_ = make_list(first, last);
            return;
        }
        std::copy(first, last, near_.begin());
        count_ = count;
        list_.reset();
    }
    Own edit() {
        T* const first = list_ ? own_list().data() : near_.data();
        return {first, first + size()};
    }
};

} // namespace storage
enum class Side { Buy, Sell };
enum class Passage : std::uint8_t { Jump, Continuous };

inline Side other_side(Side side) { return side == Side::Buy ? Side::Sell : Side::Buy; }

// Units of a side as a change of the position, and such a change as units.
template<class Count>
Count along(Side side, Count count) { return side == Side::Buy ? count : -count; }

// Importing a position requires a count for every lot.
struct StepCountOverflow : std::overflow_error {
    explicit StepCountOverflow(double amount)
        : std::overflow_error("quantity exceeds the whole step count"), units(amount) {}
    double units;
};

// Keep the units for reporting a count too large for the book.
struct OrderSize {
    double units;
    std::optional<Steps> steps;

    Steps clipped(std::optional<Steps> room = {}) const;
};

// A turn spends the opening and the opposite balance in one order.
inline std::optional<Steps> trade_steps(std::optional<Steps> opening, Steps closing) noexcept {
    if (!opening || *opening > std::numeric_limits<Steps>::max() - closing) return {};
    return *opening + closing;
}

// The count of a close that names more than the book can count.
inline constexpr Steps all_there_is = std::numeric_limits<Steps>::max();

// The same units counted in another decimal place, a whole number there as well. Only Order::spare can be more than
// that place counts, and then it is all there is.
inline Steps recount(Steps count, const order_action::SizeStep& from,
                     const order_action::SizeStep& to) noexcept {
    if (count == all_there_is) return count;
    const int power = to.decimal().power;
    for (int p = from.decimal().power; p < power; ++p) count /= 10;
    constexpr Steps most = all_there_is / 10;
    for (int p = from.decimal().power; p > power; --p) {
        if (count > most || count < -most) return count < 0 ? -all_there_is : all_there_is;
        count *= 10;
    }
    return count;
}

// One count less another, held inside what the book can count.
inline Steps difference(Steps count, Steps other) noexcept {
    constexpr Steps most = std::numeric_limits<Steps>::max();
    if (other < 0) return count > most + other ? most : count - other;
    return count < other - most ? -most : count - other;
}

// Counts that come back at the other end of their 64 bits. While a fill goes through the lots, what the
// order has left and what a lot keeps are such counts, and so is what the lots add up to. Only beside a
// lot far below zero does one of them pass an end.
inline Steps wrapped_sum(Steps count, Steps other) noexcept {
    return static_cast<Steps>(static_cast<std::uint64_t>(count) + static_cast<std::uint64_t>(other));
}
inline Steps wrapped_difference(Steps count, Steps other) noexcept {
    return static_cast<Steps>(static_cast<std::uint64_t>(count) - static_cast<std::uint64_t>(other));
}

// The lowest of them has no opposite: it is the same count on either side.
inline Steps along(Side side, Steps count) noexcept {
    return side == Side::Buy ? count : wrapped_difference(0, count);
}

// Spend whole steps. Rounding to the reporting unit happens only when
// publishing the corresponding quantity.
template<class Count>
double book_units(Count count, const order_action::SizeStep& step) noexcept {
    return order_action::step_units(count, step);
}

// Rule 18: cut the shortest decimal magnitude before rebuilding its units.
inline OrderSize whole_step_size(double units, const order_action::SizeStep& step) noexcept {
    if (!(units >= step) || !std::isfinite(units)) return {0, 0};
    // A count beyond the integer book still has a reportable size. Doubles that
    // large stand a thousand steps and more apart, so no cut to whole steps changes
    // the input magnitude. Only a step finer than 1e-8 needs the double count, for a
    // size in that unit.
    const bool finer = step < order_action::quantity_unit;
    double overflow = std::numeric_limits<double>::infinity();
    using order_action::SizeDecimal;
    const auto steps = SizeDecimal(units).whole<Steps>(step.decimal(), finer ? &overflow : nullptr);
    if (!steps) {
        const double held = std::isfinite(overflow) ? order_action::step_units(overflow, step) : units;
        return held == 0 ? OrderSize{0, 0} : OrderSize{held, std::nullopt};
    }
    const double held = book_units(*steps, step);
    return {held, held ? *steps : 0};
}

// The same answer for a lot of a book. Its units are a whole count of the smallest
// unit, so that count gives them back and nothing is spelled as a decimal. Below ten
// million units a count has at most fifteen digits, and no other decimal of that length
// reads as the same size. Any other size is cut like an order's.
inline OrderSize lot_step_size(double units, const order_action::SizeStep& step) noexcept {
    static constexpr Steps tens[] = {1, 10, 100, 1'000, 10'000, 100'000, 1'000'000, 10'000'000, 100'000'000};
    const auto& grid = step.decimal();
    const auto size = [plain = step.arithmetic() == order_action::Arithmetic::Plain](Steps count) {
        return plain ? order_action::decimal_units(count)
                     : static_cast<double>(count) * order_action::quantity_unit;
    };
    if (units >= step && units < 1e7 && grid.power >= -8 && grid.power <= 0) {
        const auto smallest = static_cast<Steps>(units * 1e8 + 0.5);
        if (size(smallest) == units) {
            const Steps each = static_cast<Steps>(grid.digits) * tens[grid.power + 8];
            const Steps count = each == 1 ? smallest : smallest / each;
            return {size(count * each), count};
        }
    }
    return whole_step_size(units, step);
}

// A size a few last bits beside a whole count is that count, and so is one
// within the tolerance of its nearest count. Cut any other.
inline OrderSize counted_size(double units, const order_action::SizeStep& step,
                              double tolerance = 0) noexcept {
    order_action::count_work(&order_action::TradeWork::counts);
    auto count = order_action::grid_count(units, step);
    if (!count && tolerance > 0 && units >= step) {
        const double nearest = order_action::held_step_count(units, step);
        if (nearest <= order_action::max_exact_steps && std::abs(nearest * step - units) <= tolerance)
            count = static_cast<Steps>(nearest);
    }
    if (count) return {book_units(*count, step), *count};
    return whole_step_size(units, step);
}

// The units of a count, spelled like the size it was cut from. A size of any other count
// has no say in them.
inline double as_written(double size, Steps count, const order_action::SizeStep& step) noexcept {
    const double units = book_units(count, step);
    return size != units && whole_step_size(size, step).steps == count ? size : units;
}

// The units of an order that names them. Where a step is declared they are a whole
// number of its steps, as asked, or nothing: no such order is cut. They are whole units
// of the book too, and a step made of those says so where a double no longer counts them.
// Where none is declared they are their count.
inline std::optional<double> named_units(double units, const std::optional<double>& declared, double tolerance = 0,
        order_action::Arithmetic how = order_action::Arithmetic::TenDigits) noexcept {
    const order_action::SizeStep unit{order_action::quantity_unit, how};
    if (!declared) return std::copysign(counted_size(std::abs(units), unit, tolerance).units, units);
    const order_action::SizeStep step{*declared, how};
    const bool whole = order_action::on_quantity_grid(units, step)
        && (order_action::on_quantity_grid(units, unit) || order_action::on_quantity_grid(step, unit)
            || step.decimal().power >= unit.decimal().power);
    return whole ? std::optional{units} : std::nullopt;
}

// A size that is named at its turn, against the units that it may close there.
struct TurnSize {
    double units;
    int beside;    // less than what is held (-1), all of it (0) or more (1)
    double taken;  // what its group has taken of it
    bool stepped;  // it has to be a whole number of the declared steps, or all that is held
    bool within;   // it may not name more than is held

    // Applied, or why it may not trade.
    execution::Status check(const order_action::SizeStep& step) const noexcept {
        if (within && beside > 0) return execution::Status::InvalidCloseTarget;
        // All that is held goes as it stands, unless its group leaves some of it.
        const bool all = !beside && !taken;
        if (stepped && step && units && !all && !order_action::on_quantity_grid(units, step))
            return execution::Status::InvalidQuantity;
        return execution::Status::Applied;
    }
};

// What a size names beyond a count of steps, in steps. A size written as that
// count, as a product or as a quotient, names nothing beyond it.
inline double beyond_steps(double units, Steps count, const order_action::SizeStep& step) noexcept {
    const double steps = static_cast<double>(count), scale = 1.0 / step;
    if (units == steps * step || units == steps / scale) return 0;
    // Nor does a large one as the book reads it.
    if (step.arithmetic() == order_action::Arithmetic::Plain && units == book_units(count, step)) return 0;
    // A double does not hold every large count, but it holds these two parts.
    const Steps last = count % 1024;
    return std::fma(units, scale, -static_cast<double>(count - last)) - static_cast<double>(last);
}

// A program's own sum of lots: it adds up their sizes as doubles, one after the other, and each
// addition rounds. The book keeps a size as its count. A whole count has two spellings, the
// book's own and the double next to its decimal, and a program can add up either.
struct OwnSum {
    double booked = 0, decimal = 0;

    // The next lot. `units` is the count's own double, `beyond` what was asked for beside it.
    void add(double units, Steps count, double beyond, const order_action::SizeStep& step) noexcept {
        const double scale = 1.0 / step;
        if (beyond == 0) {
            booked += units;
            decimal += count > order_action::max_exact_steps ? units : static_cast<double>(count) / scale;
            return;
        }
        // What the count has beyond its own double, in the two parts of beyond_steps.
        const Steps last = count % 1024;
        const double rest = std::fma(-units, scale, static_cast<double>(count - last)) + static_cast<double>(last);
        const double size = units + (rest + beyond) / scale;
        booked += size;
        decimal += size;
    }
    // Where the spellings mix, the sum can still stand a last bit beside.
    bool is(double size) const noexcept {
        const double bit = order_action::money_detail::gap_above(size);
        return std::abs(booked - size) <= bit || std::abs(decimal - size) <= bit;
    }
};

struct Price {
    enum Kind { Market, Stop, Limit, StopLimit, Trail } kind = Market;
    double level = 0;
    // StopLimit: level arms the order, limit prices it. An order that is a trail: level is its
    // start and limit its distance; from its start on they are its best price and its stop.
    double limit = 0;

    bool reached_above(Side side) const {
        return (side == Side::Buy) == (kind == Stop || kind == StopLimit);
    }
    // Can the order trade at an opening at which nobody traded? A stop and a trail
    // wait for a print, and so does a stop-limit, also once its stop has been met.
    constexpr bool trades_without_print() const { return kind == Market || kind == Limit; }
    // Its stop has been met: a stop-limit still waits for its limit, a stop for nothing.
    // A trail that has started waits for its stop.
    Price behind_stop() const {
        return kind == StopLimit ? Price{Limit, limit} : kind == Trail ? Price{Stop, limit} : Price{};
    }
    // Always true for a market order. Other levels compare in whole ticks. With `beyond`
    // the level itself does not count.
    bool reached(Side side, double price, double tick, bool beyond = false) const;
};

// Compare the distance past the last tick with the band in price steps.
// Subtracting the band before rounding can lose the last bit of a level
// just outside it.
inline Price on_tick(Price price, Side side, double tick, PriceSteps steps) {
    if (price.kind == Price::Market) return price;
    const auto grid = steps.grid(tick);
    const bool above = price.reached_above(side);
    price.level = grid.directional(price.level, above);
    if (price.kind == Price::StopLimit) price.limit = grid.directional(price.limit, !above);
    return price;
}

inline Price on_tick(Price price, Side side, double tick, double unit = 0) {
    return on_tick(price, side, tick, PriceSteps{unit});
}

// What an order, a lot or a group goes by. A script gives a text: up to 15
// letters lie in place, a longer one lies on the heap. A program's order has a
// number. Its name is that number in digits, which are written for whoever asks.
// No text is the same name, not even one with these digits: a script can call an order "5".
class Name {
    static constexpr unsigned char near = 15, far = 16, numbered = 17;
    // Letters, a number or an address, then zeros. The last byte is the kind: up to
    // near it counts the letters in place. A name is written and moved as two words.
    alignas(std::uint64_t) char bytes_[near + 1] = {};

    struct Words {
        std::uint64_t low, high;
        bool operator==(const Words& other) const { return low == other.low && high == other.high; }
    };
    // take() is always put in place, and GCC by itself puts no other function into such a
    // one early. Left to it, these two stay calls, so they have the mark as well.
    [[gnu::always_inline]] Words words() const noexcept {
        Words value;
        std::memcpy(&value.low, bytes_, sizeof value.low);
        std::memcpy(&value.high, bytes_ + sizeof value.low, sizeof value.high);
        return value;
    }
    // Every order carries three names along, so to write, move or drop one is no call.
    // Only the letters of a long name are worth one.
    [[gnu::always_inline]] void put(Words value) noexcept {
        std::memcpy(bytes_, &value.low, sizeof value.low);
        std::memcpy(bytes_ + sizeof value.low, &value.high, sizeof value.high);
    }
    unsigned char kind() const noexcept { return static_cast<unsigned char>(bytes_[near]); }
    template<class T>
    T held() const noexcept {
        T value;
        std::memcpy(&value, bytes_, sizeof value);
        return value;
    }
    template<class T>
    [[gnu::always_inline]] static Words with(T value, unsigned char kind) noexcept {
        Words result{};
        std::memcpy(&result.low, &value, sizeof value);
        char last[sizeof result.high] = {};
        last[sizeof last - 1] = static_cast<char>(kind);
        std::memcpy(&result.high, last, sizeof last);
        return result;
    }
    [[gnu::always_inline]] void take(Name& other) noexcept {
        put(other.words());
        other.put({0, 0});
    }
    [[gnu::noinline]] static Words copy_far(const Name& other) {
        return with(new std::string(other.letters()), far);
    }
    [[gnu::noinline]] static void end_far(const std::string* letters) noexcept { delete letters; }
    [[gnu::always_inline]] void drop() noexcept {
        if (kind() == far) end_far(held<std::string*>());
    }
    template<class Text>
    using IfText = std::enable_if_t<std::is_convertible_v<const Text&, std::string_view>, bool>;
public:
    Name() noexcept = default;
    Name(std::string_view text) {
        if (text.size() > near) put(with(new std::string(text), far));
        else bytes_[near] = static_cast<char>(text.copy(bytes_, near));
    }
    Name(const std::string& text) : Name(std::string_view(text)) {}
    Name(const char* text) : Name(std::string_view(text)) {}
    explicit Name(std::uint64_t number) noexcept {
        put(number ? with(number, numbered) : with('0', 1));
    }
    Name(const Name& other) { put(other.kind() == far ? copy_far(other) : other.words()); }
    Name(Name&& other) noexcept { take(other); }
    [[gnu::always_inline]] Name& operator=(const Name& other) {
        if (kind() == far || other.kind() == far) return *this = Name(other);
        put(other.words());
        return *this;
    }
    [[gnu::always_inline]] Name& operator=(Name&& other) noexcept {
        if (this == &other) return *this;
        drop();
        take(other);
        return *this;
    }
    ~Name() { drop(); }

    // The next number of a program's order, written where it stays. A copy of a name that was
    // just made waits until both of its words are written.
    [[gnu::always_inline]] void renumber(std::uint64_t number) noexcept {
        drop();
        put(with(number, numbered));
    }

    // 0 for a text.
    std::uint64_t number() const noexcept { return kind() == numbered ? held<std::uint64_t>() : 0; }
    bool empty() const noexcept { return !kind(); }
    // The text as it was given. A number has none.
    std::string_view letters() const noexcept {
        if (kind() <= near) return {bytes_, kind()};
        return kind() == far ? std::string_view(*held<std::string*>()) : std::string_view{};
    }
    // Lends the name as a text for the length of one call.
    template<class Use>
    auto spell(Use use) const {
        if (kind() != numbered) return use(letters());
        char digits[std::numeric_limits<std::uint64_t>::digits10 + 1];
        const auto last = std::to_chars(digits, digits + sizeof digits, held<std::uint64_t>()).ptr;
        return use(std::string_view(digits, static_cast<std::size_t>(last - digits)));
    }
    std::string text() const { return spell([](std::string_view text) { return std::string(text); }); }
    operator std::string() const { return text(); }
    // What a long name takes on the heap: its string, and the letters of that.
    std::size_t heap_bytes() const noexcept {
        using detail::LiveMemory;
        return kind() == far
            ? LiveMemory::block_bytes(sizeof(std::string)) + LiveMemory::text_bytes(*held<std::string*>()) : 0;
    }
private:
    // It stands behind spell(), whose answer has no type before its own lines are read.
    [[gnu::noinline]] static bool same_text(const Name& a, const Name& b) {
        return a.spell([&](std::string_view text) { return text == b; });
    }
public:

    // Numbers and short texts are compared where they stand. Only a long text is worth a call.
    // A number is never a text, also where that has the same digits.
    friend bool operator==(const Name& a, const Name& b) {
        if (a.words() == b.words()) return true;
        const auto kind = a.kind(), other = b.kind();
        if (kind == numbered || other == numbered || (kind <= near && other <= near)) return false;
        return same_text(a, b);
    }
    friend bool operator!=(const Name& a, const Name& b) { return !(a == b); }
    template<class Text> friend IfText<Text> operator==(const Name& a, const Text& b) {
        return a.spell([&](std::string_view text) { return text == std::string_view(b); });
    }
    template<class Text> friend IfText<Text> operator==(const Text& a, const Name& b) { return b == a; }
    template<class Text> friend IfText<Text> operator!=(const Name& a, const Text& b) { return !(a == b); }
    template<class Text> friend IfText<Text> operator!=(const Text& a, const Name& b) { return !(b == a); }
    friend std::string operator+(const std::string& a, const Name& b) { return a + b.text(); }
    template<class Char, class Traits>
    friend std::basic_ostream<Char, Traits>& operator<<(std::basic_ostream<Char, Traits>& out, const Name& name) {
        return out << name.text();
    }
};
static_assert(sizeof(Name) == 2 * sizeof(std::uint64_t));

// Every working order whose kind is not None is a member, at market or at a
// price. Without a kind the name only tells two calls of one key apart. The kind
// of the order that trades says what happens to the others: Cancel ends them with
// its last fill, Reduce lowers its own side and ends the other, ReduceAll lowers
// the units of both sides and changes nothing else. Cancel and ReduceAll under
// one name are one group. Reduce under that name is another. An exit of a lot
// (Cover) has the kind Reduce or None, and joins once it has a price with units.
struct Group {
    enum Kind { None, Cancel, Reduce, ReduceAll } kind = None;
    // What a fill does to another member: it takes units off it, its last one as well, or it
    // ends it however many it has.
    enum Cut { Units, LastUnit, Ends };
    Name name;
    // Members with the same number here leave each other alone. Without a
    // number an order acts on all the others, and all of them act on it.
    std::optional<std::int64_t> subgroup = {};

    bool operator==(const Group& other) const {
        return kind == other.kind && (kind == None || name == other.name);
    }
};

// ThisPoint permits execution at the current point. An order at a price spends the
// word as it is sent: it joins the round that is on, and behind that round it waits
// like any other. Unseen stays: the order does not see the price at which it was armed
// (Instruction::opened). So does Asleep: a limit of the run has left this close at a price
// no units, and it gets them at the first look at its lots behind that (Machine::wake_closes).
enum class From { NextPoint, ThisPoint, Unseen, Asleep };

// Of the market orders due at a price the lower number goes first, whatever their
// sides and batches. Equal numbers leave the turn to the batch sent first, and
// within a batch to the usual places.
struct MarketRank {
    std::uint64_t open = 0; // in the round of an opening
    std::uint64_t path = 0; // in every other round
};

// How an order is paid for.
struct Funding {
    // When the account is asked. At the call an entry can lose its own units, and the answer is
    // the highest price up to which the money reaches. At the fill it is asked for the whole
    // order and its fee, at the price it gets. At both the order has to fit at its call as well.
    enum class At : std::uint8_t { Call, Fill, Both } at = At::Call;
    // How its size was given: as a number of units, as a sum of money that has bought them, or
    // not before the order's turn. What money has bought fits where it still buys as many:
    // their count can cost a last bit more.
    enum class Size : std::uint8_t { Units, Money, Turn } size = Size::Units;
    // Does the order trade at this price? One that opens needs it above zero, unless its call
    // has named the units. One that is asked at its fill needs a number there.
    bool takes(double price, bool opens) const {
        return (price > 0 || !opens || size == Size::Units) && (at == At::Call || std::isfinite(price));
    }
};

// The order key and the id of any lot opened by the fill can differ.
struct Instruction {
    Name key, lot_id;
    From from = From::NextPoint;
    Group group = {};
    std::optional<double> highest = {}; // maximum fill price on either side
    // Orders of one key that carry this take from a lot once. A call changes the first exit of its
    // key on a lot. When one has taken units there, the exits of that key leave at the lot's next
    // look, and no later call of that key gets one. When an exit sent for one entry's lots has
    // closed the last of them, the call of that key for all lots ends as well. A key that is a
    // number names one order alone. That one takes from a lot as often as it trades.
    bool once_per_lot = false;
    Funding funding = {};
    bool account_call = false; // the account's own margin call: no caller has sent it
    // In a run with a tick every price of an order goes on whole ticks. Those of this one stay what
    // they are: a level between two ticks works from there on, what the order pays goes on no tick, and
    // 0 is a price like any other. A trail whose stop lies at its best price waits for one beyond.
    bool as_sent = false;
    // How many ticks past its limit a price has to go before the order trades.
    // At 0 a touch is enough. Without a number of its own the order needs the
    // distance of the run, Market::through.
    std::optional<std::uint32_t> ticks_through = {};
    // Orders with one number are one batch: they were sent together. Of two
    // batches the one with the lower number was sent first.
    std::uint64_t batch = 0;
    // The number of the call that sent it, also where its batch has another one.
    // Machine::newest_call says which calls a price still takes. The exits of one
    // number share the units of a lot, the earlier ones first. Each number starts
    // with the whole lot.
    std::uint64_t call = 0;
    MarketRank rank = {}; // of a market order
    // The number of the price at which the fill of another order has armed this one, or at which
    // a trail was sent that counts it. There it is an order like any other, whenever it was
    // called, unless it doesn't see that price (From::Unseen). 0: an order from its call on, as
    // a script's exit is.
    std::uint64_t opened = 0;
    bool exceeds_limit(double booked) const noexcept { return highest && booked > *highest; }
    bool takes_once() const { return once_per_lot && !key.number(); }
    // A script can give an exit the name of a margin call. They stay two orders with nothing in common.
    bool has_key_of(const Instruction& other) const { return account_call == other.account_call && key == other.key; }
    bool counts_as_one_with(const Instruction& other) const {
        return takes_once() && other.once_per_lot && has_key_of(other);
    }
};

namespace storage {
struct SavedName {
    Text text;
    std::uint64_t number; // a number writes no text

    static SavedName save(Pool& pool, const Name& name) {
        if (name.number()) return {{}, name.number()};
        return {pool.save(name.letters()), 0};
    }
    Name read(const Pool& pool) const { return number ? Name(number) : Name(pool.load(text)); }
    bool is(const Pool& pool, const Name& name) const {
        return number || name.number() ? read(pool) == name : pool.equal(text, name.letters());
    }
};

struct SavedTerms {
    SavedName key, lot, group;
    From from;
    Group::Kind kind;
    std::optional<double> highest;
    bool once_per_lot;
    Funding funding;
    bool account_call, as_sent;
    std::optional<std::uint32_t> ticks_through;
    std::uint64_t batch, call;
    std::optional<std::int64_t> subgroup;
    MarketRank rank;

    static SavedTerms save(Pool& pool, const Instruction& terms) {
        if (auto* work = order_action::TradeWork::active)
            work->texts += !terms.key.number() + !terms.lot_id.number() + !terms.group.name.number();
        return {SavedName::save(pool, terms.key), SavedName::save(pool, terms.lot_id),
                SavedName::save(pool, terms.group.name),
                terms.from, terms.group.kind, terms.highest, terms.once_per_lot, terms.funding,
                terms.account_call, terms.as_sent, terms.ticks_through, terms.batch, terms.call,
                terms.group.subgroup, terms.rank};
    }
    Instruction read(const Pool& pool) const {
        return {key.read(pool), lot.read(pool), from, {kind, group.read(pool), subgroup}, highest, once_per_lot,
                funding, account_call, as_sent, ticks_through, batch, call, rank};
    }
};
} // namespace storage

// The account's margin call, and each exit that it makes on a lot.
inline bool is_account_call(const Instruction& terms) { return terms.account_call; }

struct Lot;

// The openings that a close names, by the numbers of their orders, ascending. The
// id of such a lot is that number in decimal. A list names them for good. A roster
// has one number for each of its lots that is held: its client puts it there as the
// lot opens and takes it off with the last unit.
struct Openings {
    std::vector<Ticket, detail::Live<Ticket>> numbers;
    // Of a roster: Lot::arrival of the lot that came when it held none. Its client says it.
    std::uint64_t since = 0;
    // The lots of these openings stand in a list of whoever runs the machine, which can have
    // closed others than the book. While one of them is held there, every lot here will do.
    bool elsewhere = false;
    bool includes(const Name& lot_id) const;
    // The number that the id of a lot is or says. A name says none.
    static std::optional<Ticket> number_of(const Name& lot_id) {
        if (const auto number = lot_id.number()) return number;
        if (lot_id.empty()) return {};
        return read_number(lot_id.letters());
    }
    static std::optional<Ticket> read_number(std::string_view letters);
};

// Whose lots an order takes first: those of one id, those of a set, or all.
struct Scope {
    Name id;
    // A list of openings, or a roster that its client can change while the close stands.
    std::shared_ptr<const Openings> set = {};
    std::optional<Side> closed_by = {}; // only lots that an order of this side closes
    // No lot that opens behind its first turn can belong to it: the close ends with
    // the lots it finds there, and at once if it finds none. At market they also give
    // it its side.
    bool complete = false;
    // Its lots are held as it is called, and no other can come. It ends with the last of
    // them wherever it stands: also at market, and before its first turn.
    bool bound = false;

    // By the id alone. A call that has an exit on each lot asks for no more.
    template<class Id> bool includes(const Id& lot_id) const { return id.empty() || id == lot_id; }
    // Does it name the lot of this id, held or just spent?
    bool names(const Name& lot_id) const { return includes(lot_id) && (!set || set->includes(lot_id)); }
    // Does it name the lot of this opening, in a list that knows its lots by these numbers?
    bool names_opening(Ticket opening) const {
        return (id.empty() || id.number() == opening)
            && (!set || std::binary_search(set->numbers.begin(), set->numbers.end(), opening));
    }
    bool names_openings() const { return set || !id.empty(); }
    // Is this lot one that the close takes?
    bool takes(const Lot& lot) const;
    // Does it take each lot as it comes?
    bool takes_all() const { return !set && !closed_by && id.empty(); }
    // A roster with no lot held. Its close stands, and no price reaches it.
    bool empty() const { return set && set->numbers.empty(); }
    // Does a close with none of its lots held stand? One that has no side yet
    // does, till its turn or longer, and one whose set can still gain a lot.
    bool waits_on(bool no_side) const { return !bound && (no_side || (set && !complete)); }
};

struct Leg {
    Price::Kind kind = Price::Stop; // Market: a close on every lot of its scope
    // An infinite price counts like the largest number of its sign.
    // A nonfinite distance has no level. The reservation stores it as NaN.
    // A price of the same kind takes precedence. An unpriced limit is
    // met at once; an unpriced stop or trail distance is never met.
    double level = 0; // Trail: activation on the winning side
    bool from_opening = false; // level is a distance from the lot's opening price
    double offset = 0; // Trail: distance behind the best price, below zero beyond it; NaN leaves the stop unpriced
    Ticket client_terms = 0; // Equal numbers identify equal terms for the client.
};

struct Cover {
    Instruction terms;
    Scope scope;
    QuantityIntent wish;
    storage::Held<Leg> legs; // keep distances for lots that have yet to open
    // It covers the lots held at its call, and each new one as it opens. Waiting survives a flat
    // position so a pending opening gets its exit. Covering ends there, or the next holding would
    // inherit an old exit.
    bool waiting = false;
    Ticket number = 0; // shared by all lots; a margin call's cover has the place of its order
};

struct Trigger : Price {
    double offset = 0;
    std::optional<double> best = {}; // the first best price of an order that starts as a trail
};

struct TrailState {
    std::optional<double> price, distance; // absolute and relative activation
    double start = 0, offset = 0; // the start stands on its tick
    std::optional<double> best;
    Ticket place = 0; // no place without a claim
    // This mark belongs to a place among like starts of the same cover.
    enum class Halt { Pending, Visited };
    Halt halt = Halt::Pending;
    // What it was given counts to zero without being a start of zero ticks: a huge start that wraps to it, or a
    // distance without an end. Its lot has yet to see a price of zero for it.
    bool zero = false;

    bool pending() const { return place && halt == Halt::Pending; }
    // The next price shows the lot that zero, unless the trail still waits for its start.
    bool shows_zero() const { return zero && (best || !place); }
    Trigger trigger() const { return {{Price::Trail, start}, offset}; }
};

// The executable size and level of an order before group reductions.
// A stop-limit also has a second price. Equality is exact on the grid.
struct Grant {
    std::optional<double> level;
    Steps units;
    Ticket client_terms = 0;
    double limit = 0;

    bool operator==(const Grant& other) const {
        return level == other.level && units == other.units
            && client_terms == other.client_terms && limit == other.limit;
    }
};

// A limit and a stop can have different reductions from the same group.
struct Working {
    Price::Kind kind;
    std::optional<double> level; // no stop price until the trail starts
    std::size_t leg;
    Ticket place = 0;
    Steps steps = 0;
    // A reduced price can stand beside an older record. A look can
    // change the grant without changing the call that owns this order.
    std::optional<Grant> reservation = {}, last_call = {};
    Ticket client_terms = 0;
    // A kept leg retains the passage of its working price.
    Passage first_leg = Passage::Jump;
    // Index in State::seen at the first priced grant, or no entry name. A
    // lot whose id is a number puts that number here.
    std::size_t entry = std::string::npos;
};

struct Exit {
    // A lot may have two reservations of the same key under different scopes.
    Ticket number = 0;
    Instruction terms;
    Steps plan = 0; // before the earlier claims of its call's number
    Steps made = 0; // before the group acted
    storage::Held<Leg> legs; // absolute prices and distances from the opening
    storage::Held<Working> work; // limit then stop, or just a market order
    TrailState trail;
    // Asleep preserves the plan without spending a projected close twice.
    // Working keeps its claim even when the book later shows fewer units.
    bool asleep = false;
    Ticket team = 0; // only while a price stands with units
    Ticket cover = 0;
    Scope scope; // an exit can outlive the call that supplied it
    QuantityIntent wish = QuantityIntent::all(); // original request, before the plan and grant
};
using Exits = std::vector<Exit, ::pineforge::detail::Live<Exit>>;

// Which side is a lot on? Its balance tells, unless it lies below zero: a
// long lot of -2 has the balance of a short lot of 2. An order of the other
// side ends the first and leaves the second alone.
inline Side lot_side(Steps steps, bool below) {
    return (steps > 0) != below ? Side::Buy : Side::Sell;
}

// A lot stays on its side whatever sign a cut leaves it with.
inline bool lies_below(Side side, Steps steps) {
    return steps && lot_side(steps, false) != side;
}

struct Lot {
    Ticket number = 0;
    Name id;
    Steps steps = 0; // signed balance: what the lot adds to the position
    Steps size = 0;  // the units that opened it, on its side: what an exit for the whole lot asks for
    double opened_at = 0; // the price a distance counts from
    Exits exits;
    // Reservations still standing until the next look at this lot.
    storage::Held<Ticket> spent = {};
    bool below = false; // it lies below zero, until an order of more units below zero turns it
    bool due = false; // Machine::due_looks_ has it
    bool seen = false; // State::seen has its id since it opened here. That of one that was handed in can be missing
    std::size_t takers = 0;  // how many keys State::takers holds for it
    std::uint64_t arrival = 0; // rises from lot to lot in the order of the book, 0 while one opens

    Side side() const { return lot_side(steps, below); }
    // Units on the lot's own side.
    Steps units() const { return along(side(), steps); }

    bool spent_exit(Ticket exit) const {
        return std::find(spent.begin(), spent.end(), exit) != spent.end();
    }
};

// A row of the table that finds the lots of an opening by its number.
struct OpenedLot {
    Ticket opening = 0;
    std::uint64_t arrival = 0; // of the lot

    bool operator<(const OpenedLot& other) const {
        return opening != other.opening ? opening < other.opening : arrival < other.arrival;
    }
};

// The name by which a call finds a lot, and a lot the calls that are meant for it.
inline const Name& name_of(const Lot& lot) { return lot.id; }
inline const Name& name_of(const Cover& call) { return call.scope.id; }

// The rows of a list that carry one name, in the order of the list. The table comes
// from the list alone and is never saved. It takes up new rows at the next question.
// Whoever takes the first rows out of the list says so before, and whoever takes out
// any others clears the table.
template<class Row, class List = detail::RowList<Row, detail::Live<Row>>>
class RowsByName {
    static constexpr std::size_t none = std::string::npos;
    // A row keeps its number while others leave in front: its place and those gone before.
    std::vector<std::size_t, detail::Live<std::size_t>> last_; // by the hash of a name, its last row
    std::vector<std::size_t, detail::Live<std::size_t>> next_; // of the same name; behind the last row comes the first
    std::size_t gone_ = 0; // rows that have left in front since the table was made
    std::size_t known_ = 0; // the number behind the last row that it has taken up
    std::size_t in_vain_ = 0; // rows of other names gone over since the table was cleared

    // There are half as many places here as for the names, and never fewer than rows.
    std::size_t& next(std::size_t row) { return next_[row & (next_.size() - 1)]; }
    std::size_t place_of(const List& rows, const Name& name) const;
    std::size_t last_row(const List& rows, const Name& name);
public:
    void clear() noexcept {
        last_.clear();
        next_.clear();
        gone_ = known_ = in_vain_ = 0;
    }
    // So many of the first rows are about to leave.
    void first_leave(const List& rows, std::size_t count);
    // An answer of false ends the walk.
    template<class Use>
    void each(const List& rows, const Name& name, Use use) {
        // A table costs as much as a few walks over the list. It is made once that
        // many have gone over other names in vain, and never for a short list.
        if (last_.empty() && (rows.size() <= 8 || in_vain_ <= 8 * rows.size())) {
            for (std::size_t row = 0; row < rows.size(); ++row) {
                order_action::count_work(&order_action::TradeWork::asked);
                if (name_of(rows[row]) != name) ++in_vain_;
                else if (!use(row)) return;
            }
            return;
        }
        const auto last = last_row(rows, name);
        if (last == none) return;
        for (auto row = next(last);; row = next(row)) {
            order_action::count_work(&order_action::TradeWork::asked);
            if (!use(row - gone_) || row == last) return;
        }
    }
};

// A named working price can only name its own lot, even after the
// workspace that held the table of names has gone. `digest` says what the
// number of the client's terms stands for.
template<class Sink, class Digest>
void hash_price_history(Sink& f, const Lot& lot, const Exit& exit, const Working& work, Digest digest) {
    if (!work.reservation) return;
    const auto grant = [&](const Grant& value) {
        f.b(value.level.has_value());
        if (value.level) f.d(*value.level);
        f.i(value.units);
        f.u(digest(value.client_terms));
        f.d(value.limit);
    };
    // An indirect replacement has no last call to keep a later reduction in place.
    if (!(work.last_call == work.reservation)) {
        f.s("last-call/v1");
        f.b(work.last_call.has_value());
        if (work.last_call) grant(*work.last_call);
    }
    const bool named = work.entry != std::string::npos;
    if (named ? lot.id != exit.scope.id : !exit.scope.id.empty()) {
        f.s("price-entry/v1");
        f.b(named);
        if (named) f.s(lot.id.text());
    }
    if (!(*work.reservation == Grant{work.level, work.steps, work.client_terms})) {
        f.s("price-record/v1");
        grant(*work.reservation);
    }
    // A retained price can outlive the leg that supplied its text.
    if (work.level && work.steps && (work.leg >= exit.legs.size()
        || work.client_terms != exit.legs[work.leg].client_terms)) {
        f.s("price-text/v1");
        f.u(digest(work.client_terms));
    }
}
template<class Sink>
void hash_price_history(Sink& f, const Lot& lot, const Exit& exit, const Working& work) {
    hash_price_history(f, lot, exit, work, [](Ticket terms) { return terms; });
}

struct BookLot {
    Name id;
    Steps steps = 0;
    Ticket lot = 0; // zero for a projected opening
    bool below = false;
};

// A restored book can hold both sides, even when the net is zero.
struct LotBalance {
    Steps net = 0;
    std::size_t buys = 0, sells = 0;
    // What projected openings have of the net, and how many of the lots they are.
    Steps opened = 0;
    std::size_t openings = 0;
    void add(Steps steps, bool below = false, bool opening = false) {
        net = wrapped_sum(net, steps);
        if (steps) ++(lot_side(steps, below) == Side::Buy ? buys : sells);
        if (!opening || !steps) return;
        opened = wrapped_sum(opened, steps);
        ++openings;
    }
    void remove(Steps steps, bool below = false, bool opening = false) {
        net = wrapped_difference(net, steps);
        if (steps) --(lot_side(steps, below) == Side::Buy ? buys : sells);
        if (!opening || !steps) return;
        opened = wrapped_difference(opened, steps);
        --openings;
    }
    // The held lots alone: their net, and whether there is one.
    Steps held() const { return wrapped_difference(net, opened); }
    bool holds() const { return live() != openings; }
    // Can the net still be counted after this change?
    bool counts(Steps change) const {
        constexpr Steps most = std::numeric_limits<Steps>::max();
        return change > 0 ? net <= most - change : net >= -most - change;
    }
    std::size_t against(Side side) const { return side == Side::Buy ? sells : buys; }
    std::size_t live() const { return buys + sells; }
};

class ProjectedBook {
    friend class Machine;
    struct Row {
        storage::SavedName id;
        Steps steps;
        Ticket lot;
        std::size_t room;
        bool below;
        Side side() const { return lot_side(steps, below); }
    };
    // Without a pool it has no rows, and keeps the sums alone.
    storage::Rows<Row> rows_{storage::make_pool(CacheDefaults::default_order_pool_bytes)};
    // Lots mostly leave at the front. Their slots stay there, vacant, so
    // that no other row has to move.
    std::size_t vacant_ = 0;
    LotBalance balance_;
    // The rows without owning copies of their ids.
    struct Standing {
        const ProjectedBook& book;
        std::size_t size() const { return book.size(); }
        Row operator[](std::size_t i) const { return book.slot(book.vacant_ + i); }
    };
    static void count_row() {
        if (auto* work = order_action::TradeWork::active) ++work->played_rows;
    }
    Row slot(std::size_t place) const {
        count_row();
        return rows_[place];
    }
    // A slot keeps its name buffer for the next lot.
    Row reuse(Row row, const BookLot& lot) {
        count_row();
        auto& text = row.id.text;
        const auto letters = lot.id.letters();
        if (letters.size() > row.room) {
            row.room = std::max(letters.size(), row.room * 2);
            text.offset = pool()->allocate(row.room);
        }
        text.size = letters.size();
        if (text.size) pool()->write(text.offset, letters.data(), text.size);
        row.id.number = lot.id.number();
        return {row.id, lot.steps, lot.lot, row.room, lot.below};
    }
    void move_row(std::size_t to, std::size_t from, const Row& row) {
        if (to == from) return;
        rows_.set(from, rows_[to]);
        rows_.set(to, row);
    }
    // Put a lot before the others, into the last vacant slot.
    void push_front(const BookLot& lot) {
        --vacant_;
        rows_.set(vacant_, reuse(rows_[vacant_], lot));
        balance_.add(lot.steps, lot.below);
    }
    void pop_front() {
        const auto row = slot(vacant_++);
        balance_.remove(row.steps, row.below, !row.lot);
    }
    // Drop the spent lots. None stands among the rows [from, to), and those
    // stay in place. Returns how many have left before them.
    std::size_t close_up(std::size_t from, std::size_t to) {
        if (balance_.live() == size()) return 0;
        auto first = vacant_ + from, last = vacant_ + to;
        for (auto i = first; i-- > vacant_;)
            if (const auto row = slot(i); row.steps) move_row(--first, i, row);
        for (auto i = last; i < rows_.size(); ++i)
            if (const auto row = slot(i); row.steps) move_row(last++, i, row);
        rows_.resize(last);
        const auto left = first - vacant_;
        vacant_ = first;
        if (empty()) clear();
        return left;
    }
public:
    static constexpr std::size_t row_bytes = sizeof(Row);
    ProjectedBook() = default;
    // Each slot owns writable name bytes. A restored copy must not
    // overwrite the original book's names when either reuses a slot.
    ProjectedBook(const ProjectedBook& other) : ProjectedBook(other, other.pool()) {}
    ProjectedBook(const ProjectedBook& other, const storage::Shared& to)
        : rows_(other.pool() ? to : nullptr), balance_(other.balance_) {
        if (other.empty()) return;
        const auto held = other.size();
        rows_.reserve(other.rows_.room_in(to, held));
        for (std::size_t i = 0; i < held; ++i) {
            auto row = other.rows_[other.vacant_ + i];
            auto& text = row.id.text;
            const auto offset = pool()->allocate(text.size);
            pool()->copy(offset, *other.pool(), text.offset, text.size);
            text.offset = offset;
            row.room = text.size;
            rows_.push_back(row);
        }
        rows_.resize(rows_.capacity()); // a spare slot has no room for a name yet
        rows_.resize(held);
    }
    ProjectedBook(ProjectedBook&&) noexcept = default;
    ProjectedBook& operator=(ProjectedBook&&) noexcept = default;
    ProjectedBook& operator=(const ProjectedBook& other) {
        if (this != &other) *this = ProjectedBook(other);
        return *this;
    }
    const LotBalance& balance() const { return balance_; }
    using const_iterator = storage::Reader<ProjectedBook, BookLot>;
    const storage::Shared& pool() const { return rows_.pool(); }
    std::size_t size() const { return rows_.size() - vacant_; }
    bool empty() const { return !size(); }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
    // A balance query needs no owning copies of the stored lot ids.
    Steps total_steps() const;
    BookLot operator[](std::size_t i) const {
        const auto row = slot(vacant_ + i);
        return {row.id.read(*pool()), row.steps, row.lot, row.below};
    }
    BookLot at(std::size_t i) const { return (*this)[i]; }
    BookLot front() const { return (*this)[0]; }
    BookLot back() const { return (*this)[size() - 1]; }
    void erase_from(const_iterator first) {
        if (!first.index) return clear();
        while (size() > first.index) {
            const auto row = rows_.back();
            balance_.remove(row.steps, row.below, !row.lot);
            rows_.pop_back();
        }
    }
    void push_back(const BookLot& lot) {
        if (rows_.size() == rows_.capacity() && vacant_ && vacant_ >= size()) {
            // Use the vacant slots before asking for more. As many lots have
            // left since the last time as there are rows to move here.
            const auto held = size();
            for (std::size_t i = 0; i < held; ++i) move_row(i, vacant_ + i, slot(vacant_ + i));
            rows_.resize(held);
            vacant_ = 0;
        }
        rows_.push_back(reuse(rows_.recycled_slot(), lot));
        balance_.add(lot.steps, lot.below, !lot.lot);
    }
    void set_steps(std::size_t i, Steps steps) {
        auto row = slot(vacant_ + i);
        balance_.remove(row.steps, row.below, !row.lot);
        row.below = lies_below(row.side(), steps);
        row.steps = steps;
        rows_.set(vacant_ + i, row);
        balance_.add(row.steps, row.below, !row.lot);
    }
    void remove_spent() { close_up(0, 0); }
    void clear() { rows_.clear(); vacant_ = 0; balance_ = {}; }
    void release() noexcept { rows_ = storage::Rows<Row>(nullptr); vacant_ = 0; balance_ = {}; }
};

struct Order {
    // Only a close has a scope. Distinguish the two unscoped orders
    // in the same slot so their kind travels with the working order.
    struct Plain {};
    struct Entry {};
    class Target {
        enum Kind { Unscoped, Enters, Closes } kind_ = Unscoped;
        Scope scope_;
    public:
        Target(Plain = {}) {}
        Target(Entry) : kind_(Enters) {}
        Target(Scope scope) : kind_(Closes), scope_(std::move(scope)) {}

        // For an order that names no lots, in place of another such: an opening, an entry, or a
        // close of all that its turn finds.
        void name_none(bool enters, bool closes) {
            assert(scope_.id.empty() && !scope_.set && !scope_.closed_by && !scope_.bound);
            kind_ = closes ? Closes : enters ? Enters : Unscoped;
            scope_.complete = closes;
        }

        bool enters() const { return kind_ == Enters; }
        bool has_value() const { return kind_ == Closes; }
        bool same_kind(const Target& other) const { return kind_ == other.kind_; }
        explicit operator bool() const { return has_value(); }
        const Scope& operator*() const { return scope_; }
        const Scope* operator->() const { return &scope_; }
    };

    Instruction terms;
    Side side = Side::Buy;
    Steps steps = 0; // units still working; below zero they open a lot below zero
    Price price;
    // A close spends matching lots first, then the oldest remaining lots.
    Target close;
    Ticket place = 0; // zero until queued
    // Once a StopLimit reaches its stop, the limit stays active even
    // if the price moves away from the stop or a new bar starts.
    // The current price alone cannot tell us whether the stop was reached.
    // A Stop that has traded and waits for more lots of its roster has met it as well.
    // A Trail that has started stays started, also while none of its lots is held. It has one
    // best price for all the lots it closes, whenever they come.
    bool armed = false;
    bool margin = false;  // a waiting call keeps its terms; with close it is for the whole balance
    // This trail runs, and the way has not been at its start yet: it was sent beyond that, or a print has
    // jumped over it. The mark that TrailState::halt is for an exit, in a run with Machine::halts_at_starts.
    // Where `sent` has no number, the start is a 0 that is none (Market::zero_start_is_none).
    bool start_ahead = false;
    Ticket team = 0; // collected orders keep the group they joined
    // The first calculation consumes the jump, even if nothing filled.
    Passage first_leg = Passage::Jump;
    // A close at a price has no side until its turn, where the lots held say it, and no price
    // reaches it before. It ends with the last of them, or has no side again if its scope can
    // still gain a lot. A trail that names units, and a stop or a limit that names its lots,
    // have their side from the call.
    bool no_side = false;
    // What fills in its group have taken since its call. The limit on the
    // position needs it: an entry called with 10 units, of which a fill took
    // 4, still counts as 10 when it is called again. A size that is still open
    // loses them when it comes.
    Steps lowered = 0;
    // Its price as it was sent. `price` is on the ticks of the side it has, and a
    // close at a price can wait again for lots of the other side. A trail keeps its
    // distance here, and with `start_ahead` its start.
    Price sent = {};
    // A best price that a trail has from before its start, where its call names one. A better
    // one than that of the start counts, but it never moves the start.
    std::optional<double> seed = {};
    // The number that its group knows it by: its place when it joined. It keeps this one
    // when it takes another place.
    Ticket joined = 0;
    // The count of all changes in the groups at which its own had its name and another member.
    std::uint64_t looked = 0;
    // The place at which an order at a price began: that of its call or, for a close, where it had one of its
    // lots as well. It keeps this one when it takes another place. Where one price moves the stops of several
    // trails, and where one look wakes several closes, the one that began first goes first. For an order at market of a
    // script that has a turn behind younger calls: the place of its call, or of the call whose turn it has
    // (Machine::takes_turn). Only an order that a host sends brings that.
    Ticket began = 0;
    // What the limit on the position has left over at the call of an entry, beyond the units that it asked for. Below
    // zero the entry has got so many fewer. Behind an order that a host sends this follows the position
    // (Machine::trade_first). Without a limit it is all there is.
    Steps spare = all_there_is;

    bool closes_at_price() const { return close && price.kind != Price::Market; }
    // A close that a fill can end by taking its lots. Any other one at market is there for
    // what its turn finds.
    bool ends_with_lots() const { return closes_at_price() || (close && close->bound); }
    // The side of a close is that of the lots it closes: none, no side.
    bool has_side() const { return !no_side && !(close && close->empty()); }
    // No price reaches one that sleeps. It still meets its lots, and its trail goes on and comes to its start.
    bool asleep() const {
        return terms.from == From::Asleep && has_side() && (armed || price.kind != Price::Trail);
    }

    Price working_price() const { return armed ? price.behind_stop() : price; }
    // An order that is a trail and has started.
    bool trailing() const { return armed && price.kind == Price::Trail; }
    // The units of its call, whatever its group has taken since.
    Steps called() const { return steps + lowered; }
    // What the whole order does to the position.
    Steps change() const { return along(side, steps); }
};

// The working orders, one behind the other. A row stays at its place in memory while others
// come and go, and the queue is a list of those places. So an order that goes behind the
// others is neither copied nor moved.
class OrderQueue {
    using Row = std::optional<Order>;
    static_assert(std::is_nothrow_move_constructible_v<Row>);
    template<class T> using Table = std::vector<T, detail::Live<T>>;
    Table<Row> rows_;
    // The rows in the order of the queue, then the free ones, in a ring. So the first order goes behind the
    // others without a move.
    detail::RowRing<std::uint32_t, detail::Live<std::uint32_t>> list_;

    // The order in this slot.
    Order& row(std::size_t slot) { return *rows_[list_[slot]]; }
    const Order& row(std::size_t slot) const { return *rows_[list_[slot]]; }

    // It goes by the slot, and the queue alone knows where the order of that slot lies. When one
    // ahead of it leaves, it comes to the next order.
    template<class Value, class Owner>
    class Walk {
        friend OrderQueue;
        Owner* owner_;
        std::size_t slot_;
        Walk(Owner* owner, std::size_t slot) : owner_(owner), slot_(slot) {}
    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type = Order;
        using difference_type = std::ptrdiff_t;
        using pointer = Value*;
        using reference = Value&;
        Value& operator*() const { return owner_->row(slot_); }
        Value* operator->() const { return &**this; }
        Walk& operator++() { ++slot_; return *this; }
        Walk& operator--() { --slot_; return *this; }
        Walk operator++(int) { auto old = *this; ++slot_; return old; }
        Walk operator--(int) { auto old = *this; --slot_; return old; }
        friend Walk operator+(Walk from, std::ptrdiff_t rows) { return {from.owner_, from.slot_ + rows}; }
        friend Walk operator-(Walk from, std::ptrdiff_t rows) { return {from.owner_, from.slot_ - rows}; }
        friend std::ptrdiff_t operator-(Walk a, Walk b) { return static_cast<std::ptrdiff_t>(a.slot_ - b.slot_); }
        friend bool operator==(Walk a, Walk b) { return a.slot_ == b.slot_; }
        friend bool operator!=(Walk a, Walk b) { return a.slot_ != b.slot_; }
    };

public:
    using iterator = Walk<Order, OrderQueue>;
    using const_iterator = Walk<const Order, const OrderQueue>;
    static constexpr std::size_t row_bytes = sizeof(Row) + sizeof(std::uint32_t);

    OrderQueue() = default;
    OrderQueue(const OrderQueue&) = default; // each order has the row it had
    OrderQueue(OrderQueue&& other) noexcept
        : rows_(std::move(other.rows_)), list_(std::move(other.list_)) {}
    OrderQueue& operator=(OrderQueue other) noexcept {
        rows_.swap(other.rows_);
        std::swap(list_, other.list_);
        return *this;
    }

    std::size_t size() const { return list_.size(); }
    bool empty() const { return list_.empty(); }
    iterator begin() { return {this, 0}; }
    iterator end() { return {this, size()}; }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
    Order& operator[](std::size_t slot) { return row(slot); }
    const Order& operator[](std::size_t slot) const { return row(slot); }
    const Order& at(std::size_t slot) const {
        if (slot >= size()) throw std::out_of_range("order queue");
        return row(slot);
    }
    const Order& front() const { return row(0); }
    Order& back() { return row(size() - 1); }
    const Order& back() const { return row(size() - 1); }

    // The order is made where it stays.
    template<class... Args>
    Order& emplace_back(Args&&... args) {
        if (size() == list_.places()) {
            rows_.emplace_back();
            list_.widen(static_cast<std::uint32_t>(rows_.size() - 1));
        }
        auto& order = rows_[list_[size()]].emplace(std::forward<Args>(args)...);
        list_.extend();
        return order;
    }
    void to_back(std::size_t slot) noexcept { list_.to_back(slot); }
    void erase(iterator order) noexcept {
        rows_[list_[order.slot_]].reset();
        list_.erase(order.slot_);
    }
    // Asks once about each from this slot on, in their order. Until the last answer they are
    // all still here.
    template<class Remove>
    bool erase_if(std::size_t slot, Remove remove) {
        auto kept = slot;
        for (; slot < size(); ++slot)
            if (!remove(row(slot), slot)) std::swap(list_[kept++], list_[slot]);
        if (kept == size()) return false;
        for (auto at = kept; at != size(); ++at) rows_[list_[at]].reset();
        list_.resize(kept);
        return true;
    }
    // In the order of their places, as they have come. No order moves in memory.
    void sort_by_place() {
        Table<std::uint32_t> rows;
        rows.reserve(size());
        for (std::size_t slot = 0; slot < size(); ++slot) rows.push_back(list_[slot]);
        std::stable_sort(rows.begin(), rows.end(), [this](std::uint32_t a, std::uint32_t b) {
            return rows_[a]->place < rows_[b]->place;
        });
        for (std::size_t slot = 0; slot < size(); ++slot) list_[slot] = rows[slot];
    }

    // Where its rows lie, and for how many it has room.
    const void* table() const { return rows_.data(); }
    std::size_t capacity() const { return rows_.capacity(); }
    // As for any other living table, see detail::make_room.
    friend void make_room(OrderQueue& queue) {
        detail::make_room(queue.rows_);
        make_room(queue.list_);
    }
};

// The name that the lot of an opening will carry.
inline const Name& name_of(const Order& order) { return order.terms.lot_id; }

// The living tables: they count for the run's memory, and above its limit they lie
// in its work file. Lots mostly leave at the front, and so do the calls for them.
using Lots = detail::RowList<Lot, detail::Live<Lot>>;
using Covers = detail::RowList<Cover, detail::Live<Cover>>;

// The orders that wait for another one to open, each on the number of that order and
// behind those called before it. An opening or an end looks at its own children only.
// The numbers are the client's.
class Children {
    static constexpr auto none = detail::NumberPages::none;
    // It names the others by their rows.
    struct Link {
        Ticket number = 0;
        std::uint32_t parent = none;               // none once it waits for nobody
        std::uint32_t before = none, after = none; // of the same parent
        std::uint32_t first = none, last = none;   // its own children
    };
    // A link stands in memory as long as its number waits or has children. Then the next
    // new one takes its row.
    struct Links {
        std::vector<Link, detail::Live<Link>> rows;
        detail::NumberPages places; // the row of each number
        std::uint32_t free = none;  // one of the free rows. Its `first` names another
        std::uint32_t waiting = 0;  // so many wait for somebody
    };
    std::unique_ptr<Links> links_; // nothing before the first child

    // While nobody waits there is no link to look for.
    std::uint32_t find(Ticket number) const noexcept { return empty() ? none : links_->places.find(number); }
    Ticket named(Ticket number, std::uint32_t Link::* other) const noexcept {
        auto at = find(number);
        if (at != none) at = links_->rows[at].*other;
        return at == none ? 0 : links_->rows[at].number;
    }
    // The row of its link, a new one if it has none.
    std::uint32_t row(Ticket number) {
        auto& all = *links_;
        auto at = all.places.find(number);
        if (at != none) return at;
        all.places.room(number);
        at = all.free;
        if (at == none) {
            at = static_cast<std::uint32_t>(all.rows.size());
            all.rows.emplace_back();
        } else {
            all.free = all.rows[at].first;
            all.rows[at] = {};
        }
        all.rows[at].number = number;
        all.places.set(number, at);
        return at;
    }
    // A link that neither waits nor has children goes.
    void leave(std::uint32_t at) noexcept {
        auto& link = links_->rows[at];
        if (link.parent != none || link.first != none) return;
        links_->places.erase(link.number);
        link.first = std::exchange(links_->free, at);
    }
public:
    // One for each that waits and one for each that has children, beside the place of its number.
    static constexpr std::size_t row_bytes = sizeof(Link);

    Children() = default;
    Children(Children&&) noexcept = default;
    Children& operator=(Children&&) noexcept = default;
    Children(const Children& other)
        : links_(other.links_ ? std::make_unique<Links>(*other.links_) : nullptr) {}
    Children& operator=(const Children& other) { return *this = Children(other); }

    // 0 where there is none.
    Ticket parent(Ticket child) const { return named(child, &Link::parent); }
    Ticket first(Ticket parent) const { return named(parent, &Link::first); }
    Ticket next(Ticket child) const { return named(child, &Link::after); }
    bool empty() const noexcept { return !links_ || !links_->waiting; }
    std::size_t bytes() const noexcept {
        return links_ ? links_->rows.capacity() * sizeof(Link) + links_->places.bytes() : 0;
    }
    // How many looks were not for one of the numbers set last.
    std::uint64_t searched() const noexcept { return links_ ? links_->places.searched() : 0; }

    // A child that is sent again goes behind the others.
    void add(Ticket child, Ticket parent) {
        remove(child);
        if (!links_) links_ = std::make_unique<Links>();
        // A new row can move the others, so both come first.
        const auto own = row(child), above = row(parent);
        auto& rows = links_->rows;
        auto& home = rows[above];
        rows[own].parent = above;
        rows[own].before = home.last;
        (home.last == none ? home.first : rows[home.last].after) = own;
        home.last = own;
        ++links_->waiting;
    }
    // Its own children stay on its number. False: it waits for nobody.
    bool remove(Ticket child) {
        const auto own = find(child);
        if (own == none) return false;
        auto& rows = links_->rows;
        auto& link = rows[own];
        const auto above = link.parent;
        if (above == none) return false;
        (link.before == none ? rows[above].first : rows[link.before].after) = link.after;
        (link.after == none ? rows[above].last : rows[link.after].before) = link.before;
        link.parent = link.before = link.after = none;
        --links_->waiting;
        leave(above);
        leave(own);
        return true;
    }
};

// The ticket of each group's first member, by the name of the group. Most programs have one
// group at a time, a stop and a target. So one whose name is a number stands here by itself
// if it finds the table empty.
class Groups {
    storage::Index<Ticket> table_;
    Ticket kind_ = 0, number_ = 0, alone_ = 0; // its name and its ticket: 0 if there is none

    bool is_alone(const storage::Key& name) const {
        return alone_ && name.name.empty() && name.number == kind_ && name.part == number_;
    }
public:
    explicit Groups(storage::Shared pool) : table_(std::move(pool)) {}
    // The same in another pool.
    Groups(const Groups& other, storage::Shared pool)
        : table_(other.table_, std::move(pool)), kind_(other.kind_), number_(other.number_), alone_(other.alone_) {}
    const storage::Shared& pool() const { return table_.pool(); }
    bool empty() const { return !alone_ && table_.empty(); }
    std::optional<Ticket> find(const storage::Key& name) const {
        return is_alone(name) ? alone_ : table_.find(name);
    }
    Ticket at(const storage::Key& name) const { return is_alone(name) ? alone_ : table_.at(name); }
    bool count(const storage::Key& name) const { return find(name).has_value(); }
    // The ticket of the group with this name. It is this one if there was no such group.
    Ticket claim(const storage::Key& name, Ticket first) {
        if (is_alone(name)) return alone_;
        if (alone_ || !name.name.empty() || !table_.empty()) {
            order_action::count_work(&order_action::TradeWork::group_names);
            return table_.claim(name, first);
        }
        kind_ = name.number;
        number_ = name.part;
        return alone_ = first;
    }
    void erase(const storage::Key& name) {
        if (is_alone(name)) {
            alone_ = 0;
        } else if (!table_.empty()) {
            order_action::count_work(&order_action::TradeWork::group_names);
            table_.erase(name);
        }
    }
    void clear() {
        table_.clear();
        alone_ = 0;
    }
};

// Restore with the same market and lot order. A waiting margin call belongs
// to orders; the caller saves and restores the money side separately.
struct State {
    // Derived from State::seen and name_places. Links are indexes into
    // seen, so copying a machine never leaves links to the old one.
    class Names {
        friend class Machine;
        static constexpr auto none = std::string::npos;
        struct Links {
            std::size_t parent = none;
            std::size_t child[2] = {none, none};
            bool red = false;
        };
        struct Node : Links {
            std::uint32_t hash;
            storage::Text key;
            std::size_t order; // first appearance until a tree reorders the place
            std::size_t next = none, previous = none;
            std::size_t visit = none;
        };
        struct Visit : Links {
            std::size_t before = 0; // live visits in the left subtree
            bool live = true;
        };
        // The tree of a place that eight names or more share. It is made and split with as many places
        // as the table has at that moment.
        struct Place {
            std::size_t first = none;
            std::size_t size = 0;
            std::size_t root = none;
            std::size_t visits = none;
            std::size_t places = 0;
            std::uint32_t all = ~0U, any = 0;
            void include(std::uint32_t hash) {
                all &= hash;
                any |= hash;
                ++size;
            }
            bool holds(std::uint32_t hash) const { return !((hash ^ all) & (places - 1)); }
        };
        // The names whose hashes end in the same six bits. A tree has one entry there for all its names.
        // From 64 places on the names of one place stand in one bucket, so it says how many there are, and
        // that a name is new, without a look at the others.
        struct Bucket {
            static constexpr std::size_t room = 14;
            static constexpr std::uint32_t tree = std::uint32_t{1} << 31;
            std::uint32_t hash[room] = {};
            std::uint32_t entry[room] = {}; // the number of a name from 1 on, that of a tree with `tree`. 0: free
            bool add(std::uint32_t own, std::uint32_t what) {
                for (std::size_t i = 0; i < room; ++i) {
                    if (entry[i]) continue;
                    hash[i] = own;
                    entry[i] = what;
                    return true;
                }
                return false;
            }
        };
        // So many buckets, one for each end of a hash, are a leaf. A full leaf is parted in two by the bit
        // ahead of those that its names have in common. Names that count up have hashes that follow each
        // other. So they stand in one leaf for a while, and one page of the file answers for all of them.
        static constexpr std::size_t leaf_buckets = 64;
        // Which leaf is it for the bits of a hash ahead of the last six? Such a row holds its number in this
        // unit, and below that how many of these bits the leaf goes by.
        static constexpr std::uint32_t leaf_unit = 32;
        storage::NameRows<Node> nodes;
        storage::NameRows<Bucket> buckets;
        storage::NameRows<std::uint32_t> leaves;
        storage::NameRows<Place> trees;
        storage::NameRows<Visit> visits;

        template<class Edit> void change(std::size_t id, Edit edit) {
            auto node = nodes[id];
            edit(node);
            nodes.set(id, node);
        }

        template<class Row> struct Tree;
        void hang(Place& place, std::size_t id, Node value, std::string_view name);
        std::size_t position(std::size_t visit) const;
        std::size_t visit(Place& place, std::size_t position);
        void lift(Place& place);
        void tree(Place& place);
        std::size_t bucket(std::uint32_t hash) const;
        void put(std::uint32_t hash, std::uint32_t entry);
        void part(std::uint32_t hash);
        void split(std::uint32_t number, std::size_t places);
        std::optional<std::uint32_t> tree_at(std::uint32_t hash, std::size_t places);
        void lookup(State& state);
        std::optional<std::size_t> find(std::string_view name, std::uint32_t hash) const;
        void add(State& state, std::uint32_t hash, storage::Text key, std::string_view name);
    public:
        explicit Names(const storage::Shared& pool)
            : nodes(pool), buckets(pool), leaves(pool), trees(pool), visits(pool) {}
        std::size_t size() const { return nodes.size(); }
        bool empty() const { return nodes.empty(); }
        std::optional<std::size_t> find(storage::Key key) const;
        std::size_t at(storage::Key key) const {
            const auto index = find(key);
            if (!index) throw std::out_of_range("order index key");
            return *index;
        }
        bool count(storage::Key key) const { return find(key).has_value(); }
    };

    // An order at market that says nothing but its units, how they are paid for and what it may
    // close: it is in no group, has no rank, and is alone in its batch, whose number is that of
    // its call.
    struct AtMarket {
        enum Target : unsigned char { Plain, Entry, All }; // as Order::close. All: whatever is held
        Ticket number; // the name of the order and of the lot it can open
        Ticket place;
        std::uint64_t call;
        Steps steps;
        Side side;
        Target target;
        Passage first_leg;
        Funding funding;

        bool opens() const { return target != All; }
    };

    Lots lots;
    OrderQueue orders;
    // As long as only such orders wait, they all stand here, in the order of their calls, and
    // there is none in `orders`. Whatever else comes gives them their whole rows first.
    std::vector<AtMarket, detail::Live<AtMarket>> at_market;
    ProjectedBook book;
    Covers cover;
    storage::Strings seen{storage::make_pool()}; // first lot or first accepted exit naming the id
    Names seen_at{seen.pool()};
    Ticket tail = 0; // last ticket given
    double here = 0; // chart price, before conversion to ticks
    // The prices of orders and exits, by their places, that the way here has run past unseen
    // (Market::unseen). Their turn comes behind the first round here.
    storage::Index<> run_past{book.pool()};
    // A name can be free while a previous group still has working members.
    Groups groups{book.pool()};
    // The keys of the orders with Instruction::once_per_lot that have taken units from a lot still
    // held: by lot and turn, and by lot and key. They leave with their lot. The second has none of a
    // margin call: each of these is a new one, and a later exit of a script can have its name.
    storage::Index<storage::Text> takers{book.pool()};
    storage::Index<> spent_keys{book.pool()};
    void spend(Lot& lot, const Instruction& terms);
    void forget(const Lot& lot);
    Children children; // no orders yet: no rule asks for them before the opening
    Ticket margin_calls = 0; // numbers taken by calls, also by those that never trade or are made
    static constexpr std::size_t first_places = 16; // initial places for new names
    static constexpr std::size_t load_divisor = 4;  // leave one quarter free
    // The table's places. Each time a fill looks up an entry id, it first
    // doubles the table if the ids already placed number more than three
    // quarters of the places.
    // A fill looks up its entry id when it opens a lot and when it closes
    // a lot whole. An accepted exit or close naming an id looks it up
    // at the call using the same comparison. A call that takes several lots
    // takes them in the table's order as it stands when the call is issued;
    // the growth its own whole closes cause changes only later look-ups.
    std::size_t name_places = first_places;
    Ticket tick = 0; // one visit, including all rounds at that point
};

struct Taken {
    Ticket lot;
    Steps steps; // units on the lot's side, below zero from a lot below zero
    // A later fill can spend this same lot before the first is delivered.
    std::size_t index = 0; // slot before this fill compacts the book
    Steps remaining = 0;  // signed balance just after this cut
    double opened_at = 0;
    Ticket opening = 0;   // the lot's id, if it is a number
};

// One row for each lot that a trade cuts, in the machine's order. It seldom cuts
// more than two, and those rows stay here, each written and read in its place. The
// pool keeps the others. They come and go by value in calls of their own, so a row
// that stays here is never built a second time for them.
template<class Row>
class CutRows {
    std::array<Row, 2> near_; // as many as size_ says
    std::size_t size_ = 0;
    storage::Slice<Row> rest_;

    [[gnu::noinline]] Row from_pool(std::size_t i) const { return rest_[i]; }
    [[gnu::noinline]] void to_pool(Row cut, const storage::Shared& pool) {
        if (rest_.empty()) rest_ = storage::Slice<Row>(pool);
        rest_.push_back(cut);
    }
public:
    // Shows a row that stays here where it lies. One of the pool is read into the reader.
    class const_iterator {
        const CutRows* rows_;
        std::size_t at_;
        mutable std::optional<Row> stored_;
    public:
        using iterator_category = std::input_iterator_tag;
        using value_type = Row;
        using difference_type = std::ptrdiff_t;
        using pointer = const Row*;
        using reference = const Row&;
        const_iterator(const CutRows& rows, std::size_t at) : rows_(&rows), at_(at) {}
        reference operator*() const {
            if (at_ < rows_->near_.size()) return rows_->near_[at_];
            return stored_.emplace(rows_->from_pool(at_ - rows_->near_.size()));
        }
        pointer operator->() const { return &**this; }
        const_iterator& operator++() { ++at_; return *this; }
        const_iterator operator++(int) { auto old = *this; ++at_; return old; }
        bool operator==(const const_iterator& other) const { return at_ == other.at_; }
        bool operator!=(const const_iterator& other) const { return at_ != other.at_; }
    };
    CutRows() = default;
    CutRows(std::initializer_list<Row> cuts) {
        for (const auto& cut : cuts) push_back(cut);
    }
    std::size_t size() const { return size_; }
    bool empty() const { return !size_; }
    Row operator[](std::size_t i) const {
        return i < near_.size() ? near_[i] : from_pool(i - near_.size());
    }
    const Row& front() const { return near_.front(); }
    const_iterator begin() const { return {*this, 0}; }
    const_iterator end() const { return {*this, size_}; }
    void push_back(const Row& cut, const storage::Shared& pool = {}) {
        if (size_ < near_.size()) near_[size_] = cut;
        else to_pool(cut, pool);
        ++size_;
    }
    // The same of a new row, field by field. It is made where it stays: a copy of one that has
    // just been written would wait for its words.
    template<class... Field>
    void emplace_back(const storage::Shared& pool, const Field&... field) {
        if (size_ < near_.size()) ::new (static_cast<void*>(&near_[size_])) Row{field...};
        else to_pool(Row{field...}, pool);
        ++size_;
    }
    void clear() {
        if (size_ > near_.size()) rest_ = {};
        size_ = 0;
    }
};
using Cuts = CutRows<Taken>;

// What one trade moves, for whoever books it. A Fill also has the words of its
// order and the prices that a new lot brings along.
struct Deal {
    Side side = Side::Buy;
    // What was in the way, the first in this order: the count of the position, a price that the
    // order doesn't take (Funding::takes), a limit of the run, the money, and a price above
    // terms.highest. Nothing trades then, and the order's group is left alone. Only a price
    // above terms.highest ends a script's cancel group.
    enum Refusal : std::uint8_t { None, Count, NoPrice, Stopped, Direction, Units, Lots, Money, TooHigh };
    Refusal refused = None;
    Steps steps = 0; // on the order's side, as are the opened units: both can lie below zero
    Steps opened = 0;
    Steps left = 0; // unmatched steps, including the full size on refusal
    double price = 0; // on the tick, after slippage (Market::fill_price)
    double raw_price = 0; // the round's booking before slippage
    Price price_order = {}; // working price before execution
    Ticket place = 0; // the order or exit leg that filled
    Cuts taken;
};

// The comment on every trade a margin sale ends.
inline constexpr char margin_call_comment[] = "Margin call";
// The name of a margin call. Calls count from 0, those that never trade too.
inline std::string margin_call_name(Ticket number) {
    return std::string(margin_call_comment) + ' ' + std::to_string(number);
}

struct Fill {
    Instruction terms;
    Side side = Side::Buy;
    Steps steps = 0; // on the order's side, as are the opened units: both can lie below zero
    double price = 0; // on the tick, after slippage (Market::fill_price)
    storage::Slice<Taken> taken;
    Steps opened = 0;
    Ticket lot = 0; // zero if nothing opened
    Ticket owner = 0; // the exit's own lot, even if it was spent before this fill
    std::size_t leg = 0; // which leg of the exit filled
    bool margin = false;
    Deal::Refusal refused = Deal::None; // what was in the way: nothing traded
    Ticket place = 0; // the order or exit leg that filled
    Steps left = 0; // unmatched steps, including the full size on refusal
    Price price_order = {}; // working price before execution
    Ticket general_cover = 0; // shared by children of the same all-lot instruction
    Ticket team = 0; // group at collection, even if its name has since been reused
    // A round may spend the new lot before the host sees its opening.
    // Carry the prices installed at birth on the delivery, not in State.
    struct Arm {
        Ticket cover;
        std::size_t index;
        Leg leg;
        double level;
        std::string id;
        Ticket place;
    };
    struct ArmCodec {
        struct Record {
            Ticket cover;
            std::size_t index;
            Leg leg;
            double level;
            storage::Text id;
            Ticket place;
        };
        static Record save(storage::Pool& pool, const Arm& a) {
            return {a.cover, a.index, a.leg, a.level, pool.save(a.id), a.place};
        }
        static Arm read(const storage::Pool& pool, const Record& a) {
            return {a.cover, a.index, a.leg, a.level, pool.load(a.id), a.place};
        }
    };
    storage::Slice<Arm, ArmCodec> arms = {};
    Trigger trigger = {}; // submitted terms, independent of the working price
    double raw_price = 0; // the round's booking before slippage
};

// Fill headers belong to the output pool. Text, cuts and installed
// prices are immutable ranges in the match pool, retained through delivery.
class Fills {
    struct Row {
        storage::SavedTerms terms;
        Side side;
        Steps steps;
        double price;
        storage::Range<Taken> taken;
        Steps opened;
        Ticket lot, owner;
        std::size_t leg;
        bool margin;
        Deal::Refusal refused;
        Ticket place;
        Steps left;
        Price order;
        Ticket general_cover, team;
        storage::Range<Fill::ArmCodec::Record> arms;
        Trigger trigger;
        double raw_price;
    };
    storage::Shared output_, match_;
    storage::Range<Row> rows_;
    friend class Machine;
protected:
    Fills(storage::Shared output, storage::Shared match)
        : output_(std::move(output)), match_(std::move(match)) {}
    // A single visit can span several batches from the same machine.
    // Share their immutable text, cuts and arms, copying only the header.
    void append_from(const Fills& batch, std::size_t i) {
        rows_.append(*output_, batch.rows_.get(*output_, i));
    }
private:
    void append(const Fill& f, const storage::SavedTerms& terms) {
        rows_.append(*output_, {terms, f.side, f.steps,
            f.price, f.taken.range(), f.opened, f.lot, f.owner, f.leg, f.margin, f.refused,
            f.place, f.left, f.price_order, f.general_cover, f.team, f.arms.range(), f.trigger, f.raw_price});
    }
public:
    static constexpr std::size_t row_bytes = sizeof(Row);
    Fills() = default;
    using const_iterator = storage::Reader<Fills, Fill>;
    std::size_t size() const { return rows_.count; }
    bool empty() const { return !size(); }
    Fill at(std::size_t i) const {
        if (i >= size()) throw std::out_of_range("fill index");
        const auto r = rows_.get(*output_, i);
        return {r.terms.read(*match_), r.side, r.steps, r.price, {match_, r.taken},
                r.opened, r.lot, r.owner, r.leg, r.margin, r.refused, r.place, r.left, r.order,
                r.general_cover, r.team, {match_, r.arms}, r.trigger, r.raw_price};
    }
    Fill operator[](std::size_t i) const { return at(i); }
    Fill front() const { return at(0); }
    Fill back() const { return at(size() - 1); }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
    operator std::vector<Fill>() const {
        std::vector<Fill> values;
        values.reserve(size());
        for (auto row : *this) values.push_back(std::move(row));
        return values;
    }
};

struct Outcome {
    enum class What { Placed, Replaced, Corrected, Kept, Cancelled, Refused, Nothing };
    enum class Why { None, NoUnits, EntryLimit, Money, NothingToCover, Withdrawn, DirectionChange,
                     UnrepresentableQuantity };
    What what = What::Nothing;
    Name key;            // the id of the order (or exit) the outcome is about
    Ticket place = 0;    // the standing order's place, zero for a reservation
    Ticket before = 0;   // the previous place, zero for a new order
    Why why = Why::None; // set for Refused and Cancelled
    double here = 0;     // the chart price at submission (State::here)
};

// The head is patched with its queue ticket after withdrawals. Further
// outcomes are append-only and read back in notification order.
class Outcomes {
    struct Row {
        Outcome::What what;
        storage::SavedName key;
        Ticket place, before;
        Outcome::Why why;
        double here;
    };
    storage::Shared pool_;
    std::optional<Outcome> first_;
    storage::Range<Row> tail_;
public:
    static constexpr std::size_t row_bytes = sizeof(Row);
    using const_iterator = storage::Reader<Outcomes, Outcome>;
    explicit Outcomes(storage::Shared pool = {}) : pool_(std::move(pool)) {}
    Outcomes(std::initializer_list<Outcome> values) {
        for (const auto& value : values) push_back(value);
    }
    std::size_t size() const { return first_.has_value() + tail_.count; }
    bool empty() const { return !first_; }
    Outcome& front() { return first_.value(); }
    const Outcome& front() const { return first_.value(); }
    Outcome at(std::size_t i) const {
        if (!i) return front();
        if (i >= size()) throw std::out_of_range("order outcome");
        const auto row = tail_.get(*pool_, i - 1);
        return {row.what, row.key.read(*pool_), row.place, row.before, row.why, row.here};
    }
    Outcome operator[](std::size_t i) const { return at(i); }
    Outcome back() const { return at(size() - 1); }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
    void push_back(Outcome value) {
        if (!first_) {
            first_ = std::move(value);
            return;
        }
        if (!pool_) pool_ = storage::make_pool();
        tail_.append(*pool_, {value.what, storage::SavedName::save(*pool_, value.key), value.place,
                              value.before, value.why, value.here});
    }
    operator std::vector<Outcome>() const { return {begin(), end()}; }
};

// How a price between two ticks counts: as the nearest one, a half away from zero, or as the
// next one that the order asks for. Without a tick it counts as it is.
struct TickGrid {
    double tick = 0;
    bool nearest = true; // otherwise the next tick against the order, for a limit the one on its own side

    double on_tick(double price, Side side, bool limit) const noexcept;
};

struct Market {
    order_action::SizeStep step; // quantity step
    double tick = 0; // caller supplies minmove / pricescale; 0 with an explicit grid = raw prices
    double slippage = 0; // price against the order, for market orders and stops
    double through = 0;  // how far past its limit a price has to go, unless the order has a distance of its own
    double unit = 0; // the price step, 1 / pricescale; 0 = infer the counts from the tick
    // The level that the way doesn't see. Where it is the nearest one of the stops, those of the
    // stop-limits among them, or of the limits, no order of that kind is seen on that step. Those that
    // the step runs past have their turn behind the first round where it ends. An order that keeps its
    // prices (Instruction::as_sent) is always seen and hides no other one. Empty: every level is seen.
    std::optional<double> unseen = 0.0;
    bool limits_slip = false; // a limit has slippage too, as far as its own level
    TickGrid fills = {};
    // How raw prices count for the orders that wait. A level stands on the next tick that its
    // order asks for and works from the first price that counts as that one, a limit behind
    // its distance as well. A trail's best price is a tick, too, but for trail_meets_at_best. A
    // script's run has a tick, where every level stands already, and leaves this alone. A program's
    // run takes it from its settings, price_grid and grid_rounding. The exits that a Cover makes on
    // each lot take raw prices as they are.
    TickGrid levels = {};
    // Does a limit need its distance at the opening of a bar, too? If not, an opening that has
    // reached the limit trades it. One that is sent at the opening of a bar's way needs it there
    // all the same: it meets that price as the first of the way.
    bool limit_distance_at_opening = true;
    // Does the limit of a stop-limit need its distance, too, once the stop is met? If not, a touch
    // is enough for it, unless the order has a distance of its own.
    bool limit_distance_behind_stop = true;
    // A limit asks for a distance, and a stretch of the way begins exactly at the price that meets
    // it. Does it pay its own level, as where the way comes to that price, or the price there?
    bool limit_level_at_start = true;
    // Does the price at which a trail is sent count for its start and for its best price, or does it
    // begin with the first price after its call?
    bool trail_counts_call = true;
    // The start of a trail that counts to 0 is none. The trail runs from its call on, and its best price
    // so far is 0. Otherwise, and for one that keeps its prices, 0 is a start like any other.
    bool zero_start_is_none = true;
    // The stop of a trail is an order of its own, with a place of its own (Machine::stops_to_back()). So
    // a price there meets it even where it lies at the best price. That one is the price itself then,
    // also between two ticks of `levels`, and only the stop goes to a tick. Otherwise such a stop has
    // the place of the trail's call and rides the best price: a price there leaves it alone, the first one
    // beyond trades. See Machine::jump() for a stop that an opening has just moved there, and
    // Machine::observed() for a single trade.
    bool trail_meets_at_best = true;

    // The price of a fill that starts from this one: first on the grid of fills, then against the
    // order by the slippage, and last no farther than the level of a limit. Without a level
    // nothing holds a limit, and a price out of range is not held.
    double fill_price(double start, Side side, bool limit = false,
                      const std::optional<double>& level = {}) const noexcept;

    bool grows = false; // the step is only the unit of the book: a larger one can take its place (make_room)
};

// The stop stands where a stop order at the best price less the offset would: the plain difference, put on the tick.
inline double trail_stop(double best, double offset, Side side, double tick,
                         PriceSteps steps = {}) noexcept {
    return steps.grid(tick).trail_stop(best, offset, side == Side::Buy);
}

// booked comes once for what a fill closes: steps is the total with
// the sign of the lots, lot is the first taken. It comes once for what
// the fill opens, with taken empty, before the new lot's exits are made.
// The cuts are those of the fill itself, lent for this call.
struct Booked {
    Ticket lot;
    Steps steps;
    double price;
    bool opened;
    Ticket place; // same ticket for both postings of a reversal
    Steps whole = 0; // units of the whole fill, over all its lots
    const Cuts& taken; // lots cut, in the machine's order
    Steps rest = 0; // with the cuts: what the same fill opens afterwards, on its side
    bool below = false; // as on a lot: with the steps it tells the side of the lots

    Side side() const { return lot_side(steps, below); }
    Steps units() const { return along(side(), steps); }
};

struct Asked {
    bool entry = false;
    Side side = Side::Buy;
    Steps own = 0;
    Steps units = 0; // with their sign, and with what an entry would close in the book
    Price price;     // on the tick
    Steps held = 0;  // signed sum of the open lots
    double here = 0; // the price the script stands at
    bool bought = false; // money has bought these units (Funding::Size::Money)
};

struct Allowed {
    Steps units = 0;
    bool refused = false;
    double highest = std::numeric_limits<double>::infinity();
};

struct Due {
    Steps steps = 0; // recovery alone leaves a waiting call intact
    // As for Allowed, an order with no stated price cap is unbounded.
    // An absent value requests market exits on individual lots.
    std::optional<double> highest = std::numeric_limits<double>::infinity();
    bool sent = false; // money is missing at this look
    // Take the balance in place of any margin call. Rare, so its room isn't part of every look.
    std::shared_ptr<const Instruction> close = {};
    // What the look that found the money missing has read. Without `sent` they mean nothing.
    double equity = 0, required = 0;

    // A look that finds nothing missing leaves the call of an earlier one in the same fill.
    void keep(const Due& earlier) noexcept {
        if (sent || !earlier.sent) return;
        sent = true;
        equity = earlier.equity;
        required = earlier.required;
    }
};

// Between these two prices nothing that waits can trade, start or follow a
// better price. Whoever waits for one draws its side in: the nearest edge counts.
// The machine keeps its band until the book is marked as changed. So whoever changes
// a level, a start, a best price or a sleeping exit marks the book.
struct Band {
    double below = -std::numeric_limits<double>::infinity();
    double above = std::numeric_limits<double>::infinity();

    void edge(bool up, double price) {
        if (up) above = std::min(above, price);
        else below = std::max(below, price);
    }
    // Only what both leave free. An edge that is no number moves none.
    void edge(const Band& other) {
        edge(true, other.above);
        edge(false, other.below);
    }
    // An order trades at its very level, so a price on an edge is outside.
    bool holds(double low, double high) const { return below < low && high < above; }
};

class Account; // order_money.hpp

// The caller owns the account. Each look gets the steps still waiting
// and returns what should wait in their place.
class Money {
public:
    virtual ~Money() = default;
    // The account that is asked for the money of every order, when the order says so.
    // Without one no order needs money.
    virtual const Account* payer() const { return nullptr; }
    virtual Due booked(const Booked& lot, Steps waiting) = 0;
    // The run's limits are asked first, then the money. The price is the print as it is.
    virtual Due look(double price, Steps waiting) = 0;
    // The same price without a question for the money, where margin calls trade at once: the look
    // for one comes behind the round (Machine::call_here).
    virtual void pass(double /*price*/) {}
    // A margin call is sent under this number. Its order gets the name next.
    virtual void call_issued(Ticket) {}
    // A close at a price that has met its lots reports once with no price of
    // its own (Market), before any price can reach it. The last number is the lot whose
    // trail has started. This lot alone sees the price: it is no mark of the whole account.
    virtual void activated(const Instruction&, Ticket, Trigger, double, Side, Steps, Ticket) {}
    // What the trail of this lot was given counts to zero (TrailState::zero), so the lot sees a price
    // of zero. It alone does: that is no mark of the whole account either.
    virtual void sees_zero(Ticket /*lot*/) {}
    // A close has ended at this price: none of its lots is held, and it waits for no
    // other. `turn`: in the turn that it had, with others to come behind it.
    virtual void closed_nothing(const Instruction&, Ticket, double /*price*/, bool /*turn*/) {}
    // A fill has taken the last lot of this close, and the close has ended with it.
    virtual void lost_lots(const Instruction&) {}
    // The book needs another unit (Machine::make_room). Can the account count in this one as well?
    virtual bool can_count_in(const order_action::SizeStep&) const { return false; }
    // Then both do from now on (AccountTurn::count_in).
    virtual void count_in(const order_action::SizeStep&) {}
};

class Limits; // what a run may hold and lose, beside its account (order_money.hpp)

// Lots: one balance cannot tell how much of a particular id is left.
// Working orders: a price may be reached several calculations later.
// Book: a second close must see what the first one already spent.
// Cover: a reservation for a future lot can trade at its opening price.
// Exits on each lot: a reservation can work on one lot and sleep on another.
class Machine {
public:
    explicit Machine(Market market, Money* money = nullptr, const Limits* limits = nullptr,
                     std::optional<PriceSteps> declared = {});
    // The lots of another machine and nothing else of it, counted in this unit (unit_for). It
    // answers a question that this machine can't in its own.
    Machine(const Machine& held, const order_action::SizeStep& unit);
    virtual ~Machine() = default;

    struct CacheUsage { storage::Usage orders, names, match, output; };
    void set_order_cache_policy(const CacheDefaults& policy, const std::string& directory = {},
                                const ScratchIoPolicy& io = {}) {
        order_pool()->configure(policy.order_cache_bytes);
        state_.seen.pool()->configure(policy.name_cache_bytes, detail::Store::names);
        match_->configure(policy.match_cache_bytes, detail::Store::matches);
        output_->configure(policy.output_cache_bytes, detail::Store::output);
        for (const auto& pool : {order_pool(), state_.seen.pool(), match_, output_})
            pool->set_scratch(directory, io);
    }
    CacheUsage order_cache_usage() const noexcept {
        return {order_pool()->usage(), state_.seen.pool()->usage(), match_->usage(), output_->usage()};
    }

    void set_slippage(double price) noexcept { market_.slippage = price; }
    // The run parameter max_unfilled_orders, kDefaultMaxUnfilledOrders unless
    // set. One working order or standing exit instruction more than this stops
    // the run with max_unfilled_orders_exceeded; at the parameter exactly the
    // run goes on.
    void set_max_unfilled_orders(std::uint64_t most) noexcept { max_unfilled_orders_ = most; }
    std::uint64_t max_unfilled_orders() const noexcept { return max_unfilled_orders_; }
    // The most memory that a member of a group takes beside its own order, exit or call: in the list
    // of its group and, while another member fills, in two lists that grow. The second of these has
    // a row for each of its prices.
    static std::size_t member_bytes(std::size_t prices = 1) noexcept {
        return Members::bytes() + 3 * (sizeof(Found) + prices * sizeof(Survivor));
    }
    // The row of an order or an exit that has its turn at a price.
    static std::size_t turn_bytes() noexcept { return sizeof(Queued); }
    // The row of an order at market whose place a later call of its calculation has taken. For each of these: the order
    // as it stood, the last ticket given before that call, and whether that call has corrected it.
    static std::size_t earlier_bytes() noexcept { return sizeof(Earlier); }
    template<class Each>
    void each_earlier(const Each& each) const {
        for (const auto& call : earlier_) each(call.order, call.until, call.corrected);
    }
    // The row of a close at a price that meets its lots at the next print.
    static std::size_t met_bytes() noexcept { return sizeof(Standing::Met); }
    virtual void start();
    // A calculation can follow a quiet leg without a matching visit.
    // Keep the existing price bits on equality, including signed zero.
    void start_calculation(double price) {
        if (state_.here != price) set_calculation_price(price);
        start();
    }
    // Admission prices and sizes the order without touching the queue.
    // The returned order is valid until the next change to the book.
    struct Quote {
        Order order;
        Outcome::Why why = Outcome::Why::None;
    };
    // A client may address the slot already occupied by a different
    // member. Only the owner can correct an existing market projection.
    struct Address {
        Ticket place, owner;
        Address(Ticket ticket = 0) : place(ticket), owner(ticket) {}
        Address(Ticket slot, Ticket member) : place(slot), owner(member) {}

        bool owns(const Order& old, const Order& next) const {
            return owner == old.place && old.close.same_kind(next.close);
        }
    };
    Quote quote(Instruction terms, Side side, Steps steps, Price price,
                std::optional<std::size_t> cap = {}, Address target = {});
    // Put the scope's exits to sleep at the call. A receiver that sizes
    // at the turn needs no quote against the current balance and lot count.
    std::pair<Steps, std::size_t> prepare_close(const Scope& scope);
    Quote closing(Instruction terms, Scope scope, QuantityIntent wish);
    Outcomes place(Quote&& next, Ticket replace = 0);
    Outcomes amend(Address target, Quote&& next);
    Outcomes cancel_all() { return cancel_all({}); }
    // All but the orders for which `stays` says yes. They keep their places and their groups.
    using Stays = detail::Borrowed<bool(const Order&)>;
    Outcomes cancel_all(const Stays& stays);
    // A child is sent at the opening of its parent. Until then it is no order yet: only its
    // number stands here, and nothing above reaches it.
    void wait_for_parent(Ticket number, Ticket parent) { state_.children.add(number, parent); }
    // False: it does not wait.
    bool leave_parent(Ticket number) { return state_.children.remove(number); }
    bool has_exit_target(const Scope& scope) const;
    // The machine finds the exits that a call changes: one that takes from a lot once has those of
    // its key, any other has those of the call it replaces.
    Outcome protect(Cover next);
    Outcome amend(Ticket ticket, Cover next);
    Outcome close_lots(Ticket ticket, Cover next);
    double mark(double price) const; // the nearest tick
    // The same tick as a count.
    double print_tick(double price) const {
        return order_action::print_index(price, market_.tick, market_.unit);
    }
    // Exclude from, include to. With `leaving` a way halts at `from` itself for the stop of a trail
    // that is met there, and for one at its best price that the way goes beyond.
    std::optional<double> next(double from, double to, bool leaving = false) const;
    using Prints = std::array<double, 4>;
    // Would a walk between these two prices leave the book as it is? Only the
    // caller knows whether a calculation or the account needs a stop on the way.
    // A close that has yet to meet its lots meets them at the first price of the
    // way. With `meet` the caller sees to that for the closes that unmet() counts.
    bool quiet(double low, double high, bool meet = false);
    std::size_t unmet() const noexcept { return standing_.band ? standing_.met.size() : 0; }
    // The band as it was drawn last. None if the book has changed since, or while a close
    // has lots to meet.
    const Band* kept_band() const noexcept {
        return standing_.band && standing_.band->revision == book_revision_ && standing_.met.empty()
            ? &*standing_.band : nullptr;
    }
    // How often the band was drawn: after a change of the book, never for each bar.
    std::uint64_t bands_drawn() const noexcept { return bands_drawn_; }
    // Orders and members asked and lots looked at while an order was cancelled or sent anew.
    // The rest of the book costs such a call nothing.
    std::uint64_t rows_touched() const noexcept { return rows_touched_; }
    // Pass so many prints on a quiet way. The last of them is the price from here on.
    void pass_print(double last, std::uint64_t prints = 1) {
        state_.tick += prints;
        state_.here = last;
        state_.run_past.clear(); // as at a price that is walked to (begin_tick)
    }
    // A visit borrows its receiver. Only the machine discovers a reached
    // price and assigns its turn. The receiver can supply the final units,
    // execution price and preferred lots at that turn, before the next one.
    using Preferred = detail::Borrowed<bool(const Lot&)>;
    // Report affected order keys while the machine still owns the collected turns, and what the
    // fill does to an order. The machine has decided that. The recipient journal has no say in it
    // and need not work it out. An exit is only named: it always comes with Group::Units.
    using Affected = detail::Borrowed<void(const Name&, Group::Cut)>;
    // The units of a turn, and those its order goes on with after this fill. A
    // tolerance can end an order at a lot beside its size. The others of its group
    // lose the size, so `beside` is the size less the units it trades.
    struct Amount {
        Amount(Steps steps, Steps rest = 0, Steps beside = 0) : steps(steps), rest(rest), beside(beside) {}
        Steps steps, rest, beside;
    };
    // Takes the turn on offer. The call answers with the whole fill and adds it
    // to those of the round. book() trades the same for a receiver that needs no
    // more than what has moved: it writes that where the receiver wants it, keeps
    // no row, and executed() hears nothing. A receiver that prefers the lots of a
    // scope can hand it over as well. They are found by their numbers then, and no
    // lot ahead of them is asked.
    class Take {
    public:
        Fill operator()(Amount, double price, const Preferred&, const std::optional<double>& highest,
                        const Affected&) const;
        void book(Deal&, Amount, double price, const Preferred&, const std::optional<double>& highest,
                  const Affected&, const Scope* scope = nullptr) const;
        // Is this price above the highest one that the order has from its call, where that counts?
        bool too_high(double price) const;
        // Has the way run past the level of this order unseen (Market::unseen)?
        bool run_past() const;
        // Does the way of this order begin here? Then no way has come to its level, and it pays the price of
        // this place. A limit that has its own level all the same says no.
        bool begins() const;
    private:
        friend class Machine;
        struct Offer;
        explicit Take(Offer& offer) noexcept : offer_(&offer) {}
        Offer* offer_;
    };
    // The final argument counts live peers on either side before Take.
    // A fill can withdraw the rest.
    using AtTurn = detail::Borrowed<void(const Order&, double, double, const Preferred&, const Take&,
                                         std::size_t)>;
    // A driver may present a price that predates a working order. Decide
    // eligibility before collection removes the order from the queue.
    using Eligible = detail::Borrowed<bool(const Order&)>;
    static void as_placed(const Order&, double, double, const Preferred&, const Take&, std::size_t);
    Fills jump(double price, const AtTurn& = as_placed);  // first price after a gap
    // `announced` is the number of this price among the calls. An order of a later
    // call was sent here, before the round of the price: if it is a close at a price,
    // it goes behind the round's market orders. `opens` says whether the price opens
    // a bar (MarketRank, Market::limit_distance_at_opening). An order at market that has no
    // whole row (State::at_market) and was sent before the call `unasked` may trade here, so
    // nobody is asked about it. `leaves`: a way goes on from this price, or a bar opens at the next
    // one. With Market::trail_meets_at_best the trails that are orders look behind the orders here
    // then, as those of the exits do, and a stop that this price moves to itself has its turn there.
    // `made`: a price of a made bar, no single trade. A lot that comes here counts the next one that is shown.
    Fills jump(double price, const AtTurn&, const Eligible&,
               std::optional<std::uint64_t> announced = {}, bool opens = true, std::uint64_t unasked = 0,
               bool leaves = false, bool made = false);
    // The opening of an interval without a print, at the last price. It takes
    // market orders and limits. Stops and trails wait for a real price.
    Fills carried_open(double price, const AtTurn&, const Eligible&,
                       std::optional<std::uint64_t> announced = {});
    Fills jump_to_close(double price, const AtTurn& = as_placed);
    // With `only_markets` no order at a price has a turn, and no trail starts ahead of a market order.
    // This price is then none for a trail that is an order of its own. The orders look at the last print
    // once more, and one that was armed there and didn't see it waits on. That print is the end of the
    // way (Way::to), or the one with the number `repeats` where this look has a number of its own.
    Fills after_close(const AtTurn& = as_placed, const Eligible& = {}, bool only_markets = false,
                      std::optional<std::uint64_t> repeats = {});
    // Have the running trails seen the price of the round that is on? Not in such a one, nor where they
    // look at it behind the orders.
    bool trails_saw() const;
    // Would that round take an order that was sent before the account's own?
    bool call_follows(bool only_markets) const;
    // A single trade. What it has run past unseen still waits for its turn (leave_leg()). So does, with
    // Market::trail_meets_at_best, the stop of a trail that it has moved to itself: the trails look behind
    // the orders here. One that starts on the way here, with its stop at the start, trades here like any stop.
    // `look_at_start`: with it the account looks at each start that the way comes past for the first time, ahead of
    // the orders here. What it sends at one has its turn here, also if the look at the next one sends more.
    using AtStart = detail::Borrowed<void(double)>;
    Fills observed(double price, const AtTurn& = as_placed, const Eligible& = {},
                   std::optional<std::uint64_t> announced = {}, const AtStart& look_at_start = {});
    // These orders (all without a test) have met a print. A later one that
    // jumps over a limit among them trades it at its own level.
    void met_print(const Eligible& = {});
    Fills point(double price, bool on_the_way = false, const AtTurn& = as_placed);
    // `onward`: the way goes on from here to this price, and trails are asked as in depart(). If it
    // stands at this price already, what it has run past unseen has its turn here, too, unless
    // `turns_here` says no.
    Fills point(double price, bool on_the_way, const AtTurn&, const Eligible&,
                std::optional<double> onward = {}, bool turns_here = true);
    // The way goes on from here to this price, and only trails are asked. One trades whose stop is
    // met here, and one whose stop lies at its best price here if the way goes beyond it.
    Fills depart(double to, const AtTurn&, const Eligible&);
    Fills reply(const AtTurn& = as_placed, const Eligible& = {}, std::optional<double> onward = {});

    // A point look can put exits to sleep. Take a waiting call either
    // by itself here or with the market orders at the next jump.
    void look(double price);
    void withdraw_call();
    // The look that sends this order supplies the side and quantity.
    std::optional<Instruction> balance_close(Instruction terms) const {
        if (lots().empty()) return {};
        return terms;
    }
    // For all that is held now, beside what the account has sent already.
    void account_close(Instruction terms);
    // The close of a limit takes the place of a margin call. One that waits already stays as it
    // was made.
    void replace_call(Instruction close);
    Fills margin_call(double price, const AtTurn& = as_placed);

    const State& state() const { return state_; }
    // Reserve an identity for a pending leg before it has a working price.
    // Use the same sequence as queue places, without adding a book order.
    Ticket reserve_ticket() {
        if (state_.tail == std::numeric_limits<Ticket>::max()) return 0;
        return ++state_.tail;
    }
    const PriceSteps& price_steps() const { return grid_; }
    // How far past its limit the present price has to go before this order trades.
    double limit_distance(const Instruction& terms) const;
    const order_action::SizeStep& quantity_step() const noexcept { return market_.step; }
    // An order that can open these units asks before it is counted, and a close with none. Where
    // Market::grows allows it the book then counts in the finest unit with room for them, for what
    // is held and for what waits to open, as long as each count of the book stays a whole number.
    // `replaced` is the waiting order whose place it takes. Only one of the two will open.
    // True: another unit.
    bool make_room(double units, Ticket replaced = 0) {
        return !has_room(units) && look_for_room(units, replaced);
    }
    // Mostly the book counts in the finest unit and has room for these units and for all that
    // waits. Half of a count's range has to be left, so nobody reads a count for it.
    bool has_room(double units) noexcept {
        if (!money_ || !market_.grows) return true;
        constexpr double plenty = 0x1p62 * order_action::quantity_unit;
        const double all = awaited() + units;
        if (!(units >= 0) || !(all < plenty) || market_.step != order_action::quantity_unit
            || std::abs(holdings_.net) >= Steps{1} << 62) return false;
        awaited_ = all;
        return true;
    }
    // The unit that such an order would get now. The book stays as it is.
    order_action::SizeStep unit_for(double units) const;
    // The book counts in a larger unit than 0.00000001, for the room.
    bool grown() const noexcept { return market_.grows && market_.step != order_action::quantity_unit; }
    void restore(State state);
    const Lots& lots() const { return state_.lots; }
    // The keys spent on a lot, one for each order that took units there, the first one first.
    struct Takers {
        const State& state;
        Ticket lot;
        std::size_t length;
        using Iterator = storage::Reader<Takers, std::string>;
        std::size_t size() const { return length; }
        bool empty() const { return !size(); }
        std::string operator[](std::size_t i) const {
            return state.takers.pool()->load(state.takers.at({lot, i}));
        }
        Iterator begin() const { return {this, 0}; }
        Iterator end() const { return {this, length}; }
        bool operator==(const std::vector<std::string>& keys) const {
            return keys.size() == size() && std::equal(begin(), end(), keys.begin());
        }
    };
    Takers done(const Lot& lot) const { return {state_, lot.number, lot.takers}; }
    // The lots that a close with this scope takes, in the order of the book,
    // each with its place there. A use can answer, and false ends the walk.
    // A close of everything takes each lot as it comes, so none is held against the scope.
    template<class Use>
    [[gnu::always_inline]] void each_lot(const Scope& scope, Use&& use) const {
        if (!scope.takes_all()) return each_named_lot(scope, use);
        for (std::size_t place = 0; place < lots().size(); ++place) {
            order_action::count_work(&order_action::TradeWork::asked);
            if (!goes_on(use, place, lots()[place])) return;
        }
    }
    // The same for a scope that names some, apart from the way of those that name none. One
    // opening and a list are found by their numbers, a name by its table. A list as long as the
    // book goes over the book.
    template<class Use>
    [[gnu::noinline]] void each_named_lot(const Scope& scope, Use& use) const {
        const auto taken = [&](std::size_t place, const Lot& lot) {
            return !scope.takes(lot) || goes_on(use, place, lot);
        };
        if (!scope.id.empty() || !scope.set || scope.set->elsewhere
            || scope.set->numbers.size() >= lots().size())
            return each_named(scope.id, taken);
        auto places = find_lots(*scope.set);
        for (const auto place : places)
            if (!taken(place, lots()[place])) break;
        places.clear();
        place_storage_.swap(places);
    }
    // The lots of an id, all of them without one, as Scope::includes says.
    template<class Use>
    void each_named(const Name& id, Use use) const {
        // One equality check also distinguishes numbered openings from ids written in digits.
        if (lots().size() == 1) {
            order_action::count_work(&order_action::TradeWork::asked);
            if (id.empty() || lots()[0].id == id) goes_on(use, 0, lots()[0]);
            return;
        }
        const auto opening = id.empty() ? std::nullopt : Openings::number_of(id);
        if (!opening) return each_in(id, lots(), lots_by_name_, use);
        each_opened(*opening, [&](std::size_t place) {
            return lots()[place].id != id || goes_on(use, place, lots()[place]);
        });
    }
    // Is a lot of this opening held?
    bool holds_lot(Ticket opening) const {
        bool held = false;
        each_opened(opening, [&](std::size_t) {
            held = true;
            return false;
        });
        return held;
    }
    bool has_named(const Name& id) const {
        bool found = false;
        each_named(id, [&](std::size_t, const Lot&) {
            found = true;
            return false;
        });
        return found;
    }
    // The waiting orders that carry the name of such a lot.
    template<class Use>
    void each_order(const Name& id, Use use) const { each_in(id, orders(), orders_by_name_, use); }
    std::size_t exit_count() const { return exits_; }
    // Does nothing wait for a price here? No order, no exit of a lot, no part of a cover and
    // no call of the account.
    bool idle() const noexcept {
        return state_.orders.empty() && state_.at_market.empty() && !exits_ && state_.cover.empty()
            && !may_have_margin();
    }
    // The whole rows. While nothing but plain market orders waits, those stand in State::at_market and none is here.
    const OrderQueue& orders() const { return state_.orders; }
    std::size_t priced_orders() const noexcept { return standing_.priced; } // so many in front wait for a price
    // The waiting order with this ticket, null without one.
    const Order* order_at(Ticket ticket) const {
        const auto row = row_of(ticket);
        return row < orders().size() ? &orders()[row] : nullptr;
    }
    // Does an order of the account wait, and with this number for its batch if one is given?
    bool has_waiting_call(std::optional<std::uint64_t> batch = {}) const {
        return std::any_of(first_possible_call(), orders().end(),
            [&](const Order& order) { return order.margin && (!batch || order.terms.batch == *batch); });
    }
    // Orders present at the start of the calculation, while that prefix keeps its tickets. A queue edit empties it.
    std::size_t resting_orders() const noexcept { return standing_.shorter ? 0 : standing_.rested; }
    bool sent_now(Ticket call) const { return round_ ? called_here(call) : call > before_calculation_; }
    // Can an order wait here that a later call than this one has sent?
    bool may_be_later(std::uint64_t call) const noexcept {
        return standing_.counted() != orders().size() || standing_.last_call > call
            || (!state_.at_market.empty() && state_.at_market.back().call > call);
    }
    // Appending preserves every earlier ticket and key.
    std::uint64_t order_revision() const noexcept { return order_revision_; }
    const ProjectedBook& book() const { return state_.book; }
    const Covers& cover() const { return state_.cover; }
    Steps held() const;
    Steps projected() const;
    // The side on which a close trades: against the position. The lots are all on one side, but one
    // with units below zero can outweigh the others. None while the position is zero.
    std::optional<Side> closing_side() const {
        if (!holdings_.net) return std::nullopt;
        return holdings_.net > 0 ? Side::Sell : Side::Buy;
    }
    // Can this order trade, as things stand? `due` says whether the price meets an order that has its side. A close
    // at a price gets its side at its turn. Before that it counts as a close of what is held now, and a trail among
    // these has no stop yet. A close at market can get its lots from what trades ahead of it.
    bool can_trade(const Order& order, const Eligible& due) const;
    // Has the projected position this many lots on that side already?
    bool full(Side side, std::size_t openings) const;
    // The position a waiting market order meets at its turn in the usual places: the
    // held lots after every market order and close that trades before it. The
    // account's own call is left out, since a look can still change its size.
    // For one that a round has collected, a stop too: after all that the round trades before it.
    Steps position_at_turn(const Order& order) const;
    // A change the book can size: a flatten, a reduce or a trade.
    using Action = execution::Action;
    // Sizes as they were asked for, beside their counts in the unit of the book. They say,
    // like the counts, at which lot an order ends.
    struct AskedSizes {
        // The order's, in units, or 0 where its plan has it. With a declared step its plan
        // always does, and this is the size that a close was sent with.
        double order = 0;
        std::function<double(std::size_t)> lot;  // by index: what the lot has beyond its count
        // The order's own count, where its units read as another one.
        std::optional<Steps> count = {};
        // The answers: the same for the lot in which the order ends or which it
        // opens, and whether nothing of the order is left.
        double left = 0;
        bool spent = false;
    };
    // The lots that a change would take now, without trading it. The book supplies the
    // count. The caller lends the literal quantity of each lot for precision checks.
    execution::Status allocation(Deal& quote, const Action&, const Preferred&,
                                 const std::function<double(std::size_t)>& quantity,
                                 const order_action::SizeStep& step, double tolerance,
                                 AskedSizes& asked) const;
    // That one says how much a change closes and opens, and names no lot. This one names the
    // lots of a signed change, without trading it or taking a place. It writes the side, the
    // units and the cuts, and leaves the rest alone. `scope` as with Take::book.
    void allocation(Deal& quote, Steps change, const Preferred& first, const Scope* scope = nullptr) const;
    // The count of the units named at a turn, or none if the book cannot count them.
    std::optional<Steps> named_steps(double units) const;

protected:
    // A calculation can follow a quiet price leg. Move its quote without
    // replaying the book or advancing the matching tick.
    void set_calculation_price(double price) noexcept { state_.here = price; }
    // What a close asks for. More than the book can count is all there is.
    Steps amount(const QuantityIntent& wish, Steps basis) const;
    // For a client whose calls never trade ahead in the projected book, as place() lets them.
    // It writes no row of that book. The sum follows the lots just as the rows would.
    void project_sum_alone() noexcept { state_.book.release(); }
    // No more calls or matching on this machine. Drop the projection and
    // lookup workspaces, not the lots, working orders or their exit slices:
    // those are still read by the native continuation fold.
    void release_workspace() noexcept {
        ++book_revision_;
        state_.book.release();
        common_ = {};
        state_.groups = Groups(nullptr);
        state_.takers = storage::Index<storage::Text>(nullptr);
        state_.spent_keys = storage::Index<>(nullptr);
        state_.run_past = storage::Index<>(nullptr);
        state_.children = Children();
        members_ = {};
        found_storage_ = decltype(found_storage_)();
        survivor_storage_ = decltype(survivor_storage_)();
        close_storage_ = Places();
        state_.seen = storage::Strings(nullptr);
        state_.seen_at = State::Names(nullptr);
        lots_by_name_ = {};
        calls_by_name_ = {};
        orders_by_name_ = {};
        exit_keys_ = decltype(exit_keys_)();
        match_.reset();
        lists_ = {};
        due_looks_ = decltype(due_looks_)();
        TrailRows().swap(trail_rows_);
        output_.reset();
    }
    const storage::Shared& order_pool() const { return state_.groups.pool(); }
    const storage::Shared& match_pool() const { return match_; }
    // The same pool for a call or a halt that begins, without the lists of the one before it: each
    // can list all open lots or all their exits. Returned fills, slices and outcomes can outlive
    // it, so each workspace is reused only when the machine is its last owner.
    const storage::Shared& call_pool() const noexcept {
        for (const auto* pool : {&match_, &output_})
            if (pool->use_count() == 1) (*pool)->rewind();
        return match_;
    }
    // Writes every table of the order pool anew into this one. Who keeps tables of its own in
    // that pool adds them here.
    virtual void move_rows(const storage::Shared& pool);
    // A reader indexing the whole book also depends on appends, balances
    // and live reservations. Do not force the name index to rebuild for those.
    std::uint64_t book_revision() const noexcept { return book_revision_; }
    // Rises whenever an order of an exit is gone that a Fill::arms has named: its exit has ended, or
    // was made anew with an order at another place. Orders that come and those that requeued() names
    // don't count, nor does one that a call has sent since the last opening.
    std::uint64_t legs_left() const noexcept { return legs_left_; }
    // A call can say again what its cover says while every exit in its scope
    // stands as that call made it. Then only the numbers of the call move on:
    // no exit is made and the book's revision stays. With `may_move` its prices
    // can be others: they are written where they stand, with the places that
    // the exits made anew would get. Any other call gets no answer and changes
    // nothing.
    std::optional<Outcome> repeated(Ticket ticket, const Cover& next, bool may_move,
                                    std::size_t standing = std::string::npos);
    // The place of the first standing call for this scope that is the wanted one, or
    // the number of calls.
    template<class Wanted>
    std::size_t find_call(const Scope& scope, Wanted wanted) const {
        auto found = cover().size();
        calls_by_name_.each(cover(), scope.id, [&](std::size_t place) {
            if (!wanted(cover()[place])) return true;
            found = place;
            return false;
        });
        return found;
    }
    // Whether a standing call or an exit can have this key. A no is certain, a yes is not.
    bool may_have_exit(const std::string& key) const;
    OrderSize cut(double units) const;
    // What a signed change closes and opens, by the counts alone. It names no lot: the
    // trade does.
    void size_up(Deal& quote, Steps change) const;
    // What is in the way of this order at this price: a limit of the run, or the money
    // of an order that is asked at its fill.
    Deal::Refusal in_the_way(const Order& order, double price) const;
    // The same at its call. Only an order that is asked at both is asked there.
    Outcome::Why in_the_way_at_call(const Order& order, double price) const {
        if (!order.steps || order.terms.funding.at != Funding::At::Both) return Outcome::Why::None;
        const auto found = in_the_way(order, price);
        return !found ? Outcome::Why::None
            : found == Deal::Money ? Outcome::Why::Money : Outcome::Why::EntryLimit;
    }
    // The order in this slot leaves the queue for its turn, whole.
    Order leave_for_turn(std::size_t slot);
    // So does the account's own order that waits, if it may trade here. A call gets its number
    // here if it has none.
    std::optional<Order> take_waiting(const Eligible& eligible = {});
    // An order that trades at once has its turn here, at this price, as at a print and beside
    // every round. No other order has one, but the fill ends or lowers the others of its group.
    // An order that has never stood in the queue gets its ticket when it trades.
    Fills trade_at_once(Order order, double price, const AtTurn& receive = as_placed);
    // `trade` books an order that goes by a number, and says whether it has traded. No call has
    // counted on it. So those that still wait get the size that they would have if it had come before
    // them. An entry counts in its size what it closes: that part follows the position. It opens the
    // units that its call asked for, as far as the limit of that call leaves room for them from there
    // (Order::spare). A close takes no more than is held now, and one that names no
    // entry and was called `for_all` takes all of that. With `here` it books this order, to which
    // follows() has said yes, and only what was called in the middle of the round gets another size.
    // `own`: the units that an entry asks to open for itself, whatever the limit leaves of them. One that
    // waits for its price can have been called while less stood against it than now. It loses no more than
    // what it was to close.
    void trade_first(const detail::Borrowed<bool()>& trade, const detail::Borrowed<bool(const Order&)>& for_all,
                     const Order* here = nullptr, const detail::Borrowed<Steps(const Order&)>& own = {});
    // What a script has in this machine, as it stands: its orders, its calls for exits and their exits on the lots.
    // What another one sends beside the calculations (sends_in) goes by numbers and is not in it.
    struct Stood {
        std::vector<Order, detail::Live<Order>> orders;
        std::vector<Cover, detail::Live<Cover>> calls;
        struct OnLot {
            Ticket lot;
            Exits exits;
            storage::Held<Ticket> spent;
        };
        std::vector<OnLot, detail::Live<OnLot>> lots; // those with an exit
        struct Named {
            Group group;
            Ticket team;
        };
        std::vector<Named, detail::Live<Named>> groups;
        order_action::SizeStep step; // the unit of all these counts
    };
    void note(Stood& stood) const;
    // What the calls of a script change here, so that it can be taken back. A script calls on every bar, and mostly it
    // says what stands already. So a call for exits that comes again, in the same words or with other prices alone,
    // writes down the little that it changes (repeated()), and so does an order at a price that comes again under its
    // id (submit()). Any other one has all that stands noted before it changes the first of it, and behind that
    // nothing more is written.
    struct Changes {
        struct Step {
            Ticket before, now;         // the number of the call, or the place of the order
            std::uint64_t batch;        // of the orders that are sent now. The call keeps an older one.
            std::size_t levels, prices; // where its own begin in the lists below; of an order its row and its label
            bool moved;                 // it has other prices, or the order another place
            bool order = false;
        };
        struct Price {
            Ticket place;
            std::optional<double> level;
            std::size_t leg;
            Passage first_leg;
        };
        // A renewal leaves all three names and the group kind in its row. A later
        // replacement is undone first, so no name needs copying or borrowing.
        struct Renewal {
            Steps steps, lowered, spare;
            order_machine::Price sent;
            std::uint64_t batch, call, opened;
            MarketRank rank;
            std::optional<double> highest;
            std::optional<std::int64_t> subgroup;
            std::optional<std::uint32_t> ticks_through;
            From from;
            Side side;
            Funding funding;
            bool once_per_lot, account_call, as_sent;
            struct Moved {
                order_machine::Price price;
                Passage first_leg;
                bool armed, start_ahead, no_side;
            };
            std::optional<Moved> moved;

            Renewal(const Order& order, bool moves) noexcept;
            void restore(Order& order, Ticket before) const noexcept;
        };
        static_assert(std::is_trivially_copyable_v<Renewal>);
        std::vector<Step, detail::Live<Step>> steps;
        std::vector<double, detail::Live<double>> levels; // of the legs that such a call had
        std::vector<Price, detail::Live<Price>> prices;   // of their exits on the lots
        std::vector<Renewal, detail::Live<Renewal>> orders;
        // New ungrouped prices need only their tickets. Undo them after later
        // renewals have restored those tickets, even across a full snapshot.
        std::vector<Ticket, detail::Live<Ticket>> added;
        order_action::SizeStep unit;                      // of their counts
        bool whole = false; // all that stood is noted, and no step comes any more
        std::vector<Ticket, detail::Live<Ticket>> account; // the orders and calls of the account itself
        std::size_t names = 0, places = 0; // of State::seen, and of its table
        Ticket margin_calls = 0;
    };
    // From now on. It writes only while changes_ says where.
    void begin_changes(Changes& changes) const;
    // Are the orders of the account still those that stood there then?
    bool account_as(const Changes& changes) const;
    // Does a close of the account's wait for its turn, in the queue or in a round? It has put every exit to sleep.
    bool account_close_waits() const;
    // Something changes that has no step.
    void changes_more() {
        if (changes_ && !changes_->whole) {
            changes_->whole = true;
            note_all();
        }
    }
    // Notes all that stands with what its owner knows of it.
    virtual void note_all() {}
    // Takes back all that the calls since then have sent, changed and cancelled. The lots have to be those that stood
    // then. What the other one has sent since stays, and no number is given a second time. First what was noted whole,
    // then each step, the last one first, and behind them what follows from the rows.
    void put_back(const Stood& stood);
    void take_back(const Changes& changes, std::size_t step);
    void gone_back(const Changes& changes);
    Changes* changes_ = nullptr;
    // The same calls once more, at the price of their calculation, on what an order that goes by a number has left. In
    // a round they have their turns as if they had come before it. `looked`: the look behind that calculation is over,
    // so the trails that these calls send have theirs here.
    void call_anew(double price, bool looked, const detail::Borrowed<void()>& calls);
    // What waits at market plays into a projected book that knows only the lots, in the order of the
    // calls. An order that goes by a number does not, and in a round only what was called there does.
    // `but`: the calls that don't.
    void play_waiting(const detail::Borrowed<bool(const Instruction&)>& but = {});
    // A call in the middle of a round trades behind all that has its turn there. Nobody knows yet what
    // that will leave. So the call counts on the lots as they are, and on what was called there
    // before it, but not on an older order of its id, whose place it takes. Its size follows each
    // fill until its own turn. A close doesn't count on one of the same name (`close`) either.
    void count_here(const std::string& close = {});
    // Was this one called in the middle of the round that is on? And does any such order still wait?
    bool called_here(Ticket place) const;
    bool called_here() const;
    // Has the projected book the play of this order? In a round it has only what was called there.
    bool in_book(const Order& order) const { return !round_ || called_here(order.place); }
    // Has it ever been in it, and put exits to sleep? None at a price has, and none that another one sends beside
    // the calculations (sends_in).
    bool was_played(const Order& order) const {
        return order.price.kind == Price::Market && (!sends_in() || !order.terms.key.number());
    }
    // Does one wait there that has not counted on this order?
    bool follows(const Order& order) const;
    // The round in whose middle something was called is over. In the order of these calls each order that
    // `stays` plays into a book of the lots that are left, and the exits there wait asleep for its fill.
    // Where each lot is closed by itself, a close gets the units that it would get if it came now.
    void play_calls(const detail::Borrowed<bool(const Order&)>& stays);
    // A call has given an exit that the round has collected another price, and nothing else. There it
    // waits like any other, so it has no turn at the old one.
    void end_moved_exits();
    // Whoever hears of a fill can call while a round is on. What it has collected still has its turn.
    bool in_round() const noexcept { return round_ != nullptr; }
    // The ticket with which this order has come into the round that is on. A stop-limit whose stop is
    // met there takes a new one. 0 for one that was sent for this very point, and joined the round.
    Ticket first_place(Ticket place) const;
    // Only take a place in the queue. The book changes when the order trades.
    // The receiver can still supply its size there. The price comes as it was sent.
    // No side: a close at a price that has met no lots yet. It gets its side at its
    // turn, from the lots it meets there. Any other has it at once.
    // Armed: a stop-limit sent again that has met its stop before, or a trail that has
    // started. The level of such a trail is its best price, else its start. NaN: no start.
    // Lowered: what the group has taken of a size that is still open, for an order that
    // stands again. `old`: the slot of an order that is sent anew. That one is cancelled
    // first, and the lots are looked at as behind a cancel, unless `looks` says no.
    // Seed: Order::seed of a trail.
    void place_price(Instruction&& terms, Side side, Price price, Steps units, Order::Target&& target = {},
                     bool no_side = false, bool armed = false, Steps lowered = 0,
                     std::optional<std::size_t> old = {}, bool looks = true,
                     std::optional<double> seed = {});
    // What the queue hears of a program's call. Its number is the name of the order and of
    // the lot it can open.
    struct Sent {
        Ticket number;
        std::uint64_t call, batch;
        MarketRank rank;
        Group group;
        From from;
        bool touch; // a limit trades where a price touches it
        Funding funding;
        std::uint64_t opened = 0; // Instruction::opened
        std::optional<double> highest = {}; // of an order whose money was asked at its call
        bool as_sent = false; // Instruction::as_sent
        Ticket began = 0; // Order::began of the one whose place it takes, where it goes on as that one

        Instruction terms() const {
            // For a constant between its braces the compiler clears the whole row first.
            bool once_per_lot = true, account_call = false;
            return {Name(number), Name(number), from, group, highest, once_per_lot, funding, account_call,
                    as_sent, touch ? std::optional<std::uint32_t>(0) : std::nullopt, batch, call, rank, opened};
        }
    };
    // place_price() for such a call: the order is made of these numbers where it stays.
    void place_sent(Sent&& call, Side side, const Price& price, Steps units, Order::Target&& target,
                    bool no_side, bool armed, Steps lowered, const std::optional<std::size_t>& old, bool looks,
                    std::optional<double> seed = {});
    // The same for an order at market that has nothing else to say. It gets a short row, which
    // is made and taken out for a fraction of what a whole one costs. False where one of
    // another kind waits, and nothing has happened then.
    bool wait_at_market(Ticket number, std::uint64_t call, Side side, Steps units,
                        State::AtMarket::Target target, Funding funding);
    // The short row of this order, if it has one. It stays until the queue changes.
    const State::AtMarket* market_row(Ticket number) const noexcept;
    // Every order in a short row gets the whole one that its call would have made.
    void write_out();
    // Where the order with this number for a key stands in the queue, if it does. Who has a
    // list of its own in the same order says the place it has there. Mostly it is that one.
    std::optional<std::size_t> slot_of(std::uint64_t number, std::size_t likely = std::string::npos) const {
        assert(number && "a text has the number 0");
        if (likely < orders().size() && orders()[likely].terms.key.number() == number) ++rows_touched_;
        else likely = search_slot(number, likely);
        // The answer is made once, of one number. Two answers that meet here would do so in
        // memory, and whoever reads the one would wait for its two halves.
        if (likely == std::string::npos) return {};
        return likely;
    }
    // place_price() for the order in this slot, sent anew with nothing new but its numbers,
    // its price, as it was sent, and its units. With 0 for `number` it keeps its name. The row
    // goes behind all others and nothing of it is made again. The band stays, cut by its new
    // level if that is another one, and a close that has met its lots meets them again at the
    // next price. The lots don't get the look of a cancel: who wants it asks lots_settled()
    // first. False if may_move() says no: nothing has happened then. Without `anew` it is
    // reprice() below.
    bool move_order(std::size_t slot, std::uint64_t number, Ticket call, std::uint64_t batch,
                    Side side, const Price& sent, Steps units, bool anew = true);
    // Would a look at the lots leave them and the projected book as they are?
    bool lots_settled() const { return (!exits_ || settled_ == book_revision_) && shows_lots(); }
    // Another price for the order in this slot, as it was sent. It keeps its lots, its group,
    // its units and what its group has taken of them. Only a price that has met it before
    // counts no more. The call is a new one, so it goes behind all others as well.
    void reprice(std::size_t slot, Ticket call, std::uint64_t batch, const Price& sent);
    // Cancels the order in this slot alone. The others of its group work on.
    void withdraw(std::size_t slot) { take_out(slot, true); }
    bool activate(Ticket place, double price);
    // The trail that a call has just queued runs from the price of that call on, if this price has
    // reached its start. A close meets its lots with it, and without any of them nothing starts.
    bool start_trail(Ticket place, double price);
    // The limit on the position keeps its units: a fine grid may not count it.
    Quote quote(Instruction terms, Side side, OrderSize size, Price price,
                std::optional<std::size_t> cap, Address target, std::optional<OrderSize> limit);
    // The address identifies the slot and its owner. A continuing place
    // leaves the other members of its group standing.
    Outcomes submit(Quote&& next, Address target, Ticket continuing);
    // The price of a close as it was sent, on the ticks of the side it closes.
    Price closing_price(const Price& sent, Side side) const {
        order_action::count_work(&order_action::TradeWork::close_prices);
        return has_grid() ? close_on_grid(sent, side) : sent;
    }
    // Is this price a tick of the run? One can be written in two ways: 1001 ticks of 0.1 are not to
    // the last digit 100.1. Where the run has no tick, no price lies between two.
    bool on_a_tick(double price) const {
        return market_.tick == 0 || !std::isnan(grid_.grid(market_.tick).exact_index(price));
    }
    // The tick that this price names, as this book writes it, or the price itself between two ticks.
    double tick_or_price(double price) const {
        const double count = grid_.grid(market_.tick).exact_index(price);
        return std::isnan(count) ? price : count * market_.tick;
    }
    // The next tick above this price, or below it. The grid counts a price below zero by its size.
    double tick_beside(double price, bool above) const {
        return grid_.grid(market_.tick).directional(price, above != (price < 0));
    }
    // The side that a close has, or would get from the lots held now.
    std::optional<Side> closing_side(const Order& close) const;
    // The side on which a close with this scope trades: against the first lot that it takes.
    // None while no such lot is held.
    std::optional<Side> side_against(const Scope& scope) const {
        return scope.takes_all() ? closing_side() : side_against_named(scope);
    }
    std::optional<Side> side_against_named(const Scope& scope) const;
    // The same where a close meets its lots or has its turn. With lots below zero among them the lots of
    // a roster can add up to nothing on that side.
    std::optional<Side> side_to_close(const Scope& scope) const {
        const auto side = side_against(scope);
        return side && scope.waits_on(false) && !held_by(scope, *side) ? std::nullopt : side;
    }
    // Closes at a price that wait outside a round take the lots held now, and a
    // complete one ends if there are none. `onward`: the way goes on from here to this price.
    // Those behind an eligible trail whose stop is met as it leaves wait for what that one leaves.
    void take_sides(const Eligible& eligible, std::optional<double> onward = {});
    // The price at which this order has its turn. A limit can need some ticks more than its level.
    Price due_at(const Order& order) const { return trigger(order.working_price(), order.side, order.terms); }
    // Behind a yes of quiet() nobody has a turn before the closes that unmet() counts, so
    // they meet their lots as the question has found them. Its band goes on: the levels
    // they wait for from here on are among its edges. With `tell` the money side hears of
    // each, as at a turn.
    void meet_lots(bool tell = true);
    // The closes at a price of a roster with no lot held wait for its next lot. A
    // fill sees to it; a client that takes the last number off itself calls this.
    void rest_closes();
    // Notifications carry tickets only. The broker resolves all prices,
    // quantities and queue positions before announcing a working leg.
    // A stop that only goes along with its trail is not announced again.
    virtual void attached(Ticket, Ticket) {}
    virtual void priced(Ticket, const Working&) {}
    virtual void reserved(Ticket, Ticket) {}
    virtual void requeued(Ticket, Ticket) {}
    virtual void collected(const Exit&, const Working&) {}
    // When supplied, targets address exit reservations separately from
    // order and cover tickets, by opening.
    using Targets = storage::Index<Ticket>;
    // Cancelling an order ends the others of its cancel group.
    Outcomes cancel_selected(const storage::Index<>& tickets, const Targets* targets);
    // Removing an order alone only releases its place in the group.
    Outcomes remove_selected(const storage::Index<>& tickets, const Targets* targets = nullptr,
                             bool ends_group = false);
    // What the running round has collected stands in no queue. Those of these orders for which
    // `goes` says yes end before their turns. An exit is asked by its number, and leaves its
    // lot by itself. The account's close at a limit is not asked.
    void end_collected(const detail::Borrowed<bool(const Order&, Ticket exit)>& goes, Outcomes& result);
    void each_collected(const detail::Borrowed<void(const Order&)>& visit) const; // no exits
    virtual void executed(const Fill&) {} // also a refused one
    virtual void closing_order(Ticket) {}
    virtual void withdrawn(const Cover&, Outcomes&);
    virtual void withdrawn(const Exit&, Outcomes&);
    // A round is over in whose middle something was called. That has its turn in the next one.
    virtual void calls_come() {}
    // Every fill so far has been delivered, and what waits rests: in front of a calculation, and at
    // a state of a live bar without one.
    virtual void rested() {}
    // The row and its key are still intact, before compaction.
    virtual void removing_order(const Order&) {}
    // So is the row of a cover or a reservation that leaves, for any reason.
    virtual void ended(const Cover&) {}
    virtual void ended(const Exit&) {}
    // After all that the batch of this number trades at a price, before the next batch has
    // its turn. Orders can be sent, moved and cancelled here.
    virtual void batch_ended(std::uint64_t) {}
    // The batch in which the calculations on this account send at present. Zero where each order is a
    // batch of its own.
    virtual std::uint64_t sends_in() const { return 0; }
    // The call of the newest order that waits and is a batch by itself: in the queue, in its round, or behind an entry
    // that has yet to trade. The order of this number trades just now and waits no more. Zero where there is none.
    virtual std::uint64_t newest_alone(std::uint64_t /*trades*/) const { return 0; }
    // Do the limits of the run bind a close at a price that stands in the queue as an order of its own?
    // Where another one sends beside the calculations of an account, its limits are those of the
    // calculations. Their exits stand on their lots, so such a close is the other's.
    virtual bool limits_bind_orders() const { return true; }
    // The newest call that a price still takes, named for as long as that price is visited.
    // An order of a later one was sent since the price was reached, and waits for the next look.
    std::uint64_t newest_call = std::numeric_limits<std::uint64_t>::max();
    // The way that the price walks. Whoever walks says it. Calls and prices have their numbers
    // from one count.
    struct Way {
        std::uint64_t to = 0; // the number of the price where it ends
        std::optional<bool> falls = {}; // nothing at a print, which is no way
        bool halted = false; // it stands at a price before its end
        bool start = false; // it has come to the start of a trail where it stands
        // Closes have woken at the price of this number, or on the way to it (wake_closes()). Whoever walks
        // owes them a look there, and takes this away with it.
        std::optional<std::uint64_t> woken = {};
        // Where prices count on Market::levels, a way halts at the raw price from which a level
        // counts. The first order that crosses there has reached its level as it was written,
        // and that is the price of the place for those behind it.
        std::optional<double> crossed = {};
        double level = 0;
    } way;
    // Does this order see the price at which it was armed? Nothing once the way leads to
    // another one, and nothing for any other order.
    std::optional<bool> sees_opening(const Instruction& terms) const { return sees_opening(terms, way.to); }
    // The same for a look that comes back to the price of this number.
    static std::optional<bool> sees_opening(const Instruction& terms, std::uint64_t price) {
        if (!terms.opened || terms.opened < price) return {};
        return terms.from != From::Unseen;
    }
    // Did this order come into being since the present way was named, and does it not see the
    // price where it did? On the way it has a turn only at its own level then.
    bool came_late(const Instruction& terms) const {
        return !sees_opening(terms).value_or(terms.call <= way.to);
    }
    // The counts of Market::levels. A level past all of them can wrap (PriceSteps::wraps).
    internal::PriceGrid level_counts() const noexcept { return grid_.grid(market_.levels.tick); }
    // The price at which a limit is passed by a distance: the level moved by it.
    double past_limit(double limit, double distance, bool above) const;
    // A price that has reached this limit or stop: is it on the tick from which that counts, and not on
    // one farther out? Without Market::levels only the level itself is.
    bool on_tick_of(Price due, Side side, double price) const;
    // Do these two prices of the way count as one tick for the levels that it comes to? Without
    // Market::levels a way halts at the level itself, and then the answer is no.
    bool on_one_tick(double price, double other) const;
    // The tick as which a print counts for a trail on this side, and the price that the trail sees there.
    double trail_tick(double price, Side side) const;
    double trail_print(double price, Side side) const;
    // The best price of such a trail once it has seen that print.
    double best_after(double best, double price, Side side) const;
    // Every trail that runs in the queue, in the order of their places.
    template<class Use> void each_trail(Use use) {
        trails_.each(state_.orders, [&](const Order& order) { use(order); });
    }
    // For a client that shows the running trails the prices of a way itself, ahead of the turns there.
    // Every one that has its lots sees this price. The closes of those lots wake behind the turns.
    void show(double price) { follow(nullptr, price); }
    // The same for those alone that have met their lots and seen no price since.
    void show_new(double price) {
        shown_ = arrivals_;
        bool moved = false;
        trails_.each_new([&](Ticket place) {
            moved |= follow(*previous(place), price);
            return true;
        });
        if (moved) changed_prices();
    }
    // Prices that nobody walks to are none better than the best price of a running trail. So this is all
    // that seeing them leaves. `every`: a lot that comes now counts the last of them, a single trade.
    void saw_quiet(bool every) noexcept {
        trails_.all_seen();
        shown_ = every ? every_lot : arrivals_;
    }
    // Which lots count a price for a trail? At a single trade every one that is there or comes there. On the bars of
    // a walk that shows the trails where a stretch begins only those held when it is shown (held_lots_see()).
    void counts_every_lot(bool every) noexcept {
        if (every != (shown_ == every_lot)) shown_ = every ? every_lot : arrivals_;
    }
    // Do all trails see the price where a step of a modeled move ends (halt())? Without a round there none does.
    bool step_shows() const noexcept { return !market_.trail_meets_at_best || exits_ || closes_; }
    // Both marks as they stand, and put back: for a proof that plays the same prices twice.
    struct Seen {
        std::uint64_t shown;
        std::vector<Ticket, detail::Live<Ticket>> unseen; // the trails that have met their lots and seen no price
    };
    Seen seen() const { return {shown_, trails_.unseen()}; }
    void seen(const Seen& before) {
        shown_ = before.shown;
        trails_.unseen(before.unseen);
    }
    std::size_t unseen_trails() const noexcept { return trails_.unseen().size(); }
    // A running trail that waits for a lot of its roster has met it with this, whoever has a turn
    // here before it.
    void bind_trails(const Eligible& eligible);
    // Does the account look where the way first comes to the start of a trail that is an order, as it does
    // for the trail of an exit? Then whoever walks halts there, also for one that runs already.
    bool halts_at_starts = false;
    // Where a way that falls, or one that rises, comes to the start of this trail.
    double start_of(const Order& order, bool falls) const;
    // Is it there now, for the first time? The answer is the start, and from now on it has been there.
    // Every running trail sees that tick then, unless `shows` says no.
    std::optional<double> comes_to_start(bool shows = true) {
        if (!halts_at_starts || trails_.empty()) return {};
        const auto start = meet_start();
        if (start && shows) show(*start);
        stops_to_back();
        return start;
    }
    // Between the last single trade and one at this price: the next start of a trail to which the way comes for
    // the first time. A start at either end isn't between them.
    std::optional<double> next_start(double price);
    // With Market::trail_meets_at_best the stop of a trail is an order of its own. It comes into being
    // where the trail starts, and anew at each tick that it moves to. So behind the look that has
    // moved them such stops go to the back of the queue, that of the trail that began first ahead of
    // the others (Order::began). One that stays on its tick keeps its place.
    void stops_to_back() {
        if (trails_.any_moved()) give_places();
    }
    // The order sent last goes on for a trail to whose start the way has yet to come. This is its own.
    void keep_start_ahead(double start);
    // The last lot that had come when a price was last shown, by Lot::arrival. At a single trade every
    // lot counts, and in a run that never shows the trails where a stretch begins (show_new()) at each price.
    std::uint64_t shown() const noexcept { return shown_; }
    // The look behind a round, for an account whose margin calls trade at once. The call that it
    // finds has its number and its name but no place here: whoever asks trades it at this price.
    // `size` counts its units anew, for whoever knows its price better than the account. It hears
    // of the call ahead of its number and its name, with the units that waited at this look. At 0
    // there is no call.
    using CallSize = detail::Borrowed<Steps(const Order& call, Steps waiting)>;
    std::optional<Order> call_here(double price, const CallSize& size = {});
    // Only a margin call can share its queue ticket with a cover. Until
    // the index accounts for the whole queue, any row can hold that call.
    OrderQueue::const_iterator first_possible_call() const noexcept {
        return may_have_margin() ? orders().begin() : orders().end();
    }
    bool queued(const Cover& cover) const { return queued(cover.number); }
    bool queued(Ticket cover) const;

private:
    friend class Run;
    friend struct AccountTurn;
    friend class ::pineforge::NativeOrderLink; // sends its orders to a machine that somebody else runs
    enum class Visit { Point, OnTheWay, Extreme, Calculation, Opening, Carried, CloseJump, AfterClose };
    struct PriceLeg {
        double from, to;
        Passage passage;
        std::optional<double> paused = {}; // where a start last halted this leg
        bool takes_call = false; // the account's order that waits has its turn where the leg ends
        // The last ticket given before the print where this leg begins (Run::prices).
        Ticket before = std::numeric_limits<Ticket>::max();
    };
    void rest_limits();
    // From here on all that waits has rested. Only in front of a calculation does the projected
    // book go back to the open lots. At a state without one it keeps what the calls have played.
    void rest(bool calculates);
    struct Turn {
        Order order;
        Ticket owner = 0, exit = 0;
        std::size_t leg = 0;
        Trigger trigger{order.price};
        Steps rest = 0; // what the order goes on with after its fill
        Steps beside = 0; // its size, less the units it trades
    };
    // An order or an exit that has left its place for its turn, whole. It stays in this
    // row until its pass has ended.
    struct Queued : Turn {
        std::uint64_t number = 0, rank = 0;
        bool first = false;
        bool account = false; // the account's close at a limit: a cancel leaves it, as in the queue
        bool taken = false; // it has its turn now, or has had it
        explicit Queued(Turn&& due) : Turn(std::move(due)) {}
        explicit Queued(Order&& working) : Turn{std::move(working), 0, 0} {}
        // Its turn is still to come. A fill that withdraws it takes its place away.
        bool waits() const { return order.place && !taken; }
    };
    using Queue = std::vector<Queued, detail::Live<Queued>>;
    struct Round;
    struct Ahead;
    struct Withdrawals;

    Market market_;
    // The last two prices that mark() has put on their tick.
    struct Marked { double price = std::numeric_limits<double>::quiet_NaN(), tick = 0; };
    mutable Marked marked_[2];
    // An edge of the band lies this part of a tick before its level: halfway between the tick
    // before the level and the first price that can count on it. That is three quarters of a
    // tick, or a little more where a price goes to its unit first.
    double band_gap_;
    PriceSteps grid_;
    Money* money_;
    const Limits* limits_;
    State state_;
    LotBalance holdings_;
    // The rows [row, row + count) of the projected book are known to repeat
    // the live lots [lot, lot + count).
    struct Common {
        std::size_t row = 0, lot = 0, count = 0;
        // One of them changes. Keep the longer side.
        void part(std::size_t at) {
            if (at >= count) return;
            const auto behind = count - at - 1;
            if (behind > at) {
                row += at + 1;
                lot += at + 1;
                count = behind;
            } else {
                count = at;
            }
        }
    } common_;
    bool look_for_room(double units, Ticket replaced);
    // At least the units that the orders in the queue and in a round can open.
    double awaited_ = 0;
    double awaited() const noexcept {
        return !round_ && orders().empty() && state_.at_market.empty() ? 0 : awaited_;
    }
    // Every count of the lots, their exits, the queue, the projection and the turns still to come.
    // In a const machine they are only read.
    template<class Self, class Use>
    static void each_count(Self& self, Use use);
    void count_in(const order_action::SizeStep& unit);
    bool may_grow(double units) const noexcept;
    // Does the finest unit count all of this and what is held? Then no count has to be read.
    bool finest_counts(double units) const noexcept;
    // The finest unit with room for an order of these units, and the units that wait beside it.
    std::pair<order_action::SizeStep, double> room_for(double units, Ticket replaced = 0) const;
    std::size_t exits_ = 0;
    // Empty workspace only. Exit values never outlive their lot, and places their walk.
    std::vector<Exits, detail::Live<Exits>> exit_storage_; // of the lots that have left
    using Places = std::vector<std::size_t, detail::Live<std::size_t>>;
    mutable Places place_storage_;
    template<class Predicate>
    bool erase_exits(Lot& lot, Predicate drop);
    // A call that ends leaves its group.
    template<class Predicate>
    bool erase_calls(Predicate drop);
    // The same among the calls that are meant for this name, for an empty one among those
    // without a name. As long as each stands first when it ends, no other call is gone over.
    template<class Predicate>
    void erase_calls(const Name& name, Predicate drop);
    // The lots by the number of their opening, those of one opening as they came. A lot
    // gets its row when somebody next asks for an opening: `indexed_` is the last arrival
    // that has been here. The row of a lot that has left finds nothing, and goes when the
    // table starts anew.
    mutable std::vector<OpenedLot, detail::Live<OpenedLot>> by_opening_;
    mutable std::uint64_t indexed_ = 0;
    std::uint64_t arrivals_ = 0;
    static constexpr auto every_lot = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t shown_ = every_lot; // see shown()
    void index_lots() const;
    // The place of the lot that arrived then, while it is held.
    std::optional<std::size_t> find_lot(std::uint64_t arrival) const;
    // The places of the lots of these openings, ascending.
    Places find_lots(const Openings& named) const;
    // The places of one opening's lots, ascending. False ends the walk.
    template<class Use>
    void each_opened(Ticket opening, Use use) const {
        if (indexed_ != arrivals_) index_lots();
        for (auto row = std::lower_bound(by_opening_.begin(), by_opening_.end(), OpenedLot{opening, 0});
             row != by_opening_.end() && row->opening == opening; ++row) {
            const auto place = find_lot(row->arrival);
            if (place && !use(*place)) return;
        }
    }
    // Whoever takes a row out of its list, or gives it another name, clears the table
    // of that list.
    mutable RowsByName<Lot> lots_by_name_;
    mutable RowsByName<Cover> calls_by_name_;
    mutable RowsByName<Order, OrderQueue> orders_by_name_;
    // The keys of the calls and exits that stand, by their hash and in order, gathered a few
    // questions after the last new one. A key that has gone since costs a walk in vain, no more.
    mutable std::vector<std::uint32_t, detail::Live<std::uint32_t>> exit_keys_;
    mutable unsigned keys_asked_ = 0;
    void new_exit_key() noexcept {
        exit_keys_.clear();
        keys_asked_ = 0;
    }
    // Where the last search for a ticket ended: a first guess for the next one, no more.
    mutable std::size_t found_ = 0;
    // A use that answers nothing goes on.
    template<class Use, class Row>
    static bool goes_on(Use& use, std::size_t place, const Row& row) {
        if constexpr (std::is_void_v<decltype(use(place, row))>) {
            use(place, row);
            return true;
        } else {
            return use(place, row);
        }
    }
    // The rows of one name, all of them without a name, each with its place.
    template<class Row, class List, class Use>
    static void each_in(const Name& name, const List& rows, RowsByName<Row, List>& table, Use& use) {
        if (!name.empty())
            return table.each(rows, name, [&](std::size_t place) { return goes_on(use, place, rows[place]); });
        for (std::size_t place = 0; place < rows.size(); ++place) {
            order_action::count_work(&order_action::TradeWork::asked);
            if (!goes_on(use, place, rows[place])) return;
        }
    }
    storage::Shared match_ = storage::make_pool(CacheDefaults::default_match_pool_bytes);
    // A round leaves its empty lists to the next one, so a turn allocates
    // nothing. A round inside another finds none and makes its own.
    std::array<Queue, 2> lists_;
    // The turn of an order that has waited in a short row. Only what such a row says, and what
    // a turn writes, is ever anything else than in an order that has just been made.
    Turn market_turn_;
    static void spell(const State::AtMarket& row, Order& order);
    storage::Shared output_ = storage::make_pool();
    // Has a call or a round taken memory for its answers since start(), or are the tables due?
    bool workspaces_used() const noexcept {
        return (match_ && match_->used()) || (output_ && output_->used()) || tables_due();
    }
    // Do the tables hold so much that has ended that start() writes them anew?
    bool tables_due() const noexcept { return !round_ && order_pool() && order_pool()->due(); }
    std::uint64_t max_unfilled_orders_ = kDefaultMaxUnfilledOrders;
    // Every order enters the book through here, before its push, and every new
    // exit instruction before any of it is stored. An instruction counts once
    // while it stands, with or without units.
    void admit_working_order(bool exit = false) {
        if (!state_.at_market.empty()) write_out();
        if (state_.orders.size() + state_.cover.size() >= max_unfilled_orders_) count_working_orders(exit);
    }
    // There can be too many. Counted one by one, and one too many ends the run.
    void count_working_orders(bool exit) const;
    // Can its row stay when it is sent anew? Not once it has met its stop, nor in a queue that
    // has to be counted for that.
    bool may_move(const Order& order) const {
        return !order.armed && orders().size() + cover().size() <= max_unfilled_orders_;
    }
    // The account's own call is not among them: its order counts already.
    std::uint64_t standing_exits() const {
        return static_cast<std::uint64_t>(std::count_if(cover().begin(), cover().end(),
            [](const Cover& c) { return !is_account_call(c.terms); }));
    }
    // Behind all others, with the next place.
    template<class Make>
    void enqueue(From& from, const Group& group, Price::Kind kind, const Make& make);
    // An order that comes with these terms, once the one it replaces has gone. `terms` gives
    // them for the row, and `from` is theirs.
    template<class Terms>
    void place_order(From& from, const Group& group, const Terms& terms, Side side, const Price& price,
                     Steps units, Order::Target&& target, bool no_side, bool armed, Steps lowered, bool again,
                     const std::optional<double>& seed, Ticket began = 0);
    void put_last(Order&& order);
    // Takes an order out of the queue. `looks`: the lots get the look of a cancel.
    void take_out(std::size_t slot, bool looks);
    // In the middle of a round the look waits: an order that still has its turn there can have put the exits to sleep,
    // or left them no units. late_look() makes up for it when all have traded. `through`: the last ticket ahead of what
    // was called there, for that look.
    void look_at_lots(Ticket through = 0);
    bool late_look(); // was one owed?
    // The round that is on, none between two rounds. An order at a price that is
    // sent in it for this very point has a turn there, as if it had stood before.
    Round* round_ = nullptr;
    void join_round(From& from, Ticket ticket);
    // Is its call too new for this round?
    bool sent_since(const Order& order, const Round& round) const;

    // Each group keeps the list of its members. The key is the number of the
    // group and the member's own: where an order joined, or the number of an exit.
    // The list follows from their `team`, so a saved state goes without it.
    struct Member {
        enum class Kind { Order, Exit } kind;
        Ticket lot; // of an exit
        // Where the order or the exit's lot was last found. Rows are only added at the
        // back, so it can only have moved to the front since then. An order that was sent
        // anew has gone behind the others and doesn't say so.
        // npos: an order that has left the queue for its turn.
        std::size_t row;
        // As long as names_ stands at this number, its group is the one of its name.
        std::uint64_t named = 0;
    };
    // Rises with every name that a group gets or loses.
    std::uint64_t names_ = 1;
    // One that leaves hands its row to the next that comes, so neither asks for memory.
    // A copy of the list starts without such rows.
    class Members : std::map<std::pair<Ticket, Ticket>, Member, std::less<std::pair<Ticket, Ticket>>,
                             detail::Live<std::pair<const std::pair<Ticket, Ticket>, Member>>> {
        std::vector<node_type, detail::Live<node_type>> left_;
        std::uint64_t departures_ = 0;
    public:
        using map::end;
        using map::find;
        using map::lower_bound;
        // For one member: its row is a tree node, and once it has left it has a place in the
        // other list, which doubles as it grows.
        static std::size_t bytes() noexcept {
            return sizeof(value_type) + 4 * sizeof(void*) + detail::LiveMemory::head_bytes + 3 * sizeof(node_type);
        }
        Members() = default;
        Members(const Members& other) : map(other), departures_(other.departures_) {}
        Members& operator=(const Members& other) {
            map::operator=(other);
            left_ = decltype(left_)();
            departures_ = other.departures_;
            return *this;
        }
        Member& operator[](const key_type& key) {
            const auto next = lower_bound(key);
            if (next != end() && next->first == key) return next->second;
            if (left_.empty()) return emplace_hint(next, key, Member{})->second;
            auto row = std::move(left_.back());
            left_.pop_back();
            row.key() = key;
            return insert(next, std::move(row))->second;
        }
        void erase(const key_type& key) {
            if (auto row = extract(key)) leave(std::move(row));
        }
        void clear() {
            while (!empty()) leave(extract(begin()));
        }
        // So many have left.
        std::uint64_t departures() const noexcept { return departures_; }
        // Does its group have another one?
        bool accompanied(iterator member) {
            const auto beside = [&](iterator other) { return other->first.first == member->first.first; };
            const auto next = std::next(member);
            return (next != end() && beside(next)) || (member != begin() && beside(std::prev(member)));
        }
    private:
        void leave(node_type&& row) {
            left_.push_back(std::move(row));
            ++departures_;
        }
    } members_;
    // While a group acts on a fill: its members in the order of the book, and the prices of those
    // that work on, in the order of their new turns. Empty workspace between two fills. So where
    // one price fills many members, each fill uses the room of the one before it.
    struct Found {
        Member::Kind kind;
        std::size_t row;
    };
    struct Survivor {
        bool own; // on the lot of the exit that has filled
        Ticket first;
        std::size_t index, exit = std::string::npos, leg = 0;
    };
    std::vector<Found, detail::Live<Found>> found_storage_;
    std::vector<Survivor, detail::Live<Survivor>> survivor_storage_;
    // Does an order that is sent anew stay the member it is? It does unless nobody else keeps
    // the name of its group, or a group has got or lost a name since it looked for its own.
    // A yes holds until a group gets or loses a name or loses a member.
    bool stays_member(Order& order) {
        // Neither of the two numbers falls, so the same sum says that both are the same.
        if (order.looked != names_ + members_.departures()) return look_for_member(order);
        assert(accompanied(order));
        return true;
    }
    bool look_for_member(Order& order);
    bool accompanied(const Order& order);
    // The search behind slot_of(): from the likely place to the front, then from the back,
    // where the last ones sent stand. npos if it isn't there.
    std::size_t search_slot(std::uint64_t number, std::size_t likely) const;
    // `named`: names_, if it has just looked for the group of its name.
    void enter(Order& order, std::size_t row, std::uint64_t named = 0);
    void enter(const Lot& lot, const Exit& exit);
    std::size_t locate(Ticket number, Member& member) const;

    // Derived from the working queue. These bounds only prove that no
    // order can trade. The queue decides every possible match as usual.
    struct Standing {
        // Beside each order counted, the ticks that leave it alone: those short of its level.
        // The edges are no numbers where every tick may reach the order, at market or without
        // a side yet. Such a band holds nothing and moves no bound.
        detail::RowRing<Band, detail::Live<Band>> levels;
        static constexpr Band reachable{std::numeric_limits<double>::quiet_NaN(),
                                        std::numeric_limits<double>::quiet_NaN()};
        std::size_t counted() const noexcept { return levels.size(); }
        // So many at the front wait for a level. While `ticks` holds a price, none of them
        // has a turn there.
        std::size_t priced = 0;
        std::size_t rested = 0; // so many at the front have rested, also in short rows
        bool shorter = false; // an order has left since then
        bool ascending = true; // the batches of those counted, from the front on
        std::uint64_t last_call = 0; // none of those counted comes from a later one
        Band ticks; // all these levels together
        bool margin = false, unnumbered = false;
        bool unmet = false; // a close that has yet to meet its lots
        // Drawn with the band: one of them goes on waiting, because none of its lots is held.
        bool waits = false;
        // An order has left or gone to another price, and its old level may still bound the
        // ticks and the band.
        bool narrow = false;
        // Of all that waits, in prices. A start lies on one side of the price
        // for which the band was drawn. The market can have passed it since.
        struct Edges : Band {
            Edges() noexcept : Band() {} // Clang sees the default values below only behind the class Machine
            std::uint64_t revision = 0;
            bool sided = false;
            // The same without the best prices of the trails. Between these edges nobody has a
            // turn and no trail starts. The most that a price does there is to move trails.
            Band turns;
            bool in_order = true; // a walk over the lots comes to the trails as they were sent
        };
        std::optional<Edges> band;
        // The closes that meet their lots at the next price, as they stand from there
        // on, and the ticks that leave each of them alone then.
        struct Met {
            std::size_t slot;
            Side side;
            Price price;
            Band own;
        };
        std::vector<Met, detail::Live<Met>> met;

        // Orders come here often, so each field goes back on its own.
        // The edges and the closes of a band that is gone need no clearing.
        void forget() noexcept {
            levels.clear();
            priced = rested = 0;
            last_call = 0;
            ticks = {};
            ascending = true;
            margin = unnumbered = unmet = narrow = shorter = false;
            band.reset();
        }
        // One more order, behind the others. `level`: it waits for one, with a side or without.
        void count(const Band& own, bool level) {
            levels.push_back(own);
            priced += level && priced + 1 == levels.size();
        }
        // The order in this slot has left it. The others keep their sequence.
        void lose(std::size_t slot) noexcept {
            priced -= slot < priced;
            rested -= slot < rested;
            if (slot < levels.size()) levels.erase(slot);
        }
        // It has gone behind the others, all of them counted.
        void to_back(std::size_t slot, const Band& own, bool level) noexcept {
            priced -= slot < priced;
            rested -= slot < rested;
            levels.to_back(slot);
            levels.back() = own;
            priced += level && priced + 1 == levels.size();
        }
        // The bounds without the levels of the orders that have left or moved.
        void widen() noexcept {
            ticks = {};
            for (std::size_t i = 0; i < levels.size(); ++i) ticks.edge(levels[i]);
            narrow = false;
            band.reset();
        }
        // The first of them that may have a turn at this tick. The bounds get wider on the way, but
        // not if it reaches one of the levels: they would not hold it then either.
        std::size_t first_due(double tick) noexcept {
            auto first = levels.size();
            Band wider;
            for (std::size_t slot = 0; slot < levels.size(); ++slot) {
                const auto& own = levels[slot];
                if (!own.holds(tick, tick)) {
                    first = std::min(first, slot);
                    if (!std::isnan(own.above)) return first;
                }
                wider.edge(own);
            }
            ticks = wider;
            narrow = false;
            band.reset();
            return first;
        }
    } standing_;
    std::uint64_t bands_drawn_ = 0;
    mutable std::uint64_t rows_touched_ = 0;
    std::uint64_t order_revision_ = 0;
    std::uint64_t legs_left_ = 0;
    Ticket told_ = 0; // no order of an exit with a later ticket has been named in a Fill::arms
    void exit_gone(const Exit& exit) {
        ++legs_left_;
        ended(exit);
    }
    // The last ticket given when this calculation began.
    Ticket before_calculation_ = 0;
    // The orders at market whose place a later call of this calculation has taken, in the order of those calls. What
    // they have played stays in the book, and an order that a host sends has all calls measured again. Nobody else
    // reads them. The first such order can come behind the calls, so a script alone keeps them, too.
    struct Earlier {
        Order order;
        Ticket until;   // the last ticket given ahead of the later call
        bool corrected; // that one is the same order with other units or with the same, and plays the difference alone
    };
    std::vector<Earlier, detail::Live<Earlier>> earlier_;
    // Whoever changes a lot, one of its exits, a level, a start, a best price or an
    // exit asleep raises this number. The band and the look at the lots lean on it.
    std::uint64_t book_revision_ = 0;
    // So many of these changes have only taken units, exits or lots away, or concern the
    // queue or a lot that has just come. By none of them does an exit that stood before
    // get a turn at a price where it had none.
    std::uint64_t losses_ = 0;
    void lose() noexcept {
        ++book_revision_;
        ++losses_;
    }
    std::uint64_t gains() const noexcept { return book_revision_ - losses_; }
    // Repeated calls change only numbers and the prices of their own exits. So a call with a
    // number above `last` has found its exits standing on this very book, with this room for a
    // reduction.
    struct Known {
        std::uint64_t revision = 0;
        Steps room = 0;
        Ticket last = 0;
    } known_;
    // The size of the table of names, and the last ticket given before it was seen with that size.
    // For every call behind that one ranked() goes through the lots in the same order.
    struct Named {
        std::size_t names = 0, places = 0;
        Ticket since = 0;
    } named_;
    Ticket ranked_since();
    // At this revision a look at every lot found nothing to do, and no limit stood in its
    // way. What it finds hangs on the lots and the limits alone, so a change of the queue
    // takes the number along.
    std::uint64_t settled_ = 0;
    // The lots that the next look asks, by their arrival, each once: those whose units or
    // exits have changed since the last one, and those it left with an exit asleep or short
    // of its claim. It would leave all others as they are. Rows of lots that have left
    // stay until there are more of them than lots.
    std::vector<std::uint64_t, detail::Live<std::uint64_t>> due_looks_;
    void ask_again(Lot& lot);
    void changed_queue() noexcept {
        settled_ += settled_ == book_revision_;
        lose();
    }
    // Stops have gone along with their trails, so many times. A look at the lots finds no more
    // to do than before, and what rests goes on resting.
    std::uint64_t pushes_ = 0;
    void stops_moved() noexcept {
        settled_ += settled_ == book_revision_;
        ++book_revision_;
        ++pushes_;
    }
    void changed_prices() noexcept {
        standing_.forget();
        changed_queue();
    }
    // An order has left, has moved behind the others or has another key.
    void changed_rows() noexcept {
        ++order_revision_;
        orders_by_name_.clear();
    }
    void changed_orders() noexcept {
        changed_prices();
        changed_rows();
    }
    // Without this order the bounds of the index may be others. One at any price counts too.
    bool may_bound(const Order& order) const;
    // The ticks that leave it alone, see Standing::levels.
    Band leaves_alone(const Order& order) const;
    // The tick from which on a price has to look at this level. Between two ticks a print exactly there can count for
    // the tick beside that of the level: a half goes up for a level and away from zero for a print.
    double index_tick(const Price& due, Side side, bool as_sent) const {
        const double tick = order_action::tick_index(due.level, market_.tick);
        if (!as_sent) return tick; // the level lies on it
        const double print = print_tick(due.level);
        return due.reached_above(side) ? std::min(tick, print) : std::max(tick, print);
    }
    void removing(const Order& order);
    void leave_index(const Order& order); // for one whose row stays, so nobody hears of it
    // Once removing() knows of an order, its row leaves the queue here, and its level with it.
    void erase_row(std::size_t slot) {
        standing_.lose(slot);
        state_.orders.erase(state_.orders.begin() + slot);
    }
    // The same for all from a slot on that `leaves` names.
    template<class Leaves>
    bool erase_orders(std::size_t slot, Leaves leaves);
    // Closes in the queue that can end with their lots, and so all of those at a price.
    // Without one, a round asks nothing about them.
    std::size_t closes_ = 0;
    // The trails that run in the queue, by their places. A price asks these alone. The list
    // follows from the orders, so a saved state goes without it.
    class Trails {
        static constexpr auto left = std::string::npos;
        struct Trail {
            Ticket place;
            // Where it was last found. Rows are only added at the back, so it can only have moved
            // to the front since then. `left`: it has left the queue or was sent anew.
            std::size_t row;
        };
        std::vector<Trail, detail::Live<Trail>> list_;
        // Those of them that have met their lots and seen no price since, ascending. Mostly none.
        std::vector<Ticket, detail::Live<Ticket>> new_;
        // Those whose stop has come into being or moved in the look that is on, and the closes that have woken
        // in it. That look goes from trail to trail, the one that began first ahead, and from each to the
        // closes of its lots.
        struct Moved {
            Ticket look;  // Order::began of the trail that it has come from
            Ticket began; // of this one
            Ticket place;
            bool operator<(const Moved& other) const {
                return std::tie(look, began, place) < std::tie(other.look, other.began, other.place);
            }
        };
        std::vector<Moved, detail::Live<Moved>> moved_;
        // Those that have seen a better price ahead of the turns there, while closes of their lots may sleep.
        std::vector<Ticket, detail::Live<Ticket>> better_;
        auto find(Ticket place) {
            return std::lower_bound(list_.begin(), list_.end(), place,
                                    [](const Trail& trail, Ticket other) { return trail.place < other; });
        }
    public:
        bool empty() const noexcept { return list_.empty(); }
        void add(Ticket place, std::size_t row) {
            const auto at = find(place);
            if (at != list_.end() && at->place == place) at->row = row; // it has come back
            else list_.insert(at, Trail{place, row});
        }
        void remove(Ticket place) {
            const auto at = find(place);
            assert(at != list_.end() && at->place == place);
            at->row = left;
            seen(place);
        }
        // It gets another place and stays in its row.
        void move(Ticket old, Ticket place, std::size_t row) {
            const bool waits = is_new(old);
            remove(old);
            add(place, row);
            if (waits) meets(place);
        }
        void meets(Ticket place) {
            const auto at = std::lower_bound(new_.begin(), new_.end(), place);
            if (at == new_.end() || *at != place) new_.insert(at, place);
        }
        bool is_new(Ticket place) const { return std::binary_search(new_.begin(), new_.end(), place); }
        void seen(Ticket place) {
            const auto at = std::lower_bound(new_.begin(), new_.end(), place);
            if (at != new_.end() && *at == place) new_.erase(at);
        }
        void all_seen() noexcept { new_.clear(); }
        const std::vector<Ticket, detail::Live<Ticket>>& unseen() const noexcept { return new_; }
        void unseen(const std::vector<Ticket, detail::Live<Ticket>>& places) { new_ = places; }
        // `sees` says of each whether it has seen a price now.
        template<class Sees> void each_new(Sees sees) {
            new_.erase(std::remove_if(new_.begin(), new_.end(), sees), new_.end());
        }
        void goes_back(Ticket look, const Order& order) { moved_.push_back({look, order.began, order.place}); }
        void sees_better(const Order& order) { better_.push_back(order.place); }
        bool any_moved() const noexcept { return !moved_.empty() || !better_.empty(); }
        // Has the look that is on woken this close, or moved the stop of this trail?
        bool has_moved(Ticket place) const {
            return std::any_of(moved_.begin(), moved_.end(), [place](const Moved& one) { return one.place == place; });
        }
        template<class Use> void each_better(Use use) {
            for (const auto place : better_) use(place);
            better_.clear();
        }
        // Each of those once, in the order of the look. It can have left since. `use` can move it.
        template<class Use> void each_moved(Use use) {
            std::sort(moved_.begin(), moved_.end());
            Ticket last = 0;
            for (const auto& row : moved_)
                if (std::exchange(last, row.place) != row.place) use(row.place);
            moved_.clear();
        }
        void clear() noexcept {
            list_.clear();
            new_.clear();
            moved_.clear();
            better_.clear();
        }
        template<class Use> void each(OrderQueue& orders, Use use) {
            list_.erase(std::remove_if(list_.begin(), list_.end(),
                                       [](const Trail& trail) { return trail.row == left; }), list_.end());
            assert(static_cast<std::ptrdiff_t>(list_.size())
                   == std::count_if(orders.begin(), orders.end(), [](const Order& order) { return order.trailing(); }));
            // As many rows as have left in front of one trail have mostly left in front of the next.
            std::size_t gone = 0;
            for (auto& trail : list_) {
                const auto stands = [&](std::size_t row) {
                    return row < orders.size() && orders[row].place == trail.place;
                };
                auto row = trail.row - std::min(trail.row, gone);
                if (!stands(row))
                    for (row = trail.row; row && !stands(row);) --row;
                assert(stands(row));
                gone = trail.row - row;
                trail.row = row;
                use(orders[row]);
            }
        }
    } trails_;
    // The prices of an order as they were sent, each where it counts.
    Price counts_from(const Price& sent, Side side) const {
        return has_grid() ? counts_on_grid(sent, side) : sent;
    }
    // The same with the words of the order. A close asks closing_price().
    Price counts_from(const Price& sent, Side side, const Instruction& terms, bool close) const {
        return terms.as_sent ? sent : close ? closing_price(sent, side) : counts_from(sent, side);
    }
    // Without a grid of either kind a price is what it is, to the last bit.
    bool has_grid() const noexcept { return market_.tick != 0 || market_.levels.tick != 0; }
    Price counts_on_grid(Price sent, Side side) const;
    Price close_on_grid(Price sent, Side side) const;
    // A close gets this side, and its price goes on the ticks there. A trail that runs is new then, unless
    // the price of a made bar that is shown here counts for it.
    void take_side(Order& close, Side side);
    // What a close on this side can take of these lots.
    Steps held_by(const Scope& scope, Side side) const;
    Steps held_by(const Order& close) const { return held_by(*close.close, close.side); }
    // Given a batch, only its own closes meet their lots. Most books hold no such close.
    void bind_closes(Round& round, std::optional<std::uint64_t> batch = std::nullopt) {
        if (closes_) meet_closes(round, batch);
    }
    void meet_closes(Round& round, std::optional<std::uint64_t> batch);
    // A close that waits for no lot ends at the turn that finds none of its own.
    void end_unmet(Round& round, Ahead& ahead);
    // Does Order::no_side say only what follows from the lots held? A Debug build asks at the end
    // of every round, and at the beginning of every calculation, where no round is on.
    bool sides_follow(const Round* round = nullptr) const;
    bool unbind(Order& close);
    void queue_again(Order order);
    void leave_rest(const Turn& due);
    // Asked only where a close stands or has been collected (closes_, Round::closes).
    void end_closes(Round& round, const Deal& deal);
    // Lists the closes of the queue by the lots that they name (Round::named). Not where their
    // tickets don't ascend, nor where a fill would still have to ask most of them.
    void name_closes(Round& round) const;
    // The rows of those that this fill can end by the list, in the order of the queue.
    Places named_closes(const Round& round, const Deal& deal);
    Places close_storage_; // the room of that list, empty between two fills
    // An order has got another ticket in its row, or has come back with an old one.
    void tickets_moved() noexcept;
    void index_orders();
    // An order without a level has its turn at the next price. A close has it once one of its
    // lots is held, or if none can come any more.
    bool turn_next(const Order& order) const;
    void draw_band(double price);
    // Gives the band an edge just before a level in ticks, or before the one that an order
    // waits for. The ticks that leave this order alone come back. None if it takes any price.
    void cut_band(bool up, double ticks);
    std::optional<Band> cut_band(const Price& due, Side side, bool as_sent = false);
    bool may_reach(double price) const;
    // Where the first order stands that can have a turn at this price, from the front or from
    // a slot on. None ahead of it can. With a start, one can have it there or at this price.
    std::size_t first_due(double price);
    std::size_t due_from(std::size_t slot, double price, std::optional<double> start = {}) const;
    std::optional<double> next_to_tick(double from, double to, double end, bool leaving = false) const;
    // Market::unseen for a way that falls, or one that rises: the raw price from which an order that stands
    // there counts on a grid.
    std::optional<double> unseen_level(bool falls) const;
    // A trail without a start: its best price so far is 0.
    bool runs_from_call(const TrailState& trail) const {
        return market_.zero_start_is_none && trail.start == 0;
    }
    // The same for a close that is a trail and has its side: does its start count as 0?
    bool runs_from_call(const Order& close) const;
    // Does the stop of a trail lie at its best price, where only a price beyond it trades?
    bool rides_best(double stop, double best) const {
        return !market_.trail_meets_at_best
            && order_action::tick_index(stop, market_.tick) == order_action::tick_index(best, market_.tick);
    }
    bool rides_best(const storage::Held<Leg>& legs, std::size_t leg, std::optional<double> best,
                    double stop) const {
        return best && rides_best(stop, *best) && legs[leg].kind == Price::Trail;
    }
    bool rides_best(const Order& order) const {
        if (!order.trailing()) return false;
        return order.terms.as_sent ? order.sent.limit == 0 : rides_best(order.price.limit, order.price.level);
    }
    // The best price of a trail that starts at this one. What it sees at its call is always a tick.
    double first_best(const Order& order, double reached, bool at_call) const;
    // An order that is a trail runs from this best price on, with its stop behind it.
    void trail_from(Order& order, double best) const;
    // The order in this slot starts at this price, which has reached its start: in this round, or at its call.
    void begin_trail(std::size_t slot, double price, const Round* round);
    // The same trail as it would stand behind that. Nothing happens.
    Order started(Order order, double price) const;
    // Does this trail start in the look behind the orders of this round, and not at its turn there?
    bool starts_behind(const Order& order, const Round& round) const;
    bool start_behind(Round& round); // all of them. True if there was one
    // The closes beside each trail whose start a single trade jumps over. True if one of them has woken.
    bool wake_at_starts(const Round& round);
    // A single trade has jumped over the start of this trail. Does its stop lie at the start as well? Then the
    // way to the trade has met it, wherever that stands (Market::trail_meets_at_best).
    bool met_at_start(const Order& order, const Round& round) const;
    // Had it a lot to close when the last one had come that `stood` names?
    bool had_lots(const Order& order, std::uint64_t stood) const;
    // Does the stop of a trail wait here that this price has only now moved to itself?
    bool trail_waits_here();
    // The tick on which the start of a trail counts, without Market::levels the start itself.
    double start_tick(const Order& order) const;
    // Does one of them wait for just this price to start, in a run whose way halts there?
    bool start_waits(double price) const;
    // The start to which one of them comes here for the first time. With `meets` it has been there now.
    std::optional<double> start_here(bool meets);
    std::optional<double> meet_start(); // see comes_to_start()
    bool at_its_start(const Order& order) const; // does the price here count as the start of this trail?
    double tick_count(double tick) const; // without Market::levels the price itself
    // A trail that has started sees a print, or all of them do that close a lot held now. Without a
    // round it is no print but a price of a way.
    bool follow(Order& order, double print);
    bool follow(const Round* round, double print);
    // Whose lots will have seen the price of this round, and whose count the next one.
    void held_lots_see(Round& round, bool made = false);
    // The stop of this trail has come into being or moved. See stops_to_back().
    void stop_moves(const Order& order) {
        if (market_.trail_meets_at_best && !order.terms.as_sent) trails_.goes_back(order.began, order);
    }
    // In a round the stops of trails wait for the end of the look around it. What a call, a cancel or a
    // cut has woken there gets its place at once, as an exit does.
    void give_places(bool in_round = false);
    bool may_have_margin() const noexcept {
        return standing_.margin || standing_.counted() != orders().size();
    }

    void count_held(Order& order) const {
        const Steps position = held();
        order.side = position > 0 ? Side::Sell : Side::Buy;
        order.steps = position > 0 ? position : -position;
    }
    bool keeps_nothing(const Order& call) const;
    bool keeps_in_last_cover(Steps steps);
    void erase_order(OrderQueue::iterator order) {
        removing(*order);
        erase_row(order - state_.orders.begin());
    }
    // The units that a call may still have. The limits of the run say it, for every caller alike.
    Steps left_to(const Instruction& terms) const;
    Steps reducible(const Instruction& terms) const { return reducible(terms, projected()); }
    Steps reducible(const Instruction& terms, Steps position) const {
        const Steps left = left_to(terms);
        return std::clamp(position, -left, left);
    }
    // A refused exit or close is kept with its legs and its plan, but without a row in work. So is
    // the account's own call on the lots: it takes its number, and its exits take their units like
    // any other close. Behind the limit they wait for a new look at the lot.
    bool refuses(const Instruction& terms) const { return left_to(terms) == 0; }
    // The same for an exit that stands on a lot. There a margin call's exit is bound like every other:
    // by a count that has come to its limit at once, not only when a look has found that limit reached.
    // A close that is an order asks binds_exit(), which leaves out the fill that has just brought it.
    Steps left_to_exits() const;
    // A close at a price that is an order waits for that look asleep. See Limits::binds_exit().
    bool binds_exit(bool of_fill) const;
    // Has a limit been reached that closes what is held? The look that makes that close can still be to come.
    bool limit_closes() const;
    bool sleeps_ = false; // one can be asleep, so a look has to ask
    // Without units it is no member of its group either.
    void put_to_sleep(Order& close) {
        close.terms.from = From::Asleep;
        sleeps_ = true;
        leave(close.terms.group, std::exchange(close.team, 0), close.joined);
    }
    void wake(Order& close); // in its row and at its place, and a member again
    // The look at the lots of this scope. A call for a close of one of them brings it, a cancel, a
    // better price of a trail there, and a fill that takes units from one. If no limit binds what
    // sleeps there any more, it wakes, and a new place is due (give_places()). True if one has woken.
    // One that wakes on the way has no jump ahead of it. `look`: from which trail it comes (Trails::Moved).
    // Any other look is on now, behind those of the trails.
    static constexpr Ticket now = std::numeric_limits<Ticket>::max();
    bool wake_closes(const Scope& at, Passage first_leg = Passage::Jump, Ticket look = now) {
        return sleeps_ && wake_sleepers(at, first_leg, look);
    }
    bool wake_sleepers(const Scope& at, Passage first_leg, Ticket look);
    // The close whose call has woken others takes its turn among them.
    void among_woken(const Order& called) {
        trails_.goes_back(now, called);
        give_places(/*in_round=*/true);
    }
    // The look at one lot, behind a cut there.
    void wake_at(const Lot& lot, Passage first_leg) {
        if (wake_closes({lot.id}, first_leg)) give_places(/*in_round=*/true);
    }
    // Behind a cancel it goes from lot to lot.
    void wake_everywhere() {
        if (!sleeps_) return;
        for (const auto& lot : lots()) wake_at(lot, Passage::Jump);
    }
    // Makes State::seen_at anew from the names, as the look-ups of the run have. `places`: so many the table has had.
    static void index_names(State& state, std::size_t places);
    // A number is no name of the table.
    void remember(const Name& id) { if (!id.number()) remember_letters(id); }
    void remember_letters(const Name& id);
    // The same for the id of a held lot (Lot::seen). The table has had it since the lot opened, so
    // nobody looks for it. Only the question is left whether the table grows.
    void remember_held(const Name& id, bool seen) {
        if (!seen) remember(id);
        else if (!id.number()) state_.seen_at.lookup(state_);
    }
    Price trigger(Price price, Side side, const Instruction& terms) const;
    void reset_book();
    // Does the projected book show the lots as they are? Without rows the sum says so.
    bool shows_lots() const {
        const auto& book = state_.book;
        return book.pool() ? common_.count == lots().size() && book.size() == common_.count
                           : projected() == held();
    }
    Steps waiting() const;
    std::uint64_t newest_batch(const Order* trades = nullptr) const;
    void look_with_position(double price, Steps position);
    // `trades`: the order within whose fill the account has looked.
    void update(const Due& due, Steps direction, const Order* trades = nullptr);
    bool calls_wait() const;
    std::optional<Order> call_for(const Due& due, Steps direction) const;
    bool finds_call(const Due& due, Steps position) const;
    void name_call(Order& call);
    void issue_waiting_call();
    void booked(const Booked& lot, const Order& trades);
    // Collects all that the account has waiting, before its first fill can send another.
    void take_call(Round& round, const Eligible& eligible = {}) {
        if (may_have_margin()) collect_call(round, eligible);
    }
    void collect_call(Round& round, const Eligible& eligible);
    void keep_cover(Cover&& next, Covers::iterator old);
    void end_cover(Ticket place);
    // The exits of a lot it takes from sleep until the next look, if they were called before the
    // ticket `sleeps`. With 0 none does. Behind a close (`closes`) an exit at a price sleeps in any case.
    static constexpr Ticket any_call = std::numeric_limits<Ticket>::max();
    void play(const Order& order, Side side, Steps steps, Ticket owner = 0, Ticket sleeps = any_call);
    // When a call came. One that corrects an order without another size takes no ticket.
    struct CallTime {
        Ticket ticket;         // its own, or the last one given before it
        std::size_t again = 0; // it has taken the place of this one of earlier_, counted from 1

        Ticket next() const { return ticket + (again ? 1 : 0); } // whoever has a lower ticket came before it
        bool operator==(const CallTime& other) const { return ticket == other.ticket && again == other.again; }
        bool operator<(const CallTime& other) const {
            return std::tie(ticket, again) < std::tie(other.ticket, other.again);
        }
    };
    // A call with an order, or with an exit on a lot.
    struct CallRow {
        CallTime at;
        Order* order = nullptr;
        const Order* first = nullptr; // the order at market that this one has corrected
        bool gone = false;            // one of earlier_, or of those that a round has kept
        const Lot* lot = nullptr;
        const Exit* exit = nullptr;
        Steps steps = 0; // of the exit

        const Instruction& terms() const { return order ? order->terms : exit->terms; }
    };
    std::vector<CallRow, detail::Live<CallRow>> orders_called();
    template<class Each> void each_called(const Each& each, bool spent = false);
    // What its order plays at market: all its units, or the difference to the one that it has corrected.
    static std::pair<Side, Steps> as_played(const CallRow& call);
    // The ticket of its call. All calls have their order by these, also one that has taken a turn behind younger ones.
    static Ticket called_at(const Order& order) { return order.began ? order.began : order.place; }
    // That of the first call of its id, if this calculation has called that more than once.
    Ticket first_called(const Order& order) const;
    // With the units of the one that it has corrected an order has the turn of that one, with others one behind the
    // calls between them. Has a new size changed that?
    static bool takes_turn(const CallRow& call);
    // Has this close of each lot by itself been called twice? The first call has taken all that was there, and that
    // stays in the book. So it has no units on this lot, though no later one stands there and the calls ahead leave
    // some.
    static bool called_twice(const Lot& lot, Ticket close);
    void goes_behind(Order& order);
    // Does an order of the account wait? It has put the exits of the script to sleep.
    bool account_waits() const;
    // Does a close wait that closes each lot by itself?
    bool closes_wait() const;
    // An order that goes by a number has traded while closes_wait(), or while exits stand beside a call at market, or
    // it has given another one a new turn (takes_turn). All that waits is called once more, in the order of the calls,
    // against the lots that are held now. An entry closes what stands against it there: `follow` gives it its size
    // at such a position. Without it the orders have their sizes already. Each exit gets the units that are left
    // for it, also on a lot that such an order has opened, and one at a price sleeps where a later call takes that lot.
    // Where a call gets a new turn, what was called behind it gets one behind that. `twice`: the closes that were
    // called twice.
    void call_again(const detail::Borrowed<void(const CallRow&, Steps)>& follow = {},
                    const detail::Borrowed<bool(Ticket)>& twice = {});
    // Such an order has closed the last lot ahead of the turn of a close of all lots. That one takes what the next such
    // order opens before it. At its turn it ends if there is nothing, like one that is called without a lot. An exit
    // for all lots stands in the same way, up to the turn of an order of the script or the end of the round.
    // Asked at every price, and mostly there is no call at all.
    bool closes_idle() const { return !state_.cover.empty() && calls_idle(); }
    bool calls_idle() const;
    // `turn`: the order that has its turn in the round that is on, null where the round is over.
    void end_idle_closes(const Order* turn);
    void sleep_exits(Lot& lot, Ticket before = any_call, bool closes = true);
    Ticket join(const Group& group, Ticket place);
    void leave(const Group& group, Ticket team, Ticket number);
    void free_name(const Group& group, Ticket team); // unless the group still has a member
    void lose_name(const Group& group);
    OrderQueue::iterator previous(Ticket ticket);
    Outcomes submit_at(Quote&& next, Address target, Ticket continuing, OrderQueue::iterator old, bool same_member);
    std::size_t row_of(Ticket ticket) const; // the number of orders without one
    void displace(OrderQueue::iterator old, Ticket continuing, Outcomes& result);
    static bool member(Address target, const Order& old, const Order& next);
    Outcome reserve_cover(Cover&& next, Ticket ticket);
    std::optional<Ticket> own_exit(const Cover& call, const Lot& lot, Ticket replaced = 0) const;
    bool as_called(const Lot& lot, const Exit& called, const Cover& cover, Steps room) const;
    bool as_called(const Cover& cover, Steps room) const;
    // The exits of this call go to its prices. Until now each stands as_called() by the call
    // that had the number `before`.
    Outcome::What move_exits(const Cover& call, Ticket before);
    bool act(const Group& group, Ticket team, const Turn* filled, Round* round,
             Withdrawals* withdrawals = nullptr, const Affected& affected = {});
    struct RankedLot {
        std::size_t index, place = 0, before = 0; // before: ids of its place ahead of it
        bool operator<(const RankedLot& other) const {
            return std::tie(place, before, index) < std::tie(other.place, other.before, other.index);
        }
    };
    // How a call for all lots goes through them: by the place of each lot's id in the table of
    // State::seen, the lowest first. In one place the youngest id goes first, unless its tree has
    // an order of its own. Lots of one id go as they opened. An id that is a number has no place
    // in the table: such lots go as they opened.
    storage::Rows<RankedLot> ranked(const Scope& scope);
    // Those of the list. A lot has the same place among them as among all. It is off the
    // list from here on, until something happens to it again.
    storage::Rows<RankedLot> due_lots();
    RankedLot rank_of(std::size_t index);
    void put_in_order(storage::Rows<RankedLot>& rows);
    Outcome::What attach(Lot& lot, const Cover& cover, Round& round, bool birth, Ticket replace = 0,
                         std::optional<Steps> plan = {});
    // `ahead`: an order that has just cut the lot. An exit of another batch still has its turn,
    // and its own play stands in the projected book.
    Outcome::What review(Lot& lot, Round& round, double at, Ticket target = 0,
                         const Cover* terms = nullptr, bool birth = false, const Order* ahead = nullptr);
    Outcome::What make(Lot& lot, Exit& exit, Round& round, double at, Steps wanted, Steps units,
                       Ticket target, const Cover* terms);
    // A start is compared with the very price the trail is given, to the last bit. The tick counts only
    // at the exit's own call or birth, whose price comes along, while the halt at the start is ahead.
    std::optional<double> next_best(const Lot& lot, const TrailState& trail, double print,
                                    std::optional<double> call = std::nullopt) const;
    std::size_t resolve(const Lot& lot, const storage::Held<Leg>& legs, const Market& market,
                        double chart, PriceSteps grid, TrailState& trail, double& reached,
                        Steps wanted, Ticket& tail, std::optional<double> now,
                        std::array<Working, 2>& work) const;
    void release_start(Ticket cover, const TrailState& old, Ticket kept = 0);
    // A better price takes the stop of a trail along. In a lot whose exits a look would leave as
    // they are, the stop is written where it stands, with the next place. False: nothing has
    // changed yet, and the exit has to be made anew.
    struct Pushed;
    bool in_place_ = true; // off: it is always made anew
    bool push(const Lot& lot, Exit& exit, double best, Pushed& pushed);
    // The same for all trails that this print moves, in one walk, and the band goes along.
    // False: the rest of them still has to move.
    bool push_trails(double print);
    // What builds with assertions ask of an exit whose stop went along: do its legs give the
    // same levels?
    bool as_resolved(const Lot& lot, const Exit& exit) const;
    // The trails that look at one price, in the order of their places. Each halt leaves
    // its list to the next one: a bar can halt at the start of every trail.
    struct TrailPosition {
        Ticket place;
        std::size_t lot, exit;
        Ticket number;
        bool operator<(const TrailPosition& other) const { return place < other.place; }
    };
    using TrailRows = std::vector<TrailPosition, detail::Live<TrailPosition>>;
    TrailRows trail_rows_;
    bool advance(Lot& lot, Exit& exit, Round& round, double print);
    // At a halt that a start has made, every trail that looks there sees the tick, also
    // at a print. Only the pass after the second round shows the chart's own price, at an
    // extreme only one that goes farther than the start.
    bool trails(Round& round, std::size_t first = 0, std::optional<double> tick = std::nullopt);
    // With `waits` what has been run past unseen still has its turn to come.
    void begin_tick(double price, bool waits = false);
    bool arm_limit(Order&, double price);
    // A stop is met in this round, and what follows from it where prices count on Market::levels: the price of
    // the place (Way::crossed), and whether the limit behind the stop is good there. While the round lasts, such
    // a limit counts from the raw price of its stop.
    void meet_stop(Order&, Round&);
    double limit_at_stop(const Order&, const Round&) const;
    void limits_wait(const Round&);
    void name_price(const Order&, const Round&);
    // With `started` only a trail that has its best price already.
    bool start_at(double tick, bool started = false) const;
    std::optional<double> stands(double tick, std::size_t first, bool started = false);
    void made_here(Round&, Fills&, const AtTurn& = as_placed, const Eligible& = {});
    void drain(Round&, Fills&, const AtTurn&, const Eligible& = {});
    void take_run_past(Round&, Fills&, const AtTurn&, const Eligible&);
    void pass_start(Round&, Fills&, const AtTurn&, const Eligible&);
    void second(Round&, Fills&, const AtTurn& = as_placed, const Eligible& = {});
    bool fills_and_trails(Round&, Fills&, const AtTurn& = as_placed, const Eligible& = {});
    bool steps(Round&, Fills&, const AtTurn& = as_placed, const Eligible& = {});
    // In a round that can hold what the account has sent on the way.
    void arrive(Round&, double price, Visit visit, const PriceLeg& leg, Fills& fills, const AtTurn&,
                const Eligible&);
    // On the way to this price, not farther than `to`, the account looks at the starts of the trails that a host
    // has sent beside a script. The start of an exit there brings a look for both.
    void pass_starts(Round&, double price, double to, const Eligible&);
    // `first`: the first price at which something is met on the rest of this leg, or its end.
    Fills halt(double price, Visit visit, const PriceLeg& leg, const AtTurn&, const Eligible&,
               std::optional<std::uint64_t> announced, double first);
    Fills between(double price, PriceLeg* leg, const AtTurn&, const Eligible&, std::optional<double> onward = {},
                  bool counted = false); // see Round::counted
    // The whole way to this price and the halt there, if nobody has a turn on it and no trail
    // starts: the trails follow a better price, and the account looks. False: it has to be walked.
    bool pass(double price, Visit visit, const PriceLeg& leg);
    // What builds with assertions ask where a walk is left out: nobody has a turn on this way,
    // or in another round at this price.
    bool nothing_due(double price, Visit visit, const PriceLeg& leg);
    bool nothing_due(double price);
    // The end of a live leg: no second round follows it. What the leg has run past unseen has its turn
    // here, and behind that each stop of a trail that the price has moved to itself.
    Fills leave_leg(const PriceLeg& leg, const AtTurn&, const Eligible&);
    void closing_look();
    Fills on_close(const AtTurn&, const Eligible&, bool only_markets);
    Fills immediate(const AtTurn&, const Eligible&);
    Due open(const Order& order, const Deal& deal, Round& round);
    const Account* payer() const { return money_ ? money_->payer() : nullptr; }
    bool funded(const Order& order, double price) const;
    bool too_high(const Order& order, double price, bool at_print) const;
    Deal::Refusal refusal(const Order& order, double price, bool at_print) const;
    void offer(Turn&, Round&, Fills&, const AtTurn&, std::size_t pending);
    void publish(Fills&, const Fill&);
    Fill fill(const Turn& due, Round& round, double raw, double price, const Preferred&,
              const Affected& = {});
    // Asks `use` for the places of a scope's lots, one behind the other, until it answers
    // false. Without a scope nobody knows them, and the answer is false.
    template<class Use>
    bool named_lots(const Scope* scope, const Use& use) const {
        if (scope) each_lot(*scope, [&](std::size_t place, const Lot&) { return use(place); });
        return scope != nullptr;
    }
    // What trade_turn() hands over: an exit, a refusal, and the exits and calls of the lots it takes.
    bool leave_lot(const Turn& due, Round& round, Fill* told);
    void refuse_turn(Deal& deal, const Turn& due, Round& round, const Affected&);
    void end_exits(Lot& lot, bool before);
    // Can an order that was called before this ticket still open a lot of the scope?
    bool carried(const Scope& scope, Ticket before) const;
    void cut_exits(Lot& lot, const Instruction& terms);
    void end_general_call(const Order& order);
    void tell_arms(Fill& told) const;
    // An empty lot is about to leave the book.
    void lot_leaves(const Lot& lot) {
        for (const auto& exit : lot.exits) exit_gone(exit);
        exits_ -= lot.exits.size();
        if (lot.takers) state_.forget(lot);
    }
    // `gone` empty lots stand among others. The trade has emptied `emptied` of them, from the
    // place `front` to the place `back`.
    void close_up(std::size_t gone, std::size_t emptied, std::size_t front, std::size_t back);
    // The turn's trade, start to end. `told` also gets what only a Fill keeps.
    void trade_turn(Deal& deal, const Turn& due, Round& round, double raw, double price,
                    const Preferred&, const Affected&, const Scope* scope, Fill* told = nullptr);
    // Hands on each price of this exit that is due here, with its order: the limits,
    // the others, or all of them. It only asks and leaves no trace.
    template<class Record>
    void due_prices(const Lot& lot, const Exit& exit, const Round& round, std::optional<bool> limits,
                    const Eligible&, Record record) const;
    // A trail that runs from the call leaves its name to a fixed stop that the price of the call has passed
    // already: if the next price still reaches that one, the trade is the fixed stop's (recorded).
    bool leaves_name(const TrailState& trail, const Working& fixed, Side side, double price) const {
        return !round_ && market_.trail_meets_at_best && fixed.level && runs_from_call(trail)
            && Price{Price::Stop, *fixed.level}.reached(side, price, market_.tick);
    }
    std::size_t named_leg(const Lot& lot, const Exit& exit, const Working& price, double here);
    // The exit gets a turn at this price, with this order.
    void collect_price(const Lot& lot, const Exit& exit, const Working& price, Order&& order, Round& round);
    void collect(const Lot& lot, const Exit& exit, Round& round, bool limits, const Eligible& = {});
    void collect_anew(Round& round);
    inline void trade(Round&, Fills&, const AtTurn&, const Eligible& = {});
    // What trails do behind the first round of a price, with the rounds that they bring.
    void trade_trails(Round&, std::size_t first, Fills&, const AtTurn&, const Eligible&);
    // The first lot whose exits the trails have to look at next.
    std::size_t rounds(Round&, Fills&, const AtTurn& = as_placed, const Eligible& = {});
    // The turns of the orders in short rows. `traded` gets a batch that has traded and has yet
    // to end, where something else stands now that can belong to it.
    void trade_rows(Round&, Fills&, const AtTurn&, const Eligible&, std::optional<std::uint64_t>& traded);
    // The turns of all others, batch by batch. `traded` is the first and has begun.
    std::size_t trade_batches(Round&, Fills&, const AtTurn&, const Eligible&,
                              const std::optional<std::uint64_t>& traded);
};

// The whole steps of a size, by its shortest decimal digits. The count has 64 bits
// with a sign and comes back at the other end: 2^64 steps count as 0.
inline Steps step_count(double units, const order_action::SizeStep& step) noexcept {
    if (!std::isfinite(units) || !(step > 0) || !std::isfinite(step)) return 0;
    const order_action::SizeDecimal size(std::abs(units));
    const auto& grid = step.decimal();
    auto digits = size.digits;
    for (int p = size.power; p < grid.power; ++p) digits /= 10;
    std::uint64_t count = digits / grid.digits, rest = digits % grid.digits;
    for (int p = grid.power; p < size.power; ++p) {
        rest *= 10;
        count = count * 10 + rest / grid.digits;
        rest %= grid.digits;
    }
    return static_cast<Steps>(units < 0 ? 0 - count : count);
}

} // namespace pineforge::order_machine
