// SPDX-License-Identifier: Apache-2.0
// What a program's order pays when prices lie between two ticks. "`None` (0) rounds
// nothing." "`QuantizeFills` (1) compares raw prices like `None` and puts each fill on the
// tick in three steps". "`QuantizeFillsAndTriggers` (2) compares on the tick as well."
// (docs/pages/native-engine.md, "Price grid")
//
// Version 1.16.0 pays the same in each row, but for those that say so.
#include "native_current_fixture.hpp"

#include <optional>
#include <string>

using namespace r4_test;

namespace {

using Grid = NativePriceGrid;
using Rounding = NativeGridRounding;
using Price = std::optional<double>;
constexpr auto waits = std::nullopt;

enum class Kind { Market, Stop, Limit, StopLimit, Trail };

// The tick is 0.25. A row counts from 100 as a buy sees it: 0.30 is 100.30 for a buy and
// 99.70 for a sale. Every row runs as both.
struct Row {
    const char* name;
    Kind kind;
    // The order's price, or where a trail starts: 0 for at once. The second is a stop-limit's
    // limit or the distance of a trail.
    double level, second;
    // The bar behind the call.
    double open, high, low, close;
    unsigned slippage;
    // None, then each grid with HalfUp and with Directional.
    Price raw, fills_near, fills_side, levels_near, levels_side;
};

const Row rows[] = {
    // 100.10 is 400.4 ticks: the nearest is 100.00, the next one up 100.25.
    {"a market order", Kind::Market, 0, 0, 0.10, 0.10, 0.10, 0.10, 0,
     0.10, 0.00, 0.25, 0.00, 0.25},
    // Two ticks, 0.50, come on top of each of these.
    {"a market order with slippage", Kind::Market, 0, 0, 0.10, 0.10, 0.10, 0.10, 2,
     0.60, 0.50, 0.75, 0.50, 0.75},
    // 100.30 is 401.2 ticks. On the grid the stop has the tick 100.50 and 100.60 reaches it.
    // The fill starts from 100.30 all the same.
    {"a stop", Kind::Stop, 0.30, 0, 0, 0.60, 0, 0.60, 0,
     0.30, 0.25, 0.50, 0.25, 0.50},
    // The bar never went beyond 100.40. In ticks that is 100.50.
    {"a stop beyond the bar", Kind::Stop, 0.50, 0, 0, 0.40, 0, 0.40, 0,
     waits, waits, waits, 0.50, 0.50},
    // 100.30 is nearest to 100.25. In the order's favour it is 100.50.
    {"a stop just beyond the bar", Kind::Stop, 0.50, 0, 0, 0.30, 0, 0.30, 0,
     waits, waits, waits, waits, 0.50},
    // 99.70 is 398.8 ticks. The nearest is 99.75, and the limit holds the fill at 99.50.
    {"a limit", Kind::Limit, -0.30, 0, 0, 0, -0.40, -0.40, 0,
     -0.30, -0.50, -0.50, -0.50, -0.50},
    // 99.65 is past 99.70, and the limit has the tick 99.50. 99.65 is nearest to 99.75. In
    // the order's favour it is 99.50.
    {"a limit just touched", Kind::Limit, -0.30, 0, 0, 0, -0.35, -0.35, 0,
     -0.30, -0.50, -0.50, waits, -0.50},
    // The bar opens at 99.40, 397.6 ticks: the nearest is 99.50, the next one down 99.25.
    {"a limit behind the opening", Kind::Limit, -0.30, 0, -0.60, -0.60, -0.60, -0.60, 0,
     -0.60, -0.50, -0.75, -0.50, -0.75},
    // At 100.30 the stop is met and the limit of 100.80 is good. A limit rounds down.
    {"a stop-limit at its stop", Kind::StopLimit, 0.30, 0.80, 0, 0.60, 0, 0.60, 0,
     0.30, 0.25, 0.25, 0.25, 0.25},
    // The stop has the tick 100.50 and the limit 100.25. Where the stop is met the price is
    // 100.30, and that is good for the limit.
    {"a stop-limit with one price", Kind::StopLimit, 0.30, 0.30, 0, 0.60, 0, 0.60, 0,
     0.30, 0.25, 0.25, 0.25, 0.25},
    // From the best of 99.10 it is 0.50 to 99.60, 398.4 ticks. In ticks the best is 99.00.
    {"a trail", Kind::Trail, 0, 0.50, 0, 0, -0.90, 0, 0,
     -0.40, -0.50, -0.25, -0.50, -0.50},
    // The best is 99.00 and the stop 99.50. 99.30 is nearest to 99.25. In the order's favour
    // it is 99.50.
    {"a trail's stop just beyond the bar", Kind::Trail, 0, 0.50, 0, 0, -1.00, -0.70, 0,
     waits, waits, waits, waits, -0.50},
    // The start of 99.40 has the tick 99.25, and in the order's favour 99.45 is that tick. From
    // there it is 0.50 to 99.75, and 99.60 is that tick too.
    {"a trail's start just beyond the bar", Kind::Trail, -0.60, 0.50, 0, 0, -0.55, -0.40, 0,
     waits, waits, waits, waits, -0.25},
    // The start of 99.70 has the tick 99.50. That is the best price there, and the way goes on
    // in its favour, so no stop is met before the price turns at 99.00. Version 1.16.0 ended
    // this trail at its start with Directional.
    {"a trail's start between ticks", Kind::Trail, -0.30, 0.25, 0, 0, -1.00, 0, 0,
     -0.75, -0.75, -0.75, -0.75, -0.75},
    // On the tick no grid moves anything.
    {"a stop on the tick with slippage", Kind::Stop, 0.25, 0, 0, 0.50, 0, 0.50, 2,
     0.75, 0.75, 0.75, 0.75, 0.75},
};

// 1e300 is more ticks than a count can hold. "A level beyond 2^63 ticks has none and stays as
// written": every price is below it. So a buy stop and a sale's limit there wait, and so does
// a long's trail that starts there. A sell stop, a buy limit and a short's trail are past it.
// Every price is above -1e300, so there it is the other way round. Version 1.16.0 refused a
// level below zero.
//
// With `levels_wrap`, and with levels on the grid, such a level counts in 64 bits. A count past
// 2^63 - 1 on the way up goes on at -2^63, and every price is above that. On the way down it stops
// at 2^63 - 1, and every price is below that. So each order at 1e300 is met at once. At -1e300 it is
// the other way round for both, and no order there is ever met.
constexpr double beyond = 1e300;
const Row far_rows[] = {
    {"a stop beyond every count", Kind::Stop, beyond, 0, 0, 0, 0, 0, 0,
     0.00, 0.00, 0.00, 0.00, 0.00},
    {"a limit beyond every count", Kind::Limit, beyond, 0, 0, 0, 0, 0, 0,
     0.00, 0.00, 0.00, 0.00, 0.00},
    {"a stop-limit with such a limit", Kind::StopLimit, 0.50, beyond, 0, 0.75, 0, 0.75, 0,
     0.50, 0.50, 0.50, 0.50, 0.50},
    {"a trail with such a start", Kind::Trail, beyond, 0.50, 0, 0, -1, 0, 0,
     -0.50, -0.50, -0.50, -0.50, -0.50},
};

no::Request priced(Kind kind, double side, double level, double second = 0, bool closes = false) {
    auto request = closes || kind == Kind::Trail ? reduce(1, "order") : tx(side, "order");
    switch (kind) {
    case Kind::Market: break;
    case Kind::Stop: request.trigger = no::Stop{level}; break;
    case Kind::Limit: request.trigger = no::Limit{level}; break;
    case Kind::StopLimit: request.trigger = no::StopLimit{level, second}; break;
    case Kind::Trail: request.trigger = no::Trail{second}; break;
    }
    return request;
}

NativeRunSpec settings(double tick, Grid grid, Rounding rounding) {
    auto setup = spec("prices-between-ticks");
    setup.price_tick = tick;
    setup.price_grid = grid;
    setup.grid_rounding = rounding;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

// What the order pays that is sent behind the first bar, with this many units open.
Price paid(const no::Request& request, const NativeRunSpec& setup, const std::vector<Bar>& bars,
           double held = 0) {
    Host host;
    no::RequestHandle order;
    host.beginning = [&](Host& h) {
        if (held != 0) put(h, tx(held, "held"));
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) order = put(h, request);
    };
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);
    Price price;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host))
        if (fill.handle() == order) price = fill.resolved_price;
    return price;
}

