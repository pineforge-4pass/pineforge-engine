// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

class CloseAndCancel final : public source::PineStrategyHost {
public:
    explicit CloseAndCancel(const char* target) : target_(target) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) strategy_entry("first", false, none, none, 2);
        if (pine_bar_index() == 1) {
            strategy_entry("second", false, none, none, 4);
            strategy_exit("guard", "second", 22, 62);
        }
        if (pine_bar_index() == 2) {
            before = live_position_size();
            strategy_close("first");
            strategy_cancel(target_);
            strategy_entry("turn", true, none, none, 3);
        }
    }

    double before = 0;

private:
    const char* target_;
};
}

int main() {
    const Bar bars[] = {{41, 41, 41, 41, 1, 60000}, {42, 42, 42, 42, 1, 120000},
                        {43, 43, 43, 43, 1, 180000}};
    CloseAndCancel removed("guard"), missed("absent");
    for (auto* script : {&removed, &missed}) {
        script->run(bars, 3, "1", "1");
        if (script->last_run_status() || !script->last_error().empty()
            || script->script_bars_processed() != 3 || script->before != -6) {
            std::cerr << "NOT COMPARED: status " << script->last_run_status() << "/0, error '"
                      << script->last_error() << "'/'', bars " << script->script_bars_processed()
                      << "/3, held " << script->before << "/-6\n";
            return 1;
        }
    }
    // Only removing a live guard puts the first two units back in the book.
    if (removed.live_position_size() != 5 || missed.live_position_size() != 3) {
        std::cerr << "FAIL: guard removed " << removed.live_position_size() << "/5, missed "
                  << missed.live_position_size() << "/3\n";
        return 1;
    }
    std::cout << "PASS: five long after withdrawal, three after a miss\n";
}
