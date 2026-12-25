// A margin call of a native program trades at once, behind the program's orders
// that the same price has reached. It never waits for another price.
//
// Source: docs/pages/native-engine.md: "A margin call trades at once, at the
// price at which the account's look finds the shortage: an open, a corner of the
// way, a close, a tick, the price of a fill. It carries no highest price." and
// "At one price there is one call." The units are the page's too: the shortage
// times `margin_call_multiple`, cut to whole steps and at most what is held.
//
// Half of the position's worth is required. All prices are the long's, a short
// has them mirrored at 100.
//
// Red before the change: the call waited for the next price and traded there. A
// short's call was refused when the price had climbed on, and the account sent
// a new one. The host was never asked about it.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;

namespace {

double at(double side, double price) { return side > 0 ? price : 200 - price; }

// The label, the price and the closed units of a fill behind the entry.
struct Fill {
    std::string label;
    double price, units;
};

void expect(const Host& h, double side, const std::vector<Fill>& expected) {
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == expected.size() + 1);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& fill = fills[i + 1];
        CHECK(fill.request().label == expected[i].label && fill.opened_units == 0);
        CHECK(fill.resolved_price == at(side, expected[i].price));
        near(fill.closed_units, expected[i].units);
    }
}

NativeRunSpec setup(double capital, double fee = 0) {
    auto s = spec("call-at-once", fee);
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    s.initial_capital = capital;
    s.margin = NativeMarginModel{.5, .5, .5, .5, 1};
    return s;
}

// The units are bought at the opening of the second bar, at 100. Then the third
// bar comes as single prices.
void live(Host& h, const NativeRunSpec& s, double side, const std::vector<double>& prices) {
    const std::vector<Bar> bars{{100, 100, 100, 100, 1, T}, {100, 100, 100, 100, 1, T + 60000}};
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(h.stream_begin(bars.data(), int(bars.size()), "1", "1"));
    for (std::size_t i = 0; i < prices.size(); ++i) {
        const auto count = std::uint64_t(i + 1);
        REQUIRE(h.stream_push_tick(TradeTick{T + 120000 + int64_t(count) * 1000, count, at(side, prices[i]), 1}));
    }
    REQUIRE(h.stream_end(false));
    completed(h);
}

// One unit, 53 of money for the long and 59 for the short.
//   long at 80:   33 against 40, and 7 / 40 = .175
//        at 78:   31.35 against 32.175, and .825 / 39 = .021153846...
//        at 76:   29.74230768 against 30.54615408, and .8038464 / 38 = .021153852...
//   short at 120: 39 against 60, and 21 / 60 = .35
//         at 122: 37.7 against 39.65, and 1.95 / 61 = .031967213...
//         at 124: 36.46393442 against 38.31803298, and 1.85409856 / 62 = .029904815...
// 1.16.0 sells at the same three prices.
void every_tick_its_own_call(double side) {
    Host h;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(side, "entry"));
    };
    live(h, setup(side > 0 ? 53 : 59), side, {100, 80, 78, 76});
    expect(h, side, {{"Margin call 0", 80, side > 0 ? .175 : .35},
                     {"Margin call 1", 78, side > 0 ? .02115384 : .03196721},
                     {"Margin call 2", 76, side > 0 ? .02115385 : .02990481}});
}

// The same with a stop for everything at 79. The call has its price before it,
// the stop takes what is left. 1.16.0 trades the same.
void before_a_stop(double side) {
    Host h;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(side, "entry"));
        if (host.calculations != 2) return;
        auto stop = flat("stop");
        stop.trigger = no::Stop{at(side, 79)};
        put(host, stop);
    };
    live(h, setup(side > 0 ? 53 : 59), side, {100, 80, 78, 76});
    expect(h, side, {{"Margin call 0", 80, side > 0 ? .175 : .35}, {"stop", 78, side > 0 ? .825 : .65}});
}

// Whole units, 150 of them with 10000. What is short of a whole unit is left,
// and the next lower price has a call of its own, however far it is.
//   long at 65:   4750 against 4875, and 125 / 32.5 = 3.84...
//        at 64:   4603 against 4704, and 101 / 32 = 3.15...
//   short at 135: 4750 against 10125, and 5375 / 67.5 = 79.62...
//         at 136: 4679 against 4828, and 149 / 68 = 2.19...
void no_highest_price(double side) {
    Host h;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(150 * side, "entry"));
    };
    auto s = setup(10000);
    s.quantity_grid = 1;
    live(h, s, side, {100, 65, 64});
    expect(h, side, {{"Margin call 0", 65, side > 0 ? 3. : 79.}, {"Margin call 1", 64, side > 0 ? 3. : 2.}});
}

