// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_host.hpp>

#include <iostream>

namespace {
using namespace pineforge;

// The host books a result of its own, then sizes an order by its equity.
struct Host final : NativeStrategyHost {
    double result = 0;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index != 0) return;
        Trade row{};
        row.entry_id = row.exit_id = "own";
        row.entry_time = row.exit_time = bar.timestamp;
        row.entry_bar_index = row.exit_bar_index = 0;
        row.entry_price = row.exit_price = bar.close;
        row.qty = 1;
        row.is_long = true;
        row.pnl = result;
        record_close_trade(row);
        const native_order::Sized all{native_order::Side::Long, native_order::EquityFraction{1},
                                      native_order::SizeTime::AtAcceptance};
        (void)submit({all, "next", ""});
    }
};

bool check(const char* name, double result, double units) {
    NativeRunSpec spec;
    spec.identity = {"booked-trade", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:OWN";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 10000;
    spec.price_tick = 0.01;
    spec.point_value = spec.account_fx = 1;
    spec.quantity_grid = 1;
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    Host host;
    host.result = result;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << "NOT COMPARED " << name << ": setup " << int(setup.status)
                  << '/' << int(NativeSetupStatus::Applied) << '\n';
        return false;
    }
    const Bar bars[] = {{100, 100, 100, 100, 1, 1704067200000},
                        {100, 100, 100, 100, 1, 1704067260000}};
    host.run(bars, 2);
    if (host.last_run_status() || !host.last_error().empty() || host.closed_trade_count() != 1) {
        std::cerr << "NOT COMPARED " << name << ": status " << host.last_run_status()
                  << "/0 error '" << host.last_error() << "'/'' rows "
                  << host.closed_trade_count() << "/1\n";
        return false;
    }
    if (host.live_position_size() == units) return true;
    std::cerr << "FAIL " << name << ": units " << host.live_position_size() << '/' << units << '\n';
    return false;
}
} // namespace

int main() {
    // A loss of 5,000 leaves 5,000 of the capital, a gain makes it 15,000.
    bool ok = check("loss", -5000, 50);
    ok &= check("gain", 5000, 150);
    return ok ? 0 : 1;
}
