#pragma once

#include <pineforge/source/pine_adapter.hpp>

#include <cmath>
#include <iostream>
#include <optional>
#include <stdexcept>

namespace adapter_inputs {

using Adapter = pineforge::source::PineExecutionAdapter;
using Family = pineforge::source::PineOrderFamily;
using Row = pineforge::source::PlacementSnapshot;
using Table = pineforge::source::PlacementTable;

// Reach the policy counters without changing the production interface.
template<class Tag, auto Member>
struct Access {
    friend auto member(Tag) { return Member; }
};

struct SweepState { friend auto member(SweepState); };
struct Count { friend auto member(Count); };
template struct Access<SweepState, &Adapter::retired_row_scratch_>;
template struct Access<Count, &Adapter::count_live>;

inline void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

// The input controls run independently of the external result.
template<class T>
void compare(const char* name, T actual, std::optional<T> expected) {
    if (!expected) {
        std::cout << name << ": NOT COMPARED (reading missing), actual="
                  << actual << ", expected=missing\n";
        return;
    }
    if (actual != *expected || (actual == 0 && std::signbit(actual) != std::signbit(*expected))) {
        std::cerr << name << ": FAIL actual=" << actual << ", expected=" << *expected << '\n';
        throw std::runtime_error(name);
    }
}

} // namespace adapter_inputs
