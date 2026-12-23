#pragma once

#include <pineforge/series.hpp>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

namespace pineforge::detail {

// Share an indicator's allowance between its inputs and work arrays. Keep
// the I/O policy latched even if the first observation is in another scope.
inline WindowCacheCapacity ta_share(std::size_t parts, std::size_t part,
                                    WindowCacheCapacity cache = WindowCacheScope::current()) {
    const auto n = cache.private_pages();
    cache.pages = n / parts + (part < n % parts);
    return cache;
}

// std::sort needs a writable random-access iterator. No reference into a
// cache line may survive a second lookup (even the other side of a swap).
template<class T>
class TaWorkIterator {
    using Slots = WindowValues<T>;
    Slots* slots_ = nullptr;
    std::ptrdiff_t index_ = 0;

public:
    using iterator_category = std::random_access_iterator_tag;
    using value_type = T;
    using difference_type = std::ptrdiff_t;
    using pointer = void;
    struct reference {
        Slots* slots;
        std::size_t index;
        reference(Slots* owner, std::size_t i) : slots(owner), index(i) {}
        reference(const reference&) = default;
        operator T() const { return slots->read(index); }
        reference& operator=(T value) {
            slots->write(index, value);
            return *this;
        }
        reference& operator=(const reference& other) { return *this = T(other); }
        friend void swap(reference a, reference b) {
            const T saved = a;
            a = b;
            b = saved;
        }
    };

    TaWorkIterator() = default;
    explicit TaWorkIterator(Slots& slots) : slots_(&slots) {}
    reference operator*() const { return {slots_, static_cast<std::size_t>(index_)}; }
    reference operator[](difference_type n) const { return *(*this + n); }
    TaWorkIterator& operator++() { ++index_; return *this; }
    TaWorkIterator& operator--() { --index_; return *this; }
    TaWorkIterator operator++(int) { auto old = *this; ++*this; return old; }
    TaWorkIterator operator--(int) { auto old = *this; --*this; return old; }
    TaWorkIterator& operator+=(difference_type n) { index_ += n; return *this; }
    TaWorkIterator& operator-=(difference_type n) { index_ -= n; return *this; }
    TaWorkIterator operator+(difference_type n) const { auto it = *this; return it += n; }
    TaWorkIterator operator-(difference_type n) const { auto it = *this; return it -= n; }
    friend TaWorkIterator operator+(difference_type n, TaWorkIterator it) { return it += n; }
    difference_type operator-(TaWorkIterator it) const { return index_ - it.index_; }
    bool operator==(TaWorkIterator it) const { return index_ == it.index_; }
    bool operator!=(TaWorkIterator it) const { return index_ != it.index_; }
    bool operator<(TaWorkIterator it) const { return index_ < it.index_; }
    bool operator>(TaWorkIterator it) const { return index_ > it.index_; }
    bool operator<=(TaWorkIterator it) const { return index_ <= it.index_; }
    bool operator>=(TaWorkIterator it) const { return index_ >= it.index_; }
};

// A small checkpoint stays one flat allocation (assignment reuses it).
// Larger arrays go straight to WindowValues: no second resident page store,
// and no sort, clone or resize ever materializes a spilled array.
template<class T>
class TaSlots {
#ifdef PINEFORGE_READ_COUNTERS
    friend struct read_counters::Probe;
#endif
    using Slots = WindowValues<T>;
    std::vector<T> flat_;
    std::unique_ptr<Slots> backed_;
    WindowCacheCapacity cache_;

public:
    explicit TaSlots(std::size_t count = 0,
                     WindowCacheCapacity cache = WindowCacheScope::current())
        : cache_(ta_share(1, 0, cache)) {
        if (count && (count - 1) / Slots::kChunk >= cache_.page_limit())
            backed_ = std::make_unique<Slots>(count, T{}, cache_);
        else
            flat_.resize(count);
    }

    TaSlots(const TaSlots& other) : flat_(other.flat_), cache_(other.cache_) {
        if (other.backed_) backed_ = std::make_unique<Slots>(*other.backed_);
    }
    TaSlots& operator=(const TaSlots& other) {
        if (this == &other) return *this;
        if (other.backed_ || backed_ || cache_.pages != other.cache_.pages)
            *this = TaSlots(other);
        else {
            flat_ = other.flat_;
            cache_ = other.cache_;
        }
        return *this;
    }
    TaSlots(TaSlots&&) noexcept = default;
    TaSlots& operator=(TaSlots&&) noexcept = default;

