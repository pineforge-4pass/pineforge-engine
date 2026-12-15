// SPDX-License-Identifier: Apache-2.0
#include "../src/source/order_link_exit.hpp"
#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <iostream>

namespace {
using namespace pineforge::order_machine;

// order machine rule 12a: round the start price up for
// a long and down for a short, unless it is hardly past the previous tick.
bool check_start(Side side, double trail_points, double expected) {
    constexpr double scale = 100;
    constexpr Market market{1, 25 / scale, 0, 0, 0.01 / (scale * scale), 1 / scale};
    pine::orders::Desk m(market, [](const auto&, auto, auto) { return std::size_t{0}; });
    m.start();
    m.order({"H", "H", 2}, side, 1);
    m.jump(100);
    m.start();

    pine::orders::ExitCall call{};
    call.id = "T";
    call.from_entry = "H";
    call.trail_points = trail_points;
    call.trail_offset = 1;
    pineforge::source::submit_exit(m, {market.step, market.tick, 1}, call);
    if (m.lots().size() != 1 || m.lots().front().exits.size() != 1) {
        std::cerr << "NOT COMPARED: expected one lot with one exit, got " << m.lots().size()
                  << " lots and " << (m.lots().empty() ? 0 : m.lots().front().exits.size())
                  << " exits on the first lot\n";
        return false;
    }
    const double start = m.lots().front().exits.front().trail.start;
    if (start == expected) return true;
    std::cerr << "FAIL: expected trail start " << expected << ", got " << start << '\n';
    return false;
}
} // namespace

int main() {
    // A quarter tick grid puts these distances 0.0000025 and 0.00000025
    // past a tick in price, on opposite sides of the 0.000001 allowance.
    bool ok = check_start(Side::Buy, 4.00001, 101.25);
    ok &= check_start(Side::Sell, 4.00001, 98.75);
    ok &= check_start(Side::Buy, 4.000001, 101);
    ok &= check_start(Side::Sell, 4.000001, 99);
    return ok ? 0 : 1;
}
