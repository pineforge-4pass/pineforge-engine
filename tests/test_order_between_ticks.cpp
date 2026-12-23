// SPDX-License-Identifier: Apache-2.0
// Target: the tick on which a price of a script's chart counts. The price goes to its nearest
// unit first, a half away from zero, and that unit to its nearest tick, a half up
// (docs/order-machine.md, "Prices on ticks").
//
// Red before: a price went to its nearest tick at once. With units of 0.125 and ticks of 0.25
// an opening at 1.100 traded at 1.00, and TradingView trades it at 1.25. Then half a unit below
// zero went up: a low of -0.0075 counted on -0.007, and TradingView counts it on -0.008.
#include <pineforge/order_run.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using pineforge::Bar;
namespace om = pineforge::order_machine;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

void same(const std::string& what, double got, double expected) {
    if (got == expected || (std::isnan(got) && std::isnan(expected))) return;
    std::cerr << "FAIL " << what << ": expected " << expected << ", got " << got << '\n';
    ++failures;
}

using Config = pineforge::source::PineStrategyConfig;

Config without_margin(double cash) {
    Config config;
    config.initial_capital = 1e12;
    config.margin_long = config.margin_short = 0;
    if (cash > 0) {
        config.default_qty_type = static_cast<int>(pineforge::QtyType::CASH);
        config.default_qty_value = cash;
    }
    return config;
}

// The least move is `move` units of 1 / scale. `point` is what a point of one contract is worth.
struct Script final : pineforge::source::PineStrategyHost {
    std::function<void(Script&, const Bar&)> calculate;

    Script(double scale, double move, double cash = 0)
        : Script(scale, move, without_margin(cash), 5000) {}

    Script(double scale, double move, const Config& config, double point) {
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(move / scale);
        set_syminfo_metadata("pricescale", scale);
        set_syminfo_metadata("minmove", move);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_pointvalue(point);
    }
    void on_source_bar(const Bar& bar) override { calculate(*this, bar); }

    using PineStrategyHost::open_profit;
    using PineStrategyHost::open_trade_max_drawdown;
    using PineStrategyHost::open_trade_max_runup;
    using PineStrategyHost::round_to_mintick;
};

struct Prices {
    double open, high, low, close;
};