Price paid(double side, const Row& row, bool closes, Grid grid, Rounding rounding, double far, bool wraps) {
    // The far level is the same price for a purchase and for a sale.
    const auto at = [&](double distance) { return distance == beyond ? far : 100 + side * distance; };
    const bool trail = row.kind == Kind::Trail;
    auto request = priced(row.kind, side, at(row.level), trail ? row.second : at(row.second), closes);
    if (trail && row.level != 0) std::get<no::Trail>(request.trigger).arm_price = at(row.level);
    auto setup = settings(0.25, grid, rounding);
    setup.slippage_ticks = row.slippage;
    setup.order_rules.levels_wrap = wraps;
    const double one = at(row.high), two = at(row.low);
    return paid(request, setup,
                {{100, 100, 100, 100, 1, T},
                 {at(row.open), std::max(one, two), std::min(one, two), at(row.close), 1, T + 60000}},
                closes ? -side : 0);
}

void compare(const Price& price, const Price& expected) {
    CHECK(price.has_value() == expected.has_value());
    if (price && expected) near(*price, *expected);
}

// Levels on the grid with fine ticks and with odd prices. The bar behind the call goes
// straight from one price to the other.
struct Edge {
    const char* name;
    Kind kind;
    double side, tick, level, from, to;
    Price nearest, directional;
};

const Edge edges[] = {
    {"a limit on a fine tick", Kind::Limit, 1, 0.00000001, 0.05, 0.05000008, 0.05, 0.05, 0.05},
    {"a limit one fine tick beyond the bar", Kind::Limit, 1, 0.00000001, 0.05, 0.05000008, 0.05000001,
     waits, waits},
    // 0.23955506 / 0.00000001 gives 23955505.999999996. It is the tick 23955506 all the same.
    {"a limit far up on fine ticks", Kind::Limit, 1, 0.00000001, 0.23955506, 0.23955514, 0.23955506,
     0.23955506, 0.23955506},
    // These four compare on the tick too. Version 1.16.0 met them with Directional, one tick too
    // early.
    {"a limit far up one fine tick beyond the bar", Kind::Limit, 1, 0.00000001, 0.23955505, 0.23955514,
     0.23955506, waits, waits},
    {"a sale's stop far up one fine tick beyond the bar", Kind::Stop, -1, 0.00000001, 0.23955505,
     0.23955514, 0.23955506, waits, waits},
    {"a sale's limit far up one fine tick beyond the bar", Kind::Limit, -1, 0.00000001, 0.25000001,
     0.24999992, 0.25, waits, waits},
    {"a stop far up one fine tick beyond the bar", Kind::Stop, 1, 0.00000001, 0.25000001,
     0.24999992, 0.25, waits, waits},
    // 100.0800005 is 10008.00005 ticks, so the stop has the tick 100.09. The fill starts from
    // the level, and that is nearest to 100.08.
    {"a stop a hair above a tick", Kind::Stop, 1, 0.01, 100.0800005, 100, 100.08, waits, waits},
    {"a stop a hair above a tick, a tick on", Kind::Stop, 1, 0.01, 100.0800005, 100, 100.09, 100.08, 100.09},
    // 3341 ticks of 0.03 lie one last digit below 100.23. Version 1.16.0 met this limit and
    // then refused its own price.
    {"a limit off its tick by one digit", Kind::Limit, -1, 0.03, 100.23, 99.99, 100.23, 100.23, 100.23},
};

Price paid(const Edge& edge, Rounding rounding) {
    return paid(priced(edge.kind, edge.side, edge.level),
                settings(edge.tick, Grid::QuantizeFillsAndTriggers, rounding),
                {{edge.from, edge.from, edge.from, edge.from, 1, T},
                 {edge.from, std::max(edge.from, edge.to), std::min(edge.from, edge.to), edge.to, 1, T + 60000}});
}

// "Below zero count the size of the level in the same way, for the same direction of the
// price, and turn the sign". A sale is held, its best price is -20 and the stop -18.4. A
// rising price reaches it, 18.4 goes up to 19, and so the stop stands on -19. The price of
// -19.6 is nearest to -20, and in the order's favour it is -19. "A stop met on the way takes
// the tick it stands on with `Directional`, and with `HalfUp` the one nearest to its level."
// The stop of -19.6 stands on -20, and that is the best price: "a trail's stop on the tick of
// its best price rides it, and the next tick beyond ends the ride". That tick is -19 again.
// Version 1.16.0 refused every fill below zero.
void a_stop_below_zero() {
    struct { double distance, high; Price nearest, directional; } const plays[] = {
        {1.6, -19.6, waits, -19.0},
        {1.6, -19.4, -18.0, -19.0},
        {0.4, -19.6, waits, -20.0},
        {0.4, -19.4, -20.0, -20.0},
    };
    for (const auto& play : plays) {
        const auto run = [&](Rounding rounding) {
            auto setup = settings(1, Grid::QuantizeFillsAndTriggers, rounding);
            setup.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
            return paid(priced(Kind::Trail, 1, 0, play.distance), setup,
                        {{1, 1, 1, 1, 1, T}, {-20, play.high, -20, play.high, 1, T + 60000}}, -1);
        };
        compare(run(Rounding::HalfUp), play.nearest);
        compare(run(Rounding::Directional), play.directional);
    }
}

// The way goes past a level of -18.4 or of -18.5: down to a purchase's limit and a sale's
// stop, up to the other two. With fills on the grid a limit "is held at the tick of its level
// on the order's own side", the lower one for a purchase and the upper one for a sale. With
// levels on the grid each stands on -18 on the way down and on -19 on the way up. Version
// 1.16.0 refused such a level at the call.
struct Below {
    const char* name;
    Kind kind;
    double side;
    // For the two levels. Without a grid each trades at its level.
    double fills_near[2], fills_side[2], levels_near[2], levels_side[2];
};

const Below below_zero[] = {
    {"a purchase's limit below zero", Kind::Limit, 1, {-19, -19}, {-19, -19}, {-18, -18}, {-18, -18}},
    {"a sale's stop below zero", Kind::Stop, -1, {-18, -19}, {-19, -19}, {-18, -19}, {-18, -18}},
    {"a sale's limit below zero", Kind::Limit, -1, {-18, -18}, {-18, -18}, {-19, -19}, {-19, -19}},
    {"a purchase's stop below zero", Kind::Stop, 1, {-18, -19}, {-18, -18}, {-18, -19}, {-19, -19}},
};

void trade(const Below& row) {
    const bool down = (row.kind == Kind::Limit) == (row.side > 0);
    const double from = down ? -15 : -22, to = down ? -22 : -15;
    const double levels[] = {-18.4, -18.5};
    for (int i = 0; i < 2; ++i) {
        const auto pays = [&](Grid grid, Rounding rounding, double expected) {
            auto setup = settings(1, grid, rounding);
            setup.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
            compare(paid(priced(row.kind, row.side, levels[i]), setup,
                         {{from, from, from, from, 1, T}, {from, -15, -22, to, 1, T + 60000}}), expected);
        };
        pays(Grid::None, Rounding::HalfUp, levels[i]);
        pays(Grid::QuantizeFills, Rounding::HalfUp, row.fills_near[i]);
        pays(Grid::QuantizeFills, Rounding::Directional, row.fills_side[i]);
        pays(Grid::QuantizeFillsAndTriggers, Rounding::HalfUp, row.levels_near[i]);
        pays(Grid::QuantizeFillsAndTriggers, Rounding::Directional, row.levels_side[i]);
    }
}

