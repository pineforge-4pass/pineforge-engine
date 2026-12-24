// SPDX-License-Identifier: Apache-2.0
// A margin on one side only. Recorded on TradingView: where the minimum move is
// even, an order that opens on the side at 0 is refused whole, whatever its size
// and price. Where it is odd, with both margins at 0 or with no equity above zero,
// the same order fills. The prices and sizes below are our own.
#include <pineforge/bar.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_rules.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

// A step that grows with the price: the tick below each edge, and the last tick from there on.
struct Table {
    std::vector<double> edges, ticks;
};
const Table from_1{{2000, 5000, 20000, 50000, 200000, 500000}, {1, 5, 10, 50, 100, 500, 1000}};
const Table from_a_part{{1}, {0.0001, 0.01}};
const Table from_10{{900}, {10, 25}};

struct Symbol {
    const char* name;
    double move, scale;  // without a scale, move is the tick itself
    double other_margin; // in percent, on the other side
    bool opens;          // the side at 0 opens with an equity above zero
    const Table* table = nullptr;
};

constexpr Symbol symbols[] = {
    {"move 10, scale 1", 10, 1, 100, false},
    {"move 1, scale 100", 1, 100, 100, true},
    // Recorded with prices and with an equity below zero.
    {"move 2, scale 8, a margin of 1", 2, 8, 1, false},
    {"move 2, scale 8", 2, 8, 100, false},
    {"move 2, scale 10", 2, 10, 100, false},
    {"move 5, scale 10", 5, 10, 100, true},
    {"move 25, scale 100", 25, 100, 100, true},
    // Without a margin on either side nothing is asked.
    {"move 10, scale 1, both sides at 0", 10, 1, 0, true},
    {"move 2, scale 8, both sides at 0", 2, 8, 0, true},
    // docs/order-machine.md: "If the host supplies only a tick, its `minmove` counts as one."
    {"a tick of 10 alone", 10, 0, 100, true},
    // Recorded with these two tables. The lowest step decides, and in its own last decimal
    // place it is 1. The declared move of 100 is even, and 0.0001 on a scale of 100 is 0.01.
    {"move 100, scale 1, steps from 1", 100, 1, 100, true, &from_1},
    {"move 1, scale 100, steps from 0.0001", 1, 100, 100, true, &from_a_part},
    // Derived from docs/order-machine.md: "0.0001 counts as 1, 0.25 as 25 and 10 as 10".
    {"move 25, scale 1, steps from 10", 25, 1, 100, false, &from_10},
    // docs/order-machine.md: "Without a table the declared tick counts."
    {"move 100, scale 1", 100, 1, 100, false},
};

enum class Call { Entry, Plain, Limit, PassedLimit, Stop, PassedStop, PlainLimit, PlainStop, Close, CloseAll };

// One call of the script. Units above zero trade toward the side at 0.
struct Step {
    int bar;
    Call call;
    const char* id;
    int units;
};

// Units held and closed at the end, and the orders waiting right after the
// last call. A position on the side at 0 counts above zero.
struct After {
    int position, closed, waiting;
};

struct Case {
    const char* name;
    std::vector<Step> steps;
    After refused, filled;
    int most = 0; // the limit on the position, if there is one
};

// Five units on the other side, closed again, with 3 on the side at 0 in the
// same calculation.
const Step held{0, Call::Entry, "held", -5};
const Step closing{1, Call::Close, "held", 0};
const Step three{1, Call::Entry, "new", 3};

