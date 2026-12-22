// SPDX-License-Identifier: Apache-2.0
// Two prices stand in one group that reduces. One closes a part of what is
// held, the other adds to it. A close of a long sells and a close of a short
// buys, so the adding order is on the opposite side and ends with the close's
// fill. A transaction names its side itself, and a bound reduction takes it
// from the position it closes. Every row runs as a long and as its mirror
// image, with staged and with direct mutation.
#include "native_terms_fixture.hpp"

#include <string>

namespace {
using namespace r4_test;

void close_in_group(double side, bool direct, bool transaction) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    Host host;
    NativeExecutionConsumer::bound(host).set_direct_mutation(direct);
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
            CHECK(!h.native_working_request(entry));
        }
    };

    auto settings = spec("group-close-side");
    settings.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, settings, {100, 100, at(2), at(-4)});
    completed(host);
    CHECK(host.calculations == 4);

    // The last bar stands at the entry's price, and the entry is gone.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK(fills.size() == 2);
    REQUIRE(fills.size() >= 2);
    CHECK(fills[0].handle() == seed && fills[0].opened_units == 4 * side);
    CHECK(fills[1].handle() == closing && fills[1].interval_index() == 2);
    CHECK(fills[1].closed_units == 1 && fills[1].opened_units == 0);
    near(fills[1].resolved_price, at(2));
    near(host.physical_position().signed_units, 3 * side);

    // It ends whole at the close's fill. Nothing is taken off it first.
    CHECK(events<no::ReservationReducedEvent>(host).empty());
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == entry && gone[0].reason == no::CancelReason::Group);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fills[1].ordinal);
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        for (const bool direct : {false, true}) {
            const std::string row = std::string(side > 0 ? "long, " : "short, ")
                + (direct ? "direct" : "staged");
            r4_test::test(("reduce, " + row).c_str(), [&] { close_in_group(side, direct, false); });
            r4_test::test(("transaction, " + row).c_str(), [&] { close_in_group(side, direct, true); });
        }
    }
    return r4_test::failures ? 1 : 0;
}
