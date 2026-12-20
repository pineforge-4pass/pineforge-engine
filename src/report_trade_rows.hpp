#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/engine.hpp>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <sys/mman.h>
#include <type_traits>
#include <unistd.h>
#include <utility>

namespace pineforge::internal {

// FULL hands the caller a writable array. Keep ownership with the array,
// independent of the engine, the published length and any later runs.
template<class T>
class ReportRows {
    static_assert(std::is_trivial_v<T>, "mapped report rows must be plain data");
    struct alignas(std::max(alignof(T), alignof(std::size_t))) Header {
        std::size_t bytes;
        std::size_t peak;
        detail::ScratchFile* backing;
    };

    static Header* header(const T* rows) noexcept {
        return reinterpret_cast<Header*>(const_cast<T*>(rows)) - 1;
    }

    std::unique_ptr<detail::ScratchFile> file_;
    std::unique_ptr<T[]> batch_;
    std::size_t capacity_, written_ = 0, pending_ = 0, peak_ = 0;
    T* direct_ = nullptr;

    void flush() {
        if (!pending_) return;
        file_->write(sizeof(Header) + written_ * sizeof(T),
                     batch_.get(), pending_ * sizeof(T));
        written_ += pending_;
        pending_ = 0;
    }

public:
    ReportRows(std::size_t count, CacheCapacity capacity, const std::string& directory,
               ScratchIoPolicy policy)
        : capacity_(std::max<std::size_t>(1, capacity.capacity_bytes / sizeof(T))) {
        if (!count) return;
        if (count > (std::numeric_limits<std::size_t>::max() - sizeof(Header)) / sizeof(T))
            throw std::bad_array_new_length();
        if (count <= capacity_) {
            const auto bytes = sizeof(Header) + count * sizeof(T);
            auto* owner = ::new (::operator new(bytes)) Header{bytes, count, nullptr};
            direct_ = ::new (owner + 1) T[count];
            return;
        }
        file_ = std::make_unique<detail::ScratchFile>();
        file_->set_directory(directory);
        file_->set_scratch_io_policy(policy);
        file_->bound_cache();
        file_->open("pineforge-report-trades");
        batch_.reset(new T[capacity_]);
    }

    ~ReportRows() { release(direct_); }

    void append(const T& row) {
        if (direct_) {
            direct_[written_++] = row;
            return;
        }
        batch_[pending_++] = row;
        peak_ = std::max(peak_, pending_);
        if (pending_ == capacity_) flush();
    }

    T* finish() {
        if (!file_) return std::exchange(direct_, nullptr);
        flush();
        batch_.reset();
        if (!written_) return nullptr;
        const auto bytes = sizeof(Header) + written_ * sizeof(T);
        void* mapping = file_->map_report_rows(bytes);
        if (::madvise(mapping, bytes, MADV_RANDOM) != 0) {
            const int error = errno;
            ::munmap(mapping, bytes);
            throw detail::ScratchIoError(error, "trade row access");
        }
        auto* owner = ::new (mapping) Header{bytes, peak_, file_.release()};
        return ::new (owner + 1) T[written_];
    }

    static std::size_t peak(const T* rows) noexcept {
        return rows ? header(rows)->peak : 0;
    }

    // Zero is a borrowed or heap array. Only mapped arrays may drop pages.
    static std::size_t window(const T* rows) noexcept {
        return rows && header(rows)->backing ? header(rows)->peak : 0;
    }

    // A batch boundary can split a page. The next batch re-reads its
    // leading partial page. MAP_SHARED preserves edits by the presenter.
    static void drop(const T* first, std::size_t count) {
        const auto page = static_cast<std::uintptr_t>(::getpagesize());
        const auto address = reinterpret_cast<std::uintptr_t>(first);
        const auto start = address - address % page;
        if (::madvise(reinterpret_cast<void*>(start), address - start + count * sizeof(T),
                      MADV_DONTNEED) != 0)
            throw detail::ScratchIoError(errno, "release trade row window");
    }

    template<class Row, class Visit>
    static void visit(Row* rows, std::size_t count, std::size_t window, Visit visit_row) {
        for (std::size_t start = 0; start < count;) {
            const auto length = window ? std::min(window, count - start) : count - start;
            for (std::size_t i = start; i < start + length; ++i) visit_row(rows[i]);
            if (window) drop(rows + start, length);
            start += length;
        }
    }

    template<class Row, class Visit>
    static void visit(Row* rows, std::size_t count, Visit visit_row) {
        visit(rows, count, window(rows), visit_row);
    }

    static void release(T* rows) noexcept {
        if (!rows) return;
        auto* owner = header(rows);
        if (auto* file = owner->backing) {
            ::munmap(owner, owner->bytes);
            delete file;
        } else {
            ::operator delete(owner);
        }
    }

    struct Deleter {
        void operator()(T* rows) const noexcept { release(rows); }
    };
};
using ReportTradeRows = ReportRows<TradeC>;

} // namespace pineforge::internal