// Two orders on one tick below zero, and the level of the first one lies between two ticks. On the way up a
// purchase's stop at -18.4 stands on -19, beside a second one at -19 or a sale's limit there. On the way down a
// sale's stop at -18.4 stands on -18, beside another one at -18 or a purchase's limit. With Directional each of
// them takes the tick on which it stands. Version 1.16.0 refused such a level at the call.
void two_orders_on_one_tick_below_zero() {
    for (const double side : {1., -1.}) for (const Kind kind : {Kind::Stop, Kind::Limit}) {
        const double tick = side > 0 ? -19 : -18, from = side > 0 ? -22 : -15, to = side > 0 ? -15 : -22;
        Host host;
        no::RequestHandle orders[2];
        host.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            orders[0] = put(h, priced(Kind::Stop, side, -18.4));
            orders[1] = put(h, priced(kind, kind == Kind::Stop ? side : -side, tick));
        };
        auto setup = settings(1, Grid::QuantizeFillsAndTriggers, Rounding::Directional);
        setup.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        const Bar bars[] = {{from, from, from, from, 1, T}, {from, -15, -22, to, 1, T + 60000}};
        host.run(bars, 2);
        completed(host);
        Price prices[2];
        for (const auto& fill : events<no::ExecutionAppliedEvent>(host))
            for (int i = 0; i < 2; ++i)
                if (fill.handle() == orders[i]) prices[i] = fill.resolved_price;
        for (const auto& price : prices) compare(price, tick);
    }
}

// 100.30 and 100.45 both have the tick 100.50. So both stops count from 100.375, and one
// price meets the two. The next bar opens at 99.75.
struct Pair {
    const char* name;
    bool on_the_way;  // both are sent where an earlier stop has traded on the same way
    double level[2], pays[2];
    bool shared;      // the second one is there for the price of the first
    Price limit = {}; // the limit of the second one
};

const Pair pairs[] = {
    // The first one's level is the price there, and 100.45 reaches the second one too.
    {"two stops on one tick, the far one first", false, {0.45, 0.30}, {0.50, 0.50}, true},
    // 100.30 is nearest to 100.25 and doesn't reach the second one, which trades at its own.
    {"two stops on one tick, the near one first", false, {0.30, 0.45}, {0.25, 0.50}, false},
    // Each trades at its own level. Version 1.16.0 met the second one only at the bar's high.
    {"two stops on one tick, sent on the way", true, {0.45, 0.30}, {0.50, 0.25}, false},
    // The limit of 100.35 has the tick 100.25. The second stop is met at 100.30, which is nearest
    // to that tick, so the limit trades at once.
    {"a stop-limit behind a stop", false, {0.30, 0.30}, {0.25, 0.25}, false, 0.35},
    // Here it is met at 100.45. That is nearest to 100.50, and the limit waits.
    {"a stop-limit behind a stop beyond its limit", false, {0.45, 0.30}, {0.50, -0.25}, false, 0.35},
};

struct Watching final : Host {
    mutable bool shared = false;
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        if (facts.definition->request.label == "second") shared = facts.shared_cursor_collision;
        return Host::resolve_execution_terms(facts);
    }
};

void trade(double side, const Pair& pair) {
    const auto stop = [side](double distance, const char* label, const Price& limit = {}) {
        auto request = tx(side, label);
        const double level = 100 + side * distance;
        if (limit) request.trigger = no::StopLimit{level, 100 + side * *limit};
        else request.trigger = no::Stop{level};
        return request;
    };
    Watching host;
    no::RequestHandle orders[2];
    const auto send = [&](Host& h) {
        orders[0] = put(h, stop(pair.level[0], "first"));
        orders[1] = put(h, stop(pair.level[1], "second", pair.limit));
    };
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        if (pair.on_the_way) put(h, stop(0.25, "earlier"));
        else send(h);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& event) {
        if (event.request().label == "earlier") send(h);
    };
    REQUIRE(host.configure_native(settings(0.25, Grid::QuantizeFillsAndTriggers, Rounding::HalfUp)).status
            == NativeSetupStatus::Applied);
    const double end = 100 + side * 0.60, next = 100 - side * 0.25;
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {100, std::max(100., end), std::min(100., end), end, 1, T + 60000},
                        {next, next, next, next, 1, T + 120000}};
    host.run(bars, 3);
    completed(host);
    Price prices[2];
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host))
        for (int i = 0; i < 2; ++i)
            if (fill.handle() == orders[i]) prices[i] = fill.resolved_price;
    for (int i = 0; i < 2; ++i) compare(prices[i], 100 + side * pair.pays[i]);
    CHECK(host.shared == pair.shared);
}

// The way stops where an entry trades, and there the child that closes it begins. A trail
// "starts at the price at which that order trades, whatever price the fill books", and
// `AtArmPrint` "lets a leg match at that very cursor if the print already satisfies its level".
// That price is the entry's level. The bars count from 100 in favour of the entry.
struct Child {
    const char* name;
    Kind entry;
    double level;
    Kind kind;
    Price own;        // the child's price, or where its trail starts
    double second;    // the distance of the trail or the limit of a stop-limit
    double bars[2][4];
    Price pays;
    Price ahead = {}; // another order of the entry's kind, sent ahead of it
};

const Child children[] = {
    // The best price is 100.00, so 99.30 doesn't reach the stop of 99.00. From 102 the stop is 101.
    {"a trail at its entry's limit", Kind::Limit, 0, Kind::Trail, {}, 1,
     {{1, 1, -0.70, -0.70}, {-0.70, 2, -0.70, -0.70}}, 1},
    {"a trail that starts at its entry's limit", Kind::Limit, 0, Kind::Trail, 0.0, 1,
     {{1, 1, -0.70, -0.70}, {-0.70, 2, -0.70, -0.70}}, 1},
    // The first stop is 99.75, and the way goes on up from 100.00. From 102 the stop is 101.75.
    // With Directional version 1.16.0 ended both trails right behind their start.
    {"a trail at its entry's stop", Kind::Stop, 0, Kind::Trail, {}, 0.25,
     {{-1, 2, -1, -1}, {-1, -1, -1, -1}}, 1.75},
    {"a trail that starts at its entry's stop", Kind::Stop, 0, Kind::Trail, 0.0, 0.25,
     {{-1, 2, -1, -1}, {-1, -1, -1, -1}}, 1.75},
    // Both have the tick 100.00. The price there is 100.10, and the stop takes the tick of that.
    // The one nearest to its own level would be 100.25. Version 1.16.0 met a stop that was sent
    // on the way only at the end of it.
    {"a stop beside its entry's limit", Kind::Limit, 0.10, Kind::Stop, 0.20, 0,
     {{1, 1, -0.20, -0.20}, {-0.20, -0.20, -0.20, -0.20}}, 0},
    // The entry has the tick 100.25. The nearest tick is that one from 100.125 on, but the entry
    // trades at 100.10, and that is 100.00. So the stop is met at once.
    {"a stop beside its entry's stop", Kind::Stop, 0.10, Kind::Stop, 0.0, 0,
     {{-0.5, 1, -0.5, 1}, {1, 1, 1, 1}}, 0},
    // The entry has the tick 100.00 and trades at 100.15, which is 100.25. So the limit is met.
    {"a limit beside its entry's limit", Kind::Limit, 0.15, Kind::Limit, 0.25, 0,
     {{1, 1, -0.5, -0.5}, {-0.5, -0.5, -0.5, -0.5}}, 0.25},
    // Nearest to 100.10 is 100.00. That is below the limit, but the way goes on up to 100.25.
    // With the nearest tick version 1.16.0 met this limit only at the bar's high.
    {"a limit beside its entry's stop", Kind::Stop, 0.10, Kind::Limit, 0.25, 0,
     {{-0.5, 1, -0.5, 1}, {1, 1, 1, 1}}, 0.25},
    // Another entry on the same tick comes first. With the nearest tick its price doesn't reach the
    // second one, which trades at its own level. That is the price for the child of the second one.
    // Version 1.16.0 met this second one only where the way ends.
    // From 100.05, which is 100.00, the stop is 99.75. The 100.15 of the first one is 100.25.
    {"a trail behind the second entry", Kind::Limit, 0.05, Kind::Trail, {}, 0.25,
     {{1, 1, -0.5, -0.5}, {-0.5, -0.5, -0.5, -0.5}}, -0.25, 0.15},
    // The second one trades at 100.20, which is 100.25, and the way goes on up from there. The 100.10
    // of the first one is 100.00.
    {"a stop behind the second entry", Kind::Stop, 0.20, Kind::Stop, 0.0, 0,
     {{-0.5, 1, -0.5, 1}, {1, 1, 1, 1}}, waits, 0.10},
    // Both count from 100.125 and trade short of it. Behind the first one the way goes on from
    // 100.05, and behind the second one from 100.10. That is 100.00 for the child of the second one.
    {"a stop behind two entries' stops", Kind::Stop, 0.10, Kind::Stop, 0.0, 0,
     {{-0.5, 1, -0.5, 1}, {1, 1, 1, 1}}, 0, 0.05},
};

