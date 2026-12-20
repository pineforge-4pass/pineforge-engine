// Derived from rule 25's looks and rule 17's commissions.
#include <pineforge/native_host.hpp>
#include <pineforge/native_toolkit.hpp>

using namespace pineforge;

namespace {
struct WaitingSale final : NativeStrategyHost {
    int step = 0;
    double rise = 0;
    double drop = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (step == 0) (void)submit({native_order::Transact{1.0}, "buy", ""});
        if (step == 1) (void)submit({native_order::Flatten{}, "sell", ""});
        ++step;
        rise = max_runup_;
        drop = max_drawdown_;
    }
};
}

int main() {
    NativeRunSpec spec;
    spec.identity = {"waiting-sale", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:LOTS";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 1;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 1;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    WaitingSale host;
    if (host.configure_native(spec).status != NativeSetupStatus::Applied) return 1;
    const Bar bars[] = {{100, 100, 100, 100, 1, 1704067200000LL},
                        {100, 100, 100, 100, 1, 1704067260000LL},
                        {105, 105, 105, 105, 1, 1704067320000LL}};
    host.run(bars, 3);
    if (!host.last_error().empty() || host.closed_trade_count() != 1
        || host.get_trade(0).exit_price != 105) return 1;
    ReportC report{};
    host.fill_report(&report);
    const auto e = report.metrics.equity;
    BacktestEngine::free_report(&report);
    return host.rise == 4 && host.drop == 1 && e.max_equity_runup == 4
        // Entry leaves 999. The sale adds 5 less 1, a rise of 4 to 1003.
        && e.max_equity_runup_pct == 4.0 / 1003 * 100 && e.max_equity_drawdown == 1 ? 0 : 1;
}
