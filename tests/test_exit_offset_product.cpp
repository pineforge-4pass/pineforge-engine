// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();

struct Script final : source::PineStrategyHost {
    explicit Script(const char* parent) : parent(parent) {
        attach_pine_execution_adapter();
        configure_pine_strategy({});
        set_syminfo_mintick(2);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        constexpr double offset = std::numeric_limits<double>::max();
        strategy_entry("E", true, na, 120, 1);
        // "Without an open lot of that id it waits for an entry or plain
        // order of that id; if there's none, the call is nothing."
        strategy_exit("X", parent, 140, na, na, offset);
        waiting = pending_order_count();
        strategy_exit("X", parent, 140, na, 1, offset);
    }

    const char* parent;
    int waiting = -1;
};

int check(const char* parent) {
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000},
                        {120, 126, 120, 126, 1, 120000},
                        {124, 124, 100, 100, 1, 180000}};
    Script script(parent);
    script.run(bars, 3, "1", "1", false);
    if (script.waiting < 1) {
        std::cerr << "Offset NOT COMPARED: parent " << parent << " pending " << script.waiting
                  << " expected at least 1 after the unused offset; " << script.last_error() << '\n';
        return 1;
    }
    // Derived from the general path (no special case); no TradingView reading
    if (script.last_run_status() == 0 && script.script_bars_processed() == 3
        && script.live_position_size() == 1 && script.closed_trade_count() == 0)
        return 0;
    std::cerr << "Offset FAIL: parent " << parent << " status " << script.last_run_status()
              << "/0 bars " << script.script_bars_processed() << "/3 held "
              << script.live_position_size() << "/1 closed " << script.closed_trade_count()
              << "/0 " << script.last_error() << '\n';
    return 1;
}
} // namespace

int main() {
    const int waiting = check("E");
    const int unrelated = check("absent");
    return waiting || unrelated;
}
