// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {

no::RequestHandle opening_stop(Host& host, double next_open) {
    auto setup = spec("opening stop owner");
    setup.initial_capital = 204;
    setup.initial_margin_fraction = 1;
    setup.price_tick = 1;
    setup.slippage_ticks = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;

    no::RequestHandle stop;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto parent = put(h, {no::Transact{1}, "parent", "", no::Stop{102}});
        no::Request buy{no::Transact{2}, "buy", "", no::Stop{101}};
        // Only a closing leg may wait for a parent. Refuse the opening at submit.
        buy.owner = no::WaitForApplied{parent};
        const auto child = h.submit(buy);
        REQUIRE(child.status == no::SubmitStatus::Rejected && !child.handle);
        CHECK(child.reason == no::RequestRejectReason::InvalidOwner);
        REQUIRE(h.cancel(parent).status == no::CancelStatus::Cancelled);

        // With no other fill, the same stop has exactly 204 / 2 per unit.
        buy.owner = no::Independent{};
        stop = put(h, buy);
    };
    run(host, setup, {100, next_open});
    completed(host);
    return stop;
}

void gap_above_ceiling() {
    Host host;
    const auto stop = opening_stop(host, 102);
    // A gap to 102 plus one tick would cost 206.
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
    const auto denied = events<no::MatchRejectedEvent>(host);
    REQUIRE(denied.size() == 1);
    CHECK(denied.front().handle() == stop);
    CHECK(denied.front().reason == no::MatchRejectReason::InitialMargin);
}

void exactly_at_ceiling() {
    Host host;
    const auto stop = opening_stop(host, 101);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().handle() == stop);
    CHECK(fills.front().opened_units == 2);
    CHECK(fills.front().resolved_price == 102);
}

} // namespace

int main() {
    test("a waiting opening is refused and its independent stop cannot exceed the quote", gap_above_ceiling);
    test("the independent stop fills at the quoted ceiling", exactly_at_ceiling);
    return failures == 0 ? 0 : 1;
}
