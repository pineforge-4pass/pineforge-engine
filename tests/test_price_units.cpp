// SPDX-License-Identifier: Apache-2.0
// Target: the last bit of a script's prices where a tick is several units of the chart. TradingView
// reads a price as its number of units times one unit (docs/order-machine.md, "Prices on ticks"):
// 100.05 on ticks of 0.05 is 10,005 times 0.01.
//
// Red before: it was the number of ticks times the tick. 2,001 times 0.05 is the next number above,
// and a trade's profit, its run-up and its drawdown followed it.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using pineforge::Bar;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

void same(const std::string& what, double got, double expected) {
    if (got == expected) return;
    std::cerr << "FAIL " << what << ": expected " << expected << ", got " << got << '\n';
    ++failures;
}

// So many units of 0.01, five to a tick. A price that comes out alike from its ticks would prove
// nothing.
double price(double units) {
    const double written = units * 0.01;
    if (written == units / 5 * 0.05) {
        std::cerr << "FAIL " << written << " is the same number both ways\n";
        ++failures;
    }
    return written;
}

struct Script final : pineforge::source::PineStrategyHost {
    std::function<void(Script&)> calculate;

    // Without its units a symbol has the tick alone.
    explicit Script(int slippage = 0, bool units = true) {
        attach_pine_execution_adapter();
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.margin_long = config.margin_short = 0;
        config.slippage = slippage;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(0.05);
        if (units) {
            set_syminfo_metadata("pricescale", 100);
            set_syminfo_metadata("minmove", 5);
        }
        set_syminfo_metadata("qty_step", 0.00000001);
    }
    void on_source_bar(const Bar&) override { calculate(*this); }

    using PineStrategyHost::open_profit;
    using PineStrategyHost::open_trade_max_drawdown;
    using PineStrategyHost::open_trade_max_runup;
};

struct Prices {
    double open, high, low, close;

    // From one price to another without a turn.
    static Prices way(double from, double to) {
        return {from, std::fmax(from, to), std::fmin(from, to), to};
    }
    static Prices flat(double price) { return way(price, price); }
};

