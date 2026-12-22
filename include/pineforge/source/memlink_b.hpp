#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/scratch_file.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge::source::detail {

// The first whole records fit in the owner's window. Ordinals beyond it
// address ScratchFile directly, with no directory or borrowed page pointers.
// Only fixed-width, run-local representations belong here.
template<class Row>
class MemlinkRows {
    static_assert(std::is_trivially_copyable_v<Row>);
    using Store = ::pineforge::detail::Store;
    Store id_;
    ::pineforge::detail::StoreLease lease_;
public:
    MemlinkRows() : MemlinkRows(CacheDefaults::LinkWindows{}.roster_window_bytes / 2) {}
    explicit MemlinkRows(std::size_t bytes, Store id = Store::roster)
        : id_(id), capacity_(bytes / sizeof(Row)) {
        file_.bound_cache();
    }
    void configure(const std::string& directory, const ScratchIoPolicy& policy) {
        file_.set_directory(directory);
        file_.set_scratch_io_policy(policy);
    }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    std::size_t resident_rows() const noexcept { return std::min(size_, capacity_); }
    std::size_t resident_bytes() const noexcept {
        return rows_.capacity() * sizeof(Row);
    }
    Row operator[](std::size_t i) const {
        if (i >= size_) throw std::out_of_range("adapter scratch row");
        if (i < capacity_) return rows_[i];
        Row row{};
        file_.read(offset(i), &row, sizeof(row));
        return row;
    }
    void read(std::size_t first, Row* out, std::size_t count) const {
        if (first > size_ || count > size_ - first)
            throw std::out_of_range("adapter scratch range");
        const auto cached = first < capacity_ ? std::min(count, capacity_ - first) : 0;
        if (cached) std::memcpy(out, rows_.data() + first, cached * sizeof(Row));
        if (count > cached)
            file_.read(offset(first + cached), out + cached, (count - cached) * sizeof(Row));
    }
    void push_back(const Row& row) { append(&row, 1); }
    void append(const Row* values, std::size_t count) {
        if (!count) return;
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(Row) - size_)
            throw pineforge::detail::ScratchIoError(EFBIG, "adapter scratch extent");
        if (!rows_.capacity() && capacity_) {
            try {
                capacity_ = std::min(capacity_, rows_.max_size());
                capacity_ = lease_.resize(id_, capacity_ * sizeof(Row)) / sizeof(Row);
                rows_.reserve(capacity_);
            } catch (const std::bad_alloc&) {
                lease_.reset();
                capacity_ = 0;
            }
        }
        const auto cached = size_ < capacity_ ? std::min(count, capacity_ - size_) : 0;
        if (count > cached) {
            file_.open("pineforge-adapter");
            file_.attribute(id_);
            file_.write(offset(size_ + cached), values + cached, (count - cached) * sizeof(Row));
        }
        if (cached) rows_.insert(rows_.end(), values, values + cached);
        size_ += count;
    }
    void set(std::size_t i, const Row& row) {
        if (i >= size_) throw std::out_of_range("adapter scratch row");
        overwrite(i, &row, 1);
    }
    void truncate(std::size_t n) {
        if (n > size_) throw std::out_of_range("adapter scratch truncate");
        size_ = n;
        if (n <= capacity_) {
            rows_.resize(n);
            file_.clear();
        }
    }
    void clear() noexcept {
        size_ = 0;
        std::vector<Row>().swap(rows_);
        lease_.reset();
        file_.clear();
    }
    void swap(MemlinkRows& other) noexcept { std::swap(*this, other); }
    template<class Before>
    std::size_t lower_bound(Before before) const {
        std::size_t first = 0, last = size_;
        while (first < last) {
            const auto mid = first + (last - first) / 2;
            if (before((*this)[mid])) first = mid + 1;
            else last = mid;
        }
        return first;
    }
    void insert(std::size_t at, const Row& row) {
        if (at > size_) throw std::out_of_range("adapter scratch insert");
        push_back(row);
        if (at + 1 == size_) return;
        shift(at, size_ - 1, true);
        set(at, row);
    }
    void erase(std::size_t at) {
        if (at >= size_) throw std::out_of_range("adapter scratch erase");
        if (at + 1 < size_) shift(at + 1, size_, false);
        if (size_ == 1) clear();
        else truncate(size_ - 1);
    }