// 250 units trade behind the first closing calculation, at 100. Every fill
// costs 100, no fraction is required to open. Behind the entry stand 9900 against
// 12500, and the call sells (2600 + 100) / 50 = 54 at the same close. The 196 left need
// the 9800 that are there behind it.
// expectation corrected: 52 at that close and 2 at the next opening -> 54 at that close,
// because "A fee per order is added to the missing money" (docs/pages/native-engine.md).
void at_the_close_that_opened(double side) {
    Host h;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(250 * side, "entry"));
    };
    auto s = setup(10000, 100);
    s.close_execution = NativeCloseExecution::AfterCalculation;
    s.margin->initial_long = s.margin->initial_short = 0;
    run(h, s, {100, 100});
    completed(h);
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 2);
    for (const auto& fill : fills) CHECK(fill.interval_index() == 0 && fill.resolved_price == 100);
    CHECK(fills[1].request().label == "Margin call 0" && fills[1].closed_units == 54);
}

// What the program is told of a fill's price inside the notice.
struct Placed final : Host {
    std::vector<double> heard;
    void on_native_applied(const no::ExecutionAppliedEvent& event, const NativeDecisionContext& context) override {
        heard.push_back(current_execution_point()->price);
        Host::on_native_applied(event, context);
    }
};

// The place of a price: its origin, the part of the way, its time and how far along
// that part it is.
struct Place {
    NativePriceProvenance origin;
    NativePathPhase phase;
    std::int64_t time;
    double t;
};

// The first call of a run stands at this price and place, behind the fill before it.
void expect_place(const Placed& h, double side, double price, const Place& place) {
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    const auto calls = events<no::MarginCallEvent>(h);
    REQUIRE(!calls.empty() && h.heard.size() == fills.size());
    std::size_t i = 1;
    while (i < fills.size() && fills[i].ordinal != calls[0].applied.ordinal) ++i;
    REQUIRE(i < fills.size());
    const auto& call = fills[i];
    CHECK(call.cursor.point.provenance == place.origin && call.cursor.point.path_phase == place.phase);
    CHECK(call.cursor.point.effective_time_ms == place.time);
    near(call.cursor.t, place.t);
    CHECK(call.cursor.point.ordinal > fills[i - 1].cursor.point.ordinal);
    CHECK(calls[0].cursor == call.cursor);
    CHECK(call.raw_price == at(side, price));
    near(call.resolved_price, at(side, price) - side * .01);
    CHECK(h.heard[i] == call.resolved_price);
}

// The bars of live(), with the third as a whole: its open, best price, worst price and close.
void batch(Host& h, const NativeRunSpec& s, double side, double open, double best, double worst, double close) {
    const double high = at(side, side > 0 ? best : worst), low = at(side, side > 0 ? worst : best);
    const std::vector<Bar> bars{{100, 100, 100, 100, 1, T}, {100, 100, 100, 100, 1, T + 60000},
                                {at(side, open), high, low, at(side, close), 1, T + 120000}};
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    h.run(bars.data(), int(bars.size()));
    completed(h);
}

