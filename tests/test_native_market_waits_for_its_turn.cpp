// SPDX-License-Identifier: Apache-2.0
// "Commands never move lots or cash: at its call an order changes only the
// queue, and the book changes with fills." (docs/pages/native-engine.md)
//
// So a market order that is refused at its turn, or cancelled before it, leaves
// the position and the exits beside it as they were before it was sent, and the
// exits still trade.
//
// Distances are in the position's favour: -5 is 95 beside a long position from
// 100, and 105 beside a short one.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;

namespace {

// How the exit belongs to the entry: bound to its opening at the fill, sent
// with the entry as its child, or bound to its opening behind the market order.
enum class Tie { Opening, Child, Behind };

const char* name(Tie tie) {
    switch (tie) {
    case Tie::Opening: return " bound to its opening";
    case Tie::Child: return " as the entry's child";
    case Tie::Behind: return " sent behind the market order";
    }
    return "";
}

// One bar: the price goes straight from one distance to the other.
struct Stretch {
    double from, to;
};

struct Plan {
    Tie tie = Tie::Opening;
    no::Request exit;
    no::Request market;  // sent by the third calculation
    std::vector<Stretch> path;
    double entry = 2;
    bool at_open = false;  // sent at the open of the fourth bar instead
    bool cancelled = false;  // by the calculation that sent it, as its last call
};

struct Book : Host {
    Book(double side, Plan plan) : side(side), plan(std::move(plan)) {}

    const double side;
    const Plan plan;
    no::RequestHandle entry, exit, market;
    int opens = 0;

    double at(double distance) const { return 100 + side * distance; }

    void protect(no::Owner owner) {
        auto request = plan.exit;
        request.owner = std::move(owner);
        exit = put(*this, request);
    }
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        if (++opens == 4 && plan.at_open) market = put(*this, plan.market);
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        if (calculations == 1) {
            entry = put(*this, tx(side * plan.entry, "entry"));
            if (plan.tie == Tie::Child) protect(no::WaitForApplied{entry});
        }
        if (calculations != 3 || plan.at_open) return;
        market = put(*this, plan.market);
        if (plan.tie == Tie::Behind) protect(no::BindOpening{entry, cycle()});
        if (plan.cancelled) CHECK(cancel(market).status == no::CancelStatus::Cancelled);
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(fill, context);
        if (plan.tie == Tie::Opening && fill.handle() == entry)
            protect(no::BindOpening{entry, fill.cycle_after});
    }
};

NativeRunSpec next_open() {
    auto setup = spec("market-waits-for-its-turn");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

void play(Book& book, const NativeRunSpec& setup) {
    REQUIRE(book.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const auto& stretch : book.plan.path) {
        const double open = book.at(stretch.from), close = book.at(stretch.to);
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        T + static_cast<std::int64_t>(bars.size()) * 60000});
    }
    book.run(bars.data(), static_cast<int>(bars.size()));
    completed(book);
}

// Beside the entry only the exit trades. It closes its units at its own price.
void two_fills(const Book& book, int bar, double distance, double units) {
    const auto fills = events<no::ExecutionAppliedEvent>(book);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == book.entry && fills[0].opened_units == book.side * book.plan.entry);
    CHECK(fills[1].handle() == book.exit && fills[1].interval_index() == bar - 1);
    near(fills[1].resolved_price, book.at(distance));
    CHECK(fills[1].closed_units == units && fills[1].opened_units == 0);
    CHECK(book.physical_position().signed_units == book.side * (book.plan.entry - units));
}

// The market order ends at the open of the fourth bar without a trade. The
// exit then closes its units at its own price.
void only_the_exit_trades(const Book& book, no::MatchRejectReason why, int bar,
                          double distance, double units) {
    const auto refused = events<no::MatchRejectedEvent>(book);
    REQUIRE(refused.size() == 1);
    CHECK(refused[0].handle() == book.market && refused[0].reason == why);
    CHECK(refused[0].cursor.point.interval_index == 3);
    two_fills(book, bar, distance, units);
}

no::Request turn(double units) { return {no::ReverseTo{units}, "turn", ""}; }

no::Request stop_five_away(no::Request close, double side) {
    close.trigger = no::Stop{100 - 5 * side};
    return close;
}

