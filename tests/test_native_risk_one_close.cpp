// SPDX-License-Identifier: Apache-2.0
// The fill limit is reached in the closing calculation, so the kernel's close
// waits for the next open. In that bar's open hook the host closes one unit
// by hand, and this look reaches the drawdown limit too. The waiting close
// already takes all that is held, so there is no second one.
#include "native_current_fixture.hpp"

#include <iostream>

namespace {
using namespace r4_test;

struct Book final : Host {
    double side = 0;

    void on_native_bar_open(const Bar&, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index == 2) r4_test::apply(*this, put(*this, reduce(1, "by hand")));
    }
};

void second_limit(double side) {
    Book host;
    host.side = side;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(3 * side, "enter"));
        // The second fill of the day. The kernel's close waits from here on.
        if (h.calculations == 2) r4_test::apply(h, put(h, reduce(1, "trim")));
    };
    auto setup = spec("one risk close");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    auto& risk = setup.risk.emplace();
    risk.action = NativeRiskAction::FlattenAndBlock;
    risk.max_fills_per_day = 2;
    risk.max_drawdown = NativeLossLimit{15, false};
    // Two units held from 100 are down 20 at the third bar's open.
    const double open = 100 - 10 * side;
    run(host, setup, {100, 100, open, open});
    completed(host);

    const auto breaches = events<no::NativeRiskEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    std::vector<no::RequestHandle> closes;
    for (const auto& row : events<no::AcceptedEvent>(host))
        if (row.definition->origin == no::RequestOrigin::KernelRisk) closes.push_back(row.handle());
    std::cout << scenario << ": breaches " << breaches.size() << "/2, kernel closes " << closes.size()
              << "/1, fills " << fills.size() << "/4, still working " << host.native_working_requests().size() << "/0\n";

    REQUIRE(breaches.size() == 2);
    CHECK(breaches[0].kind == no::RiskLimitKind::MaxFillsPerDay && breaches[0].cursor.point.interval_index == 1);
    CHECK(breaches[1].kind == no::RiskLimitKind::MaxDrawdown && breaches[1].cursor.point.interval_index == 2);
    near(breaches[1].observed, 20);
    CHECK(closes.size() == 1);
    // Every request has ended, and the one that was made first has traded.
    CHECK(host.native_working_requests().empty());
    REQUIRE(fills.size() == 4 && !closes.empty());
    CHECK(fills[3].handle() == closes[0]);
    CHECK(fills[3].interval_index() == 2 && fills[3].closed_units == 1 && fills[3].opened_units == 0);
    near(fills[3].resolved_price, open);
    CHECK(host.physical_position().signed_units == 0);
}
} // namespace

int main() {
    r4_test::test("a second limit beside a waiting close, long", [] { second_limit(1); });
    r4_test::test("a second limit beside a waiting close, short", [] { second_limit(-1); });
    return r4_test::failures ? 1 : 0;
}
