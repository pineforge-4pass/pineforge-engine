// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

class Batch final : public source::PineStrategyHost {
public:
    Batch() {
        source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 0;
        config.pyramiding = 2;
        config.default_qty_value = 4;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        strategy_entry("first", true, none, none, 2);
        strategy_entry("second", true, none, none, 3);
        strategy_entry("turn", false);
    }
};
}

int main() {
    Batch script;
    const Bar bars[] = {{36, 36, 36, 36, 1, 60000}, {39, 39, 39, 39, 1, 120000}};
    script.run(bars, 2, "1", "1");
    if (script.last_run_status() || !script.last_error().empty() || script.script_bars_processed() != 2
        || script.closed_trade_count() != 2) {
        std::cerr << "NOT COMPARED: status " << script.last_run_status() << "/0, error '"
                  << script.last_error() << "'/'', bars " << script.script_bars_processed()
                  << "/2, closed trades " << script.closed_trade_count() << "/2\n";
        return 1;
    }
    // The sell includes both buys even though neither had filled at the call.
    const auto first = script.closed_trade(0);
    const auto second = script.closed_trade(1);
    if (first.exit_id != "turn" || second.exit_id != "turn" || first.qty != 2
        || second.qty != 3 || script.live_position_size() != -4) {
        std::cerr << "FAIL: " << first.exit_id << "/turn closed " << first.qty << "/2, "
                  << second.exit_id << "/turn closed " << second.qty << "/3, position "
                  << script.live_position_size() << "/-4\n";
        return 1;
    }
    std::cout << "PASS: five closed, four short\n";
}
