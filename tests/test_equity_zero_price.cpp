// SPDX-License-Identifier: Apache-2.0
// At a price of exactly zero the largest drawdown of the account counts nothing of what is open:
// no look there counts, and a sale booked there counts with the closed money alone. Recorded on a
// chart that touches zero, with long positions; for a short one it follows from the rule. The
// prices here are made up. A trade's own largest loss does count the price of zero (recorded, too).
// A script reads it the same way: on the tick of zero strategy.equity has only the fees off that
// the open lots have paid (recorded), so its open part, strategy.openprofit, is 0.
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

// Two lots of one unit bought at 100, the first sold at the opening of the third bar if asked.
struct TwoLots final : source::PineStrategyHost {
    bool sells;
    // What the script reads at the close of the third bar.
    double profit = std::numeric_limits<double>::quiet_NaN(), equity = profit;

    explicit TwoLots(bool sell_one, double fee = 0) : sells(sell_one) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        config.margin_long = config.margin_short = 0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.pyramiding = 2;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }
    void on_source_bar(const Bar& now) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            strategy_entry("a", true);
            strategy_entry("b", true);
        }
        if (bar == 1 && sells) strategy_close("a");
        if (bar == 2) {
            profit = open_profit(now.close);
            equity = current_equity() + profit;
        }
        if (bar == 3) strategy_close_all();
    }
};

int failures = 0;

void expect(const char* name, const char* what, double got, double expected) {
    if (got == expected) return;
    std::cerr << "FAIL " << name << ", " << what << ": expected " << expected << ", got " << got << '\n';
    ++failures;
}

void play(const char* name, bool sell_one, const Bar& third, double drop, double rise, double lost) {
    TwoLots host(sell_one);
    const std::vector<Bar> bars = {{100, 100, 100, 100, 1, 60'000}, {100, 100, 100, 100, 1, 120'000}, third,
                                   {third.close, third.close, third.close, third.close, 1, 240'000},
                                   {third.close, third.close, third.close, third.close, 1, 300'000}};
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (host.last_run_status() || !host.last_error().empty() || host.closed_trade_count() != 2) {
        std::cerr << "FAIL " << name << ": expected two closed trades, got " << host.closed_trade_count()
                  << ": " << host.last_error() << "; NOT COMPARED\n";
        ++failures;
        return;
    }
    ReportC report{};
    host.fill_report(&report);
    const auto e = report.metrics.equity;
    host.free_report(&report);
    expect(name, "largest drawdown", e.max_equity_drawdown, drop);
    expect(name, "largest drawdown in percent", e.max_equity_drawdown_pct, drop / 1000 * 100);
    expect(name, "largest run-up", e.max_equity_runup, rise);
    expect(name, "the first trade's own drawdown", host.get_trade(0).max_drawdown, lost);
}

// Both lots are open at this close, and each has paid a fee of 3.
void read(const char* name, double close, double profit) {
    TwoLots host(false, 3);
    const std::vector<Bar> bars = {{100, 100, 100, 100, 1, 60'000}, {100, 100, 100, 100, 1, 120'000},
                                   {close, close, close, close, 1, 180'000}};
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (host.last_run_status() || !host.last_error().empty()) {
        std::cerr << "FAIL " << name << ": " << host.last_error() << "; NOT COMPARED\n";
        ++failures;
        return;
    }
    expect(name, "strategy.openprofit", host.profit, profit);
    expect(name, "strategy.equity", host.equity, 1000 - 2 * 3 + profit);
}
}  // namespace

int main() {
    // The bar opens at 90, falls to 0 and closes at 60. Both lots together have lost 80 there; at
    // the low it would be 200.
    play("held through a low of 0", false, {90, 90, 0, 60, 1, 180'000}, 80, 0, 100);
    // A low of 1 counts: 2 x 99 are lost there.
    play("held through a low of 1", false, {90, 90, 1, 60, 1, 180'000}, 198, 0, 99);
    // One lot is sold at the opening of 0. The 100 it has lost count, the 100 of the other one
    // don't. At 120 the other one has won 20 since.
    play("one of two sold at 0", true, {0, 120, 0, 120, 1, 180'000}, 100, 20, 100);
    // What a script reads. A close of 0.4 lies on the tick of 0. On either side of it all counts.
    read("a close of 0", 0, 0);
    read("a close of 0.4", 0.4, 0);
    read("a close of 1", 1, -198);
    read("a close of -1", -1, -202);
    return failures ? 1 : 0;
}