private:
    void overwrite(std::size_t first, const Row* data, std::size_t count) {
        const auto cached = first < capacity_ ? std::min(count, capacity_ - first) : 0;
        if (cached) std::memcpy(rows_.data() + first, data, cached * sizeof(Row));
        if (count > cached)
            file_.write(offset(first + cached), data + cached, (count - cached) * sizeof(Row));
    }
    // Copy overlapping ranges in the direction that leaves unread rows intact.
    void shift(std::size_t first, std::size_t end, bool right) {
        if (size_ <= capacity_) {
            std::memmove(rows_.data() + (right ? first + 1 : first - 1),
                         rows_.data() + first, (end - first) * sizeof(Row));
            return;
        }
        std::array<Row, std::max<std::size_t>(1, 4096 / sizeof(Row))> block;
        while (first < end) {
            const auto count = std::min(block.size(), end - first);
            const auto start = right ? end - count : first;
            read(start, block.data(), count);
            overwrite(right ? start + 1 : start - 1, block.data(), count);
            if (right) end -= count;
            else first += count;
        }
    }
    std::uint64_t offset(std::size_t i) const {
        const auto disk = i - capacity_;
        if (disk > std::numeric_limits<std::uint64_t>::max() / sizeof(Row))
            throw pineforge::detail::ScratchIoError(EFBIG, "adapter scratch offset");
        return static_cast<std::uint64_t>(disk) * sizeof(Row);
    }
    std::size_t capacity_;
    std::size_t size_ = 0;
    std::vector<Row> rows_;
    pineforge::detail::ScratchFile file_;
};

// Sorted by incarnation solely for lookup. The exposure fold still orders
// additions by acceptance position, never by the iteration order here.
class MemlinkUnits {
    struct Unit {
        std::uint64_t first;
        double second;
    };
    MemlinkRows<Unit> rows_;
    std::size_t position(std::uint64_t id) const {
        return rows_.lower_bound([id](Unit unit) { return unit.first < id; });
    }
public:
    MemlinkUnits() = default;
    explicit MemlinkUnits(std::size_t bytes) : rows_(bytes) {}
    std::size_t size() const noexcept { return rows_.size(); }
    bool empty() const noexcept { return rows_.empty(); }
    std::size_t resident_bytes() const noexcept { return rows_.resident_bytes(); }
    void swap(MemlinkUnits& other) noexcept { rows_.swap(other.rows_); }
    void emplace(std::uint64_t id, double units) {
        const auto pos = position(id);
        if (pos == size() || rows_[pos].first != id)
            rows_.insert(pos, {id, units});
    }
    void erase(std::uint64_t id) {
        const auto pos = position(id);
        if (pos < size() && rows_[pos].first == id) rows_.erase(pos);
    }
    struct Cursor {
        const MemlinkRows<Unit>& rows;
        std::size_t at;
        Unit operator*() const { return rows[at]; }
        Cursor& operator++() { ++at; return *this; }
        bool operator==(const Cursor& other) const { return at == other.at; }
        bool operator!=(const Cursor& other) const { return !(*this == other); }
    };
    Cursor begin() const noexcept { return {rows_, 0}; }
    Cursor end() const noexcept { return {rows_, size()}; }
    Cursor find(std::uint64_t id) const {
        const auto pos = position(id);
        if (pos < size() && rows_[pos].first == id) return {rows_, pos};
        return end();
    }
};

} // namespace pineforge::source::detail
