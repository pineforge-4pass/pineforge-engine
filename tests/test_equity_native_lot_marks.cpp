// Derived from rule 25's lot comparisons, rule 15's closes and rule 17's commissions.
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
    // The first cut leaves 986 and two offsetting lots. The next leaves
    // 995 with an open loss of 10. At 125 the last lot lifts equity to 1010.
    ReportC report{};
    host.fill_report(&report);
    const auto e = report.metrics.equity;
    BacktestEngine::free_report(&report);
    return host.rise == 24 && e.max_equity_runup == 24
        // expectation corrected: empty curve -> 24/1010, because 1010 - 986 = 24.
        && e.max_equity_runup_pct == 24.0 / 1010 * 100
        && host.drop == 22 && e.max_equity_drawdown == 22 ? 0 : 1;
}