    std::size_t size() const noexcept { return backed_ ? backed_->size() : flat_.size(); }
    bool empty() const noexcept { return size() == 0; }
    T operator[](std::size_t i) const {
#ifdef PINEFORGE_READ_COUNTERS
        if (!backed_ && read_counters::observer)
            read_counters::observer->access(this, i * sizeof(T), false);
#endif
        return backed_ ? backed_->read(i) : flat_[i];
    }
    // All slots in one block, for a loop that asks once where they lie. Null
    // when they lie elsewhere or when each read has to be told to an observer.
    const T* flat() const noexcept {
#ifdef PINEFORGE_READ_COUNTERS
        if (read_counters::observer) return nullptr;
#endif
        return backed_ ? nullptr : flat_.data();
    }
    T* flat() noexcept { return const_cast<T*>(static_cast<const TaSlots&>(*this).flat()); }
    void write(std::size_t i, T value) {
#ifdef PINEFORGE_READ_COUNTERS
        if (!backed_ && read_counters::observer)
            read_counters::observer->access(this, i * sizeof(T), true);
#endif
        if (backed_) backed_->write(i, value);
        else flat_[i] = value;
    }
    void reset(std::size_t count) { *this = TaSlots(count, cache_); }
    void grow(std::size_t count, std::size_t head) {
        // Called only when full. Copy in logical order and commit after the
        // last successful transfer, retaining the original on allocation failure.
        TaSlots next(0, cache_);
        const auto limit = cache_.page_limit();
        const auto total = count + flat_.capacity();
        if (backed_ || total < count || (total - 1) / Slots::kChunk >= limit) {
            next.backed_ = std::make_unique<Slots>(cache_);
            next.backed_->reset_storage(count, T{}, limit);
        } else {
            next.flat_.resize(count);
        }
#ifdef PINEFORGE_READ_COUNTERS
        const read_counters::Scan scan("grow");
        const auto* previous = backed_.get();
        if (read_counters::observer)
            read_counters::observer->grow(this, next.backed_.get(), next.flat_.capacity() * sizeof(T));
#endif
        for (std::size_t i = 0; i < size(); ++i) {
            next.write(i, (*this)[head]);
            if (++head == size()) head = 0;
        }
#ifdef PINEFORGE_READ_COUNTERS
        if (read_counters::observer) read_counters::observer->grown(this, previous);
#endif
        *this = std::move(next);
    }
    template<class Compare>
    void sort(Compare before) {
        if (backed_) {
            const TaWorkIterator<T> first(*backed_);
            std::sort(first, first + static_cast<std::ptrdiff_t>(size()), before);
        } else {
            std::sort(flat_.begin(), flat_.end(), before);
        }
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, flat_);
        if (backed_ && out.claim(backed_.get())) {
            out.metadata(sizeof(Slots));
            backed_->observe_owned_storage(out);
        }
    }
};

// Chronological ring for the push/trim/undo protocol. The extra push slot
// is real storage; it is subject to the same allowance as every other slot.
class TaSamples {
#ifdef PINEFORGE_READ_COUNTERS
    friend struct read_counters::Probe;
#endif
    TaSlots<double> slots_;
    std::size_t head_ = 0;
    std::size_t size_ = 0;

    std::size_t slot(std::size_t i) const noexcept {
        const auto pos = head_ + i;
        return pos < slots_.size() ? pos : pos - slots_.size();
    }
    void ensure_room() {
        if (size_ < slots_.size()) return;
        slots_.grow(size_ ? size_ * 2 : 8, head_);
        head_ = 0;
    }

public:
    explicit TaSamples(WindowCacheCapacity cache = WindowCacheScope::current())
        : slots_(0, cache) {}
    std::size_t size() const noexcept { return size_; }
    std::size_t capacity() const noexcept { return slots_.size(); }
    bool empty() const noexcept { return !size_; }
    double operator[](std::size_t i) const { return slots_[slot(i)]; }
    double front() const { return slots_[head_]; }
    double back() const { return (*this)[size_ - 1]; }
    void replace_back(double value) { slots_.write(slot(size_ - 1), value); }
    void push_back(double value) {
        ensure_room();
        slots_.write(slot(size_), value);
        ++size_;
    }
    void push_front(double value) {
        ensure_room();
        const auto next = head_ ? head_ - 1 : slots_.size() - 1;
        slots_.write(next, value);
        head_ = next;
        ++size_;
    }
    void pop_front() noexcept {
        head_ = slot(1);
        --size_;
    }
    void pop_back() noexcept { --size_; }
    void release() {
        slots_.reset(0);
        head_ = size_ = 0;
    }
    // Oldest first. Where the values lie is asked once, not at each of them.
    class Iterator {
        const TaSamples* owner_;
        const double* values_;
        std::size_t index_, slot_, slots_;

    public:
        Iterator(const TaSamples& owner, std::size_t index)
            : owner_(&owner), values_(owner.slots_.flat()), index_(index),
              slot_(owner.slot(index)), slots_(owner.slots_.size()) {}
        double operator*() const { return values_ ? values_[slot_] : (*owner_)[index_]; }
        Iterator& operator++() {
            ++index_;
            if (++slot_ == slots_) slot_ = 0;
            return *this;
        }
        Iterator& operator--() {
            --index_;
            slot_ = slot_ ? slot_ - 1 : slots_ - 1;
            return *this;
        }
        bool operator!=(const Iterator& other) const { return index_ != other.index_; }
    };
    Iterator begin() const { return {*this, 0}; }
    Iterator end() const { return {*this, size_}; }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        slots_.observe_owned_storage(out);
    }
};

} // namespace pineforge::detail
