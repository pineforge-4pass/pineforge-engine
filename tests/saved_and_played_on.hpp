#pragma once
// An indicator is stopped, saved, loaded into another object and played on. It
// has to answer bit by bit what the never stopped one answers, and at the end
// both have to save the same bytes. The bytes also see a field that no answer
// shows.
#include "saved_in_blocks.hpp"
#include "saved_places.hpp"

#include <pineforge/na.hpp>
#include <pineforge/save/value.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <tuple>
#include <vector>

namespace saved_test {

inline int failures = 0;

inline void expect(bool good, const std::string& what) {
    if (good) return;
    ++failures;
    std::printf("FAIL %s\n", what.c_str());
}

template<class T>
std::string bytes_of(const T& value) {
    return saved_by([&value](pineforge::save::Writer& out) { pineforge::save::write(out, value); });
}
template<class T>
void load(const std::string& bytes, T& value) {
    loaded_by(bytes, [&value](pineforge::save::Reader& in) { pineforge::save::read(in, value); });
}
// Whether the bytes are refused with a reason.
template<class T>
bool refuses(const std::string& bytes, T& value) {
    try {
        load(bytes, value);
    } catch (const pineforge::save::Refused& refused) {
        return refused.what()[0] != '\0';
    }
    return false;
}

// One call of an indicator. A bar can be calculated again with other numbers,
// and some bars bring no value.
struct Call {
    double value = 0, high = 0, low = 0, volume = 0;
    bool condition = false;
    bool again = false;
    int bar = 0;
};

inline std::vector<Call> calls(int bars = 400) {
    std::vector<Call> result;
    std::uint64_t seed = 88172645463325252ull;
    const auto below = [&seed](std::uint64_t limit) {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return static_cast<double>(seed % limit);
    };
    double price = 100;
    for (int bar = 0; bar < bars; ++bar) {
        const auto add = [&](bool again) {
            Call call;
            call.value = price;
            call.high = price + below(100) / 64;
            call.low = price - below(100) / 64;
            call.volume = 10 + below(500);
            call.condition = below(5) == 0;
            call.again = again;
            call.bar = bar;
            if (below(23) == 0) call.value = call.high = call.low = pineforge::na<double>();
            result.push_back(call);
        };
        if (bar % 29 > 3) price += (below(2001) - 1000) / 700;   // else the price stands still
        add(false);
        while (below(4) == 0) {
            price += (below(2001) - 1000) / 900;
            add(true);
        }
    }
    return result;
}

// The bytes of a new object in memory that was filled before: a member that
// nobody sets would save what lay there.
template<class Make>
std::string bytes_of_new(Make make, int filling) {
    using T = decltype(make());
    std::vector<std::max_align_t> place(sizeof(T) / sizeof(std::max_align_t) + 1);
    std::memset(place.data(), filling, sizeof(T));
    T* const object = new (place.data()) T(make());
    const auto bytes = bytes_of(*object);
    object->~T();
    return bytes;
}

// `make` builds the indicator, `step` makes one call of it.
template<class Make, class Step>
void played_on(const std::string& name, Make make, Step step) {
    expect(bytes_of_new(make, 0) == bytes_of_new(make, 0xff), name + ": a new one has a member that nobody set");
    const auto all = calls();
    auto never_stopped = make();
    std::vector<std::string> states{bytes_of(never_stopped)}, answers;
    for (const auto& call : all) {
        answers.push_back(bytes_of(step(never_stopped, call)));
        states.push_back(bytes_of(never_stopped));
    }
    // Into a new object, into one that is made by the reader itself, as it does
    // inside of a list, and into one that has seen other inputs. What the line
    // forgets stays behind in the last two.
    auto used = make();
    for (std::size_t i = all.size() / 2; i-- > 0;) step(used, all[i]);
    for (std::size_t stop = 0; stop <= all.size(); stop += kThin * (stop < 40 ? 3 : 41)) {
        // Farther than the windows of these tests reach back. The one of several
        // pages never fills here.
        const std::size_t end = std::min(all.size(), stop + 150);
        const auto goes_on = [&](auto& loaded, const char* into) {
            const auto at = name + ", into " + into + ", call " + std::to_string(stop);
            load(states[stop], loaded);
            expect(bytes_of(loaded) == states[stop], at + ": what comes back is not what was saved");
            std::size_t next = stop;
            while (next < end && bytes_of(step(loaded, all[next])) == answers[next]) ++next;
            expect(next == end, at + ": another answer at call " + std::to_string(next));
            if (next == end)
                expect(bytes_of(loaded) == states[end], at + ": another state at call " + std::to_string(end));
        };
        auto fresh = make();
        goes_on(fresh, "a new one");
        auto blank = pineforge::save::blank<decltype(make())>();
        goes_on(blank, "a blank one");
        goes_on(used, "a used one");
    }
}

// The step of an indicator with one input.
inline constexpr auto of_value = [](auto& indicator, const Call& call) {
    return call.again ? indicator.recompute(call.value) : indicator.compute(call.value);
};
// The step of an indicator with the inputs that `inputs` takes out of a call.
template<class Inputs>
auto of(Inputs inputs) {
    return [inputs](auto& indicator, const Call& call) {
        return std::apply(
            [&](const auto&... in) {
                return call.again ? indicator.recompute(in...) : indicator.compute(in...);
            },
            inputs(call));
    };
}

} // namespace saved_test
