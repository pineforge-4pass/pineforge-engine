#pragma once

#include <pineforge/source/pine_adapter.hpp>

#include <cmath>
#include <iostream>
#include <optional>
#include <stdexcept>

namespace adapter_inputs {

using Adapter = pineforge::source::PineExecutionAdapter;

// Reach a private rule without changing the production interface.
template<class Tag, auto Member>
struct Access {
    friend auto member(Tag) { return Member; }
};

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
