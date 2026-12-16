/*
 * test_entry_bar_bracket_tie_slippage.cpp -- #1376: a strategy.exit placed in
 * the same run as its market entry, whose stop and limit legs are both
 * marketable at the entry bar's open.
 *
 * A long-only script with slippage enters at market on bar 0 and, in the same
 * run, places strategy.exit with stop = limit = P (bar 0's close). The entry
 * fills at bar 1's open plus the slippage. When bar 1 opens exactly at P, a
 * long stop at P (reached at a price <= P) and a long limit at P (reached at
 * a price >= P) are both marketable there, and only one of them can fill.
 * In that tie TradingView fills the stop, with the script's slippage, so the
 * exit and its comment are the stop leg's (measured on TradingView on both
 * sides with an owned script, 2026-12-06). A strategy.exit stop that fills on
 * its entry bar gets the script's slippage on TradingView, on both sides
 * (measured with owned scripts, 2026-12-06).
 *
 * The tie rows use two tick sizes and two slippages, so no expectation can
 * key on one tick or one slippage. The other rows pin the neighbouring cases
 * that already match: an open above P (only the limit is marketable), a
 * stop-only exit and a limit-only exit on the tie rows' bars, levels off the
 * tick grid that the engine's tick rounding does not tie, and levels apart.
 *
 * Unchanged in these modes; not measured: process_orders_on_close,
 * calc_on_order_fills, an intrabar feed, a working priced entry, an exit
 * placed on an earlier bar waiting for this entry.
 *
 * #1446 (rows T1-T3): the same-run strategy.exit holds a take-profit limit
 * and a trail whose trail_offset floors to zero ticks, and the entry's fill
 * reaches neither. When a later bar's open passes both the take-profit and
 * the trail's activation, TradingView fills the take-profit at that open,
 * unslipped. An open that passes the trail's activation alone fills the
 * trail at the open less the slippage, and an open that passes the
 * take-profit alone fills it at the open; both already match.
 */

#include <cmath>
#include <cstdio>
#include <limits>

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"
#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

static bool near(double a, double b, double tol = 1e-9) {
    return std::fabs(a - b) <= tol;
}

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// Long market entry on bar 0 and, in the same run, its strategy.exit with the
// given limit and stop (NaN leaves that leg out). Fixed quantity 1, no
// commission, no bar magnifier, calc_on_every_tick off.
class EntryBarBracketHost : public pineforge::source::PineStrategyHost {
public:
    double limit_, stop_;
    EntryBarBracketHost(double mintick, int slippage, double limit, double stop)
        : limit_(limit), stop_(stop) {
        initial_capital_ = 1'000'000;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        slippage_ = slippage;
        commission_value_ = 0;
        pyramiding_ = 1;
        syminfo_mintick_ = mintick;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("Long", true, kNaN, kNaN, 1.0, "enter");
            strategy_exit("LongX", "Long", /*limit=*/limit_, /*stop=*/stop_);
        }
    }
};

Bar mk(double o, double h, double l, double c, int64_t ts) {
    Bar b; b.open = o; b.high = h; b.low = l; b.close = c;
    b.volume = 1000.0; b.timestamp = ts; return b;
}

}  // namespace

// R1. #1376: when the stop and the limit of one strategy.exit are both
// marketable at the entry bar's open, TradingView fills the stop, with the
// script's slippage (measured on TradingView with an owned script, 2026-12-06).
// Mintick 1, slippage 2, P = 1400, stop = limit = 1400; bar 1 opens at 1400.
// Entry 1400 + 2 ticks = 1402; exit on the entry bar at 1400 - 2 ticks = 1398.
static void test_entry_bar_tie_whole_tick_fills_stop() {
    std::printf("test_entry_bar_tie_whole_tick_fills_stop\n");
    EntryBarBracketHost host(1.0, 2, /*limit=*/1400.0, /*stop=*/1400.0);
    Bar bars[3] = {
        mk(1398, 1401, 1397, 1400, 900'000),    // bar0: signal, closes at P
        mk(1400, 1405, 1400, 1403, 1'800'000),  // bar1: entry bar, opens at P
        mk(1403, 1404, 1402, 1403, 2'700'000),  // bar2: settle
    };
    host.run(bars, 3);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 1402.0));
    CHECK(host.get_trade(0).exit_bar_index == 1);
    CHECK(near(host.get_trade(0).exit_price, 1398.0));
}

