// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>

namespace {
struct Script final : pineforge::source::PineStrategyHost {
    void on_source_bar(const pineforge::Bar&) override {
        if (pine_bar_index() == 0) strategy_order("held", true, 3);
        if (pine_bar_index() == 1) {
            strategy_order("first", false, 1);
            strategy_order("second", false, 1);
        }
    }
};
} // namespace

int main() {
    Script host;
    pineforge::source::PineStrategyConfig setup;
    setup.initial_capital = 10000;
    setup.process_orders_on_close = false;
    host.configure_pine_strategy(setup);
    const pineforge::Bar bars[] = {
        {4, 4, 4, 4, 1, 0}, {5, 5, 5, 5, 1, 60000}, {7, 7, 7, 7, 1, 120000}};
    host.run(bars, 3, "1", "1");
    const auto lots = host.native_open_lots(7);
    if (!host.last_error().empty() || host.closed_trade_count() != 2 || lots.size() != 1) {
        std::cerr << "NOT COMPARED script: error=" << host.last_error()
                  << " cuts=" << host.closed_trade_count() << " expected=2 lots="
                  << lots.size() << " expected=1\n";
        return 1;
    }
    const auto& lot = lots.front();
    for (int i = 0; i < 2; ++i) {
        const auto trade = host.closed_trade(i);
        if (trade.entry_incarnation != lot.entry_incarnation || trade.qty != 1
            || trade.entry_price != 5 || trade.exit_price != 7 || trade.exit_bar_index != 2) {
            std::cerr << "FAIL script cut " << i << " did not spend one unit of the opening\n";
            return 1;
        }
    }
    if (lot.signed_units != 1 || lot.entry_price != 5 || host.live_position_size() != 1) {
        std::cerr << "FAIL script expected one unit at 5 after both cuts\n";
        return 1;
    }
}
