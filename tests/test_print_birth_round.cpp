// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

#include <iostream>

using namespace r4_test;

int main() {
    test("buy limit in the second round at the close", [] {
        Host host;
        auto setup = spec("print-birth-round");
        setup.close_execution = NativeCloseExecution::AfterCalculation;
        setup.limit_fill_penetration_ticks = 0;
        host.calculation = [](Host& h) {
            if (h.calculations == 1)
                put(h, {no::Transact{1}, "bid", "", no::Limit{101}});
        };
        // The next bar stays above the bid, so it cannot mask a missed turn.
        run(host, setup, {100, 105});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        CHECK(fills.size() == 1);
        if (fills.size() != 1) {
            std::cerr << "NOT COMPARED: expected 1 closing fill, got " << fills.size() << '\n';
            return;
        }
        const auto& fill = fills.front();
        CHECK(fill.interval_index() == 0);
        CHECK(fill.cursor.point.provenance == NativePriceProvenance::AfterCalculationClose);
        CHECK(fill.opened_units == 1);
        CHECK(fill.resolved_price == 100);
    });
    return failures == 0 ? 0 : 1;
}
