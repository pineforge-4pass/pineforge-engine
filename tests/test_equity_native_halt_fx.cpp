#include <pineforge/native_host.hpp>
#include <pineforge/native_toolkit.hpp>

#include <cstdint>

using namespace pineforge;

namespace {
struct HaltFx final : NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index == 0)
            (void)submit({native_order::Transact{1.0}, "buy", ""});
    }
};

bool closes_at(bool rate_of_the_bars_opening, double second, double drop) {
    NativeRunSpec spec;
    spec.identity = {"halt-fx", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:HALT";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000;
    spec.point_value = spec.price_tick = spec.account_fx = 1;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.account_fx_at_bar_open = rate_of_the_bars_opening;
    HaltFx host;
    if (host.configure_native(spec).status != NativeSetupStatus::Applied) return false;
    constexpr std::int64_t start = 1704067200000LL;
    const NativeFxCurve curve{{start + 60000, start + 90000}, {2, 5}};
    if (host.configure_native_fx_curve(curve).status != NativeSetupStatus::Applied) return false;

    const Bar bars[] = {{100, 100, 100, 100, 1, start},
                        {100, 105, 99, 104, 1, start + 60000},
                        {104, 104, 101, 101, 1, start + 120000}};
    host.run(bars, 3);
    if (!host.last_error().empty()) return false;
    ReportC report{};
    host.fill_report(&report);
    const auto e = report.metrics.equity;
    // expectation corrected: 1000 -> 1000 + second, because a point is the
    // account at the bar's close.
    const bool closes = report.equity_curve_len == 3
        && report.equity_curve[1].equity == 1000.0 + second
        && report.equity_curve[2].equity == 1005.0 && e.open_pl == 5;
    BacktestEngine::free_report(&report);
    // expectation corrected: rise 10 -> 0, because the second close is a new best.
    return closes && e.max_equity_runup == 0 && e.max_equity_drawdown == drop;
}
}

// One unit fills at 100, at two account units per quote unit. The rate
// changes to five halfway through that bar, so its close earns
// (104 - 100) * 5 = 20, and at the rate of the bar's opening 4 * 2 = 8. The
// next bar closes at (101 - 100) * 5 = 5, a drop of 15 or of 3. The high of
// 105 and the low of 99 inside the bar are no close.
// Source: docs/pages/native-engine.md: "A curve point counts from its own time on", and
// "With `NativeRunSpec::account_fx_at_bar_open` a chart bar keeps the rate of its opening to
// its end".
// expectation corrected: 8 and 3 -> 20 and 15 without that setting.
int main() {
    return closes_at(false, 20, 15) && closes_at(true, 8, 3) ? 0 : 1;
}
