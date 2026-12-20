#pragma once

#include <pineforge/runtime_context.hpp>
#include <iterator>

namespace pineforge {

// A single parent owns all the state required by its child iterators.
class RuntimeChildren {
public:
    RuntimeChildren(const Bar&, RuntimeSubdivision);
    class iterator {
    public:
        using value_type = Bar;
        using difference_type = std::ptrdiff_t;
        using iterator_category = std::input_iterator_tag;
        using reference = const Bar&;
        using pointer = const Bar*;
        iterator() = default;
        reference operator*() const { return child_; }
        pointer operator->() const { return &child_; }
        iterator& operator++();
        iterator operator++(int) { auto previous = *this; ++*this; return previous; }
        bool operator==(const iterator& rhs) const {
            return parent_ == rhs.parent_ && index_ == rhs.index_;
        }
        bool operator!=(const iterator& rhs) const { return !(*this == rhs); }
    private:
        friend class RuntimeChildren;
        iterator(const RuntimeChildren*, int);
        double next_time();
        const RuntimeChildren* parent_ = nullptr;
        int index_ = 0;
        int mandatory_ = 0, uniform_ = 1;
        std::int64_t extra_ = 0;
        Bar child_{};
    };
    iterator begin() const { return {this, 0}; }
    iterator end() const { return {this, subdivision_.ratio}; }
    std::size_t size() const { return static_cast<std::size_t>(subdivision_.ratio); }
private:
    friend class iterator;
    Bar bar_;
    RuntimeSubdivision subdivision_;
    double mandatory_[4]{};
    int kept_ = 0, uniform_count_ = 0;
    std::int64_t first_extra_ = 0;
    bool high_first_ = false;
};

inline RuntimeChildren runtime_children(const Bar& bar, RuntimeSubdivision subdivision) {
    return RuntimeChildren(bar, subdivision);
}
} // namespace pineforge
