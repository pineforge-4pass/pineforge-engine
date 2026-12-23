// SPDX-License-Identifier: Apache-2.0
// For a program 0 is a level like any other: its stop trades there where the way goes past
// it, and hides none behind it. "A crossing books the level itself" (native_order.hpp, Stop).
// A script keeps TradingView's rule for 0: test_order_zero_level.cpp.
#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {
using Prices = std::vector<double>;

// Two orders are sent at the close of the first bar. The second bar goes one way.
Prices paid(double units, const no::Trigger& first, const no::Trigger& second, double from, double to,
            unsigned slippage = 0) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        for (const auto& trigger : {first, second}) {
            auto order = tx(units);
            order.trigger = trigger;
            put(h, order);
        }
    };
    auto setup = spec("level-at-zero");
    setup.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
    setup.slippage_ticks = slippage;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{from, from, from, from, 1, T},
                        {from, std::max(from, to), std::min(from, to), to, 1, T + 60000}};
    host.run(bars, 2);
    completed(host);
    Prices prices;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host)) prices.push_back(fill.resolved_price);
    return prices;
}

void a_stop_at_zero_and_one_above_it() {
    const Prices rising{0, 0.5}, falling{0.5, 0};
    CHECK(paid(1, no::Stop{0}, no::Stop{0.5}, -3, 1) == rising);
    CHECK(paid(-1, no::Stop{0}, no::Stop{0.5}, 3, -1) == falling);
}

// One point more for each purchase. Version 1.16.0 pays these two prices as well: both lie
// above zero.
void slippage_goes_on_top() {
    const Prices rising{1, 1.5};
    CHECK(paid(1, no::Stop{0}, no::Stop{0.5}, -3, 1, 100) == rising);
}

} // namespace

int main() {
    test("a stop at zero and one above it", a_stop_at_zero_and_one_above_it);
    test("slippage goes on top", slippage_goes_on_top);
    std::printf("test_native_level_at_zero: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
