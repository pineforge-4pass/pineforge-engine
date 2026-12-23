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
        iterator(const RuntimeChildren* parent, int index) : parent_(parent), index_(index) {}
        const RuntimeChildren* parent_ = nullptr;
        int index_ = 0;
        // The next equal time by its number and its value, the next single one by its place.
        int equal_ = 1, single_ = 0;
        double equal_time_ = 0;
        Bar child_{};
    };
    iterator begin() const;
    iterator end() const { return {this, subdivision_.ratio}; }
    std::size_t size() const { return static_cast<std::size_t>(subdivision_.ratio); }
private:
    friend class iterator;
    Bar bar_;
    RuntimeSubdivision subdivision_;
    // The four points of the path, the lengths of its three legs and of all.
    double point_[4]{}, leg_[3]{}, length_ = 0;
    double slice_ = 0, last_volume_ = 0;
    // The children close at the equal times 1/parts_, 2/parts_, ... and at up to
    // two single times among them. The path ends at 1, so 2 stands for no time.
    double parts_ = 1, single_times_[3] = {2, 2, 2};
};

inline RuntimeChildren runtime_children(const Bar& bar, RuntimeSubdivision subdivision) {
    return RuntimeChildren(bar, subdivision);
}
} // namespace pineforge
