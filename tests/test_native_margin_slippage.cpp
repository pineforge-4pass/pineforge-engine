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
        setup.slippage_ticks = 8;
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
        // would book at ten ticks, beyond the largest finite price.
        const Bar gap{2 * tick, 2 * tick, 2 * tick, 2 * tick, 1, T + 60000};
        CHECK(!host.stream_push_bar(gap));
        const auto failure = run_failure_value_of(host);
        CHECK(failure.code == RunFailureCode::engine_command_value_invalid);
        CHECK(failure.args && *failure.args ==
              R"({"field":"slippage.fill_price","reason":"numeric_overflow","stage":"slippage"})");
        CHECK(host.rows().empty());
    });
    return failures == 0 ? 0 : 1;
}
