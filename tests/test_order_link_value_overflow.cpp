// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/run_failure.hpp>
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

bool ignored(const char* field, Command send) {
    Script script(2, send);
    const Bar bar{12, 14, 10, 12, 1, 60000};
    script.run(&bar, 1, "1", "1", false);
    if (!script.attempted) {
        std::cerr << field << " NOT COMPARED: expected one command, got none: "
                  << script.last_error() << '\n';
        return false;
    }
    if (script.returned && script.last_run_status() == 0 && script.last_error().empty()
        && script.report_trade_count() == 0 && script.pending_order_count() == 0)
        return true;
    std::cerr << field << " FAIL: returned " << script.returned << "/1 status "
              << script.last_run_status() << "/0 error '" << script.last_error()
              << "'/'' trades " << script.report_trade_count() << "/0 pending "
              << script.pending_order_count() << "/0\n";
    return false;
}

bool fails(double tick, Command send, const char* code, const char* field) {
    Script script(tick, send);
    const Bar bar{12, 14, 10, 12, 1, 60000};
    script.run(&bar, 1, "1", "1", false);
    if (!script.attempted) {
        std::cerr << field << " NOT COMPARED: expected one command, got none: "
                  << script.last_error() << '\n';
        return false;
    }

    const std::string args = std::string("{\"field\":\"") + field
        + "\",\"reason\":\"numeric_overflow\"}";
    if (!script.returned && script.native_state().kind == NativeLifecycleKind::Failed
        && std::string(run_failure_code_of(script)) == code && run_failure_args_of(script) == args)
        return true;
    std::cerr << "FAIL expected " << code << ' ' << args << ", got " << run_failure_code_of(script)
              << ' ' << run_failure_args_of(script) << ": " << script.last_error() << '\n';
    return false;
}
} // namespace

int main() {
    constexpr auto source_error = "strategy_value_invalid";

    // Rule 9: no lot and no waiting order, so no distance is needed.
    bool ok = ignored("profit", [](auto& host) {
        host.strategy_exit("out", "in", absent, absent, absent, absent, absent,
                           100, {}, absent, {}, largest);
    });
    ok &= ignored("loss", [](auto& host) {
        host.strategy_exit("out", "in", absent, absent, absent, absent, absent,
                           100, {}, absent, {}, absent, largest);
    });
    ok &= ignored("trail_points", [](auto& host) {
        host.strategy_exit("out", "in", absent, absent, largest, 1);
    });
    ok &= ignored("trail_offset", [](auto& host) {
        host.strategy_exit("out", "in", absent, absent, 1, largest);
    });

    // Both prices are present so the stop and limit must keep their own names.
    ok &= fails(0.5, [](auto& host) {
        host.strategy_entry("in", true, largest, 14);
    }, source_error, "entry.limit_price");
    ok &= fails(0.5, [](auto& host) {
        host.strategy_entry("in", true, 12, largest);
    }, source_error, "entry.stop_price");
    ok &= fails(0.5, [](auto& host) {
        host.strategy_order("in", false, 1, largest, 10);
    }, source_error, "order.limit_price");
    ok &= fails(0.5, [](auto& host) {
        host.strategy_order("in", false, 1, 12, largest);
    }, source_error, "order.stop_price");
    return ok ? 0 : 1;
}
