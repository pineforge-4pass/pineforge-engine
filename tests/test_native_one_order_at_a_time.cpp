// SPDX-License-Identifier: Apache-2.0
// One price can reach several orders of a program. They trade one at a time,
// the one that was sent first before the others, whatever their kind and side,
// and the program hears of each fill before the next order is taken. Version
// 1.16.0 did the same. Every row runs as a long and as its mirror image.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

// An order of the long program. Its mirror image trades the other way, and its
// price lies on the other side of 100.
struct Order {
    enum Kind { AtMarket, AtStop, AtLimit, AtStopLimit, Trailing };
    no::Request request;
    Kind kind = AtMarket;
    double distance = 0; // of the price from 100, or of a trail from its best price
    double limit = 0;    // the second price of a stop-limit
    bool child = false;  // waits for the first order of its row
};

no::Request mirrored(const Order& order, double side) {
    auto request = order.request;
    if (auto* trade = std::get_if<no::Transact>(&request.intent)) trade->signed_units *= side;
    if (auto* turn = std::get_if<no::ReverseTo>(&request.intent)) turn->signed_units *= side;
    const double level = 100 + side * order.distance;
    switch (order.kind) {
    case Order::AtMarket: break;
    case Order::AtStop: request.trigger = no::Stop{level}; break;
    case Order::AtLimit: request.trigger = no::Limit{level}; break;
    case Order::AtStopLimit: request.trigger = no::StopLimit{level, 100 + side * order.limit}; break;
    case Order::Trailing: request.trigger = no::Trail{order.distance, std::nullopt}; break;
    }
    return request;
}

no::Request half(const char* label) { return {no::Reduce{no::ScopeFraction{0.5}}, label, ""}; }
no::Request turn(double units, const char* label) { return {no::ReverseTo{units}, label, ""}; }

// Units closed, units opened with their side, and the price as a distance.
struct Fill { const char* label; double closed, opened, distance; };

// What the program does with the last order of its row when it hears of the
// first fill: it cancels it, moves it out of reach, or sends it again as it
// was. Or it leaves or turns at once and lets that order stand.
enum class Reply { None, Cancel, Away, Again, Leave, Turn };

struct Row {
    const char* name;
    double held;               // bought at 100 before the orders are sent
    std::vector<Order> orders; // sent by one calculation at 100, in this order
    std::vector<double> opens; // where the next bars stand
    std::vector<Fill> fills;   // one after the other
    double left;
    Reply reply = Reply::None;
    std::optional<no::GroupEffect> group = std::nullopt;
    const char* idle = nullptr; // the close that has nothing to close at its turn
    bool closing = false;       // the run also trades behind a closing calculation
};

const auto Stop = Order::AtStop;
const auto Limit = Order::AtLimit;

