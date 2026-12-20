// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"
#include <pineforge/run_failure.hpp>

using namespace r4_test;

int main() {
    test("an overflowing limit distance is refused before consuming the run", [] {
        Host host;
        auto setup = spec("limit distance");
        setup.price_tick = 0x1p1021;
        setup.limit_fill_penetration_ticks = 8;
        const Bar warmup{100, 100, 100, 100, 1, T};
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        REQUIRE(!host.stream_begin(&warmup, 1, "1", "1"));
        const auto failure = run_failure_value_of(host);
        CHECK(failure.code == RunFailureCode::strategy_settings_rejected);
        CHECK(failure.args && *failure.args == R"({"field":"price_grid"})");
        CHECK(host.calculations == 0);

        // A second attempt must still diagnose the distance, not a spent run number.
        REQUIRE(host.native_state().kind == NativeLifecycleKind::Ready);
        REQUIRE(!host.stream_begin(&warmup, 1, "1", "1"));
        const auto again = run_failure_value_of(host);
        CHECK(again.code == failure.code && again.args && failure.args && *again.args == *failure.args);
    });
    return failures == 0 ? 0 : 1;
}
