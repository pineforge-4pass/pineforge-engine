// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

using namespace r4_test;

int main() {
    test("no limit trades in the round behind the closing calculation", [] {
        Host host;
        auto setup = spec("print-birth-round");
        setup.close_execution = NativeCloseExecution::AfterCalculation;
        setup.limit_fill_penetration_ticks = 0;
        host.calculation = [](Host& h) {
            if (h.calculations == 1)
                put(h, {no::Transact{1}, "bid", "", no::Limit{101}});
        };
        // The close at 100 is below the bid; the next bar stays above it.
        run(host, setup, {100, 105});
        completed(host);
        // expectation corrected: one fill at 100 behind the calculation -> none, because
        // "Behind a bar's closing calculation only market orders trade: an order at a price
        // has its first turn at the next opening" (docs/pages/native-engine.md), as in
        // version 1.16.0. That opening, at 105, does not reach the bid.
        CHECK(events<no::ExecutionAppliedEvent>(host).empty());
        CHECK(host.native_working_requests().size() == 1);
    });
    return failures == 0 ? 0 : 1;
}