std::vector<Row> rows() {
    std::vector<Row> all;

    // The bar opens at 105, beyond both stops. The first notice finds one unit
    // held, the second 1 + 1 = 2.
    const std::vector<Order> stops{{tx(1, "first"), Stop, 1}, {tx(1, "second"), Stop, 2}};
    const Fill first{"first", 0, 1, 5}, second{"second", 0, 1, 5};
    all.push_back({"two stops", 0, stops, {5}, {first, second}, 2});
    all.push_back({"the second stop is cancelled", 0, stops, {5}, {first}, 1, Reply::Cancel});
    all.push_back({"the second stop is moved away", 0, stops, {5}, {first}, 1, Reply::Away});
    all.push_back({"the second stop is sent again", 0, stops, {5}, {first, second}, 2, Reply::Again});
    // 1 - 1 = 0, and then the second stop opens one.
    all.push_back({"the first unit leaves at once", 0, stops, {5},
                   {first, {"leave", 1, 0, 5}, second}, 1, Reply::Leave});
    // Without the cancellation the turn would open one unit on the other side.
    all.push_back({"the turn behind a stop is cancelled", 1,
                   {{flat("stop"), Stop, -4}, {turn(-1, "turn"), Stop, -5}}, {-6},
                   {{"stop", 1, 0, -6}}, 0, Reply::Cancel});
    // The stop at 96 is for everything, and it meets its lots at its own turn. The
    // notice of the purchase has turned the unit by then, 1 - 2 = -1. So the stop
    // buys, and at 100 it is past its price already.
    all.push_back({"the first unit is turned at once", 0, {{tx(1, "buy")}, {flat("stop"), Stop, -4}}, {0},
                   {{"buy", 0, 1, 0}, {"over", 1, -1, 0}, {"stop", 1, 0, 0}}, 0, Reply::Turn});

    // A child counts from its own call. It closes the whole unit, and nothing
    // is left for the half that was sent behind it.
    all.push_back({"a child before a half", 0,
                   {{tx(1, "buy")}, {flat("child"), Stop, -4, 0, true}, {half("half"), Stop, -4}}, {0, -5},
                   {{"buy", 0, 1, 0}, {"child", 1, 0, -5}}, 0});
    // It has that place also where it trades at its entry's price: 0 + 1 - 1 + 1 = 1.
    all.push_back({"a child between two purchases", 0,
                   {{tx(1, "buy")}, {flat("child"), Order::AtMarket, 0, 0, true}, {tx(1, "second")}}, {0},
                   {{"buy", 0, 1, 0}, {"child", 1, 0, 0}, {"second", 0, 1, 0}}, 1});
    // Two units are held. Half of them is one, and the other close takes the
    // rest, 2 - 1 = 1. It doesn't matter which price lies farther away.
    for (double near_by : {-3.0, -4.0}) {
        const double other = -7 - near_by;
        all.push_back({"a half before everything", 2,
                       {{half("half"), Stop, near_by}, {flat("all"), Stop, other}}, {-5},
                       {{"half", 1, 0, -5}, {"all", 1, 0, -5}}, 0});
        all.push_back({"everything before a half", 2,
                       {{flat("all"), Stop, near_by}, {half("half"), Stop, other}}, {-5},
                       {{"all", 2, 0, -5}}, 0});
    }
    // The gap to 105 reaches the target at 104 and the stop at 102. The target
    // closes the one unit there is, or both if the stop has bought its own.
    all.push_back({"a target before a purchase", 0,
                   {{tx(1, "buy")}, {flat("target"), Limit, 4}, {tx(1, "more"), Stop, 2}}, {0, 5},
                   {{"buy", 0, 1, 0}, {"target", 1, 0, 5}, {"more", 0, 1, 5}}, 1});
    all.push_back({"a purchase before a target", 0,
                   {{tx(1, "buy")}, {tx(1, "more"), Stop, 2}, {flat("target"), Limit, 4}}, {0, 5},
                   {{"buy", 0, 1, 0}, {"more", 0, 1, 5}, {"target", 2, 0, 5}}, 0});
    // The first one opens a unit, the other closes it.
    all.push_back({"a stop before a limit", 0, {{tx(1, "stop"), Stop, 2}, {tx(-1, "limit"), Limit, 3}}, {5},
                   {{"stop", 0, 1, 5}, {"limit", 1, 0, 5}}, 0});
    all.push_back({"a limit before a stop", 0, {{tx(-1, "limit"), Limit, 3}, {tx(1, "stop"), Stop, 2}}, {5},
                   {{"limit", 0, -1, 5}, {"stop", 1, 0, 5}}, 0});

    // Two units are held, and the bar opens at 95. A stop for both leaves the
    // sale behind it to open one: 0 - 1 = -1. Half leaves it one to close.
    // Behind the sale one unit is left, and half of that is 0.5.
    const Order sale{tx(-1, "sale")};
    for (const auto& all_of_it : {flat("stop"), reduce(2, "stop")}) {
        const Order stop{all_of_it, Stop, -4};
        all.push_back({"a stop before a sale", 2, {stop, sale}, {-5},
                       {{"stop", 2, 0, -5}, {"sale", 0, -1, -5}}, -1});
        all.push_back({"a sale before a stop", 2, {sale, stop}, {-5},
                       {{"sale", 1, 0, -5}, {"stop", 1, 0, -5}}, 0});
    }
    all.push_back({"a stop for half before a sale", 2, {{half("stop"), Stop, -4}, sale}, {-5},
                   {{"stop", 1, 0, -5}, {"sale", 1, 0, -5}}, 0});
    all.push_back({"a sale before a stop for half", 2, {sale, {half("stop"), Stop, -4}}, {-5},
                   {{"sale", 1, 0, -5}, {"stop", 0.5, 0, -5}}, 0.5});

    // Both are members of one group. The stop was sent first, so its fill ends
    // the sale, or leaves it 2 - 1 = 1 unit.
    all.push_back({"a stop ends the sale of its group", 2, {{tx(-2, "stop"), Stop, -4}, {tx(-2, "sale")}}, {-5},
                   {{"stop", 2, 0, -5}}, 0, Reply::None, no::GroupEffect::Cancel});
    all.push_back({"a stop lowers the sale of its group", 2, {{tx(-1, "stop"), Stop, -4}, {tx(-2, "sale")}}, {-5},
                   {{"stop", 1, 0, -5}, {"sale", 1, 0, -5}}, 0, Reply::None, no::GroupEffect::Reduce});

    // The stop-limit arms at 103 and waits at 99 from there. It is still the
    // older order.
    all.push_back({"a stop-limit keeps its number", 0,
                   {{tx(1, "older"), Order::AtStopLimit, 2, -1}, {tx(1, "younger"), Limit, -1}}, {3, -2},
                   {{"older", 0, 1, -2}, {"younger", 0, 1, -2}}, 2});
    // The best price is 103, so the trail waits at 103 - 2 = 101. It moved
    // there after the stop at 97 was sent, but its own call is the older one.
    const Order trail{flat("trail"), Order::Trailing, 2}, one{tx(-1, "stop"), Stop, -3};
    all.push_back({"a trail before a stop", 2, {trail, one}, {3, -4},
                   {{"trail", 2, 0, -4}, {"stop", 0, -1, -4}}, -1});
    all.push_back({"a stop before a trail", 2, {one, trail}, {3, -4},
                   {{"stop", 1, 0, -4}, {"trail", 1, 0, -4}}, 0});

    // A market close with nothing held at its turn ends there. It doesn't wait
    // for the purchase behind it. In front of it a sale opens a unit to close.
    const Order close{flat("close")}, buy{tx(1, "buy")};
    all.push_back({"a close with nothing held", 0, {close, buy}, {0},
                   {{"buy", 0, 1, 0}}, 1, Reply::None, std::nullopt, "close"});
    all.push_back({"a close behind a sale", 0, {sale, close, buy}, {0},
                   {{"sale", 0, -1, 0}, {"close", 1, 0, 0}, {"buy", 0, 1, 0}}, 1});
    // Among market orders a lower priority goes first. The sale has 0 and the
    // purchase sent before it has 1: 0 - 1 = -1, and -1 + 1 = 0.
    auto later = tx(1, "later");
    later.fill_priority.open = 1;
    all.push_back({"a market order of lower priority", 0, {Order{later}, sale}, {0},
                   {{"sale", 0, -1, 0}, {"later", 1, 0, 0}}, 0});
    // So has a close that was sent before a purchase. Nothing is held when the bar opens,
    // and at its own turn it finds the unit just bought: 0 + 1 - 1 = 0.
    auto last = flat("close");
    last.fill_priority.open = 1;
    all.push_back({"a close behind a purchase of lower priority", 0, {Order{last}, buy}, {0},
                   {{"buy", 0, 1, 0}, {"close", 1, 0, 0}}, 0});

    // "Behind a bar's closing calculation only market orders trade: an order at a
    // price has its first turn at the next opening" (native-engine.md), whatever the
    // closing price has reached. Version 1.16.0 does the same. The calculation is at
    // 100 and the next bar opens at 101: 2 - 1 - 1 = 0, and 1 - 1 + 1 = 1.
    // expectation corrected: the limit and the stop at 0 -> at 1.
    const auto behind = [&](const char* name, double held, std::vector<Order> orders, std::vector<Fill> fills,
                            double left) {
        all.push_back({name, held, std::move(orders), {1}, std::move(fills), left, Reply::None, std::nullopt,
                       nullptr, true});
    };
    behind("a sale at the close before a limit", 2, {{flat("limit"), Limit, -4}, sale},
           {{"sale", 1, 0, 0}, {"limit", 1, 0, 1}}, 0);
    behind("a close at the close before a stop", 1, {{tx(1, "stop"), Stop, -4}, close},
           {{"close", 1, 0, 0}, {"stop", 0, 1, 1}}, 1);
    // A close meets its lots at that opening, too: 1 + 1 = 2, and 0 + 1 = 1.
    const Order stop{flat("stop"), Stop, 4};
    behind("a purchase at the close before a stop for everything", 1, {stop, buy},
           {{"buy", 0, 1, 0}, {"stop", 2, 0, 1}}, 0);
    behind("a purchase at the close before the first turn of a stop", 0, {stop, buy},
           {{"buy", 0, 1, 0}, {"stop", 1, 0, 1}}, 0);
    // The entry trades at the close. Its child is an order at a price like any other.
    behind("a child whose entry trades at the close", 0, {buy, {flat("child"), Limit, -4, 0, true}},
           {{"buy", 0, 1, 0}, {"child", 1, 0, 1}}, 0);
    // The close at 100 is past the stop at 104, but the stop isn't met there. The next
    // bar stands at 105, which hasn't reached it, so the limit at 102 never works.
    const Order both{flat("stop-limit"), Order::AtStopLimit, 4, 2};
    all.push_back({"the stop of a stop-limit isn't met at the close", 1, {both}, {5}, {}, 1, Reply::None,
                   std::nullopt, nullptr, true});
    return all;
}

