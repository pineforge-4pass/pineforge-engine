// A program's extremes over several lots: one look at each bar's close.
#include <pineforge/native_host.hpp>
#include <pineforge/native_toolkit.hpp>

using namespace pineforge;

namespace {
struct LotMarks final : NativeStrategyHost {
    int step = 0;
    double rise = 0;
    double drop = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        rise = max_runup_;
        drop = max_drawdown_;
        if (step < 3) (void)submit({native_order::Transact{1.0}, "add", ""});
        if (step == 3) (void)submit({native_order::Transact{-2.0}, "cut", ""});
        ++step;
    }
};
}

int main() {
    NativeRunSpec spec;
    spec.identity = {"lot-marks", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:LOTS";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::CashPerUnit;
    spec.fee_value = 1;
    // The report measures its extremes over the recorded points.
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    LotMarks host;
    if (host.configure_native(spec).status != NativeSetupStatus::Applied) return 1;
    Bar bars[6]{};
    int i = 0;
    for (double price : {100., 110., 90., 110., 100., 125.}) {
        bars[i] = {price, price, price, price, 1, 1704067200000LL + i * 60000};
        ++i;
    }
    host.run(bars, 6);
    if (!host.last_error().empty() || host.closed_trade_count() != 2) return 1;
    // The lots cost 110, 90 and 110. The closes give 1000, 1000, 980 and 1020.
    // The cut at 100 books -10 and +10 less two charges on each lot, 996 in
    // all, and the third lot is 10 down: 986. At 125 it is 15 up: 1011.
    ReportC report{};
    host.fill_report(&report);
    const auto e = report.metrics.equity;
    BacktestEngine::free_report(&report);
    // expectation corrected: 24 and 22 -> 25 and 34, because the extremes are
    // measured at the closes and an entry's charge is booked with its close.
    // The host's last look comes before the last close: no rise from 986 yet.
    return host.rise == 0 && e.max_equity_runup == 25
        && e.max_equity_runup_pct == 25.0 / 986 * 100
        && host.drop == 34 && e.max_equity_drawdown == 34
        && e.max_equity_drawdown_pct == 34.0 / 1020 * 100 ? 0 : 1;
}
