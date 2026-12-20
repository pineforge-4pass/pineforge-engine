// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

using namespace r4_test;

int main() {
    test("a stop between callbacks uses the presented bar's funds", [] {
        Host host;
        auto setup = spec("stop between callbacks");
        setup.initial_capital = 101;
        setup.initial_margin_fraction = 1;
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        REQUIRE(host.configure_native_fx_curve(NativeFxCurve{{T, T + 30000}, {1, 0.5}}).status
                == NativeSetupStatus::Applied);
        const Bar warmup{100, 100, 100, 100, 1, T};
        REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));

        // The current bar began at rate one. Only the original stop fits.
        const auto stop = put(host, {no::Transact{1}, "buy", "", no::Stop{101}});
        const no::Request higher{no::Transact{1}, "buy", "", no::Stop{102}};
        const auto change = host.replace(stop, higher);
        CHECK(change.status == no::ReplaceStatus::ReplaceRejected);
        CHECK(change.reason == no::RequestRejectReason::PlacementAdmission);
        CHECK(!change.successor);
        CHECK(host.native_working_request(stop));
        expect_placement_refusal(host, higher);

        // A cheaper conversion at the next open cannot raise the first ceiling.
        REQUIRE(host.stream_push_bar({102, 102, 102, 102, 1, T + 60000}));
        REQUIRE(host.stream_end(false));
        completed(host);
        CHECK(events<no::ExecutionAppliedEvent>(host).empty());
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(refused.size() == 1);
        CHECK(refused.front().handle() == stop);
        CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
    });
    return failures == 0 ? 0 : 1;
}
