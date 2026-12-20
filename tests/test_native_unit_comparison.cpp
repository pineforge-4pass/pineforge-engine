// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"
#include <pineforge/order_action.hpp>

using namespace r4_test;

namespace {
void at_cap(double step) {
    auto settings = spec("unit-comparison");
    settings.max_abs_units = 0.3;
    if (step) settings.quantity_grid = step;
    Host host;
    host.calculation = [step](Host& h) {
        switch (h.calculations) {
        case 1: put(h, tx(0.1, "first")); break;
        case 2: put(h, tx(0.2, "at cap")); break;
        case 3: put(h, tx(step ? step : order_action::quantity_unit, "over")); break;
        }
    };
    run(host, settings, {100, 100, 100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].request().label == "at cap");
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().reason == no::MatchRejectReason::MaxAbsUnits);
    CHECK(refused.front().cursor.point.interval_index == 2);
}
} // namespace

int main() {
    test("book units without a declared step", [] { at_cap(0); });
    test("declared tenths", [] { at_cap(0.1); });
    test("proposal and remaining size", [] {
        using order_action::compare_quantity;
        CHECK(compare_quantity(0.1 + 0.2, 0.3, 0) == 0);
        CHECK(compare_quantity(0.3, 0.1 + 0.2, 0) == 0);
        CHECK(compare_quantity(0.3 + order_action::quantity_unit, 0.3, 0) > 0);
        CHECK(compare_quantity(0.1 + 0.2, 0.3, 0.25) > 0);
    });
    return failures ? 1 : 0;
}