struct Program : Host {
    std::function<void(Host&, const no::ExecutionAppliedEvent&)> after_fill;
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context, NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent* cause) override {
        if (reason == NativeCalculationReason::OrderFill && cause) after_fill(*this, *cause);
        else on_native_bar(bar, context);
    }
};

// A bar goes straight from its open to its close. Both are distances from 100.
struct Way { double open, close; };

void play(Host& host, const NativeRunSpec& setup, double side, const std::vector<Way>& ways) {
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const auto& way : ways) {
        const double open = 100 + side * way.open, close = 100 + side * way.close;
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        T + int64_t(bars.size()) * 60000});
    }
    host.run(bars.data(), int(bars.size()));
    completed(host);
}

NativeRunSpec settings(bool closing) {
    auto setup = spec("one-order-at-a-time");
    if (!closing) setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

void check_fills(const Host& host, double side, const std::vector<Fill>& wanted, double left) {
    std::vector<no::ExecutionAppliedEvent> fills;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host))
        if (fill.request().label != "start") fills.push_back(fill);
    REQUIRE(fills.size() == wanted.size());
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        CHECK(fills[i].request().label == wanted[i].label);
        CHECK(fills[i].closed_units == wanted[i].closed);
        CHECK(fills[i].opened_units == side * wanted[i].opened);
        near(fills[i].resolved_price, 100 + side * wanted[i].distance);
    }
    near(host.physical_position().signed_units, side * left);
}