// R2. #1376: when the stop and the limit of one strategy.exit are both
// marketable at the entry bar's open, TradingView fills the stop, with the
// script's slippage (measured on TradingView with an owned script, 2026-12-06).
// Mintick 0.25, slippage 3, P = 5012.50, stop = limit = 5012.50; bar 1 opens
// at P. Entry 5012.50 + 0.75 = 5013.25; exit 5012.50 - 0.75 = 5011.75.
static void test_entry_bar_tie_quarter_tick_fills_stop() {
    std::printf("test_entry_bar_tie_quarter_tick_fills_stop\n");
    EntryBarBracketHost host(0.25, 3, /*limit=*/5012.50, /*stop=*/5012.50);
    Bar bars[3] = {
        mk(5011.00, 5013.00, 5010.50, 5012.50, 900'000),    // bar0: signal
        mk(5012.50, 5015.00, 5012.50, 5014.00, 1'800'000),  // bar1: opens at P
        mk(5014.00, 5014.50, 5013.50, 5014.00, 2'700'000),  // bar2: settle
    };
    host.run(bars, 3);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 5013.25));
    CHECK(host.get_trade(0).exit_bar_index == 1);
    CHECK(near(host.get_trade(0).exit_price, 5011.75));
}

// K1. #1376: when the entry bar opens above the level of both legs, only the
// limit is marketable at the open, and TradingView fills it there, at the
// open, without slippage (measured on TradingView with an owned script,
// 2026-12-06).
// Mintick 1, slippage 2, P = 1505, stop = limit = 1505; bar 1 is 1510 flat.
// Entry 1510 + 2 ticks = 1512; exit on the entry bar at the open, 1510.
static void test_entry_bar_open_above_level_fills_limit() {
    std::printf("test_entry_bar_open_above_level_fills_limit\n");
    EntryBarBracketHost host(1.0, 2, /*limit=*/1505.0, /*stop=*/1505.0);
    Bar bars[3] = {
        mk(1503, 1506, 1502, 1505, 900'000),    // bar0: signal, closes at P
        mk(1510, 1510, 1510, 1510, 1'800'000),  // bar1: entry bar, opens above P
        mk(1510, 1511, 1509, 1510, 2'700'000),  // bar2: settle
    };
    host.run(bars, 3);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 1512.0));
    CHECK(host.get_trade(0).exit_bar_index == 1);
    CHECK(near(host.get_trade(0).exit_price, 1510.0));
}

// K2. The tie rows' first bars with a stop-only exit at 1400: the stop is
// marketable at the entry bar's open and fills there with the script's
// slippage, 1400 - 2 ticks = 1398. No TradingView side: scope guard; passes
// with and without the #1376 change.
static void test_entry_bar_stop_only_slips_at_open() {
    std::printf("test_entry_bar_stop_only_slips_at_open\n");
    EntryBarBracketHost host(1.0, 2, /*limit=*/kNaN, /*stop=*/1400.0);
    Bar bars[3] = {
        mk(1398, 1401, 1397, 1400, 900'000),    // bar0: signal, closes at 1400
        mk(1400, 1405, 1400, 1403, 1'800'000),  // bar1: entry bar, opens at 1400
        mk(1403, 1404, 1402, 1403, 2'700'000),  // bar2: settle
    };
    host.run(bars, 3);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 1402.0));
    CHECK(host.get_trade(0).exit_bar_index == 1);
    CHECK(near(host.get_trade(0).exit_price, 1398.0));
}

// K3. The tie rows' first bars with a limit-only exit at 1400: the limit is
// marketable at the entry bar's open and fills at 1400, never slipped. No
// TradingView side: scope guard; passes with and without the #1376 change.
static void test_entry_bar_limit_only_fills_at_level() {
    std::printf("test_entry_bar_limit_only_fills_at_level\n");
    EntryBarBracketHost host(1.0, 2, /*limit=*/1400.0, /*stop=*/kNaN);
    Bar bars[3] = {
        mk(1398, 1401, 1397, 1400, 900'000),    // bar0: signal, closes at 1400
        mk(1400, 1405, 1400, 1403, 1'800'000),  // bar1: entry bar, opens at 1400
        mk(1403, 1404, 1402, 1403, 2'700'000),  // bar2: settle
    };
    host.run(bars, 3);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 1402.0));
    CHECK(host.get_trade(0).exit_bar_index == 1);
    CHECK(near(host.get_trade(0).exit_price, 1400.0));
}