// The fourth bar opens where the others closed and falls past the stop.
const std::vector<Stretch> falls{{0, 0}, {0, 0}, {0, 0}, {0, -6}};

struct Size {
    const char* name;
    no::Request close;
    double units;
};

// Two units are held and two are allowed, so a turn to three is refused.
// Version 1.16.0 closes both units at the stop in the bar that falls. A half
// is taken of what is held at the match: 2 / 2 = 1.
void refused_for_its_size(Tie tie, const Size& size, double side) {
    Book book(side, {tie, stop_five_away(size.close, side), turn(-3 * side), falls});
    auto setup = next_open();
    setup.max_abs_units = 2;
    play(book, setup);
    only_the_exit_trades(book, no::MatchRejectReason::MaxAbsUnits, 4, -5, size.units);
}

// The trail starts two in favour and follows one behind the best price.
// Started: the best is 3 before the turn is refused, so the fall in the fourth
// bar meets 3 - 1 = 2. Not started: the best is 5 after the refusal, so the
// fall in the fifth bar meets 5 - 1 = 4. Version 1.16.0 trades both so.
void refused_beside_a_trail(Tie tie, bool started, double side) {
    auto exit = flat();
    exit.trigger = no::Trail{1, 100 + 2 * side};
    const std::vector<Stretch> before{{0, 0}, {0, 0}, {0, 3}, {3, -6}};
    const std::vector<Stretch> after{{0, 0}, {0, 0}, {0, 0}, {0, 5}, {5, -6}};
    Book book(side, {tie, exit, turn(-3 * side), started ? before : after});
    auto setup = next_open();
    setup.max_abs_units = 2;
    play(book, setup);
    only_the_exit_trades(book, no::MatchRejectReason::MaxAbsUnits, started ? 4 : 5,
                         started ? 2 : 4, 2);
}

// Only the held side may open. Version 1.16.0 closes both units at the stop.
void refused_for_its_direction(Tie tie, double side) {
    Book book(side, {tie, stop_five_away(flat(), side), turn(-side), falls});
    auto setup = next_open();
    setup.allowed_open_directions =
        side > 0 ? NativeOpenDirections::Long : NativeOpenDirections::Short;
    play(book, setup);
    only_the_exit_trades(book, no::MatchRejectReason::OpeningDirection, 4, -5, 2);
}

// At the call, at 100, the account of 10000 pays for the 98 * 100 = 9800 of the
// turn. The next open is 104 on either side. There the 98 units cost 10192, and
// the ten that are held make the account 10000 + 40, or 10000 - 40 beside a
// short position. "An opening denial rejects the entire Transact [...] it does
// not close old exposure first" (docs/pages/native-engine.md), so the stop
// closes all ten.
void refused_for_the_money(Tie tie, double side) {
    auto path = falls;
    path.back().from = 4 * side;
    Book book(side, {tie, stop_five_away(flat(), side), turn(-98 * side), path, 10});
    auto setup = next_open();
    setup.initial_margin_fraction = 1.0;
    play(book, setup);
    only_the_exit_trades(book, no::MatchRejectReason::InitialMargin, 4, -5, 10);
}

// The entry is the one fill allowed that day. An order with a group is refused
// at its match while openings are blocked, and "exits, brackets [...] still
// fill" (docs/pages/native-engine.md, "The block"). A ReverseTo takes no group,
// so this turn is a transaction of three units against the two that are held.
void refused_by_a_block(Tie tie, double side) {
    auto market = tx(-3 * side, "turn");
    market.group = no::Member{1, 1, no::GroupEffect::Cancel};
    Book book(side, {tie, stop_five_away(flat(), side), market, falls});
    auto setup = next_open();
    setup.risk.emplace().max_fills_per_day = 1;
    play(book, setup);
    only_the_exit_trades(book, no::MatchRejectReason::RiskLimit, 4, -5, 2);
}