// The reply comes from the notice of the fill, or from the calculation after it.
void check(const Row& row, double side, bool calculates) {
    Program host;
    std::vector<no::RequestHandle> sent;
    double held = 0;
    bool replied = false;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1 && row.held) put(h, tx(row.held * side, "start"));
        if (h.calculations != 2) return;
        for (const auto& order : row.orders) {
            auto request = mirrored(order, side);
            if (order.child) request.owner = no::WaitForApplied{sent.front()};
            if (row.group) request.group = no::Member{7, std::int64_t(sent.size()) + 1, *row.group};
            sent.push_back(put(h, request));
        }
    };
    const auto reply = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (replied || fill.request().label == "start") return;
        replied = true;
        auto next = row.orders.back();
        if (row.reply == Reply::Cancel) CHECK(h.cancel(sent.back()).status == no::CancelStatus::Cancelled);
        if (row.reply == Reply::Away) next.distance += 5;
        if (row.reply == Reply::Away || row.reply == Reply::Again)
            CHECK(h.replace(sent.back(), mirrored(next, side)).status == no::ReplaceStatus::Replaced);
        if (row.reply == Reply::Leave) apply(h, put(h, flat("leave")));
        if (row.reply == Reply::Turn) apply(h, put(h, tx(-2 * side, "over")));
    };
    host.after_fill = reply;
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        held += fill.opened_units - std::copysign(fill.closed_units, held);
        // The orders behind this one haven't traded yet.
        CHECK(h.physical_position().signed_units == held);
        if (!calculates) reply(h, fill);
    };
    auto setup = settings(row.closing);
    if (calculates) setup.calculation = NativeCalculationTrigger::BarCloseAndFills;
    std::vector<Way> ways{{0, 0}, {0, 0}};
    for (double open : row.opens) ways.push_back({open, open});
    play(host, setup, side, ways);
    check_fills(host, side, row.fills, row.left);
    // An order that is sent again at this price waits until the round is over.
    if (row.reply == Reply::Again)
        CHECK(events<no::ExecutionAppliedEvent>(host).back().cursor.point.path_phase != NativePathPhase::Open);
    if (!row.idle) return;
    const auto idle = events<no::NoEffectEvent>(host);
    REQUIRE(idle.size() == 1);
    CHECK(idle.front().request().label == row.idle);
}

