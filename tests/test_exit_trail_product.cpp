// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();

struct Script final : source::PineStrategyHost {
    Script(double points, double limit) : points_(points), limit_(limit) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        configure_pine_strategy(config);
        set_syminfo_mintick(10);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("E", true, na, na, 1);
            strategy_exit("X", "E", limit_, na, points_, 0);
        }
        if (pine_bar_index() == 1 && std::isnan(limit_) && live_position_size() > 0)
            strategy_order("CLEAN", false, 1);
    }

    double points_, limit_;
};

bool check(double points, double entry, const char* exit_id, int exit_bar, double exit_price,
           double limit = na) {
    const Bar bars[] = {
        {entry, entry, entry, entry, 1, 60000},
        {entry, entry, entry, entry, 1, 120000},
        {44600, 44600, 44600, 44600, 1, 180000},
    };
    Script script(points, limit);
    script.run(bars, 3, "1", "1", false);
    if (script.last_run_status() != 0 || !script.last_error().empty()
        || script.script_bars_processed() != 3 || script.report_trade_count() != 1) {
        std::cerr << "Rule 12a " << points << " limit " << limit << " NOT COMPARED: status "
                  << script.last_run_status() << "/0 error '" << script.last_error()
                  << "'/'' bars " << script.script_bars_processed() << "/3 trades "
                  << script.report_trade_count() << "/1\n";
        return false;
    }
    const auto trade = script.get_report_trade(0);
    if (trade.entry_id == "E" && trade.is_long && trade.qty == 1
        && trade.entry_bar_index == 1 && trade.entry_price == entry
        && trade.exit_id == exit_id && trade.exit_bar_index == exit_bar
        && trade.exit_price == exit_price && !trade.open_at_end
        && script.live_position_size() == 0)
        return true;
    std::cerr << "Rule 12a " << points << " limit " << limit << " FAIL: long " << trade.is_long
              << "/1 units " << trade.qty << "/1 entry " << trade.entry_id << "/E bar "
              << trade.entry_bar_index << "/1 price " << trade.entry_price << '/' << entry
              << " exit " << trade.exit_id << '/' << exit_id << " bar " << trade.exit_bar_index
              << '/' << exit_bar << " price " << trade.exit_price << '/' << exit_price
              << " open " << trade.open_at_end << "/0 position " << script.live_position_size()
              << "/0\n";
    return false;
}
} // namespace

int main() {
    // docs/order-machine.md: derived from rule 12a. The product is finite, but
    // the rising start's count is below INT64_MIN. The grid cuts it there,
    // then steps down once, wrapping to INT64_MAX. No print arms X (rule 12b).
    // expectation corrected: X/1/44570 -> CLEAN/2/44600, because the market
    // order at bar 1's close fills at the next open (rules 3a and 13).
    bool ok = check(-1.797603250205573e307, 44570, "CLEAN", 2, 44600);
    // Rule 12a omits the overflowing distance, leaving the same cleanup fill.
    ok &= check(-1.797783019519059e307, 44560, "CLEAN", 2, 44600);
    // Rules 9 and 13: X's limit still works and fills at the bar 2 open.
    ok &= check(-1.797783019519059e307, 44560, "X", 2, 44600, 44600);
    return ok ? 0 : 1;
}