// R3. Levels off the tick grid: mintick 1, slippage 2, bar 0 closes at 1400,
// limit 1400.4 and stop 1400.2, bar 1 opens at 1400. The engine keeps both
// levels as given (neither is within 0.01 of a whole tick), then rounds the
// sell limit up to tick 1401 and the sell stop down to tick 1400. The open
// 1400 reaches the stop only, so after the engine's tick rounding this is
// not R1's tie: the stop fills alone at the open less 2 ticks, 1398. No
// TradingView side: scope guard; passes with and without the #1376 change.
static void test_entry_bar_off_grid_levels_fill_stop() {
    std::printf("test_entry_bar_off_grid_levels_fill_stop\n");
    EntryBarBracketHost host(1.0, 2, /*limit=*/1400.4, /*stop=*/1400.2);
    Bar bars[3] = {
        mk(1398, 1401, 1397, 1400, 900'000),    // bar0: signal, closes at 1400
        mk(1400, 1405, 1400, 1403, 1'800'000),  // bar1: entry bar, opens at 1400
        mk(1403, 1404, 1402, 1403, 2'700'000),  // bar2: settle
    };
    host.run(bars, 3);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 1402.0));
    CHECK(host.get_trade(0).exit_bar_index == 1);
    CHECK(near(host.get_trade(0).exit_price, 1398.0));
}

// K4. Levels apart: stop 1395 below the open and limit 1410 above it, bar 1
// 1400/1412/1390/1405. The open reaches neither leg. The open is nearer the
// low, so the bar moves to its low first and crosses the stop, which fills
// at its level less 2 ticks, 1393. No tie. No TradingView side: scope guard;
// passes with and without the #1376 change.
static void test_entry_bar_levels_apart_fill_stop_on_path() {
    std::printf("test_entry_bar_levels_apart_fill_stop_on_path\n");
    EntryBarBracketHost host(1.0, 2, /*limit=*/1410.0, /*stop=*/1395.0);
    Bar bars[3] = {
        mk(1398, 1401, 1397, 1400, 900'000),    // bar0: signal, closes at 1400
        mk(1400, 1412, 1390, 1405, 1'800'000),  // bar1: entry bar, low first
        mk(1405, 1406, 1404, 1405, 2'700'000),  // bar2: settle
    };
    host.run(bars, 3);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 1402.0));
    CHECK(host.get_trade(0).exit_bar_index == 1);
    CHECK(near(host.get_trade(0).exit_price, 1393.0));
}

namespace {

// R1's script with the entry priced: a buy limit at the given level, and the
// strategy.exit placed in the same run while that limit still works.
class PricedEntryBracketHost : public pineforge::source::PineStrategyHost {
public:
    double level_;
    PricedEntryBracketHost(double mintick, int slippage, double level) : level_(level) {
        initial_capital_ = 1'000'000;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        slippage_ = slippage;
        commission_value_ = 0;
        pyramiding_ = 1;
        syminfo_mintick_ = mintick;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("Long", true, /*limit=*/level_, kNaN, 1.0, "enter");
            strategy_exit("LongX", "Long", /*limit=*/level_, /*stop=*/level_);
        }
    }
};

}  // namespace

// E4. A working priced entry: R1's levels and bars, with the entry a buy limit
// at P = 1400 instead of a market order. Bar 1 opens at the limit, so the
// entry fills at the open, 1400, never slipped. Its exit legs wait for that
// fill; both are reached at 1400. Derived, not measured: the stop leg fills
// first, as it does behind a market entry, two ticks lower at 1398.
static void test_entry_bar_priced_entry_keeps_order() {
    std::printf("test_entry_bar_priced_entry_keeps_order\n");
    PricedEntryBracketHost host(1.0, 2, /*level=*/1400.0);
    Bar bars[3] = {
        mk(1398, 1401, 1397, 1400, 900'000),    // bar0: signal, closes at 1400
        mk(1400, 1405, 1400, 1403, 1'800'000),  // bar1: opens at the entry limit
        mk(1403, 1404, 1402, 1403, 2'700'000),  // bar2: settle
    };
    host.run(bars, 3);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 1400.0));
    CHECK(host.get_trade(0).exit_bar_index == 1);
    // Derived, not measured: a stop ranks before a limit at one print.
    CHECK(near(host.get_trade(0).exit_price, 1398.0));
}

namespace {

// Long market entry on bar 0 and, in the same run, its strategy.exit with a
// take-profit limit and a trail of trail_points ticks whose trail_offset
// floors to zero ticks; no stop. Mintick 1, slippage 2, fixed quantity 1, no
// commission.
class TrailBracketHost : public pineforge::source::PineStrategyHost {
public:
    double limit_, trail_points_, trail_offset_;
    TrailBracketHost(double limit, double trail_points, double trail_offset)
        : limit_(limit), trail_points_(trail_points), trail_offset_(trail_offset) {
        initial_capital_ = 1'000'000;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        slippage_ = 2;
        commission_value_ = 0;
        pyramiding_ = 1;
        syminfo_mintick_ = 1.0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("Long", true, kNaN, kNaN, 1.0, "enter");
            strategy_exit("LongX", "Long", /*limit=*/limit_, /*stop=*/kNaN,
                          /*trail_points=*/trail_points_, /*trail_offset=*/trail_offset_);
        }
    }
};

}  // namespace

