// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <exception>
#include <iomanip>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Grid {
    double tick, edge, below, above;
};

struct Script final : source::PineStrategyHost {
    using Orders = void (*)(Script&, int);
    Orders script;

    Script(Orders calls, Grid grid, int slippage, int through) : script(calls) {
        source::PineStrategyConfig config;
        config.slippage = slippage;
        config.backtest_fill_limits_assumption = through;
        configure_pine_strategy(config);
        set_syminfo_mintick(grid.tick);
        const double bands[] = {grid.below, grid.above};
        set_price_tick_table(&grid.edge, bands, 1);
    }

    void on_source_bar(const Bar&) override { script(*this, pine_bar_index()); }
};

struct Prices {
    double open, high, low, close;
};

struct Fill {
    int bar;
    double price;
};

int check(const char* name, std::initializer_list<Prices> bars, Script::Orders calls,
          Fill entry, Fill exit, Grid grid = {5, 1000, 1, 5}, int slippage = 0, int through = 0) {
    try {
        Script host(calls, grid, slippage, through);
        std::vector<Bar> chart;
        std::int64_t timestamp = 1704067200000LL;
        for (const auto& bar : bars) {
            chart.push_back({bar.open, bar.high, bar.low, bar.close, 1000, timestamp});
            timestamp += 900000;
        }
        host.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false);
        if (host.last_run_status() != 0 || !host.last_error().empty()) {
            std::cerr << "FAIL " << name << ": expected status 0, got " << host.last_run_status()
                      << ' ' << host.last_error() << "; fills NOT COMPARED\n";
            return 1;
        }
        if (host.closed_trade_count() != 1 || host.live_position_size() != 0) {
            std::cerr << "FAIL " << name << ": expected one closed trade and no position, got "
                      << host.closed_trade_count() << " and " << host.live_position_size()
                      << "; fills NOT COMPARED\n";
            return 1;
        }
        const auto trade = host.get_trade(0);
        if (trade.entry_bar_index == entry.bar && trade.entry_price == entry.price
            && trade.exit_bar_index == exit.bar && trade.exit_price == exit.price) return 0;
        std::cerr << "FAIL " << name << ": expected " << entry.bar << '@' << entry.price
                  << " to " << exit.bar << '@' << exit.price << ", got "
                  << trade.entry_bar_index << '@' << trade.entry_price << " to "
                  << trade.exit_bar_index << '@' << trade.exit_price << '\n';
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << name << ": expected a completed run, got " << e.what()
                  << "; fills NOT COMPARED\n";
    }
    return 1;
}

void round_trip(Script& host, int bar) {
    if (bar == 0) host.strategy_entry("in", true);
    if (bar == 1) host.strategy_close_all();
}

// Derived from the recorded rule (one declared tick per run), not measured.
// A short at 100 with 103 in capital and full margin reaches its limit
// at 101.5. Round up to 102. Both closes mark at 99.
int open_position(double close) {
    struct Short final : source::PineStrategyHost {
        double profit = none, liquidation = none;
        double lot_profit_at_close = none;
        double first_tick = none, second_tick = none, mark = none, rounded = none;

        void on_source_bar(const Bar& bar) override {
            if (pine_bar_index() == 0) {
                first_tick = syminfo_mintick_;
                strategy_entry("in", false);
            }
            if (pine_bar_index() == 1) {
                second_tick = syminfo_mintick_;
                mark = script_mark_price(bar.close);
                rounded = round_to_mintick(bar.close);
                profit = open_profit(bar.close);
                lot_profit_at_close = open_trade_profit(0);
                liquidation = margin_liquidation_price();
            }
        }
    } host;
    source::PineStrategyConfig config;
    config.initial_capital = 103;
    host.configure_pine_strategy(config);
    SymInfo symbol;
    symbol.mintick = 1;
    symbol.tick_table = {{100}, {0.5, 5}};
    const Bar chart[] = {
        {99, 99, 99, 99, 1000, 1704067200000LL},
        {100, 100, 98, close, 1000, 1704068100000LL},
    };
    host.run(chart, 2, "15", "15", InputsMap{}, symbol);
    if (host.last_run_status() != 0 || !host.last_error().empty()
        || host.live_position_size() != -1 || host.report_trade_count() != 1) {
        std::cerr << "NOT COMPARED open position: expected status 0, no error, position -1 "
                     "and one report row; got " << host.last_run_status() << " '"
                  << host.last_error() << "' " << host.live_position_size() << ' '
                  << host.report_trade_count() << '\n';
        return 1;
    }
    const auto& table = host.price_tick_table();
    if (table.tick_at(99) != 0.5 || table.tick_at(100) != 5 || host.first_tick != 1
        || host.second_tick != 1 || host.mark != 99 || host.rounded != 99) {
        std::cerr << "FAIL Pine: expected bands 0.5/5, script ticks 1/1, script mark 99 "
                     "and rounded close 99; got " << table.tick_at(99) << '/'
                  << table.tick_at(100) << ' ' << host.first_tick << '/' << host.second_tick
                  << ' ' << host.mark << ' ' << host.rounded << '\n';
        return 1;
    }
    // Derived from rule 1 (machine play); no TradingView reading
    if (host.lot_profit_at_close != 1) {
        std::cerr << "FAIL expected open lot profit 1, got " << host.lot_profit_at_close << '\n';
        return 1;
    }
    const auto row = host.get_report_trade(0);
    if (host.profit == 1 && host.liquidation == 102 && row.open_at_end
        && row.entry_price == 100 && row.exit_price == 99 && row.pnl == 1) return 0;
    std::cerr << std::setprecision(17) << "FAIL open position at " << close
              << ": expected profit 1, liquidation 102, open row 100 to 99 with profit 1; got "
              << host.profit << ' ' << host.liquidation << ' '
              << row.open_at_end << ' ' << row.entry_price << ' ' << row.exit_price << ' '
              << row.pnl << '\n';
    return 1;
}