// The host asks for everything its list holds at the match.
struct Listed : Host {
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
};

// The close names a list of openings that is still empty when the bar opens. The
// entry's fill makes it an order that can trade, so it leaves at the same
// opening, sent before the entry or behind it. A stop at 101 is reached there
// too. A sale behind both finds nothing held and opens one: 1 - 1 - 1 = -1.
void empty_list(double side, bool stop, bool behind, bool sale) {
    Listed host;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto list = h.cohort_open();
        const no::Request all{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "close", ""};
        auto close = mirrored(stop ? Order{all, Stop, 1} : Order{all}, side);
        close.owner = no::BindCohort{list};
        if (!behind) put(h, close);
        h.cohort_add(list, put(h, tx(side, "entry")));
        if (behind) put(h, close);
        if (sale) put(h, tx(-side, "sale"));
    };
    play(host, settings(false), side, {{0, 0}, {0, 0}, {0, 0}});
    std::vector<Fill> wanted{{"entry", 0, 1, 0}, {"close", 1, 0, 0}};
    if (sale) wanted.push_back({"sale", 0, -1, 0});
    check_fills(host, side, wanted, sale ? -1 : 0);
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host)) {
        CHECK(fill.interval_index() == 1);
        CHECK(fill.cursor.point.path_phase == NativePathPhase::Open);
    }
}

// A stop at 102 buys one on the way from 100 to 103. Its notice sends an order
// at market and then a stop that 102 has already reached. Neither trades there: a
// market order waits for an opening or for the round behind the closing calculation,
// and such a stop is met "on the rest of that stretch at exactly its level, or from
// the next corner on" (native-engine.md). The rest goes from 102 to 103. It doesn't
// come to the close at 104, and it leaves the purchase at 102 behind. So both have
// the corner, 103. expectation corrected: the stop at 2 -> at 3, as in version 1.16.0.
void sent_on_the_way(double side, bool closing) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, mirrored({tx(1, "entry"), Stop, 2}, side));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label != "entry") return;
        put(h, mirrored(closing ? Order{flat("market")} : Order{tx(1, "market")}, side));
        put(h, mirrored(closing ? Order{tx(1, "stop"), Stop, 2} : Order{flat("stop"), Stop, 4}, side));
    };
    play(host, settings(closing), side, {{0, 0}, {0, 3}, {3, 3}});
    // 1 + 1 - 2 = 0, and 1 - 1 + 1 = 1.
    if (closing) check_fills(host, side, {{"entry", 0, 1, 2}, {"stop", 0, 1, 3}, {"market", 2, 0, 3}}, 0);
    else check_fills(host, side, {{"entry", 0, 1, 2}, {"stop", 1, 0, 3}, {"market", 0, 1, 3}}, 1);
}

