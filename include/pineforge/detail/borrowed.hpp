// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace pineforge::detail {

// A function that stays with whoever built it and is only called from here. It is two
// words, where the function lies and how it is called: handing it on copies nothing and
// leaves nothing to take down. An argument can be written out in the call. A borrowed
// function with a name needs one that has a name too, or it points at what has gone.
template<class Call> class Borrowed;

template<class Result, class... Args>
class Borrowed<Result(Args...)> {
    template<class F>
    static constexpr bool own = std::is_same_v<std::remove_cv_t<std::remove_reference_t<F>>, Borrowed>;

public:
    Borrowed() = default;
    template<class F, std::enable_if_t<!own<F> && std::is_invocable_r_v<Result, F&, Args...>, int> = 0>
    Borrowed(F&& function) noexcept {
        hold(function);
    }
    // What is written out in an assignment is gone behind it.
    template<class F, std::enable_if_t<!own<F> && !std::is_lvalue_reference_v<F>, int> = 0>
    Borrowed& operator=(F&&) = delete;

    explicit operator bool() const noexcept { return call_ != nullptr; }
    Result operator()(Args... args) const { return call_(place_, std::forward<Args>(args)...); }

private:
    // A function that is no object has no place that an object could have.
    union Place {
        const void* object;
        void (*function)();
    };

    template<class F> static bool missing(const F&) noexcept { return false; }
    template<class F> static bool missing(F* const& function) noexcept { return !function; }
    template<class F> static bool missing(const std::function<F>& function) noexcept { return !function; }

    template<class F> void hold(F& function) noexcept {
        if constexpr (own<F>) {
            *this = function;
        } else if constexpr (std::is_function_v<F>) {
            place_.function = reinterpret_cast<void (*)()>(&function);
            call_ = &call<F>;
        } else if (!missing(function)) {
            place_.object = std::addressof(function);
            call_ = &call<F>;
        }
    }
    // A wrapper only names the function, and goes sooner than what it names.
    template<class F> void hold(std::reference_wrapper<F>& named) noexcept { hold(named.get()); }
    template<class F> void hold(const std::reference_wrapper<F>& named) noexcept { hold(named.get()); }

    template<class F> static F& at(Place place) noexcept {
        if constexpr (std::is_function_v<F>) return *reinterpret_cast<F*>(place.function);
        else return *static_cast<F*>(const_cast<void*>(place.object));
    }
    template<class F> static Result call(Place place, Args... args) {
        if constexpr (std::is_void_v<Result>) at<F>(place)(std::forward<Args>(args)...);
        else return at<F>(place)(std::forward<Args>(args)...);
    }

    Place place_{nullptr};
    Result (*call_)(Place, Args...) = nullptr;
};

} // namespace pineforge::detail
