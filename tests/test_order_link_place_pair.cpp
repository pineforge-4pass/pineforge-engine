// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

class ClosingPair final : public source::PineStrategyHost {
public:
    ClosingPair() {
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        config.slippage = 1;
        config.pyramiding = 2;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        strategy_entry("sell", false, none, none, 2);
        strategy_entry("buy", true, none, none, 5);
    }
};
}

int main() {
    ClosingPair script;
    const Bar bars[] = {{31, 33, 30, 32, 1, 60000}, {38, 39, 37, 38, 1, 120000}};
    script.run(bars, 2, "1", "1");
    if (script.last_run_status() || !script.last_error().empty() || script.script_bars_processed() != 2
        || script.closed_trade_count() != 1) {
        std::cerr << "NOT COMPARED: status " << script.last_run_status() << "/0, error '"
                  << script.last_error() << "'/'', bars " << script.script_bars_processed()
                  << "/2, closed trades " << script.closed_trade_count() << "/1\n";
        return 1;
    }
    // The buy includes the two projected shorts, but fills before the sell.
    const auto trade = script.closed_trade(0);
    if (trade.entry_id != "buy" || trade.exit_id != "sell" || trade.qty != 2
        || trade.entry_price != 33 || trade.exit_price != 31 || script.live_position_size() != 5) {
        std::cerr << "FAIL: " << trade.entry_id << "/buy at " << trade.entry_price << "/33, "
                  << trade.exit_id << "/sell at " << trade.exit_price << "/31, closed "
                  << trade.qty << "/2, position " << script.live_position_size() << "/5\n";
        return 1;
    }
    std::cout << "PASS: two sold at the close, five left\n";
}