// Every notice sends one more stop, at 101, which the price has already reached.
// Each of these replies has its turn where the next stretch begins: the second at
// the corner, 103. The last stretch has begun there, so the third has the next
// bar's opening, and the fourth that bar's way. A bar takes no endless chain.
// expectation corrected: 2, 2, 3, 3 -> 2, 3, 3, 3, as in version 1.16.0.
void chain(double side) {
    const char* const names[] = {"first", "second", "third", "fourth"};
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, mirrored({tx(1, names[0]), Stop, 2}, side));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) {
        if (h.notified.size() < 4) put(h, mirrored({tx(1, names[h.notified.size()]), Stop, 1}, side));
    };
    play(host, settings(false), side, {{0, 0}, {0, 3}, {3, 3}});
    check_fills(host, side, {{"first", 0, 1, 2}, {"second", 0, 1, 3}, {"third", 0, 1, 3}, {"fourth", 0, 1, 3}}, 4);
    const int bars[] = {1, 1, 2, 2};
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    for (std::size_t i = 0; i < fills.size(); ++i) CHECK(fills[i].interval_index() == bars[i]);
}

// The price falls from 100 to 97 and meets three orders at 98: a purchase, a stop and a
// stop-limit with one price for both. Where its stop is met, its limit is reached too, so the
// stop-limit trades in the place in which it was sent. Whatever that place is, every fill is at
// 98 and leaves 2 + 1 - 1 - 1 = 1 unit. 98 lies on the tick, where no grid moves anything.
void one_price_for_both(double side, NativePriceGrid grid, NativeGridRounding rounding) {
    const Order orders[] = {{tx(1, "purchase"), Limit, -2}, {reduce(1, "stop"), Stop, -2}};
    const Order both{reduce(1, "stop-limit"), Order::AtStopLimit, -2, -2};
    for (int before : {0, 1, 2}) {
        std::vector<Order> sent(orders, orders + 2);
        sent.insert(sent.begin() + before, both);
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(2 * side, "start"));
            if (h.calculations != 2) return;
            for (const auto& order : sent) put(h, mirrored(order, side));
        };
        auto setup = settings(false);
        setup.price_grid = grid;
        setup.grid_rounding = rounding;
        play(host, setup, side, {{0, 0}, {0, 0}, {0, -3}});
        std::vector<Fill> wanted{{"purchase", 0, 1, -2}, {"stop", 1, 0, -2}};
        wanted.insert(wanted.begin() + before, {"stop-limit", 1, 0, -2});
        check_fills(host, side, wanted, 1);
    }
}

} // namespace

int main() {
    const auto all = rows();
    for (double side : {1.0, -1.0}) {
        const std::string way = side > 0 ? "long, " : "short, ";
        for (const auto& row : all) {
            test((way + row.name).c_str(), [&] { check(row, side, false); });
            if (row.reply != Reply::None)
                test((way + row.name + " by a calculation").c_str(), [&] { check(row, side, true); });
        }
        for (int shape = 0; shape < 8; ++shape) {
            const bool stop = shape & 1, behind = shape & 2, sale = shape & 4;
            test((way + (stop ? "a stop" : "a close") + " for an empty list" + (behind ? ", behind the entry" : "")
                  + (sale ? ", before a sale" : "")).c_str(), [&] { empty_list(side, stop, behind, sale); });
        }
        test((way + "a reply to every notice").c_str(), [&] { chain(side); });
        for (bool closing : {false, true})
            test((way + "sent on the way" + (closing ? ", a run that trades at the close" : "")).c_str(),
                 [&] { sent_on_the_way(side, closing); });
        using Grid = NativePriceGrid;
        using Rounding = NativeGridRounding;
        const auto one_price = [&](const char* word, Grid grid, Rounding rounding) {
            test((way + "a stop-limit with one price for both, " + word).c_str(),
                 [&] { one_price_for_both(side, grid, rounding); });
        };
        one_price("no grid", Grid::None, Rounding::HalfUp);
        one_price("fills, nearest tick", Grid::QuantizeFills, Rounding::HalfUp);
        one_price("fills, directional", Grid::QuantizeFills, Rounding::Directional);
        one_price("levels, nearest tick", Grid::QuantizeFillsAndTriggers, Rounding::HalfUp);
        one_price("levels, directional", Grid::QuantizeFillsAndTriggers, Rounding::Directional);
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
