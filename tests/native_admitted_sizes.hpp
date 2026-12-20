// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <charconv>
#include <cstdint>
#include <stdexcept>

namespace native_size_fixture {

// derived from rule 18 and the 1e-8 unit
// The generated FIFO books use positive cash quotients. Read eight places
// from the shortest fixed spelling, padding on the right and never rounding.
inline std::uint64_t step_count(double quantity) {
    char digits[64];
    const auto end = std::to_chars(digits, digits + sizeof digits, quantity, std::chars_format::fixed);
    if (end.ec != std::errc{}) throw std::out_of_range("fixture quantity");
    auto p = digits;
    std::uint64_t count = 0;
    while (p != end.ptr && *p != '.') count = 10 * count + (*p++ - '0');
    if (p != end.ptr) ++p;
    for (int i = 0; i < 8; ++i)
        count = 10 * count + (p == end.ptr ? 0 : *p++ - '0');
    return count;
}

inline double booked(double quantity) {
    return step_count(quantity) * 1e-8;
}

template<class Case>
Case admitted(Case c) {
    for (double& q : c.lots) q = booked(q);
    c.units = booked(c.units);
    return c;
}

} // namespace native_size_fixture