// Both are sent behind the first bar, or where an earlier order has traded on the same way. A
// trail can also come alone, from the notice of the entry's fill.
enum class Sent { Behind, OnTheWay, Alone };

using First = no::NativeArmFirstMatch;
using Fill = std::optional<no::ExecutionAppliedEvent>;

// A flat bar at the first price, then the two.
std::vector<Bar> bars_of(double side, const double (&rows)[2][4]) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    const double first = at(rows[0][0]);
    std::vector<Bar> bars{{first, first, first, first, 1, T}};
    for (const auto& [open, best, worst, close] : rows)
        bars.push_back({at(open), std::max(at(best), at(worst)), std::min(at(best), at(worst)), at(close), 1,
                        T + std::int64_t(bars.size()) * 60000});
    return bars;
}

// The fill of the child. again: one more order from that notice makes the orders look at the
// same price again.
Fill closed(double side, const Child& row, Sent sent, bool again, const NativeRunSpec& setup,
            First first = First::AtArmPrint) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle entry, child;
    const auto send_child = [&](Host& h) {
        const double second = row.kind == Kind::StopLimit ? at(row.second) : row.second;
        auto request = priced(row.kind, -side, at(row.own.value_or(0)), second, true);
        if (row.kind == Kind::Trail && row.own) std::get<no::Trail>(request.trigger).arm_price = at(*row.own);
        if (sent != Sent::Alone) {
            request.intent = no::Reduce{no::OwnerOpenedUnits{}};
            request.owner = no::WaitForApplied{entry, no::NativeArmVisibility::Working, first};
        }
        child = put(h, request);
    };
    const auto send = [&](Host& h) {
        if (row.ahead) put(h, priced(row.entry, side, at(*row.ahead)));
        entry = put(h, priced(row.entry, side, at(row.level)));
        if (sent != Sent::Alone) send_child(h);
    };
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        if (sent == Sent::OnTheWay) put(h, priced(row.entry, side, at((row.bars[0][0] + row.level) / 2)));
        else send(h);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& event) {
        if (!entry.incarnation) {
            send(h);
        } else if (event.handle() == entry) {
            if (sent == Sent::Alone) send_child(h);
            if (again) put(h, priced(Kind::Limit, side, at(-50)));
        }
    };
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const auto bars = bars_of(side, row.bars);
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);
    Fill found;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host))
        if (fill.handle() == child) found = fill;
    return found;
}

void play(double side, const Child& row) {
    for (const auto rounding : {Rounding::HalfUp, Rounding::Directional})
        for (const auto sent : {Sent::Behind, Sent::OnTheWay, Sent::Alone})
            for (const bool again : {false, true}) {
                if (sent == Sent::Alone && row.kind != Kind::Trail) continue;
                // With Directional the first one's price reaches the second one as well.
                if (row.ahead && rounding == Rounding::Directional) continue;
                const std::string label = std::string(side > 0 ? "long, " : "short, ") + row.name
                    + (rounding == Rounding::HalfUp ? ", nearest tick" : ", directional")
                    + (sent == Sent::Behind ? "" : sent == Sent::OnTheWay ? ", sent on the way" : ", sent alone")
                    + (again ? ", looked at again" : "");
                test(label.c_str(), [&] {
                    const auto fill = closed(side, row, sent, again,
                                             settings(0.25, Grid::QuantizeFillsAndTriggers, rounding));
                    compare(fill ? Price{fill->resolved_price} : Price{},
                            row.pays ? Price{100 + side * *row.pays} : Price{});
                });
            }
}

// "On the rest of the stretch in which an order came into being, the price has to come to the
// tick of its level, from either side, and the order trades at that level. The price doesn't
// come to the tick on which the order came into being, nor, for the limit of a stop-limit, to
// the tick on which its stop is met." (docs/pages/native-engine.md, "The reached rule") So with
// prices on the tick no word of the grid moves anything, and each row is played with all of
// them. With levels on the grid version 1.16.0 met such a level where the price left its tick.
using Leg = NativePathPhase;

struct Born {
    Child child;
    unsigned through;  // the entry's limit has to be exceeded by so many ticks
    bool one_tick;     // the level is one tick beside the entry's, so `AtArmPrint` does the same
    int bar;           // where the child trades: behind the first bar the next one is 1
    Leg leg;           // for a long. A short has its high where a long has its low
};