// A call has the place of the price at which the account looked, and its receipt has the
// same. The program hears of it with the price of the fill, one tick of slippage beside
// that price. Only what a program itself trades inside a call is a synchronous fill.
// Source: docs/pages/native-engine.md: "Behind the last order take the account look. A
// margin call trades here at once and has its own hooks", and
// include/pineforge/market_driver.hpp: "CurrentExecution a synchronous execute_current".
// In 1.16.0 a call has its point's place as well.
//
// Red before the change: every call was a synchronous fill. In a run over bars its time
// was the end of the bar, and the program heard the price before the slippage.
void the_place_of_its_price(double side) {
    const auto turn = side > 0 ? NativePathPhase::Low : NativePathPhase::High;
    auto s = setup(side > 0 ? 53 : 59);
    s.slippage_ticks = 1;
    const auto entry = [side](Host& host) {
        if (host.calculations == 1) put(host, tx(side, "entry"));
    };

    Placed opening;
    opening.calculation = entry;
    batch(opening, s, side, 80, 80, 80, 80);
    expect_place(opening, side, 80, {NativePriceProvenance::ModeledOHLCOpen, NativePathPhase::Open, T + 120000, 0});

    Placed corner;
    corner.calculation = entry;
    batch(corner, s, side, 100, 100, 80, 100);
    expect_place(corner, side, 80, {NativePriceProvenance::Confirmed, turn, T + 120000, 1});

    Placed tick;
    tick.calculation = entry;
    live(tick, s, side, {100, 80});
    expect_place(tick, side, 80, {NativePriceProvenance::ObservedPrint, NativePathPhase::None, T + 122000, 0});

    // Two more units trade at 90, halfway on the way from 100 to 80. The three need 135 of
    // money there and the long has 89.99, or 165 and the short has 109.99: one unit short.
    auto more = s;
    more.initial_capital = side > 0 ? 100 : 120;
    more.quantity_grid = 1;
    more.margin->initial_long = more.margin->initial_short = .25;
    Placed on_the_way;
    on_the_way.calculation = [&](Host& host) {
        entry(host);
        if (host.calculations != 2) return;
        auto limit = tx(2 * side, "more");
        limit.trigger = no::Limit{at(side, 90)};
        put(host, limit);
    };
    batch(on_the_way, more, side, 100, 100, 80, 98);
    expect_place(on_the_way, side, 90, {NativePriceProvenance::Confirmed, turn, T + 120000, .5});

    // One unit trades behind the first closing calculation, at 100. It needs 50 of money
    // and has 39.99. No fraction is required to open.
    auto behind = s;
    behind.initial_capital = 40;
    behind.close_execution = NativeCloseExecution::AfterCalculation;
    behind.margin->initial_long = behind.margin->initial_short = 0;
    Placed closing;
    closing.calculation = entry;
    run(closing, behind, {100, 100});
    completed(closing);
    expect_place(closing, side, 100,
                 {NativePriceProvenance::AfterCalculationClose, NativePathPhase::Close, T + 60000, 0});
}

// What a program sends in the notice of a call has its look at the price of that call, so
// its fill and the question for its terms have the place of that price: its number, its
// time and the part of the way. Here it is a trail that knows 100 from before. Its first
// stop is 5 behind that, so it is met at 80 and closes what the call has left.
// `opens`: the entry trades at the opening of the same bar. Otherwise nobody has had a turn
// in that bar before the call.
// Source: docs/pages/native-engine.md: "What a notice sends at the end of a stretch, at a
// corner or at the bar's close, has one look there, as at every halt on the way".
struct Answering final : Host {
    mutable no::MatchCursor place;
    mutable no::DriverEligibilityClass kind{};
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        if (facts.definition->request.label == "answer") {
            place = facts.cursor;
            kind = facts.driver_class;
        }
        return {facts.default_resolved_price, std::nullopt, no::OpeningShape::Transact};
    }
};

void an_answer_has_the_place_of_the_call(double side, bool opens) {
    Answering h;
    h.calculation = [&](Host& host) {
        if (host.calculations == (opens ? 2 : 1)) put(host, tx(side, "entry"));
    };
    h.notification = [&](Host& host, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label != "Margin call 0") return;
        auto answer = flat("answer");
        answer.trigger = no::Trail{5, {}, {}, at(side, 100)};
        put(host, answer);
    };
    batch(h, setup(side > 0 ? 53 : 59), side, 100, 100, 80, 100);
    expect(h, side, {{"Margin call 0", 80, side > 0 ? .175 : .35}, {"answer", 80, side > 0 ? .825 : .65}});

    // The first row with that price is the corner itself. The call's own comes behind it.
    const auto rows = h.native_events(0);
    const auto corner = std::find_if(rows.begin(), rows.end(), [&](const NativeMarketEvent& row) {
        return row.driver && row.driver->raw_price == at(side, 80);
    });
    REQUIRE(corner != rows.end());
    const no::MatchCursor place{corner->driver->coordinate, 1};
    CHECK(events<no::ExecutionAppliedEvent>(h)[2].cursor == place);
    CHECK(h.place == place && h.kind == no::DriverEligibilityClass::ConfirmedExcursion);
}

// The host is asked for the terms of a call and whether it may trade, like for
// every order, and its price is the call's price. A refusal ends this call. The
// account asks once at a price and not again before it looks at the next one.
// Source: include/pineforge/native_host.hpp: "consulted at every matching
// candidate", also in 1.16.0, which asks for the forced order as well.
struct Asked final : Host {
    bool admit = true;
    mutable std::vector<std::string> questions;
    static bool forced(const no::DefinitionRef& definition) {
        return definition->origin == no::RequestOrigin::KernelLiquidation;
    }
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        if (forced(facts.definition)) questions.push_back("terms");
        const double moved = forced(facts.definition) ? .25 : 0;
        return {facts.default_resolved_price + moved, std::nullopt, no::OpeningShape::Transact};
    }
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        if (!forced(view.definition)) return NativePrecommitVerdict::Admit;
        questions.push_back("trade");
        return admit ? NativePrecommitVerdict::Admit : NativePrecommitVerdict::Refuse;
    }
};

