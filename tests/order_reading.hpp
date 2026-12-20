// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <iostream>

namespace order_reading {

template<class T, std::size_t N>
void print(const std::array<T, N>& values) {
    for (const auto value : values) std::cerr << ' ' << value;
}

template<class T, std::size_t N>
int compare(const char* name, const std::array<T, N>& expected,
            const std::array<T, N>& actual) {
    if (expected == actual) return 0;
    std::cerr << "FAIL " << name << ": expected";
    print(expected);
    std::cerr << ", actual";
    print(actual);
    std::cerr << '\n';
    return 1;
}

} // namespace order_reading
