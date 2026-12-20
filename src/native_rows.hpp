#pragma once

#include <pineforge/detail/native_rows.hpp>

namespace pineforge::detail {
// Read-only ownership of an emitted sequence. A copied result keeps its
// backing alive; an iterator never lends a reference into a reused window.
template<class T>
class PublishedRows {
    std::shared_ptr<const NativeRows<T>> rows_;
public:
    PublishedRows() = default;
    explicit PublishedRows(std::shared_ptr<const NativeRows<T>> rows) : rows_(std::move(rows)) {}
    std::size_t size() const noexcept { return rows_ ? rows_->size() : 0; }
    std::size_t capacity() const noexcept { return rows_ ? rows_->capacity() : 0; }
    bool empty() const noexcept { return !size(); }
    T operator[](std::size_t i) const { return (*rows_)[i]; }
    struct const_iterator {
        using iterator_category = std::input_iterator_tag;
        using value_type = T;
        using difference_type = std::ptrdiff_t;
        using reference = T;
        using pointer = void;
        const PublishedRows* owner = nullptr;
        std::size_t index = 0;
        T operator*() const { return (*owner)[index]; }
        const_iterator& operator++() { ++index; return *this; }
        const_iterator operator++(int) { auto old = *this; ++*this; return old; }
        bool operator==(const const_iterator& other) const {
            return owner == other.owner && index == other.index;
        }
        bool operator!=(const const_iterator& other) const { return !(*this == other); }
    };
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
};
} // namespace pineforge::detail
