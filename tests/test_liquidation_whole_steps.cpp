#include "native_current_fixture.hpp"

#include <optional>

using namespace r4_test;

namespace {

void check_call(double capital, std::optional<double> step, double expected) {
    auto s = spec("liquidation-whole-steps");
    s.initial_capital = capital;
    s.quantity_grid = step;
    auto& margin = s.margin.emplace();
    margin.initial_long = margin.initial_short = 0.125;
    margin.maintenance_long = margin.maintenance_short = 0.25;
    margin.shortfall_multiple = 3.0;

    // The entry costs 126 in initial margin. At the same price maintenance
    // requires 12 * 84 * 0.25 = 252 and equity still equals capital.
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(12.0));
    };
    run(host, s, {84.0, 84.0});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().closed_units == expected);
}

}  // namespace

int main() {
    test("default step", [] {
        // Rule 21b: floor(35 / (84 * 0.25) / 1e-8) = 166666666 steps, tripled to 499999998.
        check_call(217.0, std::nullopt, 166666666.0 * 3.0 * 1e-8);
    });
    test("quarter step", [] {
        // Rule 21b: floor(35 / (84 * 0.25) / 0.25) = 6 steps, tripled to 18.
        check_call(217.0, 0.25, 6.0 * 3.0 * 0.25);
    });
    test("exact restore", [] {
        // Rule 21b: floor(42 / (84 * 0.25) / 1e-8) = 200000000 steps, tripled to 600000000.
        check_call(210.0, std::nullopt, 200000000.0 * 3.0 * 1e-8);
    });
    test("below one step", [] {
        // Rule 21b: floor(2 / (84 * 0.25) / 0.25) = 0 steps. Three times zero calls for one unit.
        check_call(250.0, 0.25, 4.0 * 0.25);
    });
    return failures == 0 ? 0 : 1;
}
