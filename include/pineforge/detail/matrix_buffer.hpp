#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/list_limits.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/script_store.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge::detail {

[[noreturn, gnu::noinline, gnu::cold]] inline void matrix_too_large(std::uint64_t most) {
    throw coded<std::overflow_error>(
        RunFailureCode::pine_runtime_limit, {{"limit", "matrix_elements"}, {"max", most}},
        "Matrix is too large. Maximum size of the matrix is " + std::to_string(most)
            + " elements.");
}

// The end that a refused side or count names. Both are ints, so without a
// bound on cells the range of an int is what is left.
inline int matrix_end() noexcept {
    constexpr std::uint64_t widest = std::numeric_limits<int>::max();
    const auto most = list_limits().matrix.maximum();
    return static_cast<int>(most ? std::min(most, widest) : widest);
}

// The bytes of that many cells. One file has to hold them, so a matrix that
// nothing else ends has its end there.
inline std::size_t matrix_bytes(std::size_t count, std::size_t cell) {
    constexpr std::uint64_t widest = std::numeric_limits<std::int64_t>::max();
    if (count > widest / cell) matrix_too_large(widest / cell);
    return count * cell;
}

// The cells of a shape, checked before any memory is taken for them. Its
// sides are ints, so their product fits.
inline std::size_t matrix_extent(std::size_t rows, std::size_t cols) {
    constexpr std::size_t widest = std::numeric_limits<int>::max();
    const auto most = list_limits().matrix.maximum();
    if (most && rows && cols > most / rows) matrix_too_large(most);
    if (rows > widest || cols > widest) matrix_too_large(matrix_end());
    return rows * cols;
}

// A fixed shape has no resident row directory. If a complete plane cannot
// be charged, transfer one record at its computed ScratchFile offset. Never
// serialize an owning C++ object as bytes.
template<class T, bool = ElementSlots<T>::uses_store() ||
                         !std::is_trivially_copyable_v<T> || !std::is_default_constructible_v<T>>
class MatrixBuffer {
    static constexpr bool spillable =
        std::is_trivially_copyable_v<T> && std::is_default_constructible_v<T>;
    ScriptCacheCharge charge_;
    std::vector<T> values_;
    std::unique_ptr<ScratchFile> file_;
    std::size_t size_ = 0;
public:
    static constexpr bool slotted = false;
    MatrixBuffer() = default;
    MatrixBuffer(std::size_t count, std::size_t limit,
                 const std::shared_ptr<ScriptCacheBudget>& budget, const MatrixBuffer* = nullptr) {
        if (!count) return;
        const auto bytes = matrix_bytes(count, sizeof(T));
        if constexpr (spillable) {
            if (count > limit || !charge_.acquire(budget, bytes)) {
                ScratchFile::check_extent(bytes, 0);
                file_ = std::make_unique<ScratchFile>();
                file_->bound_cache();
                file_->open("pineforge-matrix");
                return;
            }
        }
        values_.reserve(count);
    }
    std::size_t size() const noexcept { return size_; }
    std::size_t resident() const noexcept { return values_.capacity(); }
    void append(const T& value) {
        if (file_) file_->write(size_ * sizeof(T), &value, sizeof(T));
        else values_.push_back(value);
        ++size_;
    }
    void set(std::size_t index, const T& value) {
        if (file_) file_->write(index * sizeof(T), &value, sizeof(T));
        else values_[index] = value;
    }
    template<class Emit>
    void visit(std::size_t index, Emit&& emit) const {
        if constexpr (spillable) {
            if (file_) {
                T value{};
                file_->read(index * sizeof(T), &value, sizeof(T));
                emit(std::as_const(value));
                return;
            }
        }
        emit(values_[index]);
    }
    T get(std::size_t index) const {
        if constexpr (spillable) {
            if (file_) {
                T value{};
                file_->read(index * sizeof(T), &value, sizeof(T));
                return value;
            }
        }
        return values_[index];
    }
};

// One plane, including for a trivially copyable graph handle. Replacements
// use the source owner even if a different scope is current at the call.
template<class T>
class MatrixBuffer<T, true> {
    std::shared_ptr<MapStoreHolder> holder_;
    ElementStore* store_;
public:
    static constexpr bool slotted = true;
    ElementSlots<T> slots;

