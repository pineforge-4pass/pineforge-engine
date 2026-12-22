// SPDX-License-Identifier: Apache-2.0
// A margin on one side only. Recorded on TradingView: where the minimum move is
// even, an order that opens on the side at 0 is refused whole, whatever its size
// and price. Where it is odd, or with both margins at 0, the same order fills.
// The prices and sizes below are our own.
#include <pineforge/bar.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/order_money.hpp>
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

// The price limit on the side at 0 is the greatest whole count of 64 bits,
// 2^63 - 1, times the minimum move, over the price scale. The product keeps 64
// bits and its sign, so 5 * 2^64 - 10 reads as -10.
struct Symbol {
    const char* name;
    double move, scale;  // without a scale, move is the tick itself
    double other_margin; // in percent, on the other side
    bool opens;          // the limit lies above the prices below
};

constexpr Symbol symbols[] = {
    // 10 * (2^63 - 1) = 5 * 2^64 - 10, so the limit is -10 / 1 = -10.
    {"move 10, scale 1", 10, 1, 100, false},
    // 2 * (2^63 - 1) = 2^64 - 2, so the limit is -2 / 8 = -0.25.
    {"move 2, scale 8", 2, 8, 100, false},
    // The same product over 10 is -0.2.
    {"move 2, scale 10", 2, 10, 100, false},
    // 1 * (2^63 - 1) over 100 is above 9e16.
    {"move 1, scale 100", 1, 100, 100, true},
    // 5 * (2^63 - 1) = 2 * 2^64 + 2^63 - 5. Over 10 the rest is above 9e17.
    {"move 5, scale 10", 5, 10, 100, true},
    // 25 * (2^63 - 1) = 12 * 2^64 + 2^63 - 25. Over 100 the rest is above 9e16.
    {"move 25, scale 100", 25, 100, 100, true},
    // Without a margin on either side nothing is asked.
    {"move 10, scale 1, both sides at 0", 10, 1, 0, true},
    {"move 2, scale 8, both sides at 0", 2, 8, 0, true},
    // docs/order-machine.md: "If the host supplies only a tick, use one step
    // per tick in this product." The limit is 10 * (2^63 - 1).
    {"a tick of 10 alone", 10, 0, 100, true},
};

enum class Call { Entry, Plain, Limit, PassedLimit, Stop, Close, CloseAll };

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
    // Recorded. Each price lies one tick away. The last one is passed already.
    {"limit of 1", {{1, Call::Limit, "new", 1}}, {0, 0, 0}, {1, 0, 1}},
    {"limit of 5", {{1, Call::Limit, "new", 5}}, {0, 0, 0}, {5, 0, 1}},
    {"stop of 1", {{1, Call::Stop, "new", 1}}, {0, 0, 0}, {1, 0, 1}},
    {"passed limit of 1", {{1, Call::PassedLimit, "new", 1}}, {0, 0, 0}, {1, 0, 1}},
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
};

struct Script final : source::PineStrategyHost {
    Script(const Symbol& symbol, const Case& called, int free_side, double fee)
        : steps(called.steps), side(free_side),
          tick(symbol.scale ? symbol.move / symbol.scale : symbol.move) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
        if (symbol.scale) {
            set_syminfo_metadata("pricescale", symbol.scale);
            set_syminfo_metadata("minmove", symbol.move);
        }
        set_syminfo_metadata("qty_step", 1);
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        config.margin_long = side > 0 ? 0 : symbol.other_margin;
        config.margin_short = side > 0 ? symbol.other_margin : 0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar& bar) override {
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
            case Call::Close: strategy_close(step.id); break;
            case Call::CloseAll: strategy_close_all(); break;
            }
            waiting = pending_order_count();
        }
    }

    const std::vector<Step>& steps;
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
    for (const int ticks : path) {
        const double price = ticks * script.tick;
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
              << called.name << " at " << path[1] << " then " << path[2] << " ticks: expected position "
              << expected.position << ", closed " << expected.closed << ", waiting " << expected.waiting
              << "; got " << position << ", " << closed << ", " << script.waiting << ", error '"
              << script.last_error() << "'\n";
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
    const auto &even = symbols[0], &odd = symbols[3];
    // Orders at the market fill on the third bar. The fourth lies two ticks
    // away on the limit's side, the fifth on the stop's side.
    const Path path{40, 40, 40, 40 - 2 * side, 40 + 2 * side};
    for (const auto& symbol : symbols)
        for (const auto& called : cases)
            check(symbol, called, side, path, symbol.opens ? called.filled : called.refused);

    // Derived: a price equal to the limit passes, here one tick below zero, and
    // the fill asks the limit of the call again. One tick above zero is over it.
    for (const int i : {0, 1}) {
        check(even, cases[i], side, {-1, -1, -1, -1, -1}, {1, 0, 1});
        check(even, cases[i], side, {-1, -1, 1, 1, 1}, {0, 0, 1});
    }

    // An account below zero: two fees of 600000 leave 1000000 at -200000. The
    // refusal is derived: this limit asks for no money. The fill is recorded.
    const Case broke{"entry of 1 at an equity of -200000",
                     {held, closing, {2, Call::Entry, "new", 1}}, {0, 5, 0}, {1, 5, 1}};
    check(even, broke, side, path, broke.refused, 600'000);
    check(odd, broke, side, path, broke.filled, 600'000);

    native_account(side);
}
} // namespace

int main() {
    for (const int side : {1, -1}) free_side(side);
    return failures ? 1 : 0;
}
