// SPDX-License-Identifier: Apache-2.0
// A native run whose limits also close. The limits are tested at a bar's open,
// at its close and behind each fill, and the close trades right there, at that
// price. The numbers are what release 1.16.0 prints for the same programs.
// Prices are offsets from 100 in favour of the position, so that the short run
// is the mirror image of the long one.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace r4_test;
using Kind = no::RiskLimitKind;

struct Quote {
    double open, best, worst, close;
};

struct Program final : Host {
    double way = 1;

    double at(double offset) const { return 100 + way * offset; }
    void open(double units, const char* label, no::Trigger trigger = no::Market{}) {
        auto order = tx(units * way, label);
        order.trigger = std::move(trigger);
        put(*this, order);
    }
};

struct Row {
    const char* name;
    Kind kind;
    std::vector<Quote> bars;
    void (*play)(Program&);
    // The breach, counted from zero, and the price of the close.
    int bar;
    double price, observed;
    std::size_t fills;
    double fee = 0;
    // Orders trade at the close too, behind the calculation.
    bool at_close = false;
    int minutes = 1;
    std::uint32_t fills_a_day = 2;
    double loss_a_day = 10;
    // Units that go, and waiting orders that the same price has reached.
    double held = 2;
    int refused = 0;
};

void drive(Program& host, const Row& row, double way, NativeRiskAction action) {
    host.way = way;
    auto setup = spec(row.name, row.fee);
    if (row.minutes != 1) setup.input_tf = setup.script_tf = std::to_string(row.minutes);
    if (!row.at_close) setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    auto& risk = setup.risk.emplace();
    risk.action = action;
    if (row.kind == Kind::MaxIntradayLoss) risk.max_intraday_loss = NativeLossLimit{row.loss_a_day, false};
    if (row.kind == Kind::MaxFillsPerDay) risk.max_fills_per_day = row.fills_a_day;
    if (row.kind == Kind::MaxConsecutiveLossDays) risk.max_consecutive_loss_days = 2;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    host.beginning = [&](Host&) { row.play(host); };
    std::vector<Bar> bars;
    for (const auto& quote : row.bars) {
        const double best = host.at(quote.best), worst = host.at(quote.worst);
        const auto time = T + static_cast<std::int64_t>(bars.size()) * row.minutes * 60'000;
        bars.push_back({host.at(quote.open), std::max(best, worst), std::min(best, worst), host.at(quote.close), 1, time});
    }
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);
}

void closes_at_the_breach(const Row& row, double way) {
    Program host;
    bool blocked_too_early = false;
    host.calculation = [&](Host&) {
        // Whatever a program sends while the limit blocks, it opens nothing.
        if (host.calculations > row.bar + 1) (void)host.submit(tx(way, "late"));
        else row.play(host);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.definition->origin == no::RequestOrigin::Host) blocked_too_early |= h.native_risk_state().blocked;
    };
    drive(host, row, way, NativeRiskAction::FlattenAndBlock);

    const auto breaches = events<no::NativeRiskEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(!fills.empty());
    const auto& last = fills.back();
    std::cout << row.name << (way > 0 ? ", long" : ", short") << ": breaches " << breaches.size() << "/1, fills "
              << fills.size() << '/' << row.fills << ", last at bar " << last.interval_index() << '/' << row.bar
              << " for " << last.resolved_price << '/' << host.at(row.price) << '\n';

    REQUIRE(breaches.size() == 1);
    CHECK(breaches[0].kind == row.kind && breaches[0].cursor.point.interval_index == row.bar);
    near(breaches[0].observed, row.observed);
    // One close by the run itself, of all that was held.
    CHECK(fills.size() == row.fills);
    CHECK(std::count_if(fills.begin(), fills.end(), [](const auto& fill) {
        return fill.definition->origin == no::RequestOrigin::KernelRisk;
    }) == 1);
    CHECK(last.definition->origin == no::RequestOrigin::KernelRisk);
    CHECK(last.interval_index() == row.bar && last.closed_units == row.held && last.opened_units == 0);
    near(last.resolved_price, host.at(row.price));
    CHECK(breaches[0].ordinal < last.ordinal);
    // An order that waits and that this price has reached as well is refused there.
    const auto refused = events<no::MatchRejectedEvent>(host);
    CHECK(std::count_if(refused.begin(), refused.end(), [&](const auto& refusal) {
        return refusal.request().label == "waits" && refusal.reason == no::MatchRejectReason::RiskLimit
            && refusal.cursor.point.interval_index == row.bar;
    }) == row.refused);
    CHECK(host.physical_position().signed_units == 0 && host.native_risk_state().blocked);
    // The program hears of its own fill first, and of the run's close behind it.
    CHECK(!blocked_too_early);
    CHECK(host.notified.size() == fills.size() && host.notified.back() == last.ordinal);
}

