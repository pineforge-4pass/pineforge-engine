// SPDX-License-Identifier: Apache-2.0
// The class of the section "Native orders beside a script" in docs/pages/native-engine.md, as it
// stands there, and the two sales that the page tells of. Change both together.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <iostream>
#include <limits>

namespace no = pineforge::native_order;

class TakeOne : public pineforge::source::PineStrategyHost {
    void on_source_bar(const pineforge::Bar&) override {
        const double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) strategy_entry("long", true, none, none, 3);
        if (pine_bar_index() == 1) {
            strategy_exit("target", "long", 126, none);
            submit({no::Reduce{no::ExplicitUnits{1}}, "one", "", no::Limit{120.5}});
        }
    }
};

namespace {
struct Played final : TakeOne {
    Played() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 100000;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }
};

struct Sale {
    double units, price;
    const char* order;
};
} // namespace

int main() {
    const pineforge::Bar bars[] = {{100, 100, 100, 100, 1, 60000}, {110, 110, 110, 110, 1, 120000},
                                   {120, 121, 119, 120, 1, 180000}, {125, 127, 124, 126, 1, 240000}};
    const Sale sales[] = {{1, 120.5, "one"}, {2, 126, "target"}};
    Played host;
    host.run(bars, 4, "1", "1");
    const std::size_t closed = host.closed_trade_count();
    bool ok = host.last_error().empty() && closed == 2;
    for (std::size_t i = 0; i < closed; ++i) {
        const auto trade = host.closed_trade(i);
        ok = ok && trade.entry_price == 110 && trade.qty == sales[i].units && trade.exit_price == sales[i].price
            && trade.exit_id == sales[i].order;
        std::cout << trade.qty << " from " << trade.entry_price << " to " << trade.exit_price << " by "
                  << trade.exit_id << '\n';
    }
    if (!ok) std::cerr << "FAIL: 1 to 120.5 by one and 2 to 126 by target, error '" << host.last_error() << "'\n";
    return ok ? 0 : 1;
}
