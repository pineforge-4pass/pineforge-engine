// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

class CashSize final : public source::PineStrategyHost {
public:
    CashSize() {
        source::PineStrategyConfig config;
        config.default_qty_type = static_cast<int>(QtyType::CASH);
        config.default_qty_value = 6;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(2);
        set_syminfo_metadata("qty_step", 0.1);
    }

    void on_source_bar(const Bar& bar) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0)
            strategy_entry("buy", true, none, none, default_entry_qty(bar.close));
        // At ten with two per point, a budget of six buys three steps.
        if (pine_bar_index() == 1) strategy_order("sell", false, 0.3);
    }
};
}

int main() {
    CashSize script;
    const Bar bars[] = {{10, 10, 10, 10, 1, 60000},
                        {10, 10, 10, 10, 1, 120000},
                        {10, 10, 10, 10, 1, 180000}};
    script.run(bars, 3, "1", "1");
    if (script.last_run_status() || !script.last_error().empty() || script.script_bars_processed() != 3
        || script.closed_trade_count() != 1) {
        std::cerr << "NOT COMPARED: status " << script.last_run_status() << "/0, error '"
                  << script.last_error() << "'/'', bars " << script.script_bars_processed()
                  << "/3, closed trades " << script.closed_trade_count() << "/1\n";
        return 1;
    }
    if (script.live_position_size() != 0) {
        std::cerr << "FAIL: position " << script.live_position_size() << "/0\n";
        return 1;
    }
    std::cout << "PASS: three steps sold flat\n";
}