const Born born[] = {
    // Both have the tick 100.00, and the price goes on. The next bar opens 2.00 beside it.
    {{"a limit at its entry's limit", Kind::Limit, 0, Kind::Limit, 0.0, 0,
      {{1, 1, -1, -1}, {2, 2, 2, 2}}, 2}, 0, false, 2, Leg::Open},
    {{"a stop at its entry's stop", Kind::Stop, 0, Kind::Stop, 0.0, 0,
      {{-1, 1, -1, 1}, {-2, -2, -2, -2}}, -2}, 0, false, 2, Leg::Open},
    // From 102 the stop is 101.75.
    {{"a trail that starts at its entry's limit", Kind::Limit, 0, Kind::Trail, 0.0, 0.25,
      {{1, 1, -1, -1}, {2, 2, 1, 1}}, 1.75}, 0, false, 2, Leg::Low},
    // Nearest to 100.20, where another entry trades, is 100.25. The price comes to 100.00 behind it.
    // The trail starts there, so its stop is 99.75. With levels on the grid version 1.16.0 started
    // it at another price.
    {{"a trail that starts where another entry trades", Kind::Limit, 0.50, Kind::Trail, 0.0, 0.25,
      {{1, 1, -0.5, -0.5}, {-0.5, -0.5, -0.5, -0.5}}, -0.25, 0.20}, 0, false, 1, Leg::Low},
    // One tick of profit at 100.25, but the price only falls from 100.00. And the same for a loss.
    {{"a limit one tick beside its entry", Kind::Limit, 0, Kind::Limit, 0.25, 0,
      {{1, 1, -1, -1}, {2, 2, 2, 2}}, 2}, 0, true, 2, Leg::Open},
    {{"a stop one tick beside its entry", Kind::Stop, 0, Kind::Stop, -0.25, 0,
      {{-1, 1, -1, 1}, {-2, -2, -2, -2}}, -2}, 0, true, 2, Leg::Open},
    // The entries trade at 100.10 and at 100.15. The price goes away from 100.00 and from 100.25.
    {{"a stop beside its entry's stop", Kind::Stop, 0.10, Kind::Stop, 0.0, 0,
      {{-0.5, 1, -0.5, 1}, {-2, -2, -2, -2}}, -2}, 0, false, 2, Leg::Open},
    {{"a limit beside its entry's limit", Kind::Limit, 0.15, Kind::Limit, 0.25, 0,
      {{1, 1, -0.5, -0.5}, {2, 2, 2, 2}}, 2}, 0, false, 2, Leg::Open},
    // From 100.10 the price comes up to 100.25, and the stop has not seen it at its entry's price.
    {{"a stop beyond its entry's stop", Kind::Stop, 0.10, Kind::Stop, 0.25, 0,
      {{-0.5, 1, -0.5, 1}, {1, 1, 1, 1}}, 0.25}, 0, false, 1, Leg::High},
    // The entry is met as the price reaches 99.75, and never comes back to 100.00.
    {{"a trail that starts at a limit that is exceeded", Kind::Limit, 0, Kind::Trail, 0.0, 1,
      {{1, 1, -0.90, -0.90}, {-0.90, -0.90, -2, -2}}, waits}, 1, false, 0, Leg::None},
    // The price comes to 100.25 and to 99.75 and ends inside that tick, at 100.20 and at 99.80.
    {{"a limit whose tick ends the way", Kind::Limit, 0.60, Kind::Limit, 0.25, 0,
      {{1, 1, 0.20, 0.20}, {0.20, 0.20, 0.20, 0.20}}, 0.25}, 0, false, 1, Leg::Low},
    {{"a stop whose tick ends the way", Kind::Stop, -0.60, Kind::Stop, -0.25, 0,
      {{-1, -0.20, -1, -0.20}, {-0.20, -0.20, -0.20, -0.20}}, -0.25}, 0, false, 1, Leg::High},
    // The price turns and comes back to the tick on which the child came into being.
    {{"a limit at its entry's limit, back again", Kind::Limit, 0, Kind::Limit, 0.0, 0,
      {{1, 1, -1, 1}, {1, 1, 1, 1}}, 0}, 0, false, 1, Leg::Close},
    {{"a stop at its entry's stop, back again", Kind::Stop, 0, Kind::Stop, 0.0, 0,
      {{-1, 1, -1, -1}, {-1, -1, -1, -1}}, 0}, 0, false, 1, Leg::Close},
    // It starts there on the way up. From 103 the stop is 102.50.
    {{"a trail that starts at its entry's limit, back again", Kind::Limit, 0, Kind::Trail, 0.0, 0.5,
      {{1, 3, -0.90, 3}, {3, 3, 2, 2}}, 2.5}, 0, false, 2, Leg::Low},
    // The stop is met at 100.00. The price comes to 99.50, and that is where the way ends.
    {{"a stop-limit whose limit ends the way", Kind::Limit, 1, Kind::StopLimit, 0.0, -0.5,
      {{2, 2, -0.5, -0.5}, {-0.5, -0.5, -0.5, -0.5}}, -0.5}, 0, false, 1, Leg::Low},
    // "The price at which the stop is met is none for a limit at the same price"
    // (tests/test_native_arm_options.cpp). It is one on the next way up.
    {{"a stop-limit with one price", Kind::Limit, 1, Kind::StopLimit, 0.0, 0,
      {{2, 2, -1, -1}, {-1, 1, -1, 1}}, 0}, 0, false, 2, Leg::High},
};

const struct {
    const char* name;
    Grid grid;
    Rounding rounding;
} words[] = {
    {"no grid", Grid::None, Rounding::HalfUp},
    {"fills, nearest tick", Grid::QuantizeFills, Rounding::HalfUp},
    {"fills, directional", Grid::QuantizeFills, Rounding::Directional},
    {"levels, nearest tick", Grid::QuantizeFillsAndTriggers, Rounding::HalfUp},
    {"levels, directional", Grid::QuantizeFillsAndTriggers, Rounding::Directional},
};

void expect(double side, const Fill& fill, const Price& pays, int bar, Leg leg) {
    REQUIRE(fill.has_value() == pays.has_value());
    if (!fill) return;
    // Its own level or the opening's price, and both lie on the tick.
    near(fill->raw_price, 100 + side * *pays);
    near(fill->resolved_price, 100 + side * *pays);
    CHECK(fill->interval_index() == bar);
    if (side < 0 && leg == Leg::High) leg = Leg::Low;
    else if (side < 0 && leg == Leg::Low) leg = Leg::High;
    CHECK(fill->cursor.point.path_phase == leg);
}

void play(double side, const Born& row) {
    const struct { const char* name; Sent sent; First first; } ways[] = {
        {"a child", Sent::Behind, First::AfterArmPrint},
        {"sent alone", Sent::Alone, First::AfterArmPrint},
        {"a child by default", Sent::Behind, First::AtArmPrint},
    };
    for (const auto& word : words)
        for (const auto& way : ways)
            for (const bool again : {false, true}) {
                if (way.first == First::AtArmPrint && !row.one_tick) continue;
                const std::string label = std::string(side > 0 ? "long, " : "short, ") + row.child.name
                    + ", " + way.name + ", " + word.name + (again ? ", looked at again" : "");
                test(label.c_str(), [&] {
                    auto setup = settings(0.25, word.grid, word.rounding);
                    setup.limit_fill_penetration_ticks = row.through;
                    expect(side, closed(side, row.child, way.sent, again, setup, way.first),
                           row.child.pays, row.bar, row.leg);
                });
            }
}

// The entry trades at 100.10 on the way up to 101, and the price comes to its exit's limit of 100.25
// from there. Only with levels on the grid and Directional 100.10 is 100.25 already, for a sale's
// limit. There the exit came into being on its tick, and it waits for the corner at 101. Version
// 1.16.0 let it wait with the nearest tick as well.
void a_limit_beyond_its_entrys_stop(double side) {
    const Child row{"", Kind::Stop, 0.10, Kind::Limit, 0.25, 0, {{-0.5, 1, -0.5, 1}, {1, 1, 1, 1}}, 0.25};
    for (const auto& word : words) {
        const bool on_its_tick = word.grid == Grid::QuantizeFillsAndTriggers
            && word.rounding == Rounding::Directional;
        for (const auto sent : {Sent::Behind, Sent::Alone}) {
            const auto fill = closed(side, row, sent, false, settings(0.25, word.grid, word.rounding),
                                     First::AfterArmPrint);
            expect(side, fill, on_its_tick ? 1 : 0.25, 1, on_its_tick ? Leg::Close : Leg::High);
        }
    }
}

// A limit needs one tick here. The entry trades at 100.10, and that is past what its exit's limit of
// 99.75 needs, so the exit trades at this very price. Each grid books it as a sale's limit.
void a_limit_short_of_its_entrys_stop(double side) {
    const Child row{"", Kind::Stop, 0.10, Kind::Limit, -0.25, 0, {{-0.5, 1, -0.5, 1}, {1, 1, 1, 1}}, {}};
    const double pays[] = {0.10, 0, 0.25, 0, 0.25}; // one for each of the words
    const double* price = pays;
    for (const auto& word : words) {
        auto setup = settings(0.25, word.grid, word.rounding);
        setup.limit_fill_penetration_ticks = 1;
        const auto fill = closed(side, row, Sent::Behind, false, setup);
        compare(fill ? Price{fill->resolved_price} : Price{}, 100 + side * *price++);
    }
}

// A program sends its stop at 100.10 again whenever one has traded, three in all. Each counts from
// 100.125, but the way goes on from 100.10, which is 100.00. So the price comes to that tick once
// more for the second one. It has been there then, and the third one waits for the corner at 101.
// Version 1.16.0 let the second one wait for it as well.
void a_stop_sent_again_at_its_fill(double side) {
    const double way[2][4] = {{-0.5, 1, -0.5, 1}, {1, 1, 1, 1}};
    const auto bars = bars_of(side, way);
    const auto stop = priced(Kind::Stop, side, 100 + side * 0.10);
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, stop);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) {
        if (h.notified.size() < 3) put(h, stop);
    };
    REQUIRE(host.configure_native(settings(0.25, Grid::QuantizeFillsAndTriggers, Rounding::HalfUp)).status
            == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        near(fills[i].resolved_price, 100 + side * (i < 2 ? 0 : 1));
        CHECK(fills[i].interval_index() == 1);
    }
}

