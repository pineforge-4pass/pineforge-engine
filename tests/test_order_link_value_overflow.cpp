// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace pineforge;

constexpr double absent = std::numeric_limits<double>::quiet_NaN();
constexpr double largest = std::numeric_limits<double>::max();
using Command = void (*)(source::PineStrategyHost&);

struct Script final : source::PineStrategyHost {
    Script(double tick, Command command) : send(command) {
        attach_pine_execution_adapter();
        configure_pine_strategy({});
        set_syminfo_mintick(tick);
    }

    void on_source_bar(const Bar&) override {
        attempted = true;
        send(*this);
        returned = true;
    }

    Command send;
    bool attempted = false;
    bool returned = false;
};

// The call returns, nothing trades, and so many orders wait.
bool leaves(int pending, double tick, const char* field, Command send) {
    Script script(tick, send);
    const Bar bar{12, 14, 10, 12, 1, 60000};
    script.run(&bar, 1, "1", "1", false);
    if (!script.attempted) {
        std::cerr << field << " NOT COMPARED: expected one command, got none: "
                  << script.last_error() << '\n';
        return false;
    }
    if (script.returned && script.last_run_status() == 0 && script.last_error().empty()
        && script.report_trade_count() == 0 && script.pending_order_count() == pending)
        return true;
    std::cerr << field << " FAIL: returned " << script.returned << "/1 status "
              << script.last_run_status() << "/0 error '" << script.last_error()
              << "'/'' trades " << script.report_trade_count() << "/0 pending "
              << script.pending_order_count() << '/' << pending << '\n';
    return false;
}
} // namespace

int main() {
    // Rule 9: no lot and no waiting order, so no distance is needed.
    bool ok = leaves(0, 2, "profit", [](auto& host) {
        host.strategy_exit("out", "in", absent, absent, absent, absent, absent,
                           100, {}, absent, {}, largest);
    });
    ok &= leaves(0, 2, "loss", [](auto& host) {
        host.strategy_exit("out", "in", absent, absent, absent, absent, absent,
                           100, {}, absent, {}, absent, largest);
    });
    ok &= leaves(0, 2, "trail_points", [](auto& host) {
        host.strategy_exit("out", "in", absent, absent, largest, 1);
    });
    ok &= leaves(0, 2, "trail_offset", [](auto& host) {
        host.strategy_exit("out", "in", absent, absent, 1, largest);
    });

    // expectation corrected: refused -> waits, because TradingView counts a finite
    // price of any size in ticks and holds the count at the end of its range.
    ok &= leaves(1, 0.5, "entry.limit", [](auto& host) {
        host.strategy_entry("in", true, largest, 14);
    });
    ok &= leaves(1, 0.5, "entry.stop", [](auto& host) {
        host.strategy_entry("in", true, 12, largest);
    });
    ok &= leaves(1, 0.5, "order.limit", [](auto& host) {
        host.strategy_order("in", false, 1, largest, 10);
    });
    ok &= leaves(1, 0.5, "order.stop", [](auto& host) {
        host.strategy_order("in", false, 1, 12, largest);
    });
    return ok ? 0 : 1;
}
