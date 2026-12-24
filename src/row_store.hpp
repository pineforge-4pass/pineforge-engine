#pragma once

#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/spill_curve_reader.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace pineforge::internal {

// The engine's vector is the write batch, including the editable last row.
// The file contains complete preceding batches, at their logical offsets.
template<class T>
class RowPrefix {
    static_assert(std::is_trivially_copyable_v<T>);
    std::unique_ptr<detail::ScratchFile> file_;
    std::size_t count_ = 0;

    static std::uint64_t offset(std::size_t i) {
        if (i > std::numeric_limits<std::uint64_t>::max() / sizeof(T))
            throw std::length_error("recorded row offset exhausted");
        return i * sizeof(T);
    }
public:
    std::size_t disk_rows() const noexcept { return count_; }
    bool opened() const noexcept { return file_ != nullptr; }
    void clear() noexcept { file_.reset(); count_ = 0; }
    void append(const T* rows, std::size_t n, const std::string& directory, ScratchIoPolicy io) {
        if (!n) return;
        if (n > std::numeric_limits<std::size_t>::max() - count_)
            throw std::length_error("recorded row count exhausted");
        if (!file_) {
            auto file = std::make_unique<detail::ScratchFile>();
            if constexpr (std::is_same_v<T, pf_equity_point_t>)
                file->set_store(detail::ScratchStore::curve);
            file->set_directory(directory);
            file->set_scratch_io_policy(io);
            file->bound_cache();
            file->open("pineforge-rows");
            file_ = std::move(file);
        }
        file_->write_positional(offset(count_), rows, offset(n));
        count_ += n;
    }
    // Reserve only the final partial growth step. Smaller vectors keep their
    // normal growth and a full batch stays resident until its successor.
    void prepare(std::vector<T>& tail, std::size_t bytes, const std::string& directory,
                 ScratchIoPolicy io) {
        const auto limit = capacity(bytes);
        if (tail.size() >= limit) {
            append(tail.data(), tail.size(), directory, io);
            tail.clear();
        }
        if (tail.size() == tail.capacity() && tail.size() > limit / 2)
            tail.reserve(limit);
    }
    static std::size_t capacity(std::size_t bytes) noexcept {
        return std::max<std::size_t>(1, bytes / sizeof(T));
    }
    void trim(std::vector<T>& tail, std::size_t bytes, const std::string& directory,
              ScratchIoPolicy io) {
        const auto limit = capacity(bytes);
        if (tail.capacity() <= limit) return;
        const auto n = tail.size() > limit ? tail.size() - 1 : 0;
        std::vector<T> keep;
        keep.reserve(limit);
        keep.insert(keep.end(), tail.begin() + n, tail.end());
        append(tail.data(), n, directory, io);
        tail.swap(keep);
    }
    void reset(std::vector<T>& tail, std::size_t bytes) noexcept {
        clear();
        tail.clear();
        if (tail.capacity() > capacity(bytes)) std::vector<T>().swap(tail);
    }
    void replace(std::vector<T>& tail, std::size_t i, const T& row) {
        if (i < count_) file_->write_positional(offset(i), &row, sizeof(T));
        else tail.at(i - count_) = row;
    }
    void read(std::size_t first, T* dst, std::size_t n) const {
        if (first > count_ || n > count_ - first)
            throw std::out_of_range("recorded row prefix");
        if (n) file_->read(offset(first), dst, offset(n));
    }
    // Stage a restored history in a fresh owner. The caller publishes both
    // parts only after every source read and destination write succeeds.
    template<class Read>
    std::vector<T> restore(std::size_t total, std::size_t bytes, const std::string& directory,
                           ScratchIoPolicy io, Read source) {
        const auto held = std::min(total, capacity(bytes));
        const auto cold = total - held;
        while (count_ < cold) {
            std::array<T, 4096 / sizeof(T)> block;
            const auto n = std::min(block.size(), cold - count_);
            source(count_, block.data(), n);
            append(block.data(), n, directory, io);
        }
        std::vector<T> tail(held);
        if (held) source(cold, tail.data(), held);
        return tail;
    }