// The tick is 1 and a limit needs three. On the way from 105 down to 93 a sale's stop at 97.60 and a
// purchase's limit at 100 both count from where the nearest tick is 97. The sale was sent first and
// trades at 97.60, and behind it the purchase at 100. The stop of the sale's lot, at 99, came into
// being at 97.60, so that 100 is no price for it: "every other order has had its turn up to the
// place to which the price had come" (docs/pages/native-engine.md). It trades where the last bar
// comes back. Version 1.16.0 traded it at that 100.
void a_stop_beside_a_limit_that_needs_ticks(double side) {
    const double way[2][4] = {{5, 5, -7, -7}, {-7, 5, -7, 5}};
    const auto bars = bars_of(side, way);
    Host host;
    host.calculation = [side](Host& h) {
        if (h.calculations != 1) return;
        auto sale = tx(-3 * side, "sale"), purchase = tx(side, "purchase"), close = reduce(1, "its stop");
        sale.trigger = no::Stop{100 - side * 2.4};
        purchase.trigger = no::Limit{100.};
        close.trigger = no::Stop{100 - side};
        close.owner = no::WaitForApplied{put(h, sale)};
        put(h, close);
        put(h, purchase);
    };
    auto setup = settings(1, Grid::QuantizeFillsAndTriggers, Rounding::HalfUp);
    setup.limit_fill_penetration_ticks = 3;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);
    const struct { const char* label; double pays; int bar; } due[] = {
        {"sale", -2, 1}, {"purchase", 0, 1}, {"its stop", -1, 2}};
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(fills[i].request().label == due[i].label);
        near(fills[i].resolved_price, 100 + side * due[i].pays);
        CHECK(fills[i].interval_index() == due[i].bar);
    }
}

// The price falls from 102 to 99 and meets a purchase at 101.00 and one at 100.00. The notice of
// each sends a sale at 100.00. The price comes to that tick for the first sale. The second one
// came into being there and waits for the opening at 102.
void two_sales_on_one_tick(double side) {
    const double way[2][4] = {{2, 2, -1, -1}, {2, 2, 2, 2}};
    const auto bars = bars_of(side, way);
    for (const auto& word : words) {
        Host host;
        no::RequestHandle entries[2], sales[2];
        host.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            for (int i = 0; i < 2; ++i) entries[i] = put(h, priced(Kind::Limit, side, 100 + side * (1 - i)));
        };
        host.notification = [&](Host& h, const no::ExecutionAppliedEvent& event) {
            for (int i = 0; i < 2; ++i)
                if (event.handle() == entries[i]) sales[i] = put(h, priced(Kind::Limit, -side, 100));
        };
        REQUIRE(host.configure_native(settings(0.25, word.grid, word.rounding)).status
                == NativeSetupStatus::Applied);
        host.run(bars.data(), static_cast<int>(bars.size()));
        completed(host);
        Fill fills[2];
        for (const auto& fill : events<no::ExecutionAppliedEvent>(host))
            for (int i = 0; i < 2; ++i)
                if (fill.handle() == sales[i]) fills[i] = fill;
        expect(side, fills[0], 0.0, 1, Leg::Low);
        expect(side, fills[1], 2.0, 2, Leg::Open);
    }
}

// Does an order take the print or its own level? Its terms are told the kind of the price.
struct Telling final : Host {
    mutable std::vector<no::NativeCandidatePriceKind> kinds; // one for each fill
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        kinds.push_back(facts.price_kind);
        return Host::resolve_execution_terms(facts);
    }
};

using Told = no::NativeCandidatePriceKind;

// The last of so many fills.
void last_fill(const Telling& host, std::size_t count, double raw, double price, Told kind) {
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == count && host.kinds.size() == count);
    near(fills.back().raw_price, raw);
    near(fills.back().resolved_price, price);
    CHECK(host.kinds.back() == kind);
}

// The bar turns at the very price from which an order counts: 100.125 for a level of 100.10, the last
// price below 99.875 for one of 99.90. The program sends the order at that turn, so it is due where the
// next stretch begins, and nothing is crossed: "a crossing books the level itself while a point already
// inside the region (a gap open) books that print" (docs/pages/native-engine.md). The print is nearest
// to the next tick, the level to 100.00. With `limit_level_at_start` "the limit trades at its own price"
// there, and so does each order that waits while the way comes to that turn. A bound holds a limit at
// the tick of its level in any case. Without a grid an order counts from its level itself, and only the
// kind of the price tells the two apart.
//
// Version 1.16.0 has the same in each row but those with the word. It lets an order that is sent at a
// corner wait for the bar's last way, so this bar turns at its last corner.
enum class Meets { ThePrint, ItsOwnPrice, TheWay };

struct Due {
    const char* name;
    Kind kind;
    bool bound;
    double limit; // of a stop-limit
};

void an_order_due_where_the_way_turns(double side, const Due& row, Meets meets, bool on_ticks) {
    const double up = (row.kind == Kind::Limit) == (side > 0) ? -1 : 1; // the way that comes to its level
    const double level = 100 + up * 0.10, back = 100 - up * 0.05;
    const double turn = !on_ticks ? level : up > 0 ? 100.125 : std::nextafter(99.875, 0.);
    auto order = priced(row.kind, side, level, 100 + up * row.limit);
    if (auto* limit = std::get_if<no::Limit>(&order.trigger)) limit->fill_through = !row.bound;
    Telling host;
    bool sent = false;
    host.calculation = [&](Host& h) {
        const auto here = h.current_execution_point();
        if (sent || !here || (meets != Meets::TheWay && here->price != turn)) return;
        sent = true;
        put(h, order);
    };
    auto setup = settings(0.25, on_ticks ? Grid::QuantizeFillsAndTriggers : Grid::None, Rounding::HalfUp);
    setup.calculation = NativeCalculationTrigger::EachPoint;
    setup.order_rules.limit_level_at_start = meets == Meets::ItsOwnPrice;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    // The nearer extreme comes first.
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {100, std::max(turn, back), std::min(turn, back), 100, 1, T + 60000}};
    host.run(bars, 2);
    const bool print = meets == Meets::ThePrint;
    const double raw = print ? turn : level;
    const bool next_tick = print || (row.kind == Kind::Limit && row.bound);
    // The way of a stop-limit's limit begins where its stop is met.
    last_fill(host, 1, raw, !on_ticks ? raw : next_tick ? 100 + up * 0.25 : 100,
              print || row.kind == Kind::StopLimit ? Told::PointPrice : Told::TriggerLevel);
}

// "A price at the best price leaves it alone; the first price beyond it ends the ride, at the best price."
// So the stop of a trail without a distance can have its turn at the first price of a stretch, and the way
// crosses it there.
void a_trail_without_a_distance(double side, bool on_ticks) {
    Telling host;
    host.beginning = [side](Host& h) { put(h, tx(side, "held")); };
    host.calculation = [side](Host& h) {
        if (h.calculations == 1) put(h, priced(Kind::Trail, -side, 0));
    };
    REQUIRE(host.configure_native(settings(0.25, on_ticks ? Grid::QuantizeFillsAndTriggers : Grid::None,
                                           Rounding::HalfUp)).status == NativeSetupStatus::Applied);
    const double best = 100 + side, worst = 100 - side * 1.50;
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {100, std::max(best, worst), std::min(best, worst), worst, 1, T + 60000}};
    host.run(bars, 2);
    last_fill(host, 2, best, best, Told::TriggerLevel);
}

// The way of a child begins at the price at which its entry trades. So it crosses nothing there, also if
// that price is its own level.
void a_child_at_its_entrys_price(double side, Kind kind, bool on_ticks) {
    const double level = 100 + side * 0.50, end = 100 + side;
    Telling host;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto child = priced(kind, -side, level, 0, true);
        child.owner = no::WaitForApplied{put(h, priced(Kind::Stop, side, level))};
        put(h, child);
    };
    REQUIRE(host.configure_native(settings(0.25, on_ticks ? Grid::QuantizeFillsAndTriggers : Grid::None,
                                           Rounding::HalfUp)).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {100, std::max(100., end), std::min(100., end), end, 1, T + 60000}};
    host.run(bars, 2);
    last_fill(host, 2, level, level, Told::PointPrice);
}

