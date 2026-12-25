// SPDX-License-Identifier: Apache-2.0
// Two prices stand in one group that reduces. One closes a part of what is
// held, the other adds to it. A close of a long sells and a close of a short
// buys, so the adding order is on the opposite side. "A fill in a reduce group
// takes its units off every other order of the group, whatever its side"
// (docs/pages/native-engine.md), so the adding order works on with what is
// left. A transaction names its side itself, and a bound reduction takes it
// from the position it closes. Every row runs as a long and as its mirror
// image.
#include "native_terms_fixture.hpp"

#include <string>

namespace {
using namespace r4_test;

void close_in_group(double side, bool transaction) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle seed, closing, entry;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            seed = put(h, tx(4 * side, "seed"));
        } else if (h.calculations == 2) {
            CHECK(h.physical_position().signed_units == 4 * side);
            auto close = transaction ? tx(-side, "close") : reduce(1);
            if (!transaction) close.owner = no::BindOpening{seed, h.cycle()};
            close.trigger = no::Limit{at(2)};
            close.group = no::Member{1, 1, no::GroupEffect::Reduce};
            closing = put(h, close);
            auto add = tx(5 * side, "entry");
            add.trigger = no::Limit{at(-4)};
            add.group = no::Member{1, 2, no::GroupEffect::Reduce};
            entry = put(h, add);
        } else if (h.calculations == 3) {
            CHECK(!h.native_working_request(closing));
            // expectation corrected: gone -> four units left, because the fill
            // takes its one unit off the entry's five, as in version 1.16.0.
            const auto live = h.native_working_request(entry);
            REQUIRE(live);
            const auto* left = std::get_if<no::RemainingProjectionUnits>(&live->remaining);
            CHECK(left && left->q == 4);
        }
    };

    auto settings = spec("group-close-side");
    settings.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, settings, {100, 100, at(2), at(-4)});
    completed(host);
    CHECK(host.calculations == 4);

    // The last bar stands at the entry's price.
    // expectation corrected: 2 -> 3 fills and 3 -> 7 units, because the entry
    // buys the four units that the group has left it: 4 - 1 + 4 = 7.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].handle() == seed && fills[0].opened_units == 4 * side);
    CHECK(fills[1].handle() == closing && fills[1].interval_index() == 2);
    CHECK(fills[1].closed_units == 1 && fills[1].opened_units == 0);
    near(fills[1].resolved_price, at(2));
    CHECK(fills[2].handle() == entry && fills[2].interval_index() == 3);
    CHECK(fills[2].closed_units == 0 && fills[2].opened_units == 4 * side);
    near(fills[2].resolved_price, at(-4));
    near(host.physical_position().signed_units, 7 * side);

    // expectation corrected: ended by the group -> lowered once, because a
    // reduce group ends an order only when no units are left of it.
    const auto cuts = events<no::ReservationReducedEvent>(host);
    REQUIRE(cuts.size() == 1);
    CHECK(cuts[0].recipient == entry && cuts[0].cause.ordinal == fills[1].ordinal);
    near(cuts[0].before.q, 5);
    near(cuts[0].actual_deduction, 1);
    CHECK(events<no::CancelledEvent>(host).empty());
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string row = side > 0 ? "long" : "short";
        r4_test::test(("reduce, " + row).c_str(), [&] { close_in_group(side, false); });
        r4_test::test(("transaction, " + row).c_str(), [&] { close_in_group(side, true); });
    }
    return r4_test::failures ? 1 : 0;
}
