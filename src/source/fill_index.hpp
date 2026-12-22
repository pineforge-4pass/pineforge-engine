#pragma once

#include <pineforge/detail/scratch_file.hpp>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>

namespace pineforge::source::detail {

// Bar numbers and queue tickets are already integer addresses. Keep the
// newest interval here and write earlier intervals at their own offsets.
// A hole in the file is an absent key, even when zero is a valid value.
// Reading the past never displaces the interval still being filled.
template<class Value>
class FillIndex {
    struct Cell {
        Value value;
        std::uint64_t present;
    };
    static_assert(sizeof(Cell) == 16);
    using Key = std::uint64_t;
    using Store = ::pineforge::detail::Store;
    Store id_;
    ::pineforge::detail::StoreLease lease_;
    ::pineforge::detail::ScratchFile file_;
    std::unique_ptr<Cell[]> window_;
    std::size_t capacity_ = 0, used_ = 0, count_ = 0;
    Key first_ = 0, extent_ = 0;
    mutable Key read_first_ = 0;
    mutable std::size_t read_count_ = 0;

    // After spill, reuse the end of the same allocation for old keys. A
    // late ticket can start the file before the first full interval flush.
    std::size_t read_slots() const {
        return extent_ && !file_.run_owned() ? std::min<std::size_t>(64, capacity_ / 2) : 0;
    }

    static Key offset(Key key) {
        if (key >= std::numeric_limits<Key>::max() / sizeof(Cell))
            throw ::pineforge::detail::ScratchIoError(EFBIG, "fill index offset");
        return key * sizeof(Cell);
    }

    void write(Key key, const Cell* cells, std::size_t count) {
        read_count_ = 0;
        file_.open("pineforge-fill-index");
        file_.attribute(id_);
        file_.write_positional(offset(key), cells, count * sizeof(Cell));
        extent_ = std::max(extent_, key + count);
    }

    void store(Key key, Cell cell) {
        if (capacity_ && !window_)
            capacity_ = lease_.resize(id_, capacity_ * sizeof(Cell)) / sizeof(Cell);
        if (!capacity_ || (used_ && key < first_)) {
            // A resting order can fill after a later ticket.
            write(key, &cell, 1);
            if (used_ > capacity_ - read_slots()) {
                // Keep the newest keys; make room for a read line even
                // when this late ticket was the first write to scratch.
                const auto n = read_slots();
                write(first_, window_.get(), n);
                std::move(window_.get() + n, window_.get() + used_, window_.get());
                first_ += n;
                used_ -= n;
            }
            return;
        }
        if (!window_) window_.reset(new Cell[capacity_]);
        if (used_ && key - first_ >= capacity_ - read_slots()) {
            write(first_, window_.get(), used_);
            used_ = 0;
        }
        if (!used_) first_ = key;
        const auto slot = static_cast<std::size_t>(key - first_);
        if (slot > used_) std::fill(window_.get() + used_, window_.get() + slot, Cell{});
        window_[slot] = cell;
        used_ = std::max(used_, slot + 1);
    }

public:
    FillIndex(CacheCapacity capacity, const std::string& directory, ScratchIoPolicy policy,
              Store id = Store::fill)
        : id_(id), capacity_(capacity.capacity_bytes / sizeof(Cell)) {
        file_.set_directory(directory);
        file_.set_scratch_io_policy(policy);
        file_.bound_cache();
    }

    std::size_t size() const noexcept { return count_; }
    std::size_t resident_size() const noexcept { return window_ ? capacity_ : 0; }

    // A completed-bar snapshot must survive the host and later writes to
    // its index. Copy the occupied prefix in bounded transfers, including
    // absent cells. Preserve the unflushed interval so a late fill still
    // updates the right side of the boundary after restore.
    FillIndex snapshot(const std::string& directory, ScratchIoPolicy policy) const {
        FillIndex saved(CacheCapacity{capacity_ * sizeof(Cell)}, directory, policy, id_);
        Cell block[256];
        for (Key first = 0; first < extent_;) {
            const auto n = static_cast<std::size_t>(std::min<Key>(256, extent_ - first));
            file_.read(offset(first), block, n * sizeof(Cell));
            saved.write(first, block, n);
            first += n;
        }
        if (used_ && !saved.lease_.resize(id_, capacity_ * sizeof(Cell), false)) {
            saved.capacity_ = 0;
            saved.write(first_, window_.get(), used_);
        } else if (used_) {
            saved.window_.reset(new Cell[capacity_]);
            std::copy_n(window_.get(), used_, saved.window_.get());
            saved.first_ = first_;
            saved.used_ = used_;
        }
        saved.count_ = count_;
        return saved;
    }

    std::optional<Value> find(Key key) const {
        Cell cell{};
        if (key >= first_ && key - first_ < used_)
            cell = window_[key - first_];
        else if (key < extent_) {
            const auto slots = read_slots();
            if (slots < 2) {
                file_.read(offset(key), &cell, sizeof(cell));
            } else {
                auto* line = window_.get() + (capacity_ - slots);
                if (key < read_first_ || key - read_first_ >= read_count_) {
                    const auto first = key - key % slots;
                    const auto n = std::min<Key>(slots, extent_ - first);
                    read_count_ = 0;
                    file_.read(offset(first), line, n * sizeof(Cell));
                    read_first_ = first;
                    read_count_ = n;
                }
                cell = line[key - read_first_];
            }
        }
        if (cell.present) return cell.value;
        return std::nullopt;
    }

    Value at(Key key) const {
        const auto value = find(key);
        if (!value)
            throw coded<std::out_of_range>(
                RunFailureCode::engine_invariant, {}, "unordered_map::at");
        return *value;
    }

    bool emplace(Key key, Value value) {
        if (find(key)) return false;
        store(key, {value, 1});
        ++count_;
        return true;
    }

    void assign(Key key, Value value) {
        const auto previous = find(key);
        if (previous && *previous == value) return;
        store(key, {value, 1});
        if (!previous) ++count_;
    }
};

} // namespace pineforge::source::detail