void the_host_is_asked(double side, bool admit) {
    Asked h;
    h.admit = admit;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(150 * side, "entry"));
    };
    auto s = setup(10000);
    s.quantity_grid = 1;
    live(h, s, side, {100, 65});
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    const auto refused = events<no::MatchRejectedEvent>(h);
    REQUIRE(h.questions.size() >= 2);
    CHECK(h.questions[0] == "terms" && h.questions[1] == "trade");
    if (admit) {
        CHECK(h.questions.size() == 2 && refused.empty());
        REQUIRE(fills.size() == 2);
        CHECK(fills[1].resolved_price == at(side, 65) + .25 && fills[1].closed_units == (side > 0 ? 3 : 79));
        return;
    }
    CHECK(fills.size() == 1 && h.physical_position().signed_units == 150 * side);
    REQUIRE(refused.size() * 2 == h.questions.size());
    CHECK(Asked::forced(refused[0].definition) && refused[0].reason == no::MatchRejectReason::HostPrecommit);
    CHECK(events<no::MarginCallEvent>(h).empty());
}

// A call is accepted like every order, and nothing trades between that and its own
// fill. The program's order that the same price has reached trades before both. The
// notice of a fill finds its order among the accepted ones.
// Source: docs/pages/native-engine.md: "Its accepted event comes right before its
// fill". 1.16.0 has the event too, at the place where its order began to wait.
//
// Ten units at 100. The next price is beyond a stop for two of them.
//   long at 60:   510 - 400 = 110 against 8 * 30 = 240, and 130 / 30 = 4.33...
//   short at 140: 800 - 400 = 400 against 8 * 70 = 560, and 160 / 70 = 2.28...
void accepted_right_before_it_trades(double side) {
    Host h;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(10 * side, "entry"));
        if (host.calculations != 2) return;
        auto stop = reduce(2, "stop");
        stop.trigger = no::Stop{at(side, 80)};
        put(host, stop);
    };
    h.notification = [](Host& host, const no::ExecutionAppliedEvent& fill) {
        int found = 0;
        for (const auto& accepted : events<no::AcceptedEvent>(host)) found += accepted.handle() == fill.handle();
        CHECK(found == 1);
    };
    auto s = setup(side > 0 ? 510 : 800);
    s.quantity_grid = 1;
    live(h, s, side, {100, 60});
    expect(h, side, {{"stop", 60, 2}, {"Margin call 0", 60, side > 0 ? 4. : 2.}});

    std::vector<std::string> story;
    for (const auto& row : h.native_events(0)) {
        if (!row.command) continue;
        if (const auto* accepted = std::get_if<no::AcceptedEvent>(&*row.command))
            story.push_back("accepted " + accepted->request().label);
        if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command))
            story.push_back("traded " + fill->request().label);
    }
    const std::vector<std::string> expected{"accepted entry", "traded entry", "accepted stop", "traded stop",
                                            "accepted Margin call 0", "traded Margin call 0"};
    CHECK(story == expected);
}

}  // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string held = side > 0 ? "long: " : "short: ";
        test((held + "every tick has its own call").c_str(), [side] { every_tick_its_own_call(side); });
        test((held + "a call, then a stop at the next tick").c_str(), [side] { before_a_stop(side); });
        test((held + "a call has no highest price").c_str(), [side] { no_highest_price(side); });
        test((held + "a call at the close that opened").c_str(), [side] { at_the_close_that_opened(side); });
        test((held + "a call has the place of its price").c_str(), [side] { the_place_of_its_price(side); });
        for (const bool opens : {false, true})
            test((held + "an answer has the place of the call, " + (opens ? "one bar" : "two bars")).c_str(),
                 [=] { an_answer_has_the_place_of_the_call(side, opens); });
        test((held + "the host admits a call at its price").c_str(), [side] { the_host_is_asked(side, true); });
        test((held + "the host refuses a call").c_str(), [side] { the_host_is_asked(side, false); });
        test((held + "a call is accepted right before it trades").c_str(), [side] { accepted_right_before_it_trades(side); });
    }
    std::printf("test_native_call_at_once: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