int liquidation_ticks() {
    struct Row {
        const char* name;
        double capital, first, second, fee, cut, position, level, raw;
        double tick = 1, long_margin = 50;
    };
    struct Probe final : source::PineStrategyHost {
        const Row& row;
        double level = 0, raw = 0;

        explicit Probe(const Row& r) : row(r) {}
        void on_source_bar(const Bar&) override {
            const bool buy = row.position > 0;
            if (pine_bar_index() == 0) {
                strategy_order("A", buy, row.first);
                if (row.second) strategy_order("B", buy, row.second);
            }
            if (pine_bar_index() == 1 && row.cut) strategy_order("cut", !buy, row.cut);
            if (pine_bar_index() == 2) {
                level = margin_liquidation_price();
                raw = native_liquidation_price().value_or(none);
            }
        }
    };
    // Rules 17 and 21: L is the raw equality level. The script needs equity < margin.
    // expectation corrected: 5 -> 4, 15 -> 16 and 6 -> 5, because equality funds the book.
    const Row rows[] = {
        // 2.25 + (L - 10) * 0.3 = 0.15 L gives 5. At 4: 0.45 < 0.6.
        {"long", 2.25, 0.1, 0.2, 0, 0, 0.3, 4, 5},
        // 18 + (10 - L) * 0.9 = 0.9 L gives 15. At 16: 12.6 < 14.4.
        {"short", 18, 0.3, 0.6, 0, 0, -0.9, 16, 15},
        // One lot: (3 - 2.25) / 0.15 = 5. At 4: 0.45 < 0.6.
        {"one lot", 2.25, 0.3, 0, 0, 0, 0.3, 4, 5},
        // Two halves: (10 - 7.5) / 0.5 = 5. At 4: 1.5 < 2.
        {"exact sum", 7.5, 0.5, 0.5, 0, 0, 1, 4, 5},
        // Two fees: (10 - (7.5 - 2 * 0.25)) / 0.5 = 6. At 5: 2 < 2.5.
        {"fees", 7.5, 0.5, 0.5, 0.25, 0, 1, 5, 6},
        // Cut A at cost: 0.8 left, (8 - 6) / 0.4 = 5. At 4: 1.2 < 1.6.
        {"first lot cut", 6, 0.5, 0.5, 0, 0.2, 0.8, 4, 5},
        // (10 - 7.375) / 0.5 = 5.25. At 6: 3.375 > 3; at 5: 2.375 < 2.5.
        {"long between", 7.375, 1, 0, 0, 0, 1, 5, 5.25},
        // (10 + 20.5) / 2 = 15.25. At 15: 15.5 > 15; at 16: 14.5 < 16.
        {"short between", 20.5, 1, 0, 0, 0, -1, 16, 15.25},
        // (10 - 11.25) / 0.5 = -2.5. At -2: -0.75 > -1; at -3: -1.75 < -1.5.
        {"negative between", 11.25, 1, 0, 0, 0, 1, -3, -2.5},
        // (10 - 11) / 0.5 = -2. At -2: -1 = -1; at -3: -2 < -1.5.
        {"negative on tick", 11, 1, 0, 0, 0, 1, -3, -2},
        // Full margin: 11 + (P - 10) = P + 1 always exceeds P. No level.
        {"full margin", 11, 1, 0, 0, 0, 1, none, none, 1, 100},
        // (10 - 7.825) / 0.5 = 4.35. Tick 435 covers 2.175; at 434: 2.165 < 2.17.
        // The old floor also gives 434 because 4.35 / 0.01 = 434.99999999999994.
        {"cents", 7.825, 1, 0, 0, 0, 1, 434 * 0.01, 4.35, 0.01},
    };
    const Bar bars[] = {{10, 10, 10, 10, 1, 0}, {10, 10, 10, 10, 1, 60000},
                        {10, 10, 10, 10, 1, 120000}};
    SymInfo symbol;
    symbol.qty_step = 0.1;
    const auto matches = [](double value, double expected) {
        return std::isnan(expected) ? std::isnan(value) : value == expected;
    };
    int failed = 0;
    for (const auto& row : rows) {
        symbol.mintick = row.tick;
        Probe host(row);
        source::PineStrategyConfig config;
        config.initial_capital = row.capital;
        config.margin_long = row.long_margin;
        // The cut sale must also fit the sell side's rate (rule 19).
        config.margin_short = row.position > 0 ? 50 : 100;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = row.fee;
        host.configure_pine_strategy(config);
        host.run(bars, 3, "1", "1", InputsMap{}, symbol);
        const auto held = host.physical_position();
        const auto lots = row.second ? 2U : 1U;
        if (host.last_run_status() != 0 || !host.last_error().empty()
            || held.signed_units != row.position || held.lot_count != lots) {
            std::cerr << "NOT COMPARED " << row.name << ": expected status 0, position "
                      << row.position << " in " << lots << " lots; got " << host.last_run_status()
                      << ' ' << host.last_error() << ' ' << held.signed_units << " in "
                      << held.lot_count << " lots\n";
            ++failed;
        } else if (!matches(host.level, row.level) || !matches(host.raw, row.raw)) {
            std::cerr << std::setprecision(17) << "FAIL " << row.name << ": expected script "
                      << row.level << " and raw " << row.raw << ", got script " << host.level
                      << " and raw " << host.raw << '\n';
            ++failed;
        }
    }
    return failed;
}

