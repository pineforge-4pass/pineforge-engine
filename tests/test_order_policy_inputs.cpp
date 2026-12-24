#include "adapter_rule_inputs.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

namespace adapter_inputs {
struct OpeningHost final : pineforge::source::PineStrategyHost {
    OpeningHost() {
        configure_pine_strategy({});
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const pineforge::Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_order("A", false, 1);
        } else if (pine_bar_index() == 1) {
            strategy_order("B", true, 2);
        } else if (pine_bar_index() == 2) {
            strategy_close("B");
        }
    }

    void check_precommit() {
        const auto admit = [&](double opened) {
            pineforge::NativePrecommitView fill{};
            fill.target = {{"order", 1}, 1};
            fill.account.would_open = opened > 0;
            fill.inspected_opened_units = opened;
            fill.inspected_closed_units = 1;
            require(validate_execution_precommit(fill) == pineforge::NativePrecommitVerdict::Admit,
                    "precommit must admit the inspected fill");
        };
        admit(0);
        admit(1);
    }
};

void opening_fills() {
    const pineforge::Bar bars[] = {{10, 10, 10, 10, 1, 60000}, {10, 10, 10, 10, 1, 120000},
                                   {10, 10, 10, 10, 1, 180000}, {10, 10, 10, 10, 1, 240000}};
    OpeningHost host;
    host.run(bars, 4, "1", "1");
    if (!host.last_error().empty() || host.trade_count() != 2) {
        std::cerr << "NOT COMPARED: error '" << host.last_error()
                  << "'/'', trades " << host.trade_count() << "/2\n";
        throw std::runtime_error("the turn and named close must both complete");
    }
    require(host.get_trade(0).entry_id == "A" && host.get_trade(1).entry_id == "B"
            && host.live_position_size() == 0, "the new lot must keep its own name");
    host.check_precommit();
}
} // namespace adapter_inputs

int main() {
    try {
        adapter_inputs::opening_fills();
    } catch (const std::exception& error) {
        std::cerr << "opening fills: " << error.what() << '\n';
        return 1;
    }
}