void stays_open(const Row& row, double way) {
    Program host;
    host.calculation = [&](Host&) { row.play(host); };
    drive(host, row, way, NativeRiskAction::FlattenAndBlock);
    CHECK(events<no::NativeRiskEvent>(host).empty() && !host.native_risk_state().blocked);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == row.fills);
    CHECK(host.physical_position().signed_units == 2 * way);
}

// Without the close the same breach only blocks.
void only_blocks(const Row& row, double way) {
    Program host;
    host.calculation = [&](Host&) { row.play(host); };
    drive(host, row, way, NativeRiskAction::BlockOpenings);
    const auto breaches = events<no::NativeRiskEvent>(host);
    REQUIRE(breaches.size() == 1);
    CHECK(breaches[0].cursor.point.interval_index == row.bar);
    near(breaches[0].observed, row.observed);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == row.fills - 1);
    CHECK(host.physical_position().signed_units == 2 * way && host.native_risk_state().blocked);
}

// One open reaches two orders and the day allows one fill. The first order uses
// it, and the second one is refused at that same price.
void refuses_the_second(const Row& row, double way, NativeRiskAction action) {
    const bool closes = action == NativeRiskAction::FlattenAndBlock;
    Program host;
    host.calculation = [&](Host&) { row.play(host); };
    drive(host, row, way, action);
    const auto breaches = events<no::NativeRiskEvent>(host);
    const auto refused = events<no::MatchRejectedEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    std::cout << row.name << (way > 0 ? ", long" : ", short") << (closes ? ", close" : ", block") << ": breaches "
              << breaches.size() << "/1, refused " << refused.size() << "/1, fills " << fills.size() << '/'
              << (closes ? 2 : 1) << '\n';
    REQUIRE(breaches.size() == 1 && refused.size() == 1 && fills.size() == (closes ? 2u : 1u));
    CHECK(breaches[0].kind == row.kind && breaches[0].limit == 1);
    near(breaches[0].observed, row.observed);
    CHECK(refused[0].request().label == "second" && refused[0].reason == no::MatchRejectReason::RiskLimit);
    CHECK(refused[0].cursor.point.interval_index == row.bar && breaches[0].ordinal < refused[0].ordinal);
    CHECK(fills[0].request().label == "first" && fills[0].opened_units == way);
    if (closes) CHECK(fills[1].definition->origin == no::RequestOrigin::KernelRisk && fills[1].closed_units == 1);
    for (const auto& fill : fills) {
        CHECK(fill.interval_index() == row.bar);
        near(fill.resolved_price, host.at(row.price));
    }
    CHECK(host.physical_position().signed_units == (closes ? 0 : way));
}

void hold_two(Program& p) {
    if (p.calculations == 1) p.open(2, "two");
}
void two_and_one_waiting(Program& p) {
    if (p.calculations != 1) return;
    p.open(2, "two");
    p.open(1, "waits", no::Limit{p.at(-4)});
}
// Sent before the run's first bar opens.
void two_at_the_first_open(Program& p) {
    if (p.calculations != 0) return;
    p.open(1, "first");
    p.open(1, "second");
}
void two_at_market(Program& p) {
    if (p.calculations == 1 || p.calculations == 2) p.open(1, "one");
}
void second_by_limit(Program& p) {
    if (p.calculations == 1) p.open(1, "one");
    if (p.calculations == 2) p.open(1, "one more", no::Limit{p.at(-2)});
}
void two_behind_bar_two(Program& p) {
    if (p.calculations == 2) p.open(2, "two");
}
void two_by_limit(Program& p) {
    if (p.calculations == 2) p.open(2, "two", no::Limit{p.at(-2)});
}
// Six hours a bar. Each of the first two days closes a loss of four, and the
// second one ends with a new position.
void two_lost_days(Program& p) {
    if (p.calculations == 1 || p.calculations == 4 || p.calculations == 6) p.open(2, "two");
    if (p.calculations == 2 || p.calculations == 5) put(p, flat());
}
// The first day closes a loss of four, the second one only holds a loss.
void second_day_holds(Program& p) {
    if (p.calculations == 1 || p.calculations == 4) p.open(2, "two");
    if (p.calculations == 2) put(p, flat());
}
// The first day only holds a loss, the second one closes eight and opens again.
void first_day_holds(Program& p) {
    if (p.calculations == 1 || p.calculations == 6) p.open(2, "two");
    if (p.calculations == 5) put(p, flat());
}
void two_stops(Program& p) {
    if (p.calculations != 2) return;
    p.open(1, "first", no::Stop{p.at(2)});
    p.open(1, "second", no::Stop{p.at(2.5)});
}

Quote still(double price) { return {price, price, price, price}; }
} // namespace

