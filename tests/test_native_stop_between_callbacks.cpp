// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

using namespace r4_test;

int main() {
    test("a stop between callbacks is asked at its fill", [] {
        Host host;
        auto setup = spec("stop between callbacks");
        setup.initial_capital = 101;
        setup.initial_margin_fraction = 1;
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        // A call behind the warmup bar then has that bar's rate, not the next one's.
        setup.account_fx_at_bar_open = true;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        REQUIRE(host.configure_native_fx_curve(NativeFxCurve{{T, T + 30000}, {1, 0.5}}).status
                == NativeSetupStatus::Applied);
        const Bar warmup{100, 100, 100, 100, 1, T};
        REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));

        // The current bar began at rate one, where a unit at 102 exceeds 101.
        // expectation corrected: both higher stops refused -> working, because
        // a stated size is asked for its money at the fill only
        // (docs/pages/native-engine.md, "Opening admission", and 1.16.0).
        const auto stop = put(host, {no::Transact{1}, "buy", "", no::Stop{101}});
        const no::Request higher{no::Transact{1}, "buy", "", no::Stop{102}};
        const auto change = host.replace(stop, higher);
        CHECK(change.status == no::ReplaceStatus::Replaced);
        REQUIRE(change.successor);
        CHECK(!host.native_working_request(stop));
        const auto second = put(host, higher);

        // expectation corrected: no fill -> one, because the next open converts
        // at .5: one unit needs 51, and both need 2 * 51 = 102.
        REQUIRE(host.stream_push_bar({102, 102, 102, 102, 1, T + 60000}));
        REQUIRE(host.stream_end(false));
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        CHECK(fills.front().handle() == *change.successor);
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(refused.size() == 1);
        CHECK(refused.front().handle() == second);
        CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
    });
    return failures == 0 ? 0 : 1;
}