    MatrixBuffer(std::size_t count, std::size_t, const std::shared_ptr<ScriptCacheBudget>&,
                 const MatrixBuffer* source = nullptr)
        : holder_(source ? source->holder_ : map_current_store()),
          store_(source ? source->store_ : &holder_->elements()), slots(*store_) {
        (void)matrix_bytes(count, sizeof(T));
        slots.reserve(count);
    }
    MatrixBuffer(const MatrixBuffer&) = default;
    MatrixBuffer(MatrixBuffer&&) noexcept = default;
    MatrixBuffer& operator=(MatrixBuffer&& other) noexcept {
        slots = std::move(other.slots);
        store_ = other.store_;
        holder_ = std::move(other.holder_);
        return *this;
    }
    ElementPin pin() const { return store_->pin(); }
    std::size_t size() const { return slots.size(); }
    std::size_t resident() const { return slots.uses_store() ? 0 : slots.size(); }
    void append(const T& value) { slots.append(value); }
    void set(std::size_t index, const T& value) { slots.set(index, value); }
    template<class Emit>
    void visit(std::size_t index, Emit&& emit) const {
        slots.visit(index, std::forward<Emit>(emit));
    }
    T get(std::size_t index) const { return slots.get(index); }
};

// Keep std::sort's ordering of equivalent keys on this platform, even when
// the permutation itself lives on scratch. A dereference borrows an index,
// never an address in an evictable page.
template<class T>
class MatrixIterator {
    struct Ref {
        MatrixBuffer<T>* buffer;
        std::size_t index;
        operator T() const { return buffer->get(index); }
        Ref& operator=(const T& value) {
            buffer->set(index, value);
            return *this;
        }
        Ref& operator=(const Ref& value) { return *this = static_cast<T>(value); }
        friend void swap(Ref lhs, Ref rhs) {
            const T tmp = lhs;
            lhs = rhs;
            rhs = tmp;
        }
    };
public:
    using value_type = T;
    using difference_type = std::ptrdiff_t;
    using pointer = void;
    using reference = Ref;
    using iterator_category = std::random_access_iterator_tag;

    MatrixIterator() = default;
    MatrixIterator(MatrixBuffer<T>& buffer, std::size_t index)
        : buffer_(&buffer), pos_(static_cast<difference_type>(index)) {}
    Ref operator*() const { return {buffer_, static_cast<std::size_t>(pos_)}; }
    Ref operator[](difference_type n) const { return *(*this + n); }
    MatrixIterator& operator++() { ++pos_; return *this; }
    MatrixIterator& operator--() { --pos_; return *this; }
    MatrixIterator operator++(int) { auto old = *this; ++*this; return old; }
    MatrixIterator operator--(int) { auto old = *this; --*this; return old; }
    MatrixIterator& operator+=(difference_type n) { pos_ += n; return *this; }
    MatrixIterator& operator-=(difference_type n) { pos_ -= n; return *this; }
    friend MatrixIterator operator+(MatrixIterator it, difference_type n) { return it += n; }
    friend MatrixIterator operator+(difference_type n, MatrixIterator it) { return it += n; }
    friend MatrixIterator operator-(MatrixIterator it, difference_type n) { return it -= n; }
    difference_type operator-(MatrixIterator it) const { return pos_ - it.pos_; }
    bool operator==(MatrixIterator it) const { return pos_ == it.pos_; }
    bool operator!=(MatrixIterator it) const { return pos_ != it.pos_; }
    bool operator<(MatrixIterator it) const { return pos_ < it.pos_; }
    bool operator>(MatrixIterator it) const { return pos_ > it.pos_; }
    bool operator<=(MatrixIterator it) const { return pos_ <= it.pos_; }
    bool operator>=(MatrixIterator it) const { return pos_ >= it.pos_; }
private:
    MatrixBuffer<T>* buffer_ = nullptr;
    difference_type pos_ = 0;
};

template<class T, class Less>
void matrix_sort(MatrixBuffer<T>& values, Less less) {
    std::sort(MatrixIterator<T>(values, 0), MatrixIterator<T>(values, values.size()), less);
}

} // namespace pineforge::detail
