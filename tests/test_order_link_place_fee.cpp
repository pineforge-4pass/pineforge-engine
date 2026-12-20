// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

class Budget final : public source::PineStrategyHost {
public:
    explicit Budget(QtyType type, double value) {
        source::PineStrategyConfig config;
        config.initial_capital = 480;
        config.default_qty_type = static_cast<int>(type);
        config.default_qty_value = value;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 5;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0)
            strategy_entry("quoted", true, bar.close, none, default_entry_qty(bar.close));
    }
};
}

int main() {
    const Bar bars[] = {{20, 20, 20, 20, 1, 60000}, {20, 20, 19, 20, 1, 120000}};
    Budget share(QtyType::PERCENT_OF_EQUITY, 50);
    Budget cash(QtyType::CASH, 240);
    for (auto* script : {&share, &cash}) {
        script->run(bars, 2, "1", "1");
        if (script->last_run_status() || !script->last_error().empty() || script->script_bars_processed() != 2) {
            std::cerr << "NOT COMPARED: status " << script->last_run_status() << "/0, error '"
                      << script->last_error() << "'/'', bars " << script->script_bars_processed() << "/2\n";
            return 1;
        }
    }
    // Both budgets are 240. Only the share has to cover 21 per unit.
    if (share.live_position_size() != 11 || cash.live_position_size() != 12) {
        std::cerr << "FAIL: share " << share.live_position_size() << "/11, cash "
                  << cash.live_position_size() << "/12\n";
        return 1;
    }
    std::cout << "PASS: share 11, cash 12\n";
}