    class View {
        const RowPrefix& prefix_;
        const std::vector<T>& tail_;
    public:
        View(const RowPrefix& prefix, const std::vector<T>& tail) : prefix_(prefix), tail_(tail) {}
        std::size_t size() const noexcept { return prefix_.count_ + tail_.size(); }
        std::size_t resident() const noexcept { return tail_.size(); }
        void copy(std::size_t first, T* dst, std::size_t n) const {
            if (first > size() || n > size() - first) throw std::out_of_range("recorded rows");
            if (first < prefix_.count_) {
                const auto cold = std::min(n, prefix_.count_ - first);
                prefix_.read(first, dst, cold);
                n -= cold;
                dst += cold;
                first += cold;
            }
            if (n) std::copy_n(tail_.data() + (first - prefix_.count_), n, dst);
        }
        T operator[](std::size_t i) const {
            if (i >= prefix_.count_) return tail_.at(i - prefix_.count_);
            T row;
            prefix_.read(i, &row, 1);
            return row;
        }
        template<class Visit>
        void visit(std::size_t first, std::size_t n, Visit visit_row) const {
            if (first > size() || n > size() - first) throw std::out_of_range("recorded rows");
            while (n && first < prefix_.count_) {
                std::array<T, 4096 / sizeof(T)> block;
                const auto take = std::min({n, block.size(), prefix_.count_ - first});
                prefix_.read(first, block.data(), take);
                for (std::size_t i = 0; i < take; ++i) visit_row(block[i]);
                first += take;
                n -= take;
            }
            for (std::size_t i = 0; i < n; ++i) visit_row(tail_[first - prefix_.count_ + i]);
        }
        metrics::ScratchCurveReader reader() const {
            return {this, static_cast<std::int64_t>(size()),
                [](const void* context, std::int64_t first, std::int64_t n, pf_equity_point_t* dst) {
                    static_cast<const View*>(context)->copy(first, dst, n);
                }};
        }
    };
    View view(const std::vector<T>& tail) const { return {*this, tail}; }
};

// The last points of a curve while the book is flat. They are all alike, so only their times are
// kept, and bars that follow each other without a gap are one entry. The engine's vector does
// without these points until somebody reads it (EquityCurve).
class FlatPoints {
    struct Bars {
        std::int64_t first;
        std::size_t count;
    };
    static constexpr std::size_t kMost = 4096; // entries, so 64 KiB
    std::vector<Bars> bars_;
    std::size_t count_ = 0;   // of all of them
    std::int64_t length_ = 0; // from one bar to the next
    double equity_ = 0.0;
public:
    std::size_t size() const noexcept { return count_; }
    double equity() const noexcept { return equity_; }
    void clear() noexcept { bars_.clear(); count_ = 0; }
    // So many more. Not if they are unlike those before them, or if there were too many gaps.
    bool add(std::int64_t first, std::int64_t length, std::size_t count, double equity) noexcept {
        if (count_ && (length != length_ || std::memcmp(&equity, &equity_, sizeof equity))) return false;
        if (count_ && bars_.back().first + static_cast<std::int64_t>(bars_.back().count) * length == first) {
            bars_.back().count += count;
        } else {
            if (bars_.size() == kMost) return false;
            try {
                bars_.push_back({first, count});
            } catch (const std::bad_alloc&) {
                return false;
            }
        }
        count_ += count;
        length_ = length;
        equity_ = equity;
        return true;
    }
    bool add(const pf_equity_point_t& point) noexcept {
        constexpr double flat = 0.0;
        return count_ && !std::memcmp(&point.open_profit, &flat, sizeof flat)
            && add(point.time_ms, length_, 1, point.equity);
    }
    template<class Visit>
    void visit(Visit visit_row) const {
        pf_equity_point_t point{0, equity_, 0.0};
        for (const auto& bars : bars_) {
            point.time_ms = bars.first;
            for (auto left = bars.count; left; --left, point.time_ms += length_) visit_row(point);
        }
    }
};

struct RowStores {
    std::size_t bytes = std::numeric_limits<std::size_t>::max();
    RowPrefix<pf_equity_point_t> equity;
    RowPrefix<std::uint64_t> hashes;
    RowPrefix<std::int64_t> opens, ends;
    FlatPoints flat; // behind the engine's vector
};

} // namespace pineforge::internal
