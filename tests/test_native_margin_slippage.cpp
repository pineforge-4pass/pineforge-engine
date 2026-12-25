// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"
#include <pineforge/run_failure.hpp>

using namespace r4_test;

int main() {
    test("a forced buy checks its slipped price before taking the short", [] {
        Host host;
        auto setup = spec("forced buy price");
        constexpr double tick = 0x1p1021;
        setup.initial_capital = 1;
        setup.price_tick = tick;
        setup.point_value = 1 / tick;
        // Seven ticks below the sale is still a number, so the limit can hold it: "A limit
        // without `fill_through` is then held at its own level" (docs/pages/native-engine.md).
        setup.slippage_ticks = 7;
        setup.margin.emplace();
        setup.margin->initial_long = setup.margin->initial_short = 1;
        setup.margin->maintenance_short = 1;
        host.beginning = [](Host& h) {
            put(h, {no::Transact{-1}, "short", "", no::Limit{tick}});
        };
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        const Bar warmup{tick, tick, tick, tick, 1, T};
        REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));
        REQUIRE(host.physical_position().signed_units == -1);

        // At two ticks equity is zero and maintenance costs two. The buy
        // would book at nine ticks, beyond the largest finite price.
        const Bar gap{2 * tick, 2 * tick, 2 * tick, 2 * tick, 1, T + 60000};
        CHECK(host.stream_push_bar(gap)); // moved: an overflow carries on and prints absent
        CHECK(host.stream_end(false));
        CHECK(host.last_error().empty()); // moved: an overflow carries on and prints absent
        REQUIRE(host.rows().size() == 1); // moved: an overflow carries on and prints absent
        CHECK(host.rows()[0].entry_price == tick && host.rows()[0].qty == 1);
        CHECK(std::isinf(host.rows()[0].exit_price));
        ReportC report{};
        host.fill_report(&report);
        CHECK(report.trades_len == 1 && report.trades && std::isnan(report.trades[0].exit_price));
        BacktestEngine::free_report(&report);
    });
    return failures == 0 ? 0 : 1;
}
