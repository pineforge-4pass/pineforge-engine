// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/order_action.hpp>

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

namespace pineforge::detail {

// A vector whose first rows can leave without moving the others. Their places stay free in
// front until a new row finds none at the end, so it never takes more memory than a vector
// that has held as many rows. The rows lie one behind the other, and whatever changes the
// list can move them, as in a vector.
template<class Row, class Allocator = std::allocator<Row>>
class RowList {
    using Rows = std::vector<Row, Allocator>;
    Rows rows_;
    std::size_t first_ = 0; // so many free places in front, with nothing in them

    static void count_moved(std::ptrdiff_t rows) {
        order_action::count_work(&order_action::TradeWork::moved_rows, static_cast<std::uint64_t>(rows));
    }
    void close_gap() {
        count_moved(end() - begin());
        rows_.erase(rows_.begin(), begin());
        first_ = 0;
    }

public:
    using value_type = Row;
    using size_type = std::size_t;
    using iterator = typename Rows::iterator;
    using const_iterator = typename Rows::const_iterator;

    RowList() = default;
    RowList(std::initializer_list<Row> rows) : rows_(rows) {}
    RowList(const RowList& other) : rows_(other.begin(), other.end()) {}
    RowList(RowList&& other) noexcept
        : rows_(std::move(other.rows_)), first_(std::exchange(other.first_, 0)) {}
    RowList& operator=(const RowList& other) {
        if (this == &other) return *this;
        rows_.assign(other.begin(), other.end());
        first_ = 0;
        return *this;
    }
    RowList& operator=(RowList&& other) noexcept {
        rows_ = std::move(other.rows_);
        first_ = std::exchange(other.first_, 0);
        return *this;
    }
    // A copy, for whoever keeps the rows in a vector.
    operator Rows() const { return Rows(begin(), end()); }
    // The vector itself, without free places in front.
    Rows& vector() {
        if (first_) close_gap();
        return rows_;
    }

    iterator begin() noexcept { return rows_.begin() + static_cast<std::ptrdiff_t>(first_); }
    iterator end() noexcept { return rows_.end(); }
    const_iterator begin() const noexcept { return rows_.begin() + static_cast<std::ptrdiff_t>(first_); }
    const_iterator end() const noexcept { return rows_.end(); }
    auto rbegin() noexcept { return std::make_reverse_iterator(end()); }
    auto rend() noexcept { return std::make_reverse_iterator(begin()); }
    auto rbegin() const noexcept { return std::make_reverse_iterator(end()); }
    auto rend() const noexcept { return std::make_reverse_iterator(begin()); }

    std::size_t size() const noexcept { return rows_.size() - first_; }
    bool empty() const noexcept { return !size(); }
    std::size_t capacity() const noexcept { return rows_.capacity(); }
    Row* data() noexcept { return rows_.data() + first_; }
    const Row* data() const noexcept { return rows_.data() + first_; }
    Row& operator[](std::size_t i) noexcept { return rows_[first_ + i]; }
    const Row& operator[](std::size_t i) const noexcept { return rows_[first_ + i]; }
    Row& at(std::size_t i) { return i < size() ? (*this)[i] : rows_.at(rows_.size()); }
    const Row& at(std::size_t i) const { return i < size() ? (*this)[i] : rows_.at(rows_.size()); }
    Row& front() noexcept { return (*this)[0]; }
    const Row& front() const noexcept { return (*this)[0]; }
    Row& back() noexcept { return rows_.back(); }
    const Row& back() const noexcept { return rows_.back(); }