// The script calls at the close of a flat bar at `before`. `next` is the bar behind it.
void play(Script& host, double before, const Prices& next) {
    const Bar bars[] = {{before, before, before, before, 1, 60'000},
                        {next.open, next.high, next.low, next.close, 1, 120'000}};
    host.run(bars, 2, "1", "1");
    if (host.last_run_status() == 0 && host.last_error().empty()) return;
    std::cerr << "FAIL a run ended with status " << host.last_run_status() << ": "
              << host.last_error() << '\n';
    ++failures;
}

// Where the lot was opened and closed. None: it was not.
void traded(const std::string& what, const Script& host, double entry, double exit) {
    same(what + ", entry", host.report_trade_count() ? host.get_report_trade(0).entry_price : none, entry);
    same(what + ", exit", host.closed_trade_count() ? host.closed_trade(0).exit_price : none, exit);
}

std::string label(const char* kind, bool is_long, const Prices& bar) {
    return std::string(kind) + (is_long ? ", long, open " : ", short, open ") + std::to_string(bar.open);
}

// A market order trades at the opening.
void opening(double scale, double move, const Prices& bar, double price) {
    for (const bool is_long : {true, false}) {
        Script host(scale, move);
        host.calculate = [&](Script& s, const Bar&) {
            if (s.pine_bar_index() == 0) s.strategy_entry("lot", is_long, none, none, 1);
        };
        play(host, price, bar);
        traded(label("market order", is_long, bar), host, price, none);
    }
}

// Two orders wait at -1: a buy stop and a sell limit if the price rises to them, a buy limit
// and a sell stop if it falls.
void level(double move, double before, const Prices& bar, double price) {
    for (const bool is_long : {true, false}) {
        const bool stop = is_long == (before < -1);
        Script host(8, move);
        host.calculate = [&](Script& s, const Bar&) {
            if (s.pine_bar_index() != 0) return;
            s.strategy_entry("lot", is_long, stop ? none : -1, stop ? -1 : none, 1);
        };
        play(host, before, bar);
        traded(label("order at a level", is_long, bar), host, price, none);
    }
}

// The trail is under way from the lot's first moment, since its start lies far behind.
void trail(bool is_long, double offset, const Prices& bar, double entry, double exit) {
    Script host(8, 2);
    host.calculate = [&](Script& s, const Bar&) {
        if (s.pine_bar_index() != 0) return;
        s.strategy_entry("lot", is_long, none, none, 1);
        s.strategy_exit("out", "lot", none, none, none, offset, is_long ? -10 : 10);
    };
    play(host, entry, bar);
    traded(label("trail", is_long, bar), host, entry, exit);
}

// A contract bought at 101. The high and the close of 101.075 count on 101.25, the low of
// 100.85 on 101. A quarter of a point is worth 1,250.
void open_lot() {
    Script host(8, 2);
    double profit = none, best = none, worst = none;
    host.calculate = [&](Script& s, const Bar& bar) {
        if (s.pine_bar_index() == 0) {
            s.strategy_entry("lot", true, none, none, 1);
            return;
        }
        profit = s.open_profit(bar.close);
        best = s.open_trade_max_runup(0);
        worst = s.open_trade_max_drawdown(0);
    };
    play(host, 101, {101, 101.075, 100.85, 101.075});
    same("open profit", profit, 1250);
    same("largest gain so far", best, 1250);
    same("largest loss so far", worst, 0);
    if (host.report_trade_count() != 1) return same("rows in the report", host.report_trade_count(), 1);
    const auto row = host.get_report_trade(0);
    same("price of the open row", row.exit_price, 101.25);
    same("profit of the open row", row.pnl, 1250);
    same("largest gain of the open row", row.max_runup, 1250);
    same("largest loss of the open row", row.max_drawdown, 0);
}

// 500,000,000,000 buys 987,654 contracts at 101.25, where a close of 101.075 counts. A sale
// with a limit of 101.40 waits on 101.50, where it is 985,221.
void default_size() {
    for (const bool is_long : {true, false}) {
        Script host(8, 2, 5e11);
        double asked = none;
        host.calculate = [&](Script& s, const Bar& bar) {
            if (s.pine_bar_index() != 0) return;
            asked = s.default_entry_qty(bar.close);
            s.strategy_entry("lot", is_long, is_long ? none : 101.40);
        };
        play(host, 101.075, {101, 102, 101, 102});
        same("size asked for at the close", asked, 987'654);
        same(is_long ? "size of a market order" : "size of an order at a limit",
             host.report_trade_count() ? host.get_report_trade(0).qty : none, is_long ? 987'654 : 985'221);
    }
}

// At -1 a contract is worth -5,000.
void size_below_zero() {
    Script host(8, 1, 5e11);
    double asked = none;
    host.calculate = [&](Script& s, const Bar&) { asked = s.default_entry_qty(-0.9375); };
    play(host, 1, {1, 1, 1, 1});
    same("size asked for at a price below zero", asked, -100'000'000);
}

// 1,000,000,000 units at 0.001 take all the money, and the fee of 2,000 is missing. A call sells
// four times the units that the missing money covers. That is 8,000,000, and they go at the
// opening on 0. They lose 8,000, and their fee is 2,000. The 992,000,000 units left have cost
// 992,000 and 988,000 are left to cover them, so at every price 4,000 are missing. The low of
// -0.0075 counts on -0.008, where 4,000 cover 500,000 units.
void margin_call() {
    Config config;
    config.process_orders_on_close = true;
    config.initial_capital = 1'000'000;
    config.commission_type = static_cast<int>(pineforge::CommissionType::CASH_PER_ORDER);
    config.commission_value = 2'000;
    Script host(1000, 1, config, 1);
    host.calculate = [](Script& s, const Bar&) {
        if (s.pine_bar_index() == 0) s.strategy_entry("lot", true, none, none, 1e9);
    };
    play(host, 0.001, {0.0002, 0.0002, -0.0075, -0.0031});
    const struct {
        double units, price;
    } calls[] = {{8'000'000, 0}, {2'000'000, -0.008}};
    for (std::size_t i = 0; i < std::size(calls); ++i) {
        const auto name = "margin call " + std::to_string(i + 1);
        const bool sold = i < host.closed_trade_count();
        same(name + ", units", sold ? host.closed_trade(i).qty : none, calls[i].units);
        same(name + ", price", sold ? host.closed_trade(i).exit_price : none, calls[i].price);
    }
}

// `math.round_to_mintick` goes to the nearest tick at once, a half away from zero. -0.875 is -3.5
// ticks and 1.100 is 4.4.
void own_rounding() {
    const Script host(8, 2);
    same("rounded by the script, below zero", host.round_to_mintick(-0.875), -1);
    same("rounded by the script, above zero", host.round_to_mintick(1.100), 1);
}

struct Tape final : om::Host {
    std::vector<double> prices;

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const om::Fill& fill) override { prices.push_back(fill.price); }
};

// The price of a live bar is 1. An update brings a high of 1.100 and a low of 0.850. The high
// counts a tick above 1 and the low on it, so the high is the farther one and comes first.
void live_update() {
    Tape tape;
    om::Machine book{{1, 0.25, 0, 0, 0.125}};
    om::Run run(book, {}, tape);
    book.jump(1);
    book.start();
    book.place(book.quote({"buy", "buy"}, om::Side::Buy, 1, om::Price{}));
    run.prices({1, 1, 1}, {1, 1.100, 0.850});
    same("fills of a live update", double(tape.prices.size()), 1);
    if (!tape.prices.empty()) same("market order in a live update", tape.prices.front(), 1.25);
}
} // namespace

int main() {
    std::cerr.precision(17);
    // TradingView trades these bars so, on symbols with 8 units to a point and a least move
    // of 2. Every bar has been moved by whole ticks.
    opening(8, 2, {-0.925, -0.925, -1.375, -1.175}, -0.75);
    opening(8, 2, {-0.900, -0.700, -1.375, -0.700}, -0.75);
    opening(8, 2, {-0.950, -0.525, -1.175, -0.575}, -1);
    opening(8, 2, {-0.975, -0.250, -0.975, -0.500}, -1);
    opening(8, 2, {1.075, 1.800, 1.050, 1.800}, 1.25);
    opening(8, 2, {1.100, 1.600, 0.825, 1.100}, 1.25);
    opening(8, 2, {1.050, 1.350, 0.850, 1.350}, 1);
    // The high of -1.175 counts on -1.
    level(2, -1.5, {-1.400, -1.175, -2.625, -1.725}, -1);
    level(2, -1.5, {-1.175, -1.175, -2.100, -1.675}, -1);
    // The stop stands on 1.50, and the high of 1.350 counts there.
    trail(false, 1, {1.150, 1.350, 0.625, 0.625}, 1.25, 1.50);
    // The stop stands on 0.50, and the low of 0.600 counts on 0.75.
    trail(true, 3, {1.175, 1.425, 0.600, 0.600}, 1.25, none);
    // The lot's own price is still the best one when the low of 0.825 counts on 1.
    trail(true, 1, {1.100, 1.600, 0.825, 1.100}, 1.25, 1);
    // The stop stands on -1.25, and the low of -1.175 counts on -1.
    trail(true, 2, {-0.950, -0.525, -1.175, -0.575}, -1, none);
    // The low brings the stop to -1, and the close of -1.175 counts there.
    trail(false, 2, {-0.925, -0.925, -1.375, -1.175}, -0.75, -1);
    trail(true, 1, {-0.925, -0.725, -1.375, -0.725}, -0.75, -0.75);
    // TradingView counts these the same way. The prices here are our own.
    open_lot();
    default_size();
    margin_call();
    own_rounding();

    // Worked out from the same rule, without a TradingView reading. With 10 units to a tick
    // 102.347 goes to 102.35 and then up. With an odd number of units one rounding is enough.
    opening(100, 10, {102.347, 102.347, 102.347, 102.347}, 102.4);
    opening(100, 25, {100.12, 100.12, 100.12, 100.12}, 100);
    live_update();
    // -0.9375 is -7.5 units and goes to -8, -1.1875 is -9.5 and goes to -10. With ticks of 0.25
    // they count on -1 and -1.25.
    for (const double move : {1, 2}) opening(8, move, {-0.9375, -0.9375, -0.9375, -0.9375}, -1);
    level(1, -0.5, {-0.5, -0.5, -0.9375, -0.5}, -1);
    level(2, -1.5, {-1.400, -1.1875, -2.625, -1.725}, none);
    size_below_zero();

    if (failures) std::cerr << failures << " failures\n";
    return failures ? 1 : 0;
}