// Nothing would refuse this turn. The program cancels it before the fourth bar
// opens, and "Commands never move lots or cash" (docs/pages/native-engine.md).
// So the price goes one past the exit in that bar, and the exit closes both
// units there, as if the turn had never been sent.
void cancelled_before_its_turn(Tie tie, double distance, double side) {
    auto exit = flat();
    if (distance < 0) exit.trigger = no::Stop{100 + distance * side};
    else exit.trigger = no::Limit{100 + distance * side};
    auto path = falls;
    path.back().to = distance < 0 ? distance - 1 : distance + 1;
    Book book(side, {tie, exit, turn(-side), path, 2, false, true});
    play(book, next_open());
    const auto cancelled = events<no::CancelledEvent>(book);
    REQUIRE(cancelled.size() == 1);
    CHECK(cancelled[0].handle() == book.market && cancelled[0].reason == no::CancelReason::User);
    CHECK(events<no::MatchRejectedEvent>(book).empty());
    two_fills(book, 4, distance, 2);
}

// One unit leaves at the open of the fourth bar, at 100. The stop for
// everything then closes the other one: 2 - 1 = 1. Version 1.16.0 does so when
// the unit leaves by a Reduce, sent at that open or by the calculation before.
void one_unit_leaves_first(Tie tie, bool at_open, const no::Request& unit, double side) {
    Book book(side, {tie, stop_five_away(flat(), side), unit, falls, 2, at_open});
    auto setup = next_open();
    setup.exact_waypoint_execution = at_open;
    play(book, setup);
    CHECK(events<no::MatchRejectedEvent>(book).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(book);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].handle() == book.market && fills[2].handle() == book.exit);
    for (const auto* fill : {&fills[1], &fills[2]}) {
        CHECK(fill->interval_index() == 3);
        CHECK(fill->closed_units == 1 && fill->opened_units == 0);
    }
    near(fills[1].resolved_price, 100);
    near(fills[2].resolved_price, book.at(-5));
    CHECK(book.physical_position().signed_units == 0);
}

void both_sides(const std::string& what, const std::function<void(double)>& row) {
    for (const double side : {1.0, -1.0}) {
        const std::string label = what + (side > 0 ? ", long" : ", short");
        test(label.c_str(), [&] { row(side); });
    }
}

}  // namespace

int main() {
    const Size sizes[] = {
        {"everything", flat(), 2},
        {"two units", reduce(2), 2},
        {"half", {no::Reduce{no::ScopeFraction{0.5}}, "close", ""}, 1},
    };
    for (const Tie tie : {Tie::Opening, Tie::Child, Tie::Behind})
        for (const auto& size : sizes)
            both_sides(std::string("refused for its size, a stop for ") + size.name + name(tie),
                       [&](double side) { refused_for_its_size(tie, size, side); });
    for (const Tie tie : {Tie::Opening, Tie::Child, Tie::Behind})
        for (const bool started : {true, false}) {
            // A trail that is sent behind the order can't have started before it.
            if (started && tie == Tie::Behind) continue;
            both_sides(std::string("refused beside a trail") + (started ? " that has started," : ",") + name(tie),
                       [&](double side) { refused_beside_a_trail(tie, started, side); });
        }
    for (const Tie tie : {Tie::Opening, Tie::Child}) {
        both_sides(std::string("refused for its direction, a stop") + name(tie),
                   [&](double side) { refused_for_its_direction(tie, side); });
        both_sides(std::string("refused for the money, a stop") + name(tie),
                   [&](double side) { refused_for_the_money(tie, side); });
        both_sides(std::string("refused by a block, a stop") + name(tie),
                   [&](double side) { refused_by_a_block(tie, side); });
    }
    for (const Tie tie : {Tie::Opening, Tie::Behind})
        for (const double distance : {-5.0, 5.0})
            both_sides(std::string("cancelled before its turn, a ") + (distance < 0 ? "stop" : "limit") + name(tie),
                       [&](double side) { cancelled_before_its_turn(tie, distance, side); });
    for (const bool reduces : {true, false}) {
        const auto unit = [reduces](double side) { return reduces ? reduce(1, "unit") : tx(-side, "unit"); };
        const std::string how = reduces ? "one unit reduced" : "one unit traded";
        both_sides(how + " from the notice at the open", [&](double side) {
            one_unit_leaves_first(Tie::Opening, true, unit(side), side);
        });
        both_sides(how + " before a stop" + name(Tie::Behind), [&](double side) {
            one_unit_leaves_first(Tie::Behind, false, unit(side), side);
        });
    }
    std::printf("test_native_market_waits_for_its_turn: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
