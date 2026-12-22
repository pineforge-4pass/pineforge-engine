#include <pineforge/native_host.hpp>
#include <pineforge/native_toolkit.hpp>

#include <cstdint>

using namespace pineforge;

namespace {
struct HaltFx final : NativeStrategyHost {
    double rise = 0;
    double drop = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index == 0)
            (void)submit({native_order::Transact{1.0}, "buy", ""});
        rise = max_runup_;
        drop = max_drawdown_;
    }
};
}

int main() {
    NativeRunSpec spec;
    spec.identity = {"halt-fx", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:HALT";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000;
    spec.point_value = spec.price_tick = spec.account_fx = 1;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    HaltFx host;
    if (host.configure_native(spec).status != NativeSetupStatus::Applied) return 1;
    constexpr std::int64_t start = 1704067200000LL;
    const NativeFxCurve curve{{start + 60000, start + 90000}, {2, 5}};
    if (host.configure_native_fx_curve(curve).status != NativeSetupStatus::Applied) return 1;

    // One unit fills at 100. At two account units per quote unit the low
    // costs (100 - 99) * 2 = 2 and the high earns (105 - 100) * 2 = 10.
    // The rate changes halfway through the bar. The close still earns
    // (104 - 100) * 2 = 8; using the later rate would lift the maximum to 20.
    // docs/order-machine.md: a chart bar keeps the rate in force at its open.
    const Bar bars[] = {{100, 100, 100, 100, 1, start},
                        {100, 105, 99, 104, 1, start + 60000}};
    host.run(bars, 2);
    if (!host.last_error().empty()) return 1;
    ReportC report{};
    host.fill_report(&report);
    const auto e = report.metrics.equity;
    // expectation corrected: 1008 -> 1000, because the entry at 100 has zero gain.
    const bool sample_at_fill = report.equity_curve_len == 2
        && report.equity_curve[1].equity == 1000.0 && e.open_pl == 8;
    BacktestEngine::free_report(&report);
    return sample_at_fill && host.rise == 10 && host.drop == 2
        && e.max_equity_runup == 10 && e.max_equity_drawdown == 2 ? 0 : 1;
}