// A price that falls comes to the tick of 100.125 right behind it. The entry trades at 100.125 all the
// same, and "that is the price for its children". Its child at 100.10 counts from that very price, which is
// nearest to 100.25. The level is nearest to 100.00. A stop has no bound, this limit has none either, and
// that of the stop-limit lies farther on.
void a_child_of_an_entry_between_two_ticks(Kind entry, Kind kind) {
    const double side = entry == Kind::Limit ? 1 : -1; // the way that falls comes to its level
    Telling host;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto child = priced(kind, -side, 100.10, 100.60, true);
        if (auto* limit = std::get_if<no::Limit>(&child.trigger)) limit->fill_through = true;
        child.owner = no::WaitForApplied{put(h, priced(entry, side, 100.125))};
        put(h, child);
    };
    REQUIRE(host.configure_native(settings(0.25, Grid::QuantizeFillsAndTriggers, Rounding::HalfUp)).status
            == NativeSetupStatus::Applied);
    const Bar bars[] = {{101, 101, 101, 101, 1, T}, {101, 101, 100, 100, 1, T + 60000}};
    host.run(bars, 2);
    last_fill(host, 2, 100.125, 100.25, Told::PointPrice);
}

// A stop-limit with one price, 100.10. From 100.125 on, half a tick past 100.00, the nearest tick is 100.25: "an
// order's level is reached by a print whose tick is the level's tick or lies past it" (docs/pages/native-engine.md).
// That meets the stop and not the limit. Only where the way crosses the stop is the price 100.10 itself, which is
// good for both (`rows`). Here a print meets the stop, or an order before it has given the price of that place, or
// the stop is met on the very stretch on which it was sent. So the limit waits, also at a low of exactly 100.125,
// and trades at its own level as soon as the price falls farther.
enum class Ahead { Nothing, AStop, AStopLimit, ATrail, AFill };

constexpr double half = 0.125; // 100.125, and for a sale the last price below 99.875

struct OnItsStop {
    const char* name;
    Ahead ahead;       // a stop, a stop-limit and a trail stand at 100.20, which counts from 100.125 as well
    bool at_the_turn;  // it is sent where the bar turns at that price, and not behind the first bar
    double bars[4][4]; // as in Child
    int bar;           // where the limit trades
};

const OnItsStop on_its_stop[] = {
    {"sent where the price turns and comes back", Ahead::Nothing, true,
     {{0, 0, 0, 0}, {0, half, -0.05, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}}, 1},
    {"sent where the price turns and goes on", Ahead::Nothing, true,
     {{0.5, 0.5, 0.5, 0.5}, {0.5, 0.55, half, 0.5}, {0.5, 0.5, half, 0.5}, {0.5, 0.5, 0.05, 0.05}}, 3},
    {"passed by an opening", Ahead::Nothing, false,
     {{0, 0, 0, 0}, {0.5, 0.5, 0.5, 0.5}, {0.5, 0.5, half, 0.5}, {0.5, 0.5, 0.05, 0.05}}, 3},
    {"behind a stop", Ahead::AStop, false,
     {{0, 0, 0, 0}, {0, 1, 0, 1}, {1, 1, half, 1}, {1, 1, 0.05, 0.05}}, 3},
    {"behind another stop-limit", Ahead::AStopLimit, false,
     {{0, 0, 0, 0}, {0, 1, 0, 1}, {1, 1, half, 1}, {1, 1, 0.05, 0.05}}, 3},
    {"behind the start of a trail", Ahead::ATrail, false,
     {{0, 0, 0, 0}, {0, 1, 0, 1}, {1, 1, half, 1}, {1, 1, 0.05, 0.05}}, 3},
    {"sent on the way", Ahead::AFill, false,
     {{-0.5, -0.5, -0.5, -0.5}, {-0.5, 1, -0.5, 1}, {1, 1, half, 1}, {1, 1, 0.05, 0.05}}, 3},
};

// It is sent ahead of another one. A stop trades where it is met. The limit of the stop-limit and the stop of the trail
// lie far away, so these two only wait from there on.
void put_ahead(Host& h, double side, Ahead ahead, double level) {
    if (ahead == Ahead::AStop) put(h, priced(Kind::Stop, side, level));
    if (ahead == Ahead::AStopLimit) put(h, priced(Kind::StopLimit, side, level, 100 - side * 5));
    if (ahead == Ahead::ATrail) {
        auto trail = priced(Kind::Trail, -side, 0, 50);
        std::get<no::Trail>(trail.trigger).arm_price = level;
        put(h, trail);
    }
}

void a_limit_on_its_stop(double side, const OnItsStop& row) {
    const auto at = [side](double distance) {
        return distance == half && side < 0 ? std::nextafter(99.875, 0.) : 100 + side * distance;
    };
    const auto order = priced(Kind::StopLimit, side, at(0.10), at(0.10));
    Telling host;
    bool sent = false;
    host.beginning = [&](Host& h) {
        if (row.ahead == Ahead::ATrail) put(h, tx(side, "held"));
    };
    host.calculation = [&](Host& h) {
        const auto here = h.current_execution_point();
        if (sent || !here || (row.at_the_turn && here->price != at(half))) return;
        sent = true;
        put_ahead(h, side, row.ahead, at(0.20));
        put(h, row.ahead == Ahead::AFill ? priced(Kind::Stop, side, at(-0.25)) : order);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) {
        if (row.ahead == Ahead::AFill && h.notified.size() == 1) put(h, order);
    };
    auto setup = settings(0.25, Grid::QuantizeFillsAndTriggers, Rounding::HalfUp);
    if (row.at_the_turn) setup.calculation = NativeCalculationTrigger::EachPoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const auto& [open, best, worst, close] : row.bars)
        bars.push_back({at(open), std::max(at(best), at(worst)), std::min(at(best), at(worst)), at(close), 1,
                        T + std::int64_t(bars.size()) * 60000});
    host.run(bars.data(), static_cast<int>(bars.size()));
    // A stop ahead of it trades, and so does what holds the position of the trail.
    const bool another = row.ahead != Ahead::Nothing && row.ahead != Ahead::AStopLimit;
    last_fill(host, another ? 2 : 1, at(0.10), 100, Told::TriggerLevel);
    CHECK(events<no::ExecutionAppliedEvent>(host).back().interval_index() == row.bar);
}

// 100.30 and 100.45 both count from 100.375. An order at one of them only meets its stop or its start there and waits.
// The stop-limit behind it has its stop at the other one and its limit at 100.60, good at once, so it trades at the
// price at which its stop is met: "A crossing starts from the order's level as it was written"
// (docs/pages/native-engine.md). The first level is the price there. 100.45 has reached a stop at 100.30, and 100.45 is
// paid. 100.30 has not reached a stop at 100.45, which is met at its own level, so 100.45 is paid again. The nearest
// tick is 100.50. Version 1.16.0 has the same where 100.45 comes first. Else it passes the second one by until the
// corner.
void a_limit_from_where_its_stop_is_met(double side, Ahead ahead, bool far_first) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    Telling host;
    host.beginning = [&](Host& h) {
        if (ahead == Ahead::ATrail) put(h, tx(side, "held"));
    };
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        put_ahead(h, side, ahead, at(far_first ? 0.45 : 0.30));
        put(h, priced(Kind::StopLimit, side, at(far_first ? 0.30 : 0.45), at(0.60)));
    };
    REQUIRE(host.configure_native(settings(0.25, Grid::QuantizeFillsAndTriggers, Rounding::HalfUp)).status
            == NativeSetupStatus::Applied);
    const double end = at(1);
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {100, std::max(100., end), std::min(100., end), end, 1, T + 60000}};
    host.run(bars, 2);
    last_fill(host, ahead == Ahead::ATrail ? 2 : 1, at(0.45), at(0.50), Told::PointPrice);
}