// The script calls at the close of each bar.
void play(Script& host, const std::vector<Prices>& rows) {
    std::vector<Bar> bars;
    for (const auto& row : rows)
        bars.push_back({row.open, row.high, row.low, row.close, 1,
                        static_cast<std::int64_t>(bars.size() + 1) * 60'000});
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (host.last_run_status() == 0 && host.last_error().empty()) return;
    std::cerr << "FAIL a run ended with status " << host.last_run_status() << ": "
              << host.last_error() << '\n';
    ++failures;
}

// One trade of one unit has ended.
void traded(const std::string& what, const Script& host, double entry, double exit) {
    same(what + ", trades", static_cast<double>(host.closed_trade_count()), 1);
    if (host.closed_trade_count() != 1) return;
    const auto row = host.closed_trade(0);
    same(what + ", entry", row.entry_price, entry);
    same(what + ", exit", row.exit_price, exit);
    same(what + ", profit", row.pnl, row.is_long ? exit - entry : entry - exit);
}

std::string label(const char* kind, bool is_long) { return std::string(kind) + (is_long ? ", long" : ", short"); }

// In at the opening of the second bar, out at that of the third.
void market_orders(bool is_long, int slippage, double in, double entry, double out, double exit) {
    Script host(slippage);
    host.calculate = [&](Script& s) {
        if (s.pine_bar_index() == 0) s.strategy_entry("lot", is_long, none, none, 1);
        if (s.pine_bar_index() == 1) s.strategy_close("lot");
    };
    play(host, {Prices::flat(100), Prices::flat(in), Prices::flat(out)});
    traded(label(slippage ? "market orders with slippage" : "market orders", is_long), host, entry, exit);
}

// The price comes to a level where the lot opens and then exactly to one where it closes. With the
// price a buy is a stop and against it a limit.
void levels(bool is_long, bool rises, bool rises_again) {
    const double in = rises ? 100.30 : 99.80, out = rises_again ? 100.55 : 99.55;
    Script host;
    host.calculate = [&](Script& s) {
        if (s.pine_bar_index() != 0) return;
        const bool stop = is_long == rises, limit = is_long == rises_again;
        s.strategy_entry("lot", is_long, stop ? none : in, stop ? in : none, 1);
        s.strategy_exit("out", "lot", limit ? out : none, limit ? none : out);
    };
    play(host, {Prices::flat(100), Prices::way(100, in), Prices::way(in, out)});
    traded(label("levels", is_long), host, price(rises ? 10'030 : 9'980), price(rises_again ? 10'055 : 9'955));
}

// The exit's level lies five ticks from the entry's price, so its count must not follow the last bit.
void distances(bool is_long, bool rises) {
    Script host;
    host.calculate = [&](Script& s) {
        if (s.pine_bar_index() != 0) return;
        const bool gains = is_long == rises;
        s.strategy_entry("lot", is_long, none, none, 1);
        s.strategy_exit("out", "lot", none, none, none, none, none, none, {}, none, {},
                        gains ? 5 : none, gains ? none : 5);
    };
    play(host, {Prices::flat(100), Prices::flat(100.05), Prices::way(100.05, rises ? 100.30 : 99.80)});
    traded(label("distances", is_long), host, price(10'005), price(rises ? 10'030 : 9'980));
}

// A limit that an opening has passed takes the price of the opening.
void passed_limit(bool is_long) {
    Script host;
    host.calculate = [&](Script& s) {
        if (s.pine_bar_index() != 0) return;
        s.strategy_entry("lot", is_long, none, none, 1);
        s.strategy_exit("out", "lot", is_long ? 100.10 : 100, none);
    };
    play(host, {Prices::flat(100), Prices::flat(100.05), Prices::flat(is_long ? 100.28 : 99.78)});
    traded(label("passed limit", is_long), host, price(10'005), price(is_long ? 10'030 : 9'980));
}

// The lot opens at 100.05 and sees 100 and 100.10. On each side lie 1.0000000005 for its units, a
// half in the eleventh digit, and the last bits of the two prices decide it. The way up is a little
// longer than a tick and the way down a little shorter.
void open_lot(bool is_long) {
    Script host;
    double same_price = none, higher = none, best = none, worst = none;
    host.calculate = [&](Script& s) {
        if (s.pine_bar_index() == 0) s.strategy_entry("lot", is_long, none, none, 20.00000001);
        if (s.pine_bar_index() != 1) return;
        same_price = s.open_profit(100.05);
        higher = s.open_profit(100.40);
        best = s.open_trade_max_runup(0);
        worst = s.open_trade_max_drawdown(0);
        s.strategy_close("lot");
    };
    play(host, {Prices::flat(100), {100.05, 100.10, 100, 100.05}, Prices::flat(100.05)});
    const auto what = label("open lot", is_long);
    same(what + ", profit at its own price", same_price, 0);
    const double up = 1.000000001, down = 1;
    same(what + ", largest gain", best, is_long ? up : down);
    same(what + ", largest loss", worst, is_long ? down : up);
    // Written with 100.40 as the chart has it, which is the same number both ways.
    const double way = 10'040 * 0.01 - price(10'005);
    same(what + ", profit", higher, (is_long ? way : -way) * 20.00000001);
    if (host.closed_trade_count() != 1) return same(what + ", trades", double(host.closed_trade_count()), 1);
    const auto row = host.closed_trade(0);
    same(what + ", largest gain of the closed trade", row.max_runup, is_long ? up : down);
    same(what + ", largest loss of the closed trade", row.max_drawdown, is_long ? down : up);
}

// A run that isn't told the units counts in ticks as before.
void tick_alone() {
    Script host(0, false);
    host.calculate = [&](Script& s) {
        if (s.pine_bar_index() == 0) s.strategy_entry("lot", true, none, none, 1);
        if (s.pine_bar_index() == 1) s.strategy_close("lot");
    };
    play(host, {Prices::flat(100), Prices::flat(100.05), Prices::flat(100.30)});
    traded("a symbol without units", host, 2'001 * 0.05, 2'006 * 0.05);
}
} // namespace

int main() {
    std::cerr.precision(17);
    for (const bool is_long : {true, false}) {
        // 100.03 counts on 100.05, 100.28 on 100.30 and 100.38 on 100.40.
        market_orders(is_long, 0, 100.03, price(10'005), 100.28, price(10'030));
        market_orders(is_long, 0, 100.03, price(10'005), 100.38, 10'040 * 0.01);
        market_orders(is_long, 1, is_long ? 100 : 100.10, price(10'005),
                      is_long ? 100.35 : 100.25, price(10'030));
        for (const bool rises : {true, false}) {
            for (const bool again : {true, false}) levels(is_long, rises, again);
            distances(is_long, rises);
        }
        passed_limit(is_long);
        open_lot(is_long);
    }
    tick_alone();

    if (failures) std::cerr << failures << " failures\n";
    return failures ? 1 : 0;
}