int quantity_step_per_run() {
    struct Long final : source::PineStrategyHost {
        void on_source_bar(const Bar&) override {
            if (pine_bar_index() == 0) strategy_entry("in", true, none, none, 1.625);
        }
    } host;
    const Bar bars[] = {{10, 11, 9, 10, 1, 0}, {10, 11, 9, 10, 1, 60000}};
    const auto check_run = [&](double step, double expected) {
        SymInfo info;
        info.qty_step = step;
        host.run(bars, 2, "1", "1", InputsMap{}, info);
        if (host.last_run_status() != 0 || !host.last_error().empty()) {
            std::cerr << "NOT COMPARED expected completed run, got " << host.last_run_status()
                      << ' ' << host.last_error() << '\n';
            return 1;
        }
        if (host.live_position_size() == expected) return 0;
        std::cerr << "FAIL expected size " << expected << ", got " << host.live_position_size() << '\n';
        return 1;
    };
    host.set_syminfo_metadata("qty_step", 0.25);
    // Derived from rule 18 (machine play); no TradingView reading
    // The input specifies whole units, then the handle supplies quarters.
    return check_run(1, 1) || check_run(0, 1.5);
}
} // namespace

int main() {
    int failed = open_position(98.5);
    failed += liquidation_ticks();
    failed += quantity_step_per_run();
    // Rule 1: a close just below the tick still marks the short at 99.
    failed += open_position(98.99999995);
    // The buy limit rounds down and the sell limit rounds up.
    // Both use the declared tick across the table boundary.
    failed += check("outward limits",
        {{998, 999, 997, 998}, {998, 999, 989, 994}, {994, 1007, 993, 1003}},
        [](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("in", true, 994);
            if (bar == 1) s.strategy_exit("out", "in", 1001, none);
        }, {1, 990}, {2, 1005});

    // Issue 1189: the open above 100 rounds to 103. A two-tick
    // profit order trades at 105, two points above that entry.
    failed += check("declared tick across 100",
        {{99, 99, 99, 99}, {102.75, 103, 102, 103}, {103, 106, 103, 106}},
        [](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("in", true);
            if (bar == 1) s.strategy_exit("out", "in", none, none, none, none,
                                          none, 100, {}, none, {}, 2);
        }, {1, 103}, {2, 105}, {1, 100, 0.5, 5});

    // The declared tick applies even when the open is in the finer band.
    failed += check("market opens",
        {{1002, 1003, 998, 999}, {993, 997, 991, 994}, {998, 999, 996, 997}},
        round_trip, {1, 995}, {2, 1000});

    // An open past a limit or stop trades at the rounded open.
    failed += check("passed at open",
        {{1008, 1009, 1007, 1008}, {993, 996, 992, 994}, {983, 988, 981, 984}},
        [](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("in", true, 1001);
            if (bar == 1) s.strategy_exit("out", "in", none, 991);
        }, {1, 995}, {2, 985});

    // Three ticks of slip put the entry at 1010. Profit is two ticks
    // above the entry and needs two more to trade. Only the last high
    // rounds to the required 1030.
    failed += check("slippage and limit penetration",
        {{997, 998, 996, 997}, {993, 996, 992, 994},
         {1002, 1026, 999, 1024}, {1024, 1029, 1023, 1028}},
        [](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("in", true);
            if (bar == 1) s.strategy_exit("out", "in", none, none, none, none,
                                          none, 100, {}, none, {}, 2);
        }, {1, 1010}, {3, 1020}, {5, 1000, 1, 5}, 3, 2);

    // The declared tick stays at 0.05 above 100, so a three-tick loss
    // closes the short at 100.25.
    failed += check("short loss in ticks",
        {{100.2, 100.3, 100.1, 100.2}, {100.1, 100.2, 100.0, 100.1},
         {100.1, 100.3, 100.0, 100.2}},
        [](Script& s, int bar) {
            if (bar == 0) s.strategy_order("in", false, 1);
            if (bar == 1) s.strategy_exit("out", "in", none, none, none, none,
                                          none, 100, {}, none, {}, none, 3);
        }, {1, 2002 * 0.05}, {2, 2005 * 0.05}, {0.05, 100, 0.05, 0.1});

    // The trail keeps the chart high. Subtracting one tick gives
    // 1009 - 5 = 1004, hence a stop at 1000. Rounding the high first
    // would give 1005 and exit a bar early.
    failed += check("raw trailing high",
        {{992, 994, 991, 993}, {993, 996, 992, 994},
         {996, 1009, 994, 1004}, {1004, 1006, 998, 999}},
        [](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("in", true);
            if (bar == 1) s.strategy_exit("out", "in", none, none, 1, 1);
        }, {1, 995}, {3, 1000});

    // A halt at the trail's start uses the tick.
    // The open is short of 1000 but already on its tick.
    failed += check("trail start at the open",
        {{992, 994, 991, 993}, {993, 996, 992, 994}, {998, 999, 993, 994}},
        [](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("in", true);
            if (bar == 1) s.strategy_exit("out", "in", none, none, none, 1, 999);
        }, {1, 995}, {2, 995});

    // The high reaches the buy stop only on the tick.
    // The sell stop needs the low rounded to its tick.
    failed += check("rounded extremes",
        {{993, 994, 991, 993}, {994, 998, 992, 998}, {998, 999, 991, 993}},
        [](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("in", true, none, 996);
            if (bar == 1) s.strategy_exit("out", "in", none, 994);
        }, {1, 1000}, {2, 990});

    // The entry quotient is just below the tie. The exit at
    // 14.125 / 0.01 is an exact tie and rounds up to 14.13.
    failed += check("divide before rounding",
        {{13.91, 13.92, 13.90, 13.91}, {13.915, 13.92, 13.91, 13.92},
         {14.125, 14.14, 14.11, 14.12}},
        round_trip, {1, 13.91}, {2, 1413 * 0.01}, {0.01, 14, 0.01, 0.05});
    return failed ? 1 : 0;
}
