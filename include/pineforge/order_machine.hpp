#pragma once

#include <pineforge/order_action.hpp>
#include <pineforge/execution.hpp>
#include <pineforge/execution_reverse_to.hpp>
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/price_grid.hpp>
#include <pineforge/quantity_intent.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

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
    std::size_t selection_bytes = 0;
    std::size_t stage_bytes = 0;
    std::size_t ledger_bytes = 0;
    std::size_t closes = 0;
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
    template<class> friend class Rows;
    template<class> friend class NameRows;
    friend struct NameReads;
    bool resident(std::uint64_t offset, std::size_t bytes) const noexcept {
        return offset <= resident_prefix() && bytes <= resident_prefix() - offset;
    }
public:
    explicit Pool(std::size_t bytes, detail::Store id = detail::Store::orders)
        : limit_(bytes), id_(id) { file_.bound_cache(); }
    void configure(std::size_t bytes, detail::Store id = detail::Store::orders) {
        if (end_ || held_ || file_.opened()) throw std::logic_error("order cache changed after use");
        limit_ = bytes;
        id_ = id;
    }
    // Once all ranges have expired, reuse the prefix and file from byte zero.
    void rewind() noexcept { end_ = written_ = line_end_ = 0; }
    void set_scratch(const std::string& directory, const ScratchIoPolicy& io) {
        file_.set_directory(directory);
        file_.set_scratch_io_policy(io);
    }
    Usage usage() const noexcept { return {held_, file_.opened()}; }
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
        }
        end_ = end;
        return offset;
    }
    void write(std::uint64_t offset, const void* data, std::size_t bytes) {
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
    void read(std::uint64_t offset, void* data, std::size_t bytes) const {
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
    void copy(std::uint64_t to, std::uint64_t from, std::size_t bytes) {
        // An earlier copy can have kept several rows as one record. Writing
        // one of them since then leaves that record out of date.
        if (names_) line_end_ = 0;
        std::array<unsigned char, 4096> block;
        for (std::size_t i = 0; i < bytes;) {
            const auto n = std::min(block.size(), bytes - i);
            read(from + i, block.data(), n);
            write(to + i, block.data(), n);
            i += n;
        }
    }
    Text save(std::string_view value) {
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
    std::size_t limit_;
    detail::Store id_;
    detail::StoreLease lease_;
    bool shared_ = false;
    bool names_ = false;
    std::uint64_t end_ = 0;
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

template<class T>
class Rows {
    template<class> friend class Index;
    bool resident() const noexcept { return pool_->resident(rows_.offset, rows_.count * sizeof(T)); }
public:
    using const_iterator = Reader<Rows, T>;
    explicit Rows(Shared pool) : pool_(std::move(pool)) {}
    Rows(const Rows& other) : Rows(other.pool_) {
        reserve(other.size());
        pool_->copy(rows_.offset, other.rows_.offset, other.size() * sizeof(T));
        rows_.count = other.size();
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
        auto slots = rows_;
        if (size() == capacity()) {
            slots.append(*pool_, T{});
            while (slots.count < slots.capacity) slots.append(*pool_, T{});
            slots.count = size();
            rows_ = slots;
            return {};
        }
        slots.count = capacity();
        return slots.get(*pool_, size());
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
    Range<T> rows_;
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
    Rows<Slot> slots_;
    // Keep the old range for the next rebuild. Its count stays zero so a
    // copy of the index never copies or shares writable workspace.
    Rows<Slot> spare_{slots_.pool()};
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
        Rows<Slot> next(pool());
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
    bool put(Key key, const T& value, bool replace) {
        if (slots_.empty()) slots_.resize(8);
        if (size_ + deleted_ >= slots_.size() - slots_.size() / 4) rebuild();
        const auto h = hash(key);
        auto [i, slot] = locate(key, h);
        if (slot.status == Slot::Used) {
            if (replace) {
                slot.value = value;
                slots_.set(i, slot);
            }
            return false;
        }
        slots_.set(i, {h, Slot::Used, value, key.number, key.part, pool()->save(key.name)});
        if (slot.status == Slot::Deleted) --deleted_;
        ++size_;
        return true;
    }
    void remove(std::size_t i, Slot slot) {
        slot.status = Slot::Deleted;
        slots_.set(i, slot);
        ++deleted_;
        --size_;
    }
public:
    explicit Index(Shared pool) : slots_(std::move(pool)) {}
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
    template<class Predicate> bool any_value(Predicate matches) const {
        for (const auto& slot : slots_)
            if (slot.status == Slot::Used && matches(slot.value)) return true;
        return false;
    }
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
    bool insert(Key key, const T& value = T{}) { return put(key, value, false); }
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
// shows stays when another is written over.
template<class T>
class Held {
    std::array<T, 2> near_{};
    std::size_t count_ = 0; // of near_, while there is no list
    std::shared_ptr<std::vector<T>> list_;

    std::vector<T>& own_list() {
        if (list_.use_count() != 1) list_ = std::make_shared<std::vector<T>>(*list_);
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
    Held(std::vector<T> values) {
        if (values.size() > near_.size()) list_ = std::make_shared<std::vector<T>>(std::move(values));
        else assign(values.data(), values.data() + values.size());
    }
    std::size_t size() const { return list_ ? list_->size() : count_; }
    bool empty() const { return !size(); }
    std::size_t listed() const { return list_ ? list_->size() : 0; } // rows outside the order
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
        if (!list_) list_ = std::make_shared<std::vector<T>>(begin(), end());
        own_list().push_back(value);
    }
    void assign(const T* first, const T* last) {
        const auto count = static_cast<std::size_t>(last - first);
        if (count > near_.size()) {
            list_ = std::make_shared<std::vector<T>>(first, last);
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

// The default of the run parameter max_unfilled_orders: the most working
// orders and standing exit instructions at once. A working order leaves the
// book when it trades, is cancelled or is replaced, so none of them has filled
// any part. A change of the default moves only this constant.
inline constexpr std::uint64_t kDefaultMaxUnfilledOrders = 100000;

inline bool whole_price_count(double x) {
    return std::isfinite(x) && x >= 1 && x == std::round(x);
}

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

// One count less another, held inside what the book can count.
inline Steps difference(Steps count, Steps other) noexcept {
    constexpr Steps most = std::numeric_limits<Steps>::max();
    if (other < 0) return count > most + other ? most : count - other;
    return count < other - most ? -most : count - other;
}

// Spend whole steps. Rounding to the reporting unit happens only when
// publishing the corresponding quantity.
inline double book_units(double count, const order_action::SizeStep& step) noexcept {
    return order_action::step_units(count, step);
}

// Rule 18: cut the shortest decimal magnitude before rebuilding its units.
inline OrderSize whole_step_size(double units, const order_action::SizeStep& step) noexcept {
    if (!(units >= step) || !std::isfinite(units)) return {0, 0};
    // A count beyond the integer book still has a reportable size. If even
    // the double count overflows, a step cannot change the input magnitude.
    double overflow = std::numeric_limits<double>::infinity();
    using order_action::SizeDecimal;
    const auto steps = SizeDecimal(units).whole<Steps>(step.decimal(), &overflow);
    if (!steps) {
        const double held = std::isfinite(overflow) ? order_action::step_units(overflow, step) : units;
        return held == 0 ? OrderSize{0, 0} : OrderSize{held, std::nullopt};
    }
    const double held = book_units(*steps, step);
    return {held, held ? *steps : 0};
}

struct Price {
    enum Kind { Market, Stop, Limit, StopLimit, Trail } kind = Market;
    double level = 0;
    double limit = 0; // StopLimit: level arms the order, limit prices it

    bool reached_above(Side side) const {
        return (side == Side::Buy) == (kind == Stop || kind == StopLimit);
    }
    // Always true for a market order. Other levels compare in whole ticks.
    bool reached(Side side, double price, double tick) const;
};

// Keep the whole counts when the symbol supplies them.
struct PriceSteps {
    double unit = 0;
    double move = 0;
    double scale = 0;

    internal::PriceGrid grid(double tick) const noexcept {
        return {tick, unit, move, scale};
    }
};

struct RunGrid {
    double tick;
    double step;
    PriceSteps prices;
};

// A pair specifies the tick by division. Otherwise keep the tick's exact spelling.
inline RunGrid fill_run_grid(double tick, double step, double scale = 0, double move = 0) noexcept {
    if (!(step > 0) || !std::isfinite(step)) step = order_action::quantity_unit;
    if (whole_price_count(scale) && whole_price_count(move))
        return {move / scale, step, {1.0 / scale, move, scale}};
    if (tick == 0.0) return {tick, step, {}};
    // An invalid tick falls back to SymInfo's default minimum of one cent.
    if (tick < 0 || !std::isfinite(tick)) tick = 0.01;
    else if (whole_price_count(move)) {
        // The move counts price steps in the supplied tick.
        const double inferred = move / tick;
        if (std::isfinite(inferred)) return {tick, step, {tick / move, move, inferred}};
    }
    const double unit = whole_price_count(scale) && whole_price_count(tick * scale) ? 1.0 / scale : 0;
    const auto counts = internal::PriceGrid{tick, unit}.counts();
    return {tick, step, {unit, counts.move, counts.scale}};
}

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

// Market orders keep their name but belong to no group.
struct Group {
    enum Kind { None, Cancel, Reduce } kind = None;
    std::string name;

    bool operator==(const Group& other) const {
        return kind == other.kind && (kind == None || name == other.name);
    }
};

// ThisPoint permits execution at the current point.
enum class From { NextPoint, ThisPoint };

// The order key and the id of any lot opened by the fill can differ.
struct Instruction {
    std::string key, lot_id;
    From from = From::NextPoint;
    Group group = {};
    std::optional<double> highest = {}; // maximum fill price on either side
    bool exceeds_limit(double booked) const noexcept { return highest && booked > *highest; }
};

namespace storage {
struct SavedTerms {
    Text key, lot, group;
    From from;
    Group::Kind kind;
    std::optional<double> highest;

    static SavedTerms save(Pool& pool, const Instruction& terms) {
        if (auto* work = order_action::TradeWork::active) work->texts += 3;
        return {pool.save(terms.key), pool.save(terms.lot_id), pool.save(terms.group.name),
                terms.from, terms.group.kind, terms.highest};
    }
    Instruction read(const Pool& pool) const {
        return {pool.load(key), pool.load(lot), from, {kind, pool.load(group)}, highest};
    }
};
} // namespace storage

// The account's own margin call is the one instruction without a key.
// Every script call reaches the machine with an id.
inline bool is_account_call(const Instruction& terms) { return terms.key.empty(); }

// Whose lots an order takes first. An empty id means all.
struct Scope {
    std::string id;
    bool includes(const std::string& lot_id) const { return id.empty() || id == lot_id; }
};

struct Leg {
    Price::Kind kind = Price::Stop; // Market: a close on every lot of its scope
    // A nonfinite distance has no level. The reservation stores it as NaN.
    // A price of the same kind takes precedence. An unpriced limit is
    // met at once; an unpriced stop or trail distance is never met.
    // A trail with no absolute threshold starts on its first print.
    double level = 0; // Trail: activation on the winning side
    bool from_opening = false; // level is a distance from the lot's opening price
    double offset = 0; // Trail: distance behind the best price; NaN leaves the stop unpriced
    Ticket client_terms = 0; // Equal numbers identify equal terms for the client.

    bool implicit_trail() const { return kind == Price::Trail && !from_opening && std::isnan(level); }
};

struct Cover {
    Instruction terms;
    Scope scope;
    QuantityIntent wish;
    storage::Held<Leg> legs; // keep distances for lots that have yet to open
    // Waiting survives a flat position so a pending opening gets its exit.
    // Covering ends there or the next holding would inherit an old exit.
    bool waiting = false;
    Ticket number = 0; // shared by all lots; a margin call's cover has the place of its order
    Ticket sender = 0; // all calls from one script share the default sender
};

struct Trigger : Price { double offset = 0; };

struct TrailState {
    std::optional<double> price, distance; // absolute and relative activation
    double start = 0, offset = 0; // the start stands on its tick
    std::optional<double> best;
    Ticket place = 0; // no place without a claim
    // This mark belongs to a place among like starts of the same cover.
    enum class Halt { Pending, Visited };
    Halt halt = Halt::Pending;

    bool waiting_for_print() const { return place && !price && !distance && !best; }
    bool pending() const { return place && halt == Halt::Pending; }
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
    // Index in State::seen at the first priced grant, or no entry name.
    std::size_t entry = std::string::npos;
};

struct Exit {
    // A lot may have two reservations of the same key under different scopes.
    Ticket number = 0;
    Instruction terms;
    Steps plan = 0; // before the sender's earlier claims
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
    Ticket sender = 0;
};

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
    std::string id;
    Steps steps = 0; // signed balance: what the lot adds to the position
    Steps size = 0;  // original magnitude, the basis for a share
    double opened_at = 0; // the price a distance counts from
    std::vector<Exit> exits;
    // Reservations still standing until the next look at this lot.
    storage::Slice<Ticket> spent = {};
    bool below = false; // an order of units below zero opened it

    Side side() const { return lot_side(steps, below); }
    // Units on the lot's own side.
    Steps units() const { return along(side(), steps); }

    bool spent_exit(Ticket exit) const {
        return std::find(spent.begin(), spent.end(), exit) != spent.end();
    }
};

// The name by which a call finds a lot, and a lot the calls that are meant for it.
inline const std::string& name_of(const Lot& lot) { return lot.id; }
inline const std::string& name_of(const Cover& call) { return call.scope.id; }

// The rows of a list that carry one name, in the order of the list. The table comes
// from the list alone and is never saved. It takes up new rows at the next question,
// and whoever takes a row out of the list clears it.
template<class Row>
class RowsByName {
    static constexpr std::size_t none = std::string::npos;
    std::vector<std::size_t, detail::Live<std::size_t>> last_; // by the hash of a name, its last row
    std::vector<std::size_t, detail::Live<std::size_t>> next_; // of the same name; behind the last row comes the first
    std::size_t in_vain_ = 0; // rows of other names gone over since the table was cleared

    std::size_t last_row(const std::vector<Row>& rows, const std::string& name);
public:
    void clear() noexcept {
        last_.clear();
        next_.clear();
        in_vain_ = 0;
    }
    // An answer of false ends the walk.
    template<class Use>
    void each(const std::vector<Row>& rows, const std::string& name, Use use) {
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
        for (auto row = next_[last];; row = next_[row]) {
            order_action::count_work(&order_action::TradeWork::asked);
            if (!use(row) || row == last) return;
        }
    }
};

template<class Sink, class Claim>
void hash_claim_sender(Sink& f, const Claim& claim) {
    if (!claim.sender) return;
    f.s("claim-sender/v1");
    f.u(claim.number);
    f.u(claim.sender);
}

// A named working price can only name its own lot, even after the
// workspace that held the table of names has gone.
template<class Sink>
void hash_price_history(Sink& f, const Lot& lot, const Exit& exit, const Working& work) {
    if (!work.reservation) return;
    const auto grant = [&](const Grant& value) {
        f.b(value.level.has_value());
        if (value.level) f.d(*value.level);
        f.i(value.units);
        f.u(value.client_terms);
        f.d(value.limit);
    };
    // An indirect replacement has no last call to keep a later reduction in place.
    if (!(work.last_call == work.reservation)) {
        f.s("last-call/v1");
        f.b(work.last_call.has_value());
        if (work.last_call) grant(*work.last_call);
    }
    const auto entry = work.entry == std::string::npos
        ? std::string_view{} : std::string_view{lot.id};
    if (entry != std::string_view{exit.scope.id}) {
        f.s("price-entry/v1");
        f.b(work.entry != std::string::npos);
        if (work.entry != std::string::npos) f.s(lot.id);
    }
    if (!(*work.reservation == Grant{work.level, work.steps, work.client_terms})) {
        f.s("price-record/v1");
        grant(*work.reservation);
    }
    // A retained price can outlive the leg that supplied its text.
    if (work.level && work.steps && (work.leg >= exit.legs.size()
        || work.client_terms != exit.legs[work.leg].client_terms)) {
        f.s("price-text/v1");
        f.u(work.client_terms);
    }
}

struct BookLot {
    std::string id;
    Steps steps = 0;
    Ticket lot = 0; // zero for a projected opening
    bool below = false;
};

// A restored book can hold both sides, even when the net is zero.
struct LotBalance {
    Steps net = 0;
    std::size_t buys = 0, sells = 0;
    void add(Steps steps, bool below = false) {
        net += steps;
        if (steps) ++(lot_side(steps, below) == Side::Buy ? buys : sells);
    }
    void remove(Steps steps, bool below = false) {
        net -= steps;
        if (steps) --(lot_side(steps, below) == Side::Buy ? buys : sells);
    }
    std::size_t against(Side side) const { return side == Side::Buy ? sells : buys; }
    std::size_t live() const { return buys + sells; }
};

class ProjectedBook {
    friend class Machine;
    struct Row {
        storage::Text id;
        Steps steps;
        Ticket lot;
        std::size_t room;
        bool below;
        Side side() const { return lot_side(steps, below); }
    };
    storage::Rows<Row> rows_{storage::make_pool(CacheDefaults::default_order_pool_bytes)};
    LotBalance balance_;
public:
    ProjectedBook() = default;
    // Each slot owns writable name bytes. A restored copy must not
    // overwrite the original book's names when either reuses a slot.
    ProjectedBook(const ProjectedBook& other) : rows_(other.rows_), balance_(other.balance_) {
        for (std::size_t i = 0; i < size(); ++i) {
            auto row = rows_[i];
            const auto offset = pool()->allocate(row.id.size);
            pool()->copy(offset, row.id.offset, row.id.size);
            row.id.offset = offset;
            row.room = row.id.size;
            rows_.set(i, row);
        }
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
    std::size_t size() const { return rows_.size(); }
    bool empty() const { return rows_.empty(); }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
    // A balance query needs no owning copies of the stored lot ids.
    Steps total_steps() const;
    BookLot operator[](std::size_t i) const {
        const auto row = rows_[i];
        return {pool()->load(row.id), row.steps, row.lot, row.below};
    }
    BookLot at(std::size_t i) const { return (*this)[i]; }
    BookLot front() const { return (*this)[0]; }
    BookLot back() const { return (*this)[size() - 1]; }
    void erase_from(const_iterator first) {
        if (!first.index) return clear();
        while (size() > first.index) {
            const auto row = rows_.back();
            balance_.remove(row.steps, row.below);
            rows_.pop_back();
        }
    }
    void push_back(const BookLot& lot) {
        auto row = rows_.recycled_slot();
        if (lot.id.size() > row.room) {
            row.room = std::max(lot.id.size(), row.room * 2);
            row.id.offset = pool()->allocate(row.room);
        }
        row.id.size = lot.id.size();
        pool()->write(row.id.offset, lot.id.data(), row.id.size);
        rows_.push_back({row.id, lot.steps, lot.lot, row.room, lot.below});
        balance_.add(lot.steps, lot.below);
    }
    void set_steps(std::size_t i, Steps steps) {
        auto row = rows_[i];
        balance_.remove(row.steps, row.below);
        row.below = lies_below(row.side(), steps);
        row.steps = steps;
        rows_.set(i, row);
        balance_.add(row.steps, row.below);
    }
    void remove_spent(std::size_t first = 0) {
        if (balance_.live() == size()) return;
        std::size_t kept = first;
        for (std::size_t i = first; i < rows_.size(); ++i) {
            const auto row = rows_[i];
            if (!row.steps) continue;
            if (kept != i) {
                // Swap the vacant slot back, including its name buffer.
                rows_.set(i, rows_[kept]);
                rows_.set(kept, row);
            }
            ++kept;
        }
        rows_.resize(kept);
    }
    void clear() { rows_.clear(); balance_ = {}; }
    void release() noexcept { rows_ = storage::Rows<Row>(nullptr); balance_ = {}; }
};

struct Order {
    // Only a close has a scope. Distinguish the two unscoped orders
    // in the same slot so their kind travels with the working order.
    struct Plain {};
    struct Entry {};
    struct Target : std::variant<Plain, Entry, Scope> {
        using variant::variant;
        using variant::operator=;

        bool has_value() const { return std::holds_alternative<Scope>(*this); }
        explicit operator bool() const { return has_value(); }
        const Scope* operator->() const { return std::get_if<Scope>(this); }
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
    bool armed = false;
    bool margin = false;  // a waiting call keeps its terms; with close it is for the whole balance
    Ticket team = 0; // collected orders keep the group they joined
    // The first calculation consumes the jump, even if nothing filled.
    Passage first_leg = Passage::Jump;
    // What fills in its group have taken since its call. The limit on the
    // position needs it: an entry called with 10 units, of which a fill took
    // 4, still counts as 10 when it is called again.
    Steps lowered = 0;

    Price working_price() const {
        return armed ? Price{Price::Limit, price.limit} : price;
    }
    // The units of its call, whatever its group has taken since.
    Steps called() const { return steps + lowered; }
    // What the whole order does to the position.
    Steps change() const { return along(side, steps); }
};

// The name that the lot of an opening will carry.
inline const std::string& name_of(const Order& order) { return order.terms.lot_id; }

// Restore with the same market and rank. A waiting margin call belongs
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
        // A short list needs neither tree links nor the key's bytes to
        // split. Its next link moves to Node when the list becomes a tree.
        struct Route {
            std::size_t next;
            std::uint32_t hash;
        };
        struct Place {
            std::size_t first = none;
            std::size_t size = 0;
            std::size_t root = none; // no root means a list
            std::size_t visits = none;
            std::size_t halves = none;
            std::uint32_t all = ~0U, any = 0;
            void include(std::uint32_t hash) {
                all &= hash;
                any |= hash;
                ++size;
            }
        };
        storage::NameRows<Node> nodes;
        storage::NameRows<Place> places;
        storage::NameRows<Route> routes;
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
        void tree(Place& place, bool from_list);
        std::size_t slot(std::uint32_t hash, const State& state);
        void lookup(State& state);
        std::optional<std::size_t> find(std::string_view name, std::uint32_t hash) const;
        void add(State& state, std::uint32_t hash, storage::Text key, std::string_view name);
    public:
        explicit Names(const storage::Shared& pool) : nodes(pool), places(pool), routes(pool), visits(pool) {}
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

    std::vector<Lot> lots;
    std::vector<Order> orders;
    ProjectedBook book;
    std::vector<Cover> cover;
    storage::Strings seen{storage::make_pool()}; // first lot or first accepted exit naming the id
    Names seen_at{seen.pool()};
    Ticket tail = 0; // last ticket given
    double here = 0; // chart price, before conversion to ticks
    // A name can be free while a previous group still has working members.
    storage::Index<Ticket> groups{book.pool()};
    Ticket margin_calls = 0; // calls made, including those that never trade
    static constexpr std::size_t first_places = 16; // initial places for new names
    static constexpr std::size_t load_divisor = 4;  // leave one quarter free
    std::size_t name_places = first_places;
    // The table's places once this many ids have theirs. Each time a fill
    // looks up an entry id, it first doubles the table if the ids already
    // placed number more than three quarters of the places: n placed ids
    // at P places double when n > 3P/4, that is when P < places_for(n + 1).
    // A fill looks up its entry id when it opens a lot and when it closes
    // a lot whole. An accepted exit or close naming an id looks it up
    // at the call using the same comparison. A call that takes several lots
    // takes them in the table's order as it stands when the call is issued;
    // the growth its own whole closes cause changes only later look-ups.
    static constexpr std::size_t places_for(std::size_t ids) {
        std::size_t places = first_places;
        while (ids > places - places / load_divisor + 1) places *= 2;
        return places;
    }
    Ticket tick = 0; // one visit, including all rounds at that point
};

// Report the best price shared by all started trails. A waiting trail
// has no best yet; zero is a price. No starts or differing prices give NaN.
inline double trail_best_price(const State* state) noexcept {
    constexpr double absent = std::numeric_limits<double>::quiet_NaN();
    if (!state) return absent;
    std::optional<double> best;
    for (const auto& lot : state->lots) {
        for (const auto& exit : lot.exits) {
            const auto& price = exit.trail.best;
            if (!price) continue;
            if (best && *best != *price) return absent;
            best = price;
        }
    }
    return best.value_or(absent);
}

struct Taken {
    Ticket lot;
    Steps steps; // units on the lot's side, below zero from a lot below zero
    // A later fill can spend this same lot before the first is delivered.
    std::size_t index = 0; // slot before this fill compacts the book
    Steps remaining = 0;  // signed balance just after this cut
    double opened_at = 0;
};

// The comment on every trade a margin sale ends.
inline constexpr char margin_call_comment[] = "Margin call";

struct Fill {
    Instruction terms;
    Side side = Side::Buy;
    Steps steps = 0; // on the order's side, as are the opened units: both can lie below zero
    double price = 0; // on the tick; market orders and stops with slippage, a limit without
    storage::Slice<Taken> taken;
    Steps opened = 0;
    Ticket lot = 0; // zero if nothing opened
    Ticket owner = 0; // the exit's own lot, even if it was spent before this fill
    std::size_t leg = 0; // which leg of the exit filled
    bool margin = false;
    bool refused = false; // the price was above highest: nothing traded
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
        bool margin, refused;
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
    void append(const Fill& f, storage::SavedTerms terms) {
        // The receiver can supply a new ceiling at the turn.
        terms.highest = f.terms.highest;
        rows_.append(*output_, {terms, f.side, f.steps,
            f.price, f.taken.range(), f.opened, f.lot, f.owner, f.leg, f.margin, f.refused,
            f.place, f.left, f.price_order, f.general_cover, f.team, f.arms.range(), f.trigger, f.raw_price});
    }
public:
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
    std::string key;     // the id of the order (or exit) the outcome is about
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
        storage::Text key;
        Ticket place, before;
        Outcome::Why why;
        double here;
    };
    storage::Shared pool_;
    std::optional<Outcome> first_;
    storage::Range<Row> tail_;
public:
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
        return {row.what, pool_->load(row.key), row.place, row.before, row.why, row.here};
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
        tail_.append(*pool_, {value.what, pool_->save(value.key), value.place,
                              value.before, value.why, value.here});
    }
    operator std::vector<Outcome>() const { return {begin(), end()}; }
};

struct Market {
    order_action::SizeStep step; // quantity step
    double tick = 0; // caller supplies minmove / pricescale
    double slippage = 0; // price against the order, for market orders and stops
    double through = 0;  // distance past a limit required at the open and on a move
    double unit = 0; // the price step, 1 / pricescale; 0 = infer the counts from the tick
};

// A trail counts only whole ticks of offset. It drops the fraction, so less than one tick gives no distance.
inline double trail_stop(double best, double offset, Side side, double tick,
                         PriceSteps steps = {}) noexcept {
    return steps.grid(tick).trail_stop(best, offset, side == Side::Buy);
}

// count is the number of distinct ids filled. younger is how many came
// after this id, or count if the id has not filled.
// The place among State::places_for(count) times count, plus the rank
// within that place. A fill looks up its entry id when it opens a lot and
// when it closes a lot whole, and either look-up can double the table.
// The machine takes the high bits of the place from its own table, which
// a whole close can leave wider than State::places_for(count). A tree
// supplies its own order within the place, without changing the ages
// sent to Rank.
using Rank = std::function<std::size_t(const std::string& id, std::size_t count,
                                       std::size_t younger)>;

// A reservation can survive when no steps are available to trade.
using CallSteps = std::function<Steps()>;

// booked comes once for what a fill closes: steps is the total with
// the sign of the lots, lot is the first taken. It comes once for what
// the fill opens, with taken empty, before the new lot's exits are made.
struct Booked {
    Ticket lot;
    Steps steps;
    double price;
    bool opened;
    Ticket place; // same ticket for both postings of a reversal
    Steps whole = 0; // units of the whole fill, over all its lots
    storage::Slice<Taken> taken; // lots cut, in the machine's order
    Steps rest = 0; // with the cuts: what the same fill opens afterwards, on its side
    bool below = false; // as on a lot: with the steps it tells the side of the lots

    Side side() const { return lot_side(steps, below); }
    Steps units() const { return along(side(), steps); }
};

struct Asked {
    bool entry = false;
    Side side = Side::Buy;
    Steps own = 0;
    Steps units = 0; // includes what an entry would close in the book
    Price price;     // on the tick
    Steps held = 0;  // signed sum of the open lots
    double here = 0; // the price the script stands at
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
    std::optional<Instruction> close = {}; // take the balance in place of any margin call
};

// A host can project each exit candidate onto its price grid once the
// lot is known. Only present levels reach it, including unbounded ones.
using ExitLevel = double (*)(double tick, PriceSteps grid, Price, Side);

// The caller owns the account. Each look gets the steps still waiting
// and returns what should wait in their place.
class Money {
public:
    virtual ~Money() = default;
    virtual Allowed asked(const Asked& call) = 0;
    // The one admission before a trade. Each fill of a script order asks it
    // once, before anything is spent or booked: price is the fill's price,
    // opening what the fill would open on the order's side, closing what it
    // would close of the other side. A refusal trades nothing, as a price
    // above Instruction::highest does. Take::can_fill asks it ahead of the
    // fill, so an answer must change nothing.
    virtual bool admits(const Order&, double /*price*/, Steps /*opening*/, Steps /*closing*/) {
        return true;
    }
    virtual Due booked(const Booked& lot, Steps waiting) = 0;
    virtual Due look(double price, Steps waiting) = 0;
    virtual std::string margin_call_id(Ticket number) const { return std::to_string(number); }
    virtual void traded(const Fill&) {}
    virtual void activated(const Instruction&, Ticket, Trigger, double, Side, Steps, Ticket) {}
    // A leg accepted before its opening keeps its ticket when priced.
    virtual Ticket pending_ticket(Ticket, Ticket, std::size_t) const { return 0; }
    // Mark the position carried to a halt, before its first round trades.
    // Orders from the account still take their turn at look().
    virtual void arrive(double) {}
    // Without a projection, need finite absolute prices, compare raw levels and round the winner.
    virtual ExitLevel exit_level() const { return nullptr; }
    // The caller may have a different required distance for this order.
    virtual double limit_distance(const Instruction&, double distance) const { return distance; }
    // A prior best can improve a trail's first observation, never its start.
    virtual std::optional<double> trail_seed(const Instruction&) const { return {}; }
    // A price seen by one lot alone is not a mark of the whole account.
    virtual void observe_lot(Ticket, double) {}
    virtual bool stops_margin_call() const { return false; } // while true, its exits get no order
    // Whether the account's own close takes what is held at its turn. Like any other order it
    // otherwise keeps the units and the side it was made with.
    virtual bool recounts_close() const { return false; }
};

// Lots: one balance cannot tell how much of a particular id is left.
// Working orders: a price may be reached several calculations later.
// Book: a second close must see what the first one already spent.
// Cover: a reservation for a future lot can trade at its opening price.
// Exits on each lot: a reservation can work on one lot and sleep on another.
class Machine {
public:
    Machine(Market market, Rank rank, Money* money = nullptr,
            CallSteps call_steps = [] { return std::numeric_limits<Steps>::max(); },
            std::optional<PriceSteps> declared = {});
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
            return owner == old.place && old.close.index() == next.close.index();
        }
    };
    Quote quote(Instruction terms, Side side, Steps steps, Price price,
                std::optional<std::size_t> cap = {}, Address target = {});
    // Put the scope's exits to sleep at the call. A receiver that sizes
    // at the turn needs no quote against the current balance and lot count.
    std::pair<Steps, std::size_t> prepare_close(const Scope& scope);
    Quote closing(Instruction terms, Scope scope, QuantityIntent wish);
    Outcomes place(Quote next, Ticket replace = 0);
    Outcomes replace(Ticket ticket, Quote next);
    Outcomes amend(Address target, Quote next);
    Outcomes refuse(Ticket ticket, const std::string& key);
    Outcomes cancel(const std::set<Ticket>& tickets);
    Outcomes cancel_all();
    // A cover counts only through a standing exit on one of its lots.
    bool in_group(Ticket ticket, const Group& group) const;
    bool has_exit_target(const Scope& scope) const;
    // Each target maps an opening to its reservation. A filled ticket
    // remains addressed but cannot be spent twice on the same opening.
    struct Targets : storage::Index<Ticket> {
        explicit Targets(storage::Shared pool = storage::make_pool())
            : storage::Index<Ticket>(std::move(pool)) {}
        Targets(std::initializer_list<std::pair<Ticket, Ticket>> values) : Targets() {
            for (auto item : values) insert(item.first, item.second);
        }
    };
    Outcome protect(Cover next, const Targets& targets);
    Outcome amend(Ticket ticket, Cover next, const Targets& targets);
    Outcome close_lots(Ticket ticket, Cover next, const Targets& targets);
    // A close keeps what its group cut. `left` is the request's own balance
    // after that cut. As at its call, each lot offers up to that balance.
    // No price gets a new turn.
    void keep_cut(Ticket cover, const QuantityIntent& wish, Steps left);
    double mark(double price) const; // the nearest tick
    std::optional<double> next(double from, double to) const; // exclude from, include to
    using Prints = std::array<double, 4>;
    // In path order. Only the caller knows whether a calculation or the
    // account needs a stop along the way.
    bool inside_band(const Prints& prices, Prints& marks) {
        for (std::size_t i = 0; i < prices.size(); ++i) {
            marks[i] = mark(prices[i]);
            if (!inside_band(prices[i], marks[i], i == 0)) return false;
        }
        return true;
    }
    // One print with its mark. The band stands until the book changes. Only
    // a pending trail start depends on the side it was read from: a path
    // opens with a jump, so an opening outside the band reads it again.
    bool inside_band(double print, double price, bool opening = false) {
        const double tick = order_action::tick_index(price, market_.tick);
        const auto& band = standing_.band;
        if ((!band || band->revision != book_revision_ || (opening && !band->ticks.contains(tick)))
            && (!std::isfinite(tick) || !index_band(tick))) return false;
        // The round, its look and the account each put the price on
        // the grid. Walk if the product moves on the next conversion.
        return band->ticks.contains(tick) && band->prints.contains(print)
            && order_action::tick_price(tick, market_.tick) == price;
    }
    void pass_print(double price) { begin_tick(price); }
    // A visit borrows its receiver. Only the machine discovers a reached
    // price and assigns its turn. The receiver can supply the final units,
    // execution price and preferred lots at that turn, before the next one.
    using Preferred = std::function<bool(const Lot&)>;
    // Report affected order keys while the machine still owns the collected
    // turns. The recipient journal need not reconstruct the round.
    using Affected = std::function<bool(const std::string&)>;
    // Takes the turn on offer. can_fill answers first whether the book and
    // the price limit would let that size trade; asking changes nothing.
    struct Take : std::function<Fill(Steps, double, const Preferred&, std::optional<double>,
                                     const Affected&, const storage::Slice<Taken>&)> {
        std::function<bool(Steps, double, std::optional<double>)> can_fill;
    };
    // The final argument counts live peers on either side before Take.
    // A fill can withdraw the rest; pass_ended() follows the last turn.
    using AtTurn = std::function<void(const Order&, double, double, const Preferred&, const Take&,
                                      std::size_t)>;
    // A driver may present a price that predates a working order. Decide
    // eligibility before collection removes the order from the queue.
    using Eligible = std::function<bool(const Order&)>;
    // Lower market ranks run first across sides, including zero. A missing
    // rank uses the usual side priority. Queue place breaks equal ranks.
    using TieRank = std::function<std::optional<std::uint64_t>(const std::string&, Side)>;
    static constexpr std::nullptr_t queue_order = nullptr;
    static void as_placed(const Order&, double, double, const Preferred&, const Take&, std::size_t);
    Fills jump(double price, const AtTurn& = as_placed);  // first price after a gap
    Fills jump(double price, const AtTurn&, const Eligible&, const TieRank& = queue_order);
    Fills jump_to_close(double price, const AtTurn& = as_placed, const TieRank& = queue_order);
    Fills after_close(const AtTurn& = as_placed, const TieRank& = queue_order);
    Fills observed(double price, const AtTurn& = as_placed, const TieRank& = queue_order,
                   const Eligible& = {});
    Fills point(double price, bool on_the_way = false, const AtTurn& = as_placed);
    Fills point(double price, bool on_the_way, const AtTurn&, const Eligible&, const TieRank& = queue_order);
    Fills extreme(double price); // a bar's high or low
    Fills this_point(const AtTurn& = as_placed, const TieRank& = queue_order);
    Fills reply(const AtTurn& = as_placed, const TieRank& = queue_order);
    Fills reply(const AtTurn&, const TieRank&, const Eligible&);

    // A point look can put exits to sleep. Take a waiting call either
    // by itself here or with the market orders at the next jump.
    void look(double price);
    void withdraw_call();
    // The look that sends this order supplies the side and quantity.
    std::optional<Instruction> balance_close(Instruction terms) const {
        if (lots().empty()) return {};
        return terms;
    }
    void account_close(Instruction terms); // for all that is held now
    Fills margin_call(double price, const AtTurn& = as_placed);

    const State& state() const { return state_; }
    // Reserve an identity for a pending leg before it has a working price.
    // Use the same sequence as queue places, without adding a book order.
    Ticket reserve_ticket() {
        if (state_.tail == std::numeric_limits<Ticket>::max()) return 0;
        return ++state_.tail;
    }
    const PriceSteps& price_steps() const { return grid_; }
    const order_action::SizeStep& quantity_step() const noexcept { return market_.step; }
    void restore(State state);
    const std::vector<Lot>& lots() const { return state_.lots; }
    // The lots that a call with this scope means, in the order of the book, each with
    // its place there. A use can answer, and false ends the walk.
    template<class Use>
    void each_lot(const Scope& scope, Use use) const { each_in(scope, lots(), lots_by_name_, use); }
    // The same for the waiting orders that carry the name of such a lot.
    template<class Use>
    void each_order(const Scope& scope, Use use) const { each_in(scope, orders(), orders_by_name_, use); }
    bool has_lot(const Scope& scope) const {
        bool found = false;
        each_lot(scope, [&](std::size_t, const Lot&) {
            found = true;
            return false;
        });
        return found;
    }
    std::size_t exit_count() const { return exits_; }
    const std::vector<Order>& orders() const { return state_.orders; }
    // The waiting order with this ticket, null without one.
    const Order* order_at(Ticket ticket) const {
        const auto row = row_of(ticket);
        return row < orders().size() ? &orders()[row] : nullptr;
    }
    bool has_waiting_call() const {
        return std::any_of(first_possible_call(), orders().end(),
            [](const Order& order) { return order.margin; });
    }
    // Orders present at the start of the calculation, while that prefix
    // still has the same tickets. A queue edit makes the prefix empty.
    std::size_t resting_orders() const noexcept { return standing_.rested; }
    // Appending preserves every earlier ticket and key.
    std::uint64_t order_revision() const noexcept { return order_revision_; }
    const ProjectedBook& book() const { return state_.book; }
    const std::vector<Cover>& cover() const { return state_.cover; }
    Steps held() const;
    Steps projected() const;
    // The position a waiting market order meets at its turn in queue_order: the
    // held lots after every market order and close that trades before it. The
    // account's own call is left out, since a look can still change its size.
    Steps position_at_turn(const Order& order) const;
    Steps call_steps() const { return call_steps_(); }
    // A change the book can size: a flatten, a reduce, a trade or a reversal.
    using Action = std::variant<execution::Flatten, order_action::Reduce,
                                order_action::Transact, execution::ReverseTo>;

protected:
    // A calculation can follow a quiet price leg. Move its quote without
    // replaying the book or advancing the matching tick.
    void set_calculation_price(double price) noexcept { state_.here = price; }
    std::optional<Steps> amount(const QuantityIntent& wish, Steps basis) const;
    // No more calls or matching on this machine. Drop the projection and
    // lookup workspaces, not the lots, working orders or their exit slices:
    // those are still read by the native continuation fold.
    void release_workspace() noexcept {
        ++book_revision_;
        state_.book.release();
        common_ = 0;
        state_.groups = storage::Index<Ticket>(nullptr);
        state_.seen = storage::Strings(nullptr);
        state_.seen_at = State::Names(nullptr);
        lots_by_name_ = {};
        calls_by_name_ = {};
        orders_by_name_ = {};
        match_.reset();
        output_.reset();
    }
    const storage::Shared& order_pool() const { return state_.groups.pool(); }
    const storage::Shared& match_pool() const { return match_; }
    // A reader indexing the whole book also depends on appends, balances
    // and live reservations. Do not force the name index to rebuild for those.
    std::uint64_t book_revision() const noexcept { return book_revision_; }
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
    // A call can say again what its cover says while every exit in its scope
    // stands as that call made it. Then only the numbers of the call move on:
    // no exit is made and the book's revision stays. Any other call gets no
    // answer and changes nothing. used_up tells whether a fill has used the
    // call's key on a lot that has no exit of it.
    std::optional<Outcome> repeated(Ticket ticket, const Cover& next,
                                    const std::function<bool(const Lot&)>& used_up);
    OrderSize cut(double units) const;
    // Read the allocation of a signed change without trading it or taking a place.
    Fill allocation(Steps change, const Preferred& first) const;
    // At a turn whose terms have just arrived, the book supplies the count.
    // The caller lends the literal quantity of each lot for precision checks.
    execution::Status allocation(Fill& quote, const Action&, const Preferred&,
                                 const std::function<double(std::size_t)>& quantity,
                                 double step, double tolerance) const;
    // A synchronous order takes its own place at the supplied execution
    // price. Its peers are not part of this collection.
    Fill take_current(Order order, double price, const Preferred& first);
    bool can_take_current(Order order, double price); // asks, changes nothing
    // A call whose size will be supplied by the receiver still has a price
    // and a place. Its sender has already counted the working levels on
    // the grid. It makes no projected trade before the terms arrive.
    void place_price(Instruction terms, Side side, Price price, Steps units, Order::Target target = {});
    bool activate(Ticket place, double price);
    // The limit on the position keeps its units: a fine grid may not count it.
    Quote quote(Instruction terms, Side side, OrderSize size, Price price,
                std::optional<std::size_t> cap, Address target, std::optional<OrderSize> limit);
    Quote quote(Instruction terms, Side side, OrderSize size, Price price,
                std::optional<std::size_t> cap, Address target, std::optional<OrderSize> limit,
                Steps& before_funds);
    // The address identifies the slot and its owner. A continuing place
    // leaves the other members of its group standing.
    Outcomes submit(Quote next, Address target, Ticket continuing, storage::Index<>* spent = nullptr);
    void sleep_prices(const storage::Index<>& spent,
                      const std::function<bool(const std::string&, const Lot&)>& belongs);
    void retire_price(const std::string& key, const std::function<void(const Lot&, Exit&)>& retain);
    void return_price(const Order& order);
    // A working price takes another side where it stands in the queue.
    void turn_price(Ticket place, Side side, Price price);
    // Notifications carry tickets only. The broker resolves all prices,
    // quantities and queue positions before announcing a working leg.
    virtual void attached(Ticket, Ticket) {}
    virtual void priced(Ticket, const Working&) {}
    virtual void reserved(Ticket, Ticket) {}
    virtual void requeued(Ticket, Ticket) {}
    // A client may name each price of one reservation separately. Use
    // that price's terms both to find the crossing and to take its turn.
    virtual Instruction working_terms(const Exit& exit, const Working&) const { return exit.terms; }
    virtual void collected(const Exit&, const Working&) {}
    Outcomes cancel_index(const storage::Index<>& tickets, const Cover* successor = nullptr,
                          const Group& continuing = {});
    // When supplied, targets address exit reservations separately from
    // order and cover tickets, by opening.
    Outcomes cancel_selected(const storage::Index<>& tickets, const Targets* targets,
                             const Cover* successor = nullptr, const Group& continuing = {});
    // A null continuing pointer releases only the selected memberships.
    // An explicit group (even Group{}) applies the command's cancellation rules.
    Outcomes remove_selected(const storage::Index<>& tickets, const Targets* targets = nullptr,
                             const Cover* successor = nullptr, const Group* continuing = nullptr);
    virtual storage::Index<> reduced(const Lot&, const Order&) { return storage::Index<>(match_); }
    // After booking the cuts and removing spent lots, before review or opening,
    // the caller may end one cover by ticket. Zero ends none.
    virtual Ticket cover_to_end(const Order&, const Fill&) const { return 0; }
    // A best supplied for the resolved start lets the trail run from its call.
    virtual std::optional<double> trail_best_at_call(double) const { return {}; }
    virtual void executed(const Fill&) {}
    virtual void closing_order(Ticket) {}
    virtual void withdrawn(const Cover&, Outcomes&);
    virtual void withdrawn(const Exit&, Outcomes&);
    // The row and its key are still intact, before compaction.
    virtual void removing_order(const Order&) {}
    // So is the row of a cover or a reservation that leaves, for any reason.
    virtual void ended(const Cover&) {}
    virtual void ended(const Exit&) {}
    // After one side's collected turns (or one limit), before collecting again.
    virtual void pass_ended() {}
    // Only a margin call can share its queue ticket with a cover. Until
    // the index accounts for the whole queue, any row can hold that call.
    std::vector<Order>::const_iterator first_possible_call() const noexcept {
        return may_have_margin() ? orders().begin() : orders().end();
    }
    bool queued(const Cover& cover) const { return queued(cover.number); }
    bool queued(Ticket cover) const;

private:
    friend class Run;
    enum class Visit { Point, OnTheWay, Extreme, Calculation, Opening, CloseJump, AfterClose };
    struct PriceLeg {
        double from, to;
        Passage passage;
        std::optional<double> paused = {}; // where a start last halted this leg
    };
    void rest_limits();
    struct Turn;
    struct Round;
    struct Withdrawals;

    Market market_;
    // The last two prices that mark() has put on their tick.
    struct Marked { double price = std::numeric_limits<double>::quiet_NaN(), tick = 0; };
    mutable Marked marked_[2];
    PriceSteps grid_;
    Rank rank_;
    Money* money_;
    CallSteps call_steps_;
    State state_;
    LotBalance holdings_;
    // Only the rows before this index are known to match the live lots.
    std::size_t common_ = 0;
    std::size_t exits_ = 0;
    // Empty workspace only. Exit values never outlive their lot.
    std::vector<Exit> exit_storage_;
    // Whoever takes a row out of its list, or gives it another name, clears the table
    // of that list.
    mutable RowsByName<Lot> lots_by_name_;
    mutable RowsByName<Cover> calls_by_name_;
    mutable RowsByName<Order> orders_by_name_;
    // Where the last search for a ticket ended: a first guess for the next one, no more.
    mutable std::size_t found_ = 0;
    template<class Row, class Use>
    static void each_in(const Scope& scope, const std::vector<Row>& rows, RowsByName<Row>& table, Use& use) {
        const auto goes_on = [&](std::size_t place) -> bool {
            if constexpr (std::is_void_v<decltype(use(place, rows[place]))>) {
                use(place, rows[place]);
                return true;
            } else {
                return use(place, rows[place]);
            }
        };
        if (!scope.id.empty()) return table.each(rows, scope.id, goes_on);
        for (std::size_t place = 0; place < rows.size(); ++place) {
            order_action::count_work(&order_action::TradeWork::asked);
            if (!goes_on(place)) return;
        }
    }
    template<class Predicate>
    bool erase_exits(Lot& lot, Predicate drop);
    template<class Predicate>
    bool erase_covers(Predicate drop);
    storage::Shared match_ = storage::make_pool(CacheDefaults::default_match_pool_bytes);
    storage::Shared output_ = storage::make_pool();
    std::uint64_t max_unfilled_orders_ = kDefaultMaxUnfilledOrders;
    // Every order enters the book through here, before its push, and every new
    // exit instruction before any of it is stored. An instruction counts once
    // while it stands, with or without units.
    void admit_working_order(bool exit = false) const;
    // The account's own call is not among them: its order counts already.
    std::uint64_t standing_exits() const {
        return static_cast<std::uint64_t>(std::count_if(cover().begin(), cover().end(),
            [](const Cover& c) { return !is_account_call(c.terms); }));
    }
    Ticket enqueue(Order order);

    // Derived from the working queue. These bounds only prove that no
    // order can trade. The queue decides every possible match as usual.
    struct Bounds {
        double above = std::numeric_limits<double>::infinity();
        double below = -std::numeric_limits<double>::infinity();
        void add(bool up, double tick) {
            if (up) above = std::min(above, tick);
            else below = std::max(below, tick);
        }
        bool contains(double tick) const { return below < tick && tick < above; }
    };
    struct Band {
        Bounds ticks;
        // A better print moves a trail even when the stop keeps its tick.
        Bounds prints;
        std::uint64_t revision;
    };
    struct Standing {
        std::size_t counted = 0, rested = 0;
        Bounds ticks;
        bool market = false, margin = false, unnumbered = false;
        std::optional<Band> band;
    } standing_;
    std::uint64_t order_revision_ = 0;
    std::uint64_t book_revision_ = 0;
    // Repeated calls change only numbers. So a call with a number above `last` has
    // found its exits standing on this very book, with this room for a reduction.
    struct Known {
        std::uint64_t revision = 0;
        Steps room = 0;
        Ticket last = 0;
    } known_;
    void changed_prices() noexcept {
        standing_ = {};
        ++book_revision_;
    }
    void changed_orders() noexcept {
        changed_prices();
        ++order_revision_;
        orders_by_name_.clear();
    }
    void removing(const Order& order);
    void index_orders();
    bool index_band(double from); // the tick it is read from
    bool may_reach(double price) const;
    std::optional<double> next_to_tick(double from, double to, double end) const;
    bool may_have_margin() const noexcept {
        return standing_.margin || standing_.counted != orders().size();
    }

    // An account can also stop its own market call on the lots. The call still
    // takes its number, and its exits take their units like any other close,
    // but no order is made. After the stop they wait for a new look at the lot.
    bool call_stopped() const { return money_ && money_->stops_margin_call(); }
    bool recounts_close() const { return money_ && money_->recounts_close(); }
    void count_held(Order& order) const {
        const Steps position = held();
        order.side = position > 0 ? Side::Sell : Side::Buy;
        order.steps = position > 0 ? position : -position;
    }
    bool keeps_nothing(const Order& call) const;
    void erase_order(std::vector<Order>::iterator order) {
        removing(*order);
        state_.orders.erase(order);
    }
    // A risk limit stops the script's calls, not the account's own call
    // (main gates only the script's entries after a limit).
    Steps reducible(const Instruction& terms) const {
        if (is_account_call(terms)) return call_stopped() ? 0 : projected();
        const Steps available = call_steps();
        return std::clamp(projected(), -available, available);
    }
    void remember(const std::string& id);
    Price trigger(Price price, Side side, const Instruction& terms) const;
    void reset_book();
    Steps waiting() const;
    friend struct AccountTurn;
    void look_with_position(double price, Steps position);
    void update(Due due, Steps direction);
    void issue_waiting_call();
    void booked(const Booked& lot);
    void take_call(Round& round, const TieRank& rank = queue_order);
    void keep_cover(Cover next, std::vector<Cover>::iterator old);
    void end_cover(Ticket place);
    void play(const Order& order, Side side, Steps steps, Ticket owner = 0,
              const Round* round = nullptr, storage::Index<>* spent = nullptr);
    void sleep_exits(Lot& lot, const Round* round = nullptr);
    Ticket join(const Group& group, Ticket place);
    void leave(const Group& group, Ticket team, const Round* round = nullptr);
    std::vector<Order>::iterator previous(Ticket ticket);
    std::size_t row_of(Ticket ticket) const; // the number of orders without one
    void displace(std::vector<Order>::iterator old, Ticket continuing,
                  Outcomes& result);
    static bool member(Address target, const Order& old, const Order& next);
    Outcome reserve_cover(Cover next, Ticket ticket, const Targets& targets);
    bool as_called(const Lot& lot, const Exit& called, const Cover& cover, Steps room) const;
    bool as_called(const Cover& cover, Steps room, const std::function<bool(const Lot&)>& used_up) const;
    bool act(const Group& group, const Turn* filled, Round* round,
             Withdrawals* withdrawals = nullptr, const Affected& affected = {});
    struct RankedLot { std::size_t index, split = 0, base = 0; };
    // The lots in the order of the table of names. A look at the exits needs
    // no place for a lot without any: the others keep their order.
    storage::Rows<RankedLot> ranked(const Scope& scope, bool with_exits = false);
    // The look that a cancel brings to every lot.
    void look_at_lots();
    Outcome::What attach(Lot& lot, const Cover& cover, Round& round, bool birth, Ticket replace = 0,
                         std::optional<Steps> plan = {});
    Outcome::What review(Lot& lot, Round& round, double at, Ticket target = 0,
                         const Cover* terms = nullptr, bool birth = false);
    Outcome::What make(Lot& lot, Exit& exit, Round& round, double at, Steps wanted, Steps units,
                       Ticket target, const Cover* terms);
    std::optional<double> initial_best(const TrailState& trail) const;
    // A start is compared with the very price the trail is given, to the last bit. The tick counts only
    // at the exit's own call or birth, whose price comes along, while the halt at the start is ahead.
    std::optional<double> next_best(const Lot& lot, const TrailState& trail, double print,
                                    std::optional<double> call = std::nullopt) const;
    std::size_t resolve(const Lot& lot, const storage::Held<Leg>& legs, const Market& market,
                        double chart, PriceSteps grid, const Instruction& terms,
                        const Money* money, TrailState& trail, double& reached,
                        Steps wanted, Ticket& tail, std::optional<double> now,
                        std::array<Working, 2>& work) const;
    void release_start(Ticket cover, const TrailState& old, Ticket kept = 0);
    bool advance(Lot& lot, Exit& exit, Round& round, double print);
    // At a halt that a start has made, every trail that looks there sees the tick, also
    // at a print. Only the pass after the second round shows the chart's own price, at an
    // extreme only one that goes farther than the start.
    bool trails(Round& round, std::size_t first = 0, std::optional<double> tick = std::nullopt,
                const Eligible& = {});
    void begin_tick(double price);
    bool arm_limit(Order&, double price);
    Fills move_to(double price, Visit visit, const AtTurn& = as_placed, const Eligible& = {},
                  const TieRank& = queue_order);
    bool start_at(double tick) const;
    std::optional<double> stands(double tick, std::size_t first);
    void made_here(Round&, Fills&, const AtTurn& = as_placed, const TieRank& = queue_order,
                   const Eligible& = {});
    void drain(Round&, Fills&, const AtTurn& = as_placed, const TieRank& = queue_order);
    void second(Round&, Fills&, const AtTurn& = as_placed, const TieRank& = queue_order,
                const Eligible& = {});
    bool fills_and_trails(Round&, Fills&, const AtTurn& = as_placed, const TieRank& = queue_order,
                          const Eligible& = {});
    bool steps(Round&, Fills&, const AtTurn& = as_placed, const TieRank& = queue_order,
               const Eligible& = {});
    Round arrive(double price, Visit visit, const PriceLeg& leg, Fills& fills,
                 const AtTurn& = as_placed, const TieRank& = queue_order);
    Fills halt(double price, Visit visit, const PriceLeg& leg);
    Fills between(double price, PriceLeg* leg = nullptr);
    void closing_look();
    Fills on_close();
    Fills immediate();
    Due open(const Fill& fill, Round& round, Steps whole);
    std::vector<Order>::iterator waiting_order(Order& taken);
    bool can_fill(const Order& order, double price, bool at_print) const;
    bool offer(Turn&, Round&, Fills&, const AtTurn&, std::size_t pending, const storage::SavedTerms&);
    Fill fill(const Turn& due, Round& round, double raw, double price, const Preferred&,
              const Affected& = {});
    template<class Units>
    void collect(const Lot& lot, const Exit& exit, Round& round, bool limits, Units units,
                 const Eligible& = {}, const TieRank& = queue_order);
    void collect(const Lot& lot, const Exit& exit, Round& round, bool limits, const Eligible& = {});
    void mark_arrival(const Round& round);
    void trade(Round&, Fills&, const AtTurn&, const TieRank&, const Eligible& = {});
    std::pair<bool, std::size_t> rounds(Round&, Fills&, const AtTurn& = as_placed,
                                        const TieRank& = queue_order, const Eligible& = {});
};

} // namespace pineforge::order_machine
