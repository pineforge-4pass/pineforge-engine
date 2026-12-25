// SPDX-License-Identifier: Apache-2.0
// The fill limit is reached in the closing calculation, and the kernel closes at
// that very close. The next open would reach the drawdown limit too, but nothing
// is held any more: one breach and one close.
#include "native_current_fixture.hpp"

#include <iostream>

namespace {
using namespace r4_test;

struct Book final : Host {
    double at_open = 0;

    void on_native_bar_open(const Bar&, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index == 2) at_open = physical_position().signed_units;
    }
};

void second_limit(double side) {
    Book host;
    host.at_open = 1;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(3 * side, "enter"));
        // The second fill of the day. The kernel closes the other two right behind it.
        if (h.calculations == 2) r4_test::apply(h, put(h, reduce(1, "trim")));
    };
    auto setup = spec("one risk close");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    auto& risk = setup.risk.emplace();
    risk.action = NativeRiskAction::FlattenAndBlock;
    risk.max_fills_per_day = 2;
    risk.max_drawdown = NativeLossLimit{15, false};
    // Two units held from 100 would be down 20 at the third bar's open.
    const double open = 100 - 10 * side;
    run(host, setup, {100, 100, open, open});
    completed(host);

    const auto breaches = events<no::NativeRiskEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    std::vector<no::RequestHandle> closes;
    for (const auto& row : events<no::AcceptedEvent>(host))
        if (row.definition->origin == no::RequestOrigin::KernelRisk) closes.push_back(row.handle());
    std::cout << scenario << ": breaches " << breaches.size() << "/1, kernel closes " << closes.size()
              << "/1, fills " << fills.size() << "/3, still working " << host.native_working_requests().size() << "/0\n";

    // expectation corrected: 2 -> 1 breaches and 4 -> 3 fills, because the kernel closes where it sees the breach.
    // Source: docs/pages/native-engine.md, "Risk limits": the close "trades at once, at the price of the breach".
    REQUIRE(breaches.size() == 1);
    CHECK(breaches[0].kind == no::RiskLimitKind::MaxFillsPerDay && breaches[0].cursor.point.interval_index == 1);
    CHECK(closes.size() == 1);
    CHECK(host.native_working_requests().empty());
    REQUIRE(fills.size() == 3 && !closes.empty());
    CHECK(fills[2].handle() == closes[0]);
    // expectation corrected: one unit at the third bar's open -> two at the second bar's close of 100, for the same reason.
    CHECK(fills[2].interval_index() == 1 && fills[2].closed_units == 2 && fills[2].opened_units == 0);
    near(fills[2].resolved_price, 100);
    CHECK(host.at_open == 0);
    CHECK(host.physical_position().signed_units == 0);
}
} // namespace

int main() {
    r4_test::test("a second limit behind the close, long", [] { second_limit(1); });
    r4_test::test("a second limit behind the close, short", [] { second_limit(-1); });
    return r4_test::failures ? 1 : 0;
}
