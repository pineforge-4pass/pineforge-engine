// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_host.hpp>

#include <iomanip>
#include <iostream>

namespace {
using namespace pineforge;

struct Host final : NativeStrategyHost {
    int accepted = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        const auto index = context.coordinate.interval_index;
        if (index > 1) return;
        const bool buy = index == 0;
        const auto order = submit({native_order::Transact{buy ? 1.0 : -1.0},
                                   buy ? "buy" : "sell", "",
                                   native_order::Limit{buy ? 0.99999899 : 1.00000101}});
        if (order.status == native_order::SubmitStatus::Accepted && order.handle) ++accepted;
    }
};

bool protected_limits() {
    Host host;
    NativeRunSpec spec;
    spec.identity = {"band-limits", 1};
    spec.input_tf = spec.script_tf = "15";
    spec.tickerid = "TEST:BANDS";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 10000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << "NOT COMPARED expected setup Applied, got status "
                  << static_cast<int>(setup.status) << '\n';
        return false;
    }
    const double threshold = 1;
    const double ticks[] = {0.01, 0.05};
    host.set_price_tick_table(&threshold, ticks, 1);
    // Both opens round to 1. The low and high reach the protected limits.
    const Bar bars[] = {
        {1, 1, 1, 1, 1000, 1704067200000LL},
        {0.999, 1, 0.99, 1, 1000, 1704068100000LL},
        {1.001, 1.05, 1, 1, 1000, 1704069000000LL},
    };
    host.run(bars, 3);
    const bool completed = host.native_state().kind == NativeLifecycleKind::Completed;
    if (!completed || host.accepted != 2 || host.report_trade_count() != 1 ||
        host.live_position_size() != 0) {
        std::cerr << "NOT COMPARED expected completed run, two accepted orders, one row "
                     "and no position; got " << completed << ' ' << host.accepted << ' '
                  << host.report_trade_count() << ' ' << host.live_position_size()
                  << ' ' << host.last_error() << '\n';
        return false;
    }
    const auto row = host.get_report_trade(0);

    // Buy: 100 - 0.99999899 / 0.01 and sell: 1.00000101 / 0.01 - 100
    // are both about 0.000101, more than a billionth of a tick. So the buy
    // works one tick down, at 99, and the sale one tick up, at 101
    // (docs/pages/native-engine.md, "Levels on the tick").
    if (row.entry_price == 0.99 && row.exit_price == 1.01) return true; // derived from the declared-tick rule
    std::cerr << std::setprecision(17) << "FAIL expected fills 0.99 and 1.01, got "
              << row.entry_price << " and " << row.exit_price << '\n';
    return false;
}
} // namespace

int main() {
    return protected_limits() ? 0 : 1;
}