    template<class... Values>
    Row& emplace_back(Values&&... values) {
        if (!first_ || rows_.size() < rows_.capacity())
            return rows_.emplace_back(std::forward<Values>(values)...);
        Row row(std::forward<Values>(values)...); // it can come from a row that moves now
        close_gap();
        return rows_.emplace_back(std::move(row));
    }
    void push_back(Row&& row) { emplace_back(std::move(row)); }
    void push_back(const Row& row) { emplace_back(row); }
    void clear() noexcept {
        rows_.clear();
        first_ = 0;
    }
    void reserve(std::size_t count) {
        if (count > capacity()) vector().reserve(count);
    }
    void resize(std::size_t count) {
        if (!count) return clear();
        if (count > size() && first_) close_gap();
        rows_.resize(first_ + count);
    }
    // The shorter side moves: the rows ahead of those that leave, or the ones behind them.
    iterator erase(const_iterator from, const_iterator to) {
        const auto ahead = from - std::as_const(*this).begin(), count = to - from;
        const auto behind = std::as_const(*this).end() - to;
        if (!count || ahead >= behind) {
            count_moved(count ? behind : 0);
            rows_.erase(from, to);
            if (empty()) clear();
            return begin() + ahead;
        }
        count_moved(ahead);
        const auto kept = std::move_backward(begin(), begin() + ahead, begin() + ahead + count);
        for (auto row = begin(); row != kept; ++row) static_cast<void>(Row(std::move(*row)));
        first_ += static_cast<std::size_t>(count);
        return begin() + ahead;
    }
    iterator erase(const_iterator row) { return erase(row, row + 1); }
    // As for any other living table, see detail::make_room.
    friend void make_room(RowList& list) { make_room(list.vector()); }
};

// Small rows in a ring of places. The first one goes behind the last without moving another, also where every place
// is taken, and one in the middle moves the shorter side. So the ring needs no more places than it has held rows. A
// row that leaves keeps its place, now the one behind the last, until another row comes there.
template<class T, class Allocator = std::allocator<T>>
class RowRing {
    std::vector<T, Allocator> rows_;
    std::size_t first_ = 0, size_ = 0;

    // Behind the end of the vector the places go on at its beginning.
    std::size_t place(std::size_t slot) const noexcept {
        const auto at = first_ + slot;
        return at < rows_.size() ? at : at - rows_.size();
    }

public:
    RowRing() = default;
    RowRing(const RowRing&) = default; // each row has the place it had
    RowRing(RowRing&& other) noexcept
        : rows_(std::move(other.rows_)), first_(std::exchange(other.first_, 0)),
          size_(std::exchange(other.size_, 0)) {}
    RowRing& operator=(RowRing other) noexcept {
        rows_.swap(other.rows_);
        first_ = other.first_;
        size_ = other.size_;
        return *this;
    }

    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return !size_; }
    std::size_t places() const noexcept { return rows_.size(); }
    // The slot behind the last row can be asked, too, as long as not every place is taken.
    T& operator[](std::size_t slot) noexcept { return rows_[place(slot)]; }
    const T& operator[](std::size_t slot) const noexcept { return rows_[place(slot)]; }
    T& back() noexcept { return (*this)[size_ - 1]; }

    // One more place behind the last row, with this in it. All places are taken.
    void widen(T value) {
        std::rotate(rows_.begin(), rows_.begin() + static_cast<std::ptrdiff_t>(first_), rows_.end());
        first_ = 0;
        rows_.push_back(value);
    }
    // What lies in the place behind the last row becomes a row.
    void extend() noexcept { ++size_; }
    void push_back(T value) {
        if (size_ == rows_.size()) widen(value);
        else (*this)[size_] = value;
        extend();
    }

    // The row in this slot goes behind the others.
    void to_back(std::size_t slot) noexcept {
        const T moved = (*this)[slot];
        const auto behind = size_ - 1 - slot;
        order_action::count_work(&order_action::TradeWork::queue_moves, std::min(slot, behind));
        if (slot < behind) {
            for (auto at = slot; at; --at) (*this)[at] = (*this)[at - 1];
            // That leaves the first place free. What lies behind the last row changes places with it. Where every
            // place is taken the two are one.
            rows_[first_] = (*this)[size_];
            (*this)[size_] = moved;
            first_ = place(1);
        } else {
            for (auto at = slot; at < slot + behind; ++at) (*this)[at] = (*this)[at + 1];
            back() = moved;
        }
    }
    void erase(std::size_t slot) noexcept {
        to_back(slot);
        --size_;
    }
    // Never up: the last rows leave.
    void resize(std::size_t count) noexcept { size_ = count; }
    void clear() noexcept { first_ = size_ = 0; }
    // As for any other living table, see detail::make_room.
    friend void make_room(RowRing& ring) { make_room(ring.rows_); }
};

} // namespace pineforge::detail
