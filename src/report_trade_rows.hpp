#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/mapped_pages.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/metrics_stream.hpp>
#include <pineforge/spill_curve_reader.hpp>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <string>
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
    detail::StoreLease lease_;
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
        constexpr auto id = std::is_same_v<T, TradeC> ? detail::Store::report :
            std::is_same_v<T, pf_equity_point_t> ? detail::Store::equity : detail::Store::output;
        if (detail::StoreMemory::current()) {
            const auto requested = std::min(count, capacity_) * sizeof(T);
            capacity_ = std::max<std::size_t>(1, lease_.resize(id, requested) / sizeof(T));
        }
        // A returned array may survive the run. Keep a charged direct
        // array's reservation before the header, aligned independently of T.
        if (count <= capacity_ && (!detail::StoreMemory::current() || lease_.bytes() >= count * sizeof(T))) {
            const auto bytes = sizeof(Header) + count * sizeof(T);
            const auto extra = lease_.bytes() ? sizeof(detail::StoreLease) : 0;
            if (extra > std::numeric_limits<std::size_t>::max() - bytes)
                throw std::bad_array_new_length();
            static_assert(sizeof(detail::StoreLease) % alignof(Header) == 0);
            auto* allocation = static_cast<std::byte*>(::operator new(bytes + extra));
            if (extra) ::new (allocation) detail::StoreLease(std::move(lease_));
            auto* owner = ::new (allocation + extra) Header{bytes + extra, count, nullptr};
            direct_ = ::new (owner + 1) T[count];
            return;
        }
        file_ = std::make_unique<detail::ScratchFile>();
        file_->set_directory(directory);
        file_->set_scratch_io_policy(policy);
        file_->bound_cache();
        file_->open("pineforge-report-trades");
        file_->attribute(id);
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
        lease_.reset();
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

    // A read maps the pages around its own too. A reader names the first row of
    // its walk in `rows` and gives back whole blocks of 64 KiB from there on.
    // Keep the trailing partial block until its last row has been visited.
    static void drop(const T* first, std::size_t count, bool last = true, const T* rows = nullptr) {
        const auto page = static_cast<std::uintptr_t>(::getpagesize());
        const auto block = rows ? std::max<std::uintptr_t>(page, 64 * 1024) : page;
        const auto address = reinterpret_cast<std::uintptr_t>(first);
        const auto walk = reinterpret_cast<std::uintptr_t>(rows ? rows : first);
        const auto start = std::max(address - address % block, walk - walk % page);
        auto end = address + count * sizeof(T);
        if (!last) end -= end % block;
        if (end > start && !detail::give_back_pages(reinterpret_cast<void*>(start), end - start))
            throw detail::ScratchIoError(errno, "release trade row window");
    }

    template<class Row, class Visit>
    static void visit(Row* rows, std::size_t count, std::size_t window, Visit visit_row) {
        for (std::size_t start = 0; start < count;) {
            const auto length = window ? std::min(window, count - start) : count - start;
            for (std::size_t i = start; i < start + length; ++i) visit_row(rows[i]);
            if (window) drop(rows + start, length, start + length == count, rows);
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
            const auto bytes = sizeof(Header) + owner->peak * sizeof(T);
            if (owner->bytes > bytes) {
                auto* lease = reinterpret_cast<detail::StoreLease*>(owner) - 1;
                lease->~StoreLease();
                ::operator delete(lease);
            } else ::operator delete(owner);
        }
    }

    struct Deleter {
        void operator()(T* rows) const noexcept { release(rows); }
    };
};
using ReportTradeRows = ReportRows<TradeC>;

// Equity and hash arrays predate the row header. Keep their exact new[]
// allocation when they fit. Only mapped arrays need an ownership entry:
// free_report has neither the originating engine nor its storage policy.
template<class T>
class ReportArray {
    using Rows = ReportRows<T>;
    inline static std::mutex mutex_;
    inline static std::set<const T*> mappings_;
    std::unique_ptr<T[]> heap_;
    std::optional<Rows> rows_;
    std::size_t written_ = 0;
public:
    ReportArray(std::size_t count, std::size_t bytes, const std::string& directory,
                ScratchIoPolicy policy) {
        if (!count) return;
        if (count <= std::max<std::size_t>(1, bytes / sizeof(T))) {
            heap_.reset(new T[count]);
            // The caller fills it from its first row to its last.
            pineforge::detail::prefer_large_pages(heap_.get(), count * sizeof(T));
        } else rows_.emplace(count, CacheCapacity{bytes}, directory, policy);
    }
    void append(const T& row) {
        if (heap_) heap_[written_++] = row;
        else rows_->append(row);
    }
    template<class View>
    void append_range(const View& view, std::size_t first, std::size_t n) {
        if (!n) return;
        if (heap_) {
            view.copy(first, heap_.get() + written_, n);
            written_ += n;
        } else {
            view.visit(first, n, [&](const T& row) { rows_->append(row); });
        }
    }
    T* finish() {
        if (!rows_) return heap_.release();
        std::unique_ptr<T[], typename Rows::Deleter> result(rows_->finish());
        const std::lock_guard<std::mutex> lock(mutex_);
        mappings_.insert(result.get());
        return result.release();
    }
    static std::size_t window(const T* rows) noexcept {
        if (!rows) return 0;
        const std::lock_guard<std::mutex> lock(mutex_);
        return mappings_.count(rows) ? Rows::window(rows) : 0;
    }
    static void release(T* rows) noexcept {
        if (!rows) return;
        bool mapped;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            mapped = mappings_.erase(rows) != 0;
        }
        if (mapped) Rows::release(rows);
        else delete[] rows;
    }
};

// A metric walk over a writable mapping must not pin every visited page.
// Use the same block reader as a scratch curve and drop each copied block.
template<class Visit>
void visit_report_curve(const pf_equity_point_t* points, std::int64_t count, Visit visit) {
    if (!ReportArray<pf_equity_point_t>::window(points)) {
        visit(metrics::ArrayCurve(points, count));
        return;
    }
    const metrics::ScratchCurveReader reader{points, count,
        [](const void* p, std::int64_t first, std::int64_t n, pf_equity_point_t* out) {
            const auto* rows = static_cast<const pf_equity_point_t*>(p);
            std::copy_n(rows + first, n, out);
            ReportRows<pf_equity_point_t>::drop(rows + first, n, true, rows);
        }};
    visit(metrics::SpillCurve(reader));
}

} // namespace pineforge::internal
