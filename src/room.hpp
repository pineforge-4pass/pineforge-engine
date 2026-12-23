#pragma once

#include <memory>
#include <new>
#include <utility>

namespace pineforge::detail {

// The room of a large value that not every fill has. An optional clears all of its room
// before anybody knows whether a value comes into it.
template <class T>
class Room {
public:
    Room() noexcept {} // not constexpr, or the compiler clears the room again
    ~Room() { clear(); }
    Room(const Room&) = delete;
    Room& operator=(const Room&) = delete;
    T& emplace() {
        clear();
        ::new (static_cast<void*>(std::addressof(value_))) T;
        made_ = true;
        return value_;
    }
    T& emplace(const T& from) {
        clear();
        ::new (static_cast<void*>(std::addressof(value_))) T(from);
        made_ = true;
        return value_;
    }
    // Each field is written once, with the value it gets here.
    template <class First, class Second, class... More>
    T& emplace(First&& first, Second&& second, More&&... more) {
        clear();
        ::new (static_cast<void*>(std::addressof(value_)))
            T{std::forward<First>(first), std::forward<Second>(second), std::forward<More>(more)...};
        made_ = true;
        return value_;
    }
    explicit operator bool() const noexcept { return made_; }
    T& operator*() noexcept { return value_; }
    T* operator->() noexcept { return std::addressof(value_); }

private:
    void clear() noexcept {
        if (made_) value_.~T();
        made_ = false;
    }
    union { T value_; };
    bool made_ = false;
};

} // namespace pineforge::detail
