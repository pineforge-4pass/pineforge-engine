// SPDX-License-Identifier: Apache-2.0
// A stop-limit for five units has met its stop and waits at its limit. A fill
// of its reduce group takes two units off it. "The cut changes the units and
// nothing else: the order keeps its place in the queue, and a stop-limit that
// has met its stop stays a limit" (docs/pages/native-engine.md). Version
// 1.16.0 does the same.
#include "native_current_fixture.hpp"

#include <variant>

namespace {
using namespace r4_test;

// The first stop-limit is lowered below its stop, the second one past it.
void lowered_stop_limit(double side, bool past_stop) {
    const double stop = 100 + 5 * side;
    const double limit = 100 - 5 * side;
    const double first = 100 + 10 * side;
    const double cut_price = past_stop ? 100 + 6 * side : 100;
    // expectation corrected: bar 6 -> 3 for the first one, because it trades at
    // the first touch of its limit and does not wait for its stop again.
    const int fill_bar = past_stop ? 4 : 3;

    Host host;
    no::RequestHandle target{}, sibling{};
    host.calculation = [&](Host& h) {
        const int bar = h.calculations - 1;
        if (bar == 0) {
            auto order = tx(5 * side, "stop-limit");
            order.trigger = no::StopLimit{stop, limit};
            order.group = no::Member{1, 1, no::GroupEffect::Reduce};
            target = put(h, order);
            return;
        }
        if (bar == 1) {
            auto order = tx(2 * side, "sibling");
            order.trigger = no::Limit{cut_price};
            order.group = no::Member{1, 2, no::GroupEffect::Reduce};
            sibling = put(h, order);
        }
        if (bar >= fill_bar) return;

        // Only the sibling may trade before the limit is touched.
        CHECK(h.physical_position().signed_units == (bar == 1 ? 0 : 2 * side));
        const auto live = h.native_working_request(target);
        REQUIRE(live);
        const auto* left = std::get_if<no::RemainingProjectionUnits>(&live->remaining);
        CHECK(left && left->q == (bar == 1 ? 5 : 3));
        // expectation corrected: waiting for its stop after the cut -> a limit,
        // because the cut changes the units and nothing else.
        CHECK(std::holds_alternative<no::StopLimitLive>(live->trigger_state));
    };

    auto settings = spec("group-stop-limit");
    settings.close_execution = NativeCloseExecution::NextEligiblePoint;
    settings.price_tick = 1;
    settings.quantity_grid = 1;
    if (past_stop)
        run(host, settings, {100, first, cut_price, 100, limit});
    else
        // Touch the limit, then the stop, then the limit again.
        run(host, settings, {100, first, cut_price, limit, stop, 100, limit});
    completed(host);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == sibling);
    CHECK(fills[0].interval_index() == 2);
    CHECK(fills[0].resolved_price == cut_price);
    CHECK(fills[0].opened_units == 2 * side);
    CHECK(fills[1].handle() == target);
    CHECK(fills[1].interval_index() == fill_bar);
    CHECK(fills[1].resolved_price == limit);
    CHECK(fills[1].opened_units == 3 * side);
    CHECK(host.physical_position().signed_units == 5 * side);

    const auto cuts = events<no::ReservationReducedEvent>(host);
    REQUIRE(cuts.size() == 1);
    CHECK(cuts[0].cause.ordinal == fills[0].ordinal);
    CHECK(cuts[0].recipient == target);
    CHECK(cuts[0].actual_deduction == 2);
    // expectation corrected: 2 -> 1 starts, because its stop is met once, in
    // the bar before the cut.
    const auto arms = events<no::ActivatedEvent>(host);
    REQUIRE(arms.size() == 1);
    CHECK(arms[0].cursor.point.interval_index == 1);
    CHECK(arms[0].ordinal < cuts[0].ordinal);
}
} // namespace

int main() {
    r4_test::test("a buy", [] { lowered_stop_limit(1, false); });
    r4_test::test("b buy", [] { lowered_stop_limit(1, true); });
    r4_test::test("a sell", [] { lowered_stop_limit(-1, false); });
    r4_test::test("b sell", [] { lowered_stop_limit(-1, true); });
    return r4_test::failures ? 1 : 0;
}
