// SPDX-License-Identifier: Apache-2.0
// A report number is written whole or the allocation failure reaches the caller.
#include "fail_alloc_seam.hpp"

#include "../runner/report.hpp"

#include <cassert>
#include <cstddef>
#include <limits>

int main() {
    const auto whole = [] {
        using pineforge::live::report_number;
        assert(report_number(0.1).dump() == "0.10000000000000001");
        // The 17-digit spelling of the lowest double exceeds even libc++'s
        // short string buffer, so this still exercises a real allocation.
        assert(report_number(std::numeric_limits<double>::lowest()).dump() == "-1.7976931348623157e+308");
    };
    whole(); // what only the first call needs is there now
    const auto places = fail_alloc::sweep(whole, [](std::size_t, bool fired, bool threw) { assert(fired && threw); });
    assert(places);
}
