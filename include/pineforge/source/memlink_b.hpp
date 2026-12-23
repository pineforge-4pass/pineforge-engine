#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/scratch_file.hpp>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <type_traits>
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
    MemlinkRows(std::size_t bytes, Store id)
        : id_(id), capacity_(bytes / sizeof(Row)) {
        file_.bound_cache();
    }
    void configure(const std::string& directory, const ScratchIoPolicy& policy) {
        file_.set_directory(directory);
        file_.set_scratch_io_policy(policy);
    }
    std::size_t size() const noexcept { return size_; }
    std::size_t resident_bytes() const noexcept {
        return rows_.capacity() * sizeof(Row);
    }
    void read(std::size_t first, Row* out, std::size_t count) const {
        if (first > size_ || count > size_ - first)
            throw std::out_of_range("adapter scratch range");
        const auto cached = first < capacity_ ? std::min(count, capacity_ - first) : 0;
        if (cached) std::memcpy(out, rows_.data() + first, cached * sizeof(Row));
        if (count > cached)
            file_.read(offset(first + cached), out + cached, (count - cached) * sizeof(Row));
    }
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
    void truncate(std::size_t n) {
        if (n > size_) throw std::out_of_range("adapter scratch truncate");
        size_ = n;
        if (n <= capacity_) {
            rows_.resize(n);
            file_.clear();
        }
    }
private:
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

} // namespace pineforge::source::detail
