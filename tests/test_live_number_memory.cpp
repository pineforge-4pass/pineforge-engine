// SPDX-License-Identifier: Apache-2.0
// A number of a report is written whole, or it throws: a text stream that gets
// no memory keeps the digits it has and tells nobody.
#include "fail_alloc_seam.hpp"

#include "../runner/report.hpp"

#include <cassert>
#include <cstddef>

int main() {
    const auto whole = [] { assert(pineforge::live::report_number(0.1).dump() == "0.10000000000000001"); };
    whole(); // what only the first call needs is there now
    const auto places = fail_alloc::sweep(whole, [](std::size_t, bool fired, bool threw) { assert(fired && threw); });
    assert(places);
}
