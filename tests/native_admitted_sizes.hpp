// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace native_size_fixture {

// docs/pages/native-engine.md: "a size within four last bits of a whole count
// is that count, any other is cut down." The generated FIFO books use positive
// cash quotients. Read eight places from the shortest fixed spelling, padding
// on the right and never rounding. `up` takes the next whole unit, for a close
// that ends inside a lot.
inline std::uint64_t step_count(double quantity, bool up = false) {
    const double nearest = std::round(quantity / 1e-8), whole = nearest * 1e-8;
    const double larger = std::max(quantity, whole), miss = std::abs(quantity - whole);
    const double bit = std::nextafter(larger, std::numeric_limits<double>::infinity()) - larger;
    if (miss <= 4 * bit && miss < 0.5e-8) return static_cast<std::uint64_t>(nearest);
    char digits[64];
    const auto end = std::to_chars(digits, digits + sizeof digits, quantity, std::chars_format::fixed);
    if (end.ec != std::errc{}) throw std::out_of_range("fixture quantity");
    auto p = digits;
    std::uint64_t count = 0;
    while (p != end.ptr && *p != '.') count = 10 * count + (*p++ - '0');
    if (p != end.ptr) ++p;
    for (int i = 0; i < 8; ++i)
        count = 10 * count + (p == end.ptr ? 0 : *p++ - '0');
    return count + up;
}

} // namespace native_size_fixture
