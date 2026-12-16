// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

class CancelAtSignal final : public source::PineStrategyHost {
public:
    CancelAtSignal() {
        configure_pine_strategy({});
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) {
            strategy_entry("held", true, none, none, 6);
            strategy_exit("guard", "held", 63, 37);
        }
        if (pine_bar_index() == 1) {
            before = live_position_size();
            strategy_close("held", "", 2);
            strategy_cancel("guard");
            strategy_entry("turn", false, none, none, 3);
        }
    }

    double before = 0;
};
}

int main() {
    CancelAtSignal script;
    const Bar bars[] = {{50, 50, 50, 50, 1, 60000}, {50, 51, 49, 50, 1, 120000},
                        {47, 47, 47, 47, 1, 180000}};
    script.run(bars, 3, "1", "1");
    if (script.last_run_status() || !script.last_error().empty() || script.script_bars_processed() != 3
        || script.before != 6 || script.closed_trade_count() != 2) {
        std::cerr << "NOT COMPARED: status " << script.last_run_status() << "/0, error '"
                  << script.last_error() << "'/'', bars " << script.script_bars_processed()
                  << "/3, held " << script.before << "/6, closed trades " << script.closed_trade_count() << "/2\n";
        return 1;
    }
    // The cancel restores six to the book. The close still sells two,
    // so the nine sold next spend four and open five.
    const auto turn = script.closed_trade(1);
    if (turn.exit_id != "turn" || turn.qty != 4 || turn.exit_price != 47 || script.live_position_size() != -5) {
        std::cerr << "FAIL: " << turn.exit_id << "/turn closed " << turn.qty << "/4 at "
                  << turn.exit_price << "/47, position " << script.live_position_size() << "/-5\n";
        return 1;
    }
    std::cout << "PASS: four closed at the open, five short\n";
}
