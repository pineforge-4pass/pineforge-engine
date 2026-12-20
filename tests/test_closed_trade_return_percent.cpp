// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>

namespace {
using namespace pineforge;

const Bar bars[] = {
    {383, 383, 383, 383, 1000, 1704067200000LL},
    {383, 383, 383, 383, 1000, 1704067260000LL},
    {766, 766, 766, 766, 1000, 1704067320000LL},
};

struct Pine final : source::PineStrategyHost {
    Pine() {
        source::PineStrategyConfig config;
        config.default_qty_value = 4;
        config.commission_value = 25;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true);
        if (pine_bar_index() == 1) strategy_close("L");
    }
};

struct Native final : NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        const auto bar = context.coordinate.interval_index;
        if (bar == 0) (void)submit({native_order::Transact{4}, "L", ""});
        if (bar == 1) (void)submit({native_order::Flatten{}, "exit", ""});
    }
};

bool check_return(const BacktestEngine& host, const char* route) {
    if (host.last_run_status() != 0 || host.closed_trade_count() != 1) {
        std::cerr << "NOT COMPARED " << route << ": expected status 0 and one close, got "
                  << host.last_run_status() << " and " << host.closed_trade_count()
                  << " (" << host.last_error() << ")\n";
        return false;
    }
    const auto row = host.get_report_trade(0);
    // rules :202: gross 1532 less entry fee 383 and exit fee 766 leaves 383.
    if (row.entry_price != 383 || row.exit_price != 766 || row.qty != 4
        || row.entry_commission != 383 || row.exit_commission != 766 || row.pnl != 383) {
        std::cerr << "NOT COMPARED " << route << ": expected entry, exit, qty, fees, pnl "
                     "383 766 4 383 766 383, got "
                  << row.entry_price << ' ' << row.exit_price << ' ' << row.qty << ' '
                  << row.entry_commission << ' ' << row.exit_commission << ' ' << row.pnl << '\n';
        return false;
    }
    // Only the entry fee goes into the base: 4 * 383 + 383 = 1915.
    if (row.pnl_pct == 20.0) return true;
    std::cerr << "FAIL " << route << ": expected 20% (383 on 1915), got " << row.pnl_pct << "%\n";
    return false;
}

bool pine_return() {
    Pine host;
    host.run(bars, 3, "1", "1");
    return check_return(host, "Pine");
}

bool native_return() {
    Native host;
    NativeRunSpec spec;
    spec.identity = {"closed-trade-return", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:RETURN";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000000;
    spec.point_value = spec.account_fx = spec.price_tick = 1;
    spec.fee_kind = NativeFeeKind::Percent;
    spec.fee_value = 25;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << "NOT COMPARED native: expected setup Applied, got status "
                  << static_cast<int>(setup.status) << '\n';
        return false;
    }
    host.run(bars, 3);
    return check_return(host, "native");
}
} // namespace

int main() {
    const bool pine = pine_return();
    const bool native = native_return();
    return pine && native ? 0 : 1;
}