// T1. #1446: at a later bar's open that passes both the take-profit and the
// zero-offset trail's activation, TradingView fills the take-profit at that
// open, unslipped. Take-profit 1006, trail_points 2, trail_offset 0.5 (zero
// ticks). Bar 1 opens at 1000: entry 1000 + 2 ticks = 1002, which reaches no
// level, and the trail activates 2 ticks above it, at 1004. Bar 1's high 1003
// reaches neither level. Bar 2 opens at 1010, past both: the take-profit
// fills at 1010. Before the #1446 change the trail filled there first, at the
// open less 2 ticks, 1008.
static void test_later_open_past_limit_and_trail_fills_limit() {
    std::printf("test_later_open_past_limit_and_trail_fills_limit\n");
    TrailBracketHost host(/*limit=*/1006.0, /*trail_points=*/2.0, /*trail_offset=*/0.5);
    Bar bars[4] = {
        mk(998, 1001, 997, 1000, 900'000),       // bar0: signal, closes at 1000
        mk(1000, 1003, 999, 1001, 1'800'000),    // bar1: entry bar, below both levels
        mk(1010, 1012, 1009, 1011, 2'700'000),   // bar2: opens past 1004 and 1006
        mk(1011, 1012, 1010, 1011, 3'600'000),   // bar3: settle
    };
    host.run(bars, 4);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 1002.0));
    CHECK(host.get_trade(0).exit_bar_index == 2);
    CHECK(near(host.get_trade(0).exit_price, 1010.0));
}

// T2. T1's bracket and first two bars; bar 2 opens at 1005, past the trail's
// activation 1004 and below the take-profit 1006. The trail alone fills at
// that open, at the open less 2 ticks, 1003, as on TradingView. Scope guard;
// passes with and without the #1446 change.
static void test_later_open_past_trail_only_fills_trail() {
    std::printf("test_later_open_past_trail_only_fills_trail\n");
    TrailBracketHost host(/*limit=*/1006.0, /*trail_points=*/2.0, /*trail_offset=*/0.5);
    Bar bars[4] = {
        mk(998, 1001, 997, 1000, 900'000),       // bar0: signal, closes at 1000
        mk(1000, 1003, 999, 1001, 1'800'000),    // bar1: entry bar, below both levels
        mk(1005, 1005, 1003, 1004, 2'700'000),   // bar2: opens past 1004 only
        mk(1004, 1005, 1003, 1004, 3'600'000),   // bar3: settle
    };
    host.run(bars, 4);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 1002.0));
    CHECK(host.get_trade(0).exit_bar_index == 2);
    CHECK(near(host.get_trade(0).exit_price, 1003.0));
}

// T3. The take-profit 1006 with trail_points 6, so the trail activates at
// 1008; bar 2 opens at 1007, past the take-profit only. The take-profit fills
// at that open, 1007, unslipped, as on TradingView. Scope guard; passes with
// and without the #1446 change.
static void test_later_open_past_limit_only_fills_limit() {
    std::printf("test_later_open_past_limit_only_fills_limit\n");
    TrailBracketHost host(/*limit=*/1006.0, /*trail_points=*/6.0, /*trail_offset=*/0.5);
    Bar bars[4] = {
        mk(998, 1001, 997, 1000, 900'000),       // bar0: signal, closes at 1000
        mk(1000, 1003, 999, 1001, 1'800'000),    // bar1: entry bar, below both levels
        mk(1007, 1007, 1005, 1006, 2'700'000),   // bar2: opens past 1006 only
        mk(1006, 1007, 1005, 1006, 3'600'000),   // bar3: settle
    };
    host.run(bars, 4);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() < 1) return;
    CHECK(host.get_trade(0).entry_bar_index == 1);
    CHECK(near(host.get_trade(0).entry_price, 1002.0));
    CHECK(host.get_trade(0).exit_bar_index == 2);
    CHECK(near(host.get_trade(0).exit_price, 1007.0));
}

int main() {
    test_entry_bar_tie_whole_tick_fills_stop();
    test_entry_bar_tie_quarter_tick_fills_stop();
    test_entry_bar_open_above_level_fills_limit();
    test_entry_bar_stop_only_slips_at_open();
    test_entry_bar_limit_only_fills_at_level();
    test_entry_bar_off_grid_levels_fill_stop();
    test_entry_bar_levels_apart_fill_stop_on_path();
    test_entry_bar_priced_entry_keeps_order();
    test_later_open_past_limit_and_trail_fills_limit();
    test_later_open_past_trail_only_fills_trail();
    test_later_open_past_limit_only_fills_limit();
    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
