// SPDX-License-Identifier: Apache-2.0
#include "native_margin_hooks_fixture.hpp"

#include <cmath>
#include <limits>

namespace {
using namespace l4b_fixture;

// Rules 17 and 21a. At full maintenance the long's requirement moves
// with equity. At the adjacent rate the extra requirement per unit must
// consume exactly the free capital per unit at the solved price.
void liquidation_slope() {
    const double capital = 1141240.5899999992;
    const double fee = 1.5;
    const double units = 7831;
    const double price = 3643 * 0.01;
    const auto level_at = [&](double fraction) {
        auto s = margin_spec("liquidation-slope");
        s.initial_capital = capital;
        s.fee_value = fee;
        s.margin.emplace();
        s.margin->maintenance_long = fraction;
        s.margin->maintenance_short = 0.6;
        Host host;
        host.calculation = [&](Host& h) { put(h, tx(units)); };
        run(host, s, {price});
        completed(host);
        REQUIRE(host.physical_position().signed_units == units);
        return host.native_liquidation_price();
    };

    CHECK(!level_at(1.0));
    // Native arithmetic boundary, derived from full maintenance.
    const double above = std::nextafter(1.0, std::numeric_limits<double>::infinity());
    const auto level = level_at(above);
    REQUIRE(level.has_value());
    CHECK(*level * (above - 1.0) == (capital - fee - units * price) / units);
}
} // namespace

int main() {
    r4_test::test("liquidation at adjacent maintenance rates", liquidation_slope);
    return r4_test::failures != 0;
}