int main() {
    const std::vector<Quote> gap_behind{still(0), {0, .5, -1, -1}, {-1, -.5, -7, -6}, {-9, -8.5, -11, -10}, still(-10)};
    const std::vector<Quote> falling{still(0), {0, .5, -1, -1}, {-1, -.5, -3, -2.5}, {-4, -3.5, -5, -5}, still(-5)};
    const std::vector<Quote> overnight{still(0), {0, .5, -1, -1}, {-4, -3.5, -5, -5}, still(-6)};
    // Two units lose ten at five points. A fee of twelve alone is past that limit.
    const Row at_the_close{"loss at a bar's close", Kind::MaxIntradayLoss, gap_behind, hold_two, 2, -6, 12, 2};
    const Row rows[] = {
        at_the_close,
        {"second fill at an open", Kind::MaxFillsPerDay, falling, two_at_market, 2, -1, 2, 3},
        {"second fill inside a bar", Kind::MaxFillsPerDay, falling, second_by_limit, 2, -2, 2, 3},
        {"second fill at a close", Kind::MaxFillsPerDay, overnight, two_at_market, 1, -1, 2, 3, 0, true},
        {"fee of a fill at an open", Kind::MaxIntradayLoss, overnight, two_behind_bar_two, 2, -4, 12, 2, 12},
        {"fee of a fill inside a bar", Kind::MaxIntradayLoss, falling, two_by_limit, 2, -2, 12, 2, 12},
        {"fee of a fill at a close", Kind::MaxIntradayLoss, overnight, two_behind_bar_two, 1, -1, 12, 2, 12, true},
        {"second losing day", Kind::MaxConsecutiveLossDays,
         {still(0), still(0), still(-2), still(-2), still(-2), still(-4), still(-4), still(-5), still(-6), still(-7), still(-8), still(-8)},
         two_lost_days, 8, -6, 2, 6, 0, false, 360},
        // A loss of 5.2 a day. One more order waits at -4: the first of these two third
        // bars opens past it, the other one falls through it on the way to -8.5.
        {"open past a waiting order", Kind::MaxIntradayLoss, {still(0), still(0), {-7.5, -7, -8, -8}, still(-8), still(-8)},
         two_and_one_waiting, 2, -7.5, 15, 2, 0, false, 1, 2, 5.2, 2, 1},
        {"loss at the price of a fill", Kind::MaxIntradayLoss, {still(0), still(0), {-1, -.5, -8.5, -8}, still(-8), still(-8)},
         two_and_one_waiting, 2, -4, 8, 3, 0, false, 1, 2, 5.2, 3},
        {"loss at an open", Kind::MaxIntradayLoss, {still(0), still(0), {-6, -4, -7.5, -7}, still(-7), still(-7)},
         hold_two, 2, -6, 12, 2, 0, false, 1, 2, 5.2},
        // Two fees of three are past a loss of five. The day began with the money before them.
        {"fees at the first open", Kind::MaxIntradayLoss, {{0, .5, -1, -1}, {0, .5, -1, -1}, still(-3)},
         two_at_the_first_open, 0, 0, 6, 3, 3, false, 1, 2, 5},
    };
    // Seven points down inside the third bar, two at its close and never more than four behind it.
    const Row recovered{"loss that a bar makes good", Kind::MaxIntradayLoss,
                        {still(0), {0, .5, -1, -1}, {-1, -.5, -7, -2}, {-3, -2, -4, -4}, still(-4)}, hold_two, 0, 0, 0, 1};
    // A day is lost by its closed trades. One of the two days closes none, so two lost days never follow each other.
    const Row held[] = {
        {"second day only holds its loss", Kind::MaxConsecutiveLossDays,
         {still(0), still(0), still(-2), still(-2), still(-2), still(-3), still(-4), still(-5), still(-6), still(-7), still(-8), still(-8)},
         second_day_holds, 0, 0, 0, 3, 0, false, 360},
        {"first day only holds its loss", Kind::MaxConsecutiveLossDays,
         {still(0), still(0), still(-1), still(-3), still(-3), still(-4), still(-4), still(-5), still(-6), still(-7), still(-8), still(-8)},
         first_day_holds, 0, 0, 0, 3, 0, false, 360},
    };
    const Row one_a_day[] = {
        {"one fill a day, two stops", Kind::MaxFillsPerDay, {still(0), still(0), {4, 4.5, 3.5, 4}, still(4)},
         two_stops, 2, 4, 1, 1, 0, false, 1, 1},
        {"one fill a day, two at market", Kind::MaxFillsPerDay, {{0, .5, -1, -1}, still(-1)},
         two_at_the_first_open, 0, 0, 1, 1, 0, false, 1, 1},
    };
    for (const double way : {1., -1.}) {
        for (const auto& row : rows) test(row.name, [&] { closes_at_the_breach(row, way); });
        test(recovered.name, [&] { stays_open(recovered, way); });
        for (const auto& row : held) test(row.name, [&] { stays_open(row, way); });
        test("the same loss without a close", [&] { only_blocks(at_the_close, way); });
        for (const auto& row : one_a_day)
            for (const auto action : {NativeRiskAction::BlockOpenings, NativeRiskAction::FlattenAndBlock})
                test(row.name, [&] { refuses_the_second(row, way, action); });
    }
    return r4_test::failures ? 1 : 0;
}