const Case cases[] = {
    // Recorded: from flat every order is refused. One unit is the smallest
    // size, so this is no question of money.
    {"entry of 1", {{1, Call::Entry, "new", 1}}, {0, 0, 0}, {1, 0, 1}},
    {"plain order of 1", {{1, Call::Plain, "new", 1}}, {0, 0, 0}, {1, 0, 1}},
    {"entry of 5", {{1, Call::Entry, "new", 5}}, {0, 0, 0}, {5, 0, 1}},
    {"plain order of 5", {{1, Call::Plain, "new", 5}}, {0, 0, 0}, {5, 0, 1}},
    // Recorded. Each price lies one tick away. The last two are passed already.
    {"limit of 1", {{1, Call::Limit, "new", 1}}, {0, 0, 0}, {1, 0, 1}},
    {"limit of 5", {{1, Call::Limit, "new", 5}}, {0, 0, 0}, {5, 0, 1}},
    {"stop of 1", {{1, Call::Stop, "new", 1}}, {0, 0, 0}, {1, 0, 1}},
    {"passed limit of 1", {{1, Call::PassedLimit, "new", 1}}, {0, 0, 0}, {1, 0, 1}},
    {"passed stop of 1", {{1, Call::PassedStop, "new", 1}}, {0, 0, 0}, {1, 0, 1}},
    // Recorded: the side with a margin opens.
    {"plain order of 1 on the other side", {{1, Call::Plain, "other", -1}}, {-1, 0, 1}, {-1, 0, 1}},
    // Recorded: an order that turns the position is refused whole, an entry too.
    // The 5 stay. Where it trades, 8 close the 5 and open 3.
    {"entry of 3 against 5", {held, three}, {-5, 0, 0}, {3, 5, 1}},
    {"plain order of 8 against 5", {held, {1, Call::Plain, "new", 8}}, {-5, 0, 0}, {3, 5, 1}},
    // Recorded: an order that only cuts the other side trades. That side has a
    // margin, and the account covers it.
    {"plain order of 2 against 5", {held, {1, Call::Plain, "new", 2}}, {-3, 2, 1}, {-3, 2, 1}},
    // docs/order-machine.md: "When nothing remains the reduction passes this
    // test without division."
    {"plain order of 5 against 5", {held, {1, Call::Plain, "new", 5}}, {0, 5, 1}, {0, 5, 1}},
    // Recorded: after a close in the same calculation 3 units only cut the 5
    // held at the call. The order is taken, and opens when it fills.
    {"close, then entry of 3", {held, closing, three}, {3, 5, 2}, {3, 5, 2}},
    {"close all, then plain order of 3",
     {held, {1, Call::CloseAll, "", 0}, {1, Call::Plain, "new", 3}}, {3, 5, 2}, {3, 5, 2}},
    {"close, then limit of 3", {held, closing, {1, Call::Limit, "new", 3}}, {3, 5, 2}, {3, 5, 2}},
    {"close, then stop of 3", {held, closing, {1, Call::Stop, "new", 3}}, {3, 5, 2}, {3, 5, 2}},
    // Recorded: 8 are more than the 5 held at the call. They are refused there,
    // and the close trades alone.
    {"close, then entry of 8", {held, closing, {1, Call::Entry, "new", 8}}, {0, 5, 1}, {8, 5, 2}},
    // Recorded: with 3 units on the side at 0 a plain order that only cuts them
    // is refused. A close takes them all, 5 + 3 in the end.
    {"cut of 1 from 3 on the side at 0", {held, closing, three, {2, Call::Plain, "cut", -1}},
     {3, 5, 0}, {2, 6, 1}},
    {"close of 3 on the side at 0", {held, closing, three, {2, Call::Close, "new", 0}},
     {0, 8, 1}, {0, 8, 1}},
    {"close all of 3 on the side at 0", {held, closing, three, {2, Call::CloseAll, "", 0}},
     {0, 8, 1}, {0, 8, 1}},
    // Recorded: units below zero open on the side at 0 where the minimum move is even, too. Under
    // a limit of 1 the second entry has 1 - 3 units. It takes the place of the first, which would
    // have closed the 3 and opened 1. The list books it against the 3 as a trade of -2 units, so
    // the closed ones add up to 5 - 2.
    {"entry of 1 - 3 units", {{0, Call::Plain, "held", -5}, closing, {1, Call::Plain, "new", 3},
      {2, Call::Entry, "less", -1}, {2, Call::Entry, "less", -1}}, {5, 3, 1}, {5, 3, 1}, 1},
};

// Recorded: at 400 the 3800 units that would stay cost more than the 1000000 at the margin of the
// entry's own side. That is asked first where the side at 0 is shut, too, so the second entry has
// no units, and the first one goes as well. At 0.40 the money is there, and the closed ones add up
// to 2400 - 1400.
const Case too_dear{"entry of 1000 - 2400 units, too dear",
                    {{0, Call::Plain, "held", -2400}, closing, {1, Call::Plain, "new", 2400},
                     {2, Call::Entry, "less", -1}, {2, Call::Entry, "less", -1}},
                    {2400, 2400, 0}, {3800, 1000, 1}, 1000};

