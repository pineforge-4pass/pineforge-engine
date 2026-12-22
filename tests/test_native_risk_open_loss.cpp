// SPDX-License-Identifier: Apache-2.0
// A native loss limit counts the loss of the open position. Nothing is closed
// or added between the opening and the breach. While the limit blocks, an
// order that would open is refused whole, its closing part included.
#include "native_current_fixture.hpp"

#include <iostream>

namespace {
using namespace r4_test;

struct Row {
    const char* name;
    double side;
    no::RiskLimitKind kind;
    NativeRiskAction action;
};

constexpr double units = 10, limit = 100;

NativeRunSpec limited(const Row& row) {
    NativeLossLimit loss;
    loss.value = limit;
    loss.percent = false;
    NativeRiskLimits risk;
    risk.action = row.action;
    (row.kind == no::RiskLimitKind::MaxDrawdown ? risk.max_drawdown : risk.max_intraday_loss) = loss;
    auto setup = spec(row.name);
    setup.risk = risk;
    return setup;
}

// Ten units at 100. Eight points down (up for a short) lose 80, below the limit.
// Twelve points lose 120: the limit acts at the third bar's open.
void open_loss(const Row& row) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(units * row.side, "enter"));
        if (h.calculations == 2) {
            CHECK(!h.native_risk_state().blocked);
            CHECK(h.physical_position().signed_units == units * row.side);
        }
        // The limit blocks now. Refused at the call or at the match,
        // neither order may trade a single unit.
        if (h.calculations == 4) {
            (void)h.submit(tx(row.side, "add"));
            (void)h.submit(tx(-2 * units * row.side, "turn"));
        }
    };
    const double breach = 100 - 12 * row.side;
    run(host, limited(row), {100, 100 - 8 * row.side, breach, breach, breach});
    completed(host);

    const auto fired = events<no::NativeRiskEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto state = host.native_risk_state();
    const bool closes = row.action == NativeRiskAction::FlattenAndBlock;
    std::cout << row.name << ": breaches " << fired.size() << "/1, fills " << fills.size() << '/' << (closes ? 2 : 1)
              << ", held " << host.physical_position().signed_units << '/' << (closes ? 0 : units * row.side)
              << ", blocked " << state.blocked << "/1\n";

    CHECK(state.blocked && state.reason == row.kind);
    CHECK(host.physical_position().signed_units == (closes ? 0 : units * row.side));
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].kind == row.kind && fired[0].cursor.point.interval_index == 2);
    near(fired[0].limit, limit);
    near(fired[0].observed, 12 * units);
    REQUIRE(fills.size() == (closes ? 2u : 1u));
    if (!closes) return;
    CHECK(fills[1].definition->origin == no::RequestOrigin::KernelRisk);
    CHECK(fills[1].interval_index() == 2 && fills[1].closed_units == units && fills[1].opened_units == 0);
    near(fills[1].resolved_price, breach);
    near(host.net(), -12 * units);
}

// One order turns the position on the way through the third bar, between two
// halts. The account is worth least (or most) at that fill's own price.
void turn_on_the_way(double side, no::Trigger trigger, double end, double observed) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(units * side, "enter"));
        if (h.calculations == 2) {
            auto turn = tx(-2 * units * side, "turn");
            turn.trigger = trigger;
            put(h, turn);
        }
        if (h.calculations == 3) (void)h.submit(tx(-side, "add"));
    };
    auto setup = limited({scenario, side, no::RiskLimitKind::MaxDrawdown, NativeRiskAction::BlockOpenings});
    setup.risk->max_drawdown->value = 75;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {
        {100, 100, 100, 100, 1, T},
        {100, 100, 100, 100, 1, T + 60000},
        {100, std::max(100., end), std::min(100., end), end, 1, T + 120000},
        {end, end, end, end, 1, T + 180000},
    };
    host.run(bars, 4);
    completed(host);
    const auto fired = events<no::NativeRiskEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    std::cout << scenario << (side > 0 ? ", long" : ", short") << ": breaches " << fired.size() << "/1, observed "
              << (fired.empty() ? 0 : fired[0].observed) << '/' << observed << ", fills " << fills.size()
              << "/2, held " << host.physical_position().signed_units << '/' << -units * side << '\n';
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].kind == no::RiskLimitKind::MaxDrawdown && fired[0].cursor.point.interval_index == 2);
    near(fired[0].observed, observed);
    CHECK(host.native_risk_state().blocked);
    CHECK(fills.size() == 2 && host.physical_position().signed_units == -units * side);
}

// A mark too large for a double once, then the opening's own price again.
// Nothing was lost, so there is no breach.
void infinite_mark(double side) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side, "enter"));
    };
    auto setup = limited({scenario, side, no::RiskLimitKind::MaxDrawdown, NativeRiskAction::BlockOpenings});
    setup.initial_capital = 0x1.8p1023;
    setup.point_value = 0x1p1022;
    setup.price_tick = 1;
    setup.risk->max_drawdown->value = 0x1p1020;
    // One point in favour adds 2^1022 to 3 * 2^1022. Only the sum overflows.
    const double entry = side > 0 ? 1 : 2;
    run(host, setup, {entry, entry, entry + side, entry});
    completed(host);
    const auto fired = events<no::NativeRiskEvent>(host);
    std::cout << scenario << (side > 0 ? ", long" : ", short") << ": breaches " << fired.size() << "/0, held "
              << host.physical_position().signed_units << '/' << side << '\n';
    CHECK(fired.empty() && !host.native_risk_state().blocked);
    CHECK(host.physical_position().signed_units == side);
}
} // namespace

int main() {
    constexpr auto drawdown = no::RiskLimitKind::MaxDrawdown;
    constexpr auto daily = no::RiskLimitKind::MaxIntradayLoss;
    constexpr auto close = NativeRiskAction::FlattenAndBlock;
    constexpr auto block = NativeRiskAction::BlockOpenings;
    const Row rows[] = {
        {"drawdown closes a long", 1, drawdown, close},
        {"drawdown closes a short", -1, drawdown, close},
        {"drawdown blocks beside a long", 1, drawdown, block},
        {"drawdown blocks beside a short", -1, drawdown, block},
        {"daily loss closes a long", 1, daily, close},
        {"daily loss closes a short", -1, daily, close},
        {"daily loss blocks beside a long", 1, daily, block},
        {"daily loss blocks beside a short", -1, daily, block},
    };
    for (const auto& row : rows) r4_test::test(row.name, [&] { open_loss(row); });
    for (const double side : {1., -1.}) {
        // Turned eight points down, 80 are lost. The way on to 20 points down
        // earns 120 on the other side, so the next halt sees no loss.
        r4_test::test("the loss is largest at the turn", [&] {
            turn_on_the_way(side, no::Stop{100 - 8 * side}, 100 - 20 * side, 80);
        });
        // Turned eight points up, 80 are gained. The way on to 20 points up
        // loses 120 of that peak, but only 40 of the opening capital.
        r4_test::test("the peak is highest at the turn", [&] {
            turn_on_the_way(side, no::Limit{100 + 8 * side}, 100 + 20 * side, 120);
        });
        r4_test::test("one infinite mark is no peak", [&] { infinite_mark(side); });
    }
    return r4_test::failures ? 1 : 0;
}