// With Directional a stop at 100.25 is met by the first price past 100.00, and a limit at 100.00 is good up to the last
// one before 100.25. So both are met in one place, right past 100.00. The price there is the stop's level, 100.25, and
// that is not good for the limit. "A limit is held at the tick it stands on, and that is its price when it is met on
// the way" (docs/pages/native-engine.md). Version 1.16.0 pays the same, a moment later on that way.
void a_limit_one_tick_behind_its_stop(double side) {
    const double from = 100 - side * 0.50, end = 100 + side;
    Telling host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, priced(Kind::StopLimit, side, 100 + side * 0.25, 100));
    };
    REQUIRE(host.configure_native(settings(0.25, Grid::QuantizeFillsAndTriggers, Rounding::Directional)).status
            == NativeSetupStatus::Applied);
    const Bar bars[] = {{from, from, from, from, 1, T},
                        {from, std::max(from, end), std::min(from, end), end, 1, T + 60000}};
    host.run(bars, 2);
    last_fill(host, 1, 100, 100, Told::TriggerLevel);
}

void play_prints_and_levels(double side) {
    const Due due[] = {
        {"a stop", Kind::Stop, true, 0},
        {"a limit", Kind::Limit, true, 0},
        {"a limit without a bound", Kind::Limit, false, 0},
        {"a stop-limit", Kind::StopLimit, true, 0.60},
        {"a stop-limit with one price", Kind::StopLimit, true, 0.10},
    };
    const struct { const char* name; Meets meets; } turns[] = {
        {" sent where the way turns", Meets::ThePrint},
        {" sent there, at its own price", Meets::ItsOwnPrice},
        {" waiting where the way turns", Meets::TheWay},
    };
    for (const bool on_ticks : {false, true}) {
        const auto say = [&](const std::string& name, const auto& row) {
            test(((side > 0 ? "buy, " : "sale, ") + name + (on_ticks ? ", levels, nearest tick" : ", no grid"))
                     .c_str(), row);
        };
        for (const auto& row : due)
            for (const auto& turn : turns) {
                if (turn.meets == Meets::ItsOwnPrice && row.kind != Kind::Limit) continue;
                // That print meets the stop and not the limit (`on_its_stop`).
                if (turn.meets == Meets::ThePrint && row.limit == 0.10 && on_ticks) continue;
                say(row.name + std::string(turn.name),
                    [&] { an_order_due_where_the_way_turns(side, row, turn.meets, on_ticks); });
            }
        say("a trail without a distance", [&] { a_trail_without_a_distance(side, on_ticks); });
        say("a limit at its entry's price", [&] { a_child_at_its_entrys_price(side, Kind::Limit, on_ticks); });
        say("a stop at its entry's price", [&] { a_child_at_its_entrys_price(side, Kind::Stop, on_ticks); });
    }
}

// 250049 ticks of 0.01 lie one last bit above 2500.49. A sale at a limit written so is shown
// that price, and a host may answer with it.
struct Answering final : Host {
    static constexpr double limit = 2500.49;
    mutable Price shown;
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        shown = facts.trigger_level;
        return {limit, std::nullopt, no::OpeningShape::Transact};
    }
};

void a_limit_on_the_tick_is_its_own_bound() {
    CHECK(250049 * 0.01 > Answering::limit);
    Answering host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto sale = tx(-1);
        sale.trigger = no::Limit{Answering::limit};
        put(h, sale);
    };
    auto setup = spec("limit-on-the-tick");
    setup.price_grid = Grid::QuantizeFillsAndTriggers;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{2500, 2500, 2500, 2500, 1, T}, {2500, 2501, 2500, 2501, 1, T + 60000}};
    host.run(bars, 2);
    completed(host);
    REQUIRE(host.shown);
    CHECK(*host.shown == Answering::limit);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].resolved_price == Answering::limit);
}

void play(double side, const Row& row, bool closes, bool reached, double far = beyond, bool wraps = false) {
    const auto word = [&](const char* how, Grid grid, Rounding rounding, const Price& price) {
        const std::string label = std::string(side > 0 ? "buy, " : "sale, ") + (closes ? "a close, " : "")
            + row.name + (far < 0 ? " below zero, " : ", ") + (wraps ? "levels wrap, " : "") + how;
        const bool met = wraps && grid == Grid::QuantizeFillsAndTriggers ? far > 0 : reached;
        const Price expected = met && price ? Price{100 + side * *price} : Price{};
        test(label.c_str(), [&] { compare(paid(side, row, closes, grid, rounding, far, wraps), expected); });
    };
    word("no grid", Grid::None, Rounding::HalfUp, row.raw);
    word("fills, nearest tick", Grid::QuantizeFills, Rounding::HalfUp, row.fills_near);
    word("fills, directional", Grid::QuantizeFills, Rounding::Directional, row.fills_side);
    word("levels, nearest tick", Grid::QuantizeFillsAndTriggers, Rounding::HalfUp, row.levels_near);
    word("levels, directional", Grid::QuantizeFillsAndTriggers, Rounding::Directional, row.levels_side);
}

} // namespace

int main() {
    for (const double side : {1., -1.}) {
        for (const auto& row : rows) play(side, row, row.kind == Kind::Trail, true);
        for (const double far : {beyond, -beyond}) {
            for (const auto& row : far_rows) {
                const bool reached = (side * far < 0) == (row.kind == Kind::Stop);
                for (const bool wraps : {false, true}) {
                    if (row.kind != Kind::Trail) play(side, row, false, reached, far, wraps);
                    play(side, row, true, reached, far, wraps);
                }
            }
        }
        const std::string order = side > 0 ? "buy, " : "sale, ";
        for (const auto& pair : pairs) test((order + pair.name).c_str(), [&] { trade(side, pair); });
        for (const auto& row : children) play(side, row);
        for (const auto& row : born) play(side, row);
        test((order + "a limit beyond its entry's stop").c_str(), [&] { a_limit_beyond_its_entrys_stop(side); });
        test((order + "a limit short of its entry's stop").c_str(),
             [&] { a_limit_short_of_its_entrys_stop(side); });
        test((order + "a stop sent again at its fill").c_str(), [&] { a_stop_sent_again_at_its_fill(side); });
        test((order + "a stop beside a limit that needs ticks").c_str(),
             [&] { a_stop_beside_a_limit_that_needs_ticks(side); });
        test((order + "two closes on one tick").c_str(), [&] { two_sales_on_one_tick(side); });
        play_prints_and_levels(side);
        for (const auto& row : on_its_stop)
            test((order + "a stop-limit with one price, " + row.name).c_str(), [&] { a_limit_on_its_stop(side, row); });
        for (const auto ahead : {Ahead::AStopLimit, Ahead::ATrail})
            for (const bool far_first : {false, true})
                test((order + "a limit from where its stop is met, behind "
                      + (ahead == Ahead::ATrail ? "the start of a trail" : "another stop-limit")
                      + (far_first ? ", the far one first" : "")).c_str(),
                     [&] { a_limit_from_where_its_stop_is_met(side, ahead, far_first); });
        test((order + "a limit one tick behind its stop").c_str(), [&] { a_limit_one_tick_behind_its_stop(side); });
    }
    for (const auto& edge : edges) {
        test(edge.name, [&] {
            compare(paid(edge, Rounding::HalfUp), edge.nearest);
            compare(paid(edge, Rounding::Directional), edge.directional);
        });
    }
    test("a limit of a purchase between two ticks",
         [] { a_child_of_an_entry_between_two_ticks(Kind::Limit, Kind::Limit); });
    test("a stop of a sale between two ticks", [] { a_child_of_an_entry_between_two_ticks(Kind::Stop, Kind::Stop); });
    test("a stop-limit of a sale between two ticks",
         [] { a_child_of_an_entry_between_two_ticks(Kind::Stop, Kind::StopLimit); });
    test("a stop below zero", a_stop_below_zero);
    for (const auto& row : below_zero) test(row.name, [&] { trade(row); });
    test("two orders on one tick below zero", two_orders_on_one_tick_below_zero);
    test("a limit on the tick is its own bound", a_limit_on_the_tick_is_its_own_bound);
    std::printf("test_native_prices_between_ticks: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
