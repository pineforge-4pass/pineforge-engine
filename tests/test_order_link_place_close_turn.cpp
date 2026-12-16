// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

class CloseThenTurn final : public source::PineStrategyHost {
public:
    CloseThenTurn() {
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) strategy_entry("first", true, none, none, 2);
        if (pine_bar_index() == 1) strategy_order("extra", true, 5);
        if (pine_bar_index() == 2) {
            before = live_position_size();
            strategy_close("first");
            strategy_entry("turn", false, none, none, 3);
        }
    }

    double before = 0;
};
}

int main() {
    CloseThenTurn script;
    const Bar bars[] = {{61, 61, 61, 61, 1, 60000}, {62, 62, 62, 62, 1, 120000},
                        {63, 63, 63, 63, 1, 180000}};
    script.run(bars, 3, "1", "1");
    if (script.last_run_status() || !script.last_error().empty() || script.script_bars_processed() != 3
        || script.before != 7 || script.closed_trade_count() != 2) {
        std::cerr << "NOT COMPARED: status " << script.last_run_status() << "/0, error '"
                  << script.last_error() << "'/'', bars " << script.script_bars_processed()
                  << "/3, held " << script.before << "/7, closed trades " << script.closed_trade_count() << "/2\n";
        return 1;
    }
    // The close takes two. The following entry sells the remaining five plus three.
    const auto extra = script.closed_trade(1);
    if (extra.entry_id != "extra" || extra.exit_id != "turn" || extra.qty != 5
        || script.live_position_size() != -3) {
        std::cerr << "FAIL: " << extra.entry_id << "/extra closed by " << extra.exit_id
                  << "/turn, units " << extra.qty << "/5, position " << script.live_position_size() << "/-3\n";
        return 1;
    }
    std::cout << "PASS: five closed by the turn, three short\n";
}