// Recorded: with an equity below zero nothing is asked of the side at 0. Its orders fill
// where the minimum move is even, too, from flat and beside 3 units held there. The other
// side opens nothing and cuts nothing. First what the same calls do with an equity above zero.
// expectation corrected: {0, 5, 0} -> {1, 5, 1} for the entry from flat, because the old
// answer was derived and this one is recorded.
const Case below_zero[] = {
    {"entry from flat", {held, closing, {2, Call::Entry, "more", 1}}, {0, 5, 0}, {1, 5, 1}},
    {"plain order from flat", {held, closing, {2, Call::Plain, "more", 1}}, {0, 5, 0}, {1, 5, 1}},
    {"plain limit from flat", {held, closing, {2, Call::PlainLimit, "more", 1}}, {0, 5, 0}, {1, 5, 1}},
    {"plain stop from flat", {held, closing, {2, Call::PlainStop, "more", 1}}, {0, 5, 0}, {1, 5, 1}},
    {"other side from flat", {held, closing, {2, Call::Plain, "other", -1}}, {-1, 5, 1}, {0, 5, 0}},
    {"entry beside 3", {held, closing, three, {2, Call::Entry, "more", 1}}, {3, 5, 0}, {4, 5, 1}},
    {"plain order beside 3", {held, closing, three, {2, Call::Plain, "more", 1}}, {3, 5, 0}, {4, 5, 1}},
    {"plain limit beside 3", {held, closing, three, {2, Call::PlainLimit, "more", 1}}, {3, 5, 0}, {4, 5, 1}},
    {"plain stop beside 3", {held, closing, three, {2, Call::PlainStop, "more", 1}}, {3, 5, 0}, {4, 5, 1}},
    {"cut of 1 from 3", {held, closing, three, {2, Call::Plain, "cut", -1}}, {3, 5, 0}, {3, 5, 0}},
};

struct Script final : source::PineStrategyHost {
    Script(const Symbol& symbol, const Case& called, int free_side, double fee)
        : steps(called.steps), most(called.most), side(free_side),
          tick(symbol.scale ? symbol.move / symbol.scale : symbol.move) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
        if (symbol.scale) {
            set_syminfo_metadata("pricescale", symbol.scale);
            set_syminfo_metadata("minmove", symbol.move);
        }
        if (const auto* table = symbol.table)
            set_price_tick_table(table->edges.data(), table->ticks.data(), static_cast<int>(table->edges.size()));
        set_syminfo_metadata("qty_step", 1);
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = 2; // for an entry beside another
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        config.margin_long = side > 0 ? 0 : symbol.other_margin;
        config.margin_short = side > 0 ? symbol.other_margin : 0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar& bar) override {
        if (most) set_pine_risk_max_position_size(most);
        for (const auto& step : steps) {
            if (step.bar != pine_bar_index()) continue;
            const bool buy = side * step.units > 0;
            const int units = std::abs(step.units);
            const double ahead = bar.close + (buy ? tick : -tick);
            const double behind = bar.close - (buy ? tick : -tick);
            switch (step.call) {
            case Call::Entry: strategy_entry(step.id, buy, none, none, units); break;
            case Call::Plain: strategy_order(step.id, buy, units); break;
            case Call::Limit: strategy_entry(step.id, buy, behind, none, units); break;
            case Call::PassedLimit: strategy_entry(step.id, buy, ahead, none, units); break;
            case Call::Stop: strategy_entry(step.id, buy, none, ahead, units); break;
            case Call::PassedStop: strategy_entry(step.id, buy, none, behind, units); break;
            case Call::PlainLimit: strategy_order(step.id, buy, units, behind); break;
            case Call::PlainStop: strategy_order(step.id, buy, units, none, ahead); break;
            case Call::Close: strategy_close(step.id); break;
            case Call::CloseAll: strategy_close_all(); break;
            }
            waiting = pending_order_count();
        }
    }

    const std::vector<Step>& steps;
    const int most;
    const int side; // 1 has the long side at 0, -1 the short side
    const double tick;
    int waiting = -1;
};

// Five flat bars, in ticks.
using Path = std::array<int, 5>;

