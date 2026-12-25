// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

// Derived from the order machine's rules 2, 3, 13 and 15, not measured
void collected_close_precedes_reply() {
    Host host;
    no::RequestHandle older, younger, first, selected, reply;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            older = put(h, tx(2, "older"));
            younger = put(h, tx(1, "younger"));
        } else if (h.calculations == 2) {
            auto sale = tx(-1, "first");
            auto close = reduce(1, "selected");
            close.owner = no::BindOpenings{{older, younger}, h.cycle(), {}};
            sale.trigger = close.trigger = no::Stop{95};
            first = put(h, sale);
            selected = put(h, close);
        }
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == first) reply = put(h, tx(-1, "reply"));
    };
    auto setup = spec("collected close");
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    // Each pair makes one flat bar: 100, 100, 95, 95. The stops trade at
    // the third opening, the market reply at the fourth.
    setup.script_tf = "2";
    run(host, setup, {100, 100, 100, 100, 95, 95, 95, 95});
    completed(host);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto& rows = host.rows();
    if (fills.size() != 5 || rows.size() != 3) {
        std::fprintf(stderr, "NOT COMPARED: fills %zu/5, closed rows %zu/3\n", fills.size(), rows.size());
        ++failures;
        return;
    }
    REQUIRE(fills[0].handle() == older && fills[0].opened_units == 2);
    REQUIRE(fills[1].handle() == younger && fills[1].opened_units == 1);
    REQUIRE(fills[2].handle() == first && fills[3].handle() == selected && fills[4].handle() == reply);
    CHECK(fills[2].cursor.point.ordinal == fills[3].cursor.point.ordinal);
    CHECK(fills[4].cursor.point.ordinal > fills[3].cursor.point.ordinal);
    // native_host.hpp, on_native_applied: "A market order sent here waits for the next opening".
    // expectation corrected: the bar of the stops -> the bar after it, because
    // the second round at a price has no market orders any more.
    CHECK(fills[4].interval_index() == fills[3].interval_index() + 1);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(fills[i + 2].closed_units == 1 && fills[i + 2].closed_trade_count == 1);
        CHECK(rows[i].qty == 1 && rows[i].exit_id == fills[i + 2].request().label);
    }
    // The first round spends both older units. Only the younger unit is left for the reply.
    CHECK(rows[0].entry_incarnation == older.incarnation);
    CHECK(rows[1].entry_incarnation == older.incarnation);
    CHECK(rows[2].entry_incarnation == younger.incarnation);
    CHECK(host.lots().empty() && host.physical_position().signed_units == 0);
}
} // namespace

int main() {
    r4_test::test("collected close takes the oldest unit before a callback sale", collected_close_precedes_reply);
    return r4_test::failures == 0 ? 0 : 1;
}
