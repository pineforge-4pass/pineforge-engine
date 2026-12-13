// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

class TwoLots final : public source::PineStrategyHost {
public:
    TwoLots() {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) strategy_entry("first", true, none, none, 2);
        if (pine_bar_index() == 1) {
            strategy_entry("second", true);
            strategy_exit("guard", "second", none, none, none, none, none, 100, "", none, "", 2, 4);
        }
        // FIFO reports the first trade, but the second lot is already spent.
        if (pine_bar_index() == 2) strategy_close("second");
    }
};
}

int main() {
    TwoLots script;
    const Bar bars[] = {{42, 42, 42, 42, 1, 60000}, {42, 45, 42, 45, 1, 120000},
                        {45, 48, 44, 46, 1, 180000}, {46, 46, 46, 46, 1, 240000}};
    script.run(bars, 4, "1", "1");
    if (script.last_run_status() || !script.last_error().empty() || script.script_bars_processed() != 4
        || script.closed_trade_count() != 1) {
        std::cerr << "NOT COMPARED: status " << script.last_run_status() << "/0, error '"
                  << script.last_error() << "'/'', bars " << script.script_bars_processed()
                  << "/4, closed trades " << script.closed_trade_count() << "/1\n";
        return 1;
    }
    const auto trade = script.closed_trade(0);
    if (trade.entry_id != "first" || trade.exit_id != "guard" || trade.exit_price != 47
        || script.live_position_size() != 2) {
        std::cerr << "FAIL: " << trade.entry_id << "/first, " << trade.exit_id << "/guard, price "
                  << trade.exit_price << "/47, position " << script.live_position_size() << "/2\n";
        return 1;
    }
    std::cout << "PASS: second lot spent at 47, two units left\n";
}