void check(const Symbol& symbol, const Case& called, int side, const Path& path, const After& expected,
           double fee = 0) {
    Script script(symbol, called, side, fee);
    std::vector<Bar> bars;
    std::int64_t time = 1'704'067'200'000;
    for (const int count : path) {
        const double price = count * script.tick;
        bars.push_back({price, price, price, price, 1, time});
        time += 60'000;
    }
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "1");

    double closed = 0;
    for (std::size_t i = 0; i < script.closed_trade_count(); ++i) closed += script.closed_trade(i).qty;
    const double position = side * script.live_position_size();
    if (script.last_error().empty() && position == expected.position && closed == expected.closed
        && script.waiting == expected.waiting) return;
    ++failures;
    std::cerr << "FAIL " << (side > 0 ? "long" : "short") << " side at 0, " << symbol.name << ", "
              << called.name << " at " << path[1] << " then " << path[2] << " ticks, fee " << fee
              << ": expected position " << expected.position << ", closed " << expected.closed
              << ", waiting " << expected.waiting << "; got " << position << ", " << closed << ", "
              << script.waiting << ", error '" << script.last_error() << "'\n";
}

// include/pineforge/native_run_spec.hpp: "ZERO is the MAINTENANCE-ONLY spelling
// for that side: the kernel enforces no opening requirement on it".
void native_account(int side) {
    NativeMarginModel model;
    model.initial_long = side > 0 ? 0 : 1;
    model.initial_short = side > 0 ? 1 : 0;
    model.maintenance_long = model.maintenance_short = 1;
    // One unit at 400, with a tick of 10 and a price step of 1.
    order_machine::Account account({1, 10, 0, 0, 1},
                                   margin_terms(model, order_machine::Terms{1'000'000, 1}));
    const auto buy = order_machine::Side::Buy, sell = order_machine::Side::Sell;
    const auto answer = account.asked({false, side > 0 ? buy : sell, 1, 1, {}, 0, 400});
    if (answer.units == 1 && !answer.refused && answer.highest == std::numeric_limits<double>::infinity())
        return;
    ++failures;
    std::cerr << "FAIL native " << (side > 0 ? "long" : "short")
              << " side at 0: expected 1 unit without a limit, got " << answer.units
              << (answer.refused ? " refused" : "") << " up to " << answer.highest << '\n';
}

void free_side(int side) {
    const auto &even = symbols[0], &odd = symbols[1], &recorded = symbols[2];
    // Orders at the market fill on the third bar. The fourth lies two ticks
    // away on the limit's side, the fifth on the stop's side.
    const auto around = [side](int price) -> Path {
        return {price, price, price, price - 2 * side, price + 2 * side};
    };
    // Recorded: a price far below zero changes no answer.
    for (const int price : {40, -300})
        for (const auto& symbol : symbols)
            for (const auto& called : cases)
                check(symbol, called, side, around(price), symbol.opens ? called.filled : called.refused);

    // One tick below zero, and from there to one above.
    // expectation corrected: {1, 0, 1} and {0, 0, 1} -> {0, 0, 0}, because there is no price at
    // which the side at 0 opens. The old answers were derived, the refusal at -300 is recorded.
    for (const int i : {0, 1}) {
        check(even, cases[i], side, {-1, -1, -1, -1, -1}, cases[i].refused);
        check(even, cases[i], side, {-1, -1, 1, 1, 1}, cases[i].refused);
    }

    // Two fees of 600000 leave the account of 1000000 at -200000, three at -800000.
    for (const auto& called : below_zero) {
        check(recorded, called, side, around(40), called.refused);
        for (const auto* symbol : {&recorded, &even, &odd})
            check(*symbol, called, side, around(40), called.filled, 600'000);
    }
    // Recorded: at exactly zero, here behind two fees of 500000, the order fills as well.
    for (const auto* symbol : {&even, &odd})
        check(*symbol, below_zero[0], side, around(40), below_zero[0].filled, 500'000);

    check(even, too_dear, side, around(40), too_dear.refused);
    check(odd, too_dear, side, around(40), too_dear.filled); // at 0.40 the money is there

    native_account(side);
}
} // namespace

int main() {
    for (const int side : {1, -1}) free_side(side);
    return failures ? 1 : 0;
}
