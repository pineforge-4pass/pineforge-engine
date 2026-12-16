// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();

struct Script final : source::PineStrategyHost {
    Script() {
        attach_pine_execution_adapter();
        configure_pine_strategy({});
        set_syminfo_mintick(2);
    }

    void exit_for_other_entry() {
        // Neither the order for X nor the lot it opens lets this exit wait.
        // Converting the offset to price would overflow at the declared tick.
        strategy_exit("Other guard", "Y", na, na, 1, std::numeric_limits<double>::max());
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            // Rule 9: no order yet. Even the profit needs no conversion.
            strategy_exit("Guard", "", na, 90, na, na, na, 100, {}, na, {},
                          std::numeric_limits<double>::max());
            strategy_entry("X", true, na, na, 3);
            exit_for_other_entry();
        }
        if (pine_bar_index() == 1) {
            held_after_crossing = live_position_size();
            exit_for_other_entry();
            strategy_order("CLEAN", false, 3);
        }
    }

    double held_after_crossing = na;
};
} // namespace

int main() {
    // The low crosses the early stop after the entry fills.
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 60000},
        {100, 100,  80, 100, 1, 120000},
        {100, 100, 100, 100, 1, 180000},
    };
    Script script;
    script.run(bars, 3, "1", "1", false);
    if (script.last_run_status() != 0 || !script.last_error().empty()
        || script.script_bars_processed() != 3 || script.report_trade_count() != 1) {
        std::cerr << "Rule 9 NOT COMPARED: status " << script.last_run_status()
                  << "/0 error '" << script.last_error() << "'/'' bars "
                  << script.script_bars_processed() << "/3 trades "
                  << script.report_trade_count() << "/1\n";
        return 1;
    }
    const auto trade = script.get_report_trade(0);
    if (script.held_after_crossing != 3 || !trade.is_long || trade.qty != 3
        || trade.entry_id != "X" || trade.exit_id != "CLEAN" || trade.open_at_end
        || script.live_position_size() != 0) {
        std::cerr << "Rule 9 FAIL: held " << script.held_after_crossing << "/3, long "
                  << trade.is_long << "/1, units " << trade.qty << "/3, "
                  << trade.entry_id << " -> " << trade.exit_id << " expected X -> CLEAN, open "
                  << trade.open_at_end << "/0, position " << script.live_position_size() << "/0\n";
        return 1;
    }
    return 0;
}
