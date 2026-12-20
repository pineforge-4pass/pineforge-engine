// SPDX-License-Identifier: Apache-2.0
#include "report_modes_fix_fixture.hpp"

using namespace report_modes_fix;

namespace {
struct Holding final : NativeStrategyHost {
    explicit Holding(double amount) : units(amount) {}
    const double units;

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index == 0)
            (void)submit({no::Transact{units}, "entry", ""});
    }
};

void check(double units, NativeFeeKind kind, double rate, double paid, double estimate) {
    Holding host(units);
    auto config = spec();
    config.fee_kind = kind;
    config.fee_value = rate;
    const auto setup = host.configure_native(config);
    require(setup.status == NativeSetupStatus::Applied,
            "NOT COMPARED: expected applied fee setup, got " + std::to_string(int(setup.status)));
    const Bar bars[] = {
        {100, 100, 100, 100, 1, start_ms},
        {100, 100, 100, 100, 1, start_ms + minute_ms},
        {125, 125, 125, 125, 1, start_ms + 2 * minute_ms},
    };
    host.run(bars, 3);
    require(host.last_run_status() == 0, "NOT COMPARED: expected status 0, got "
            + std::to_string(host.last_run_status()) + ": " + host.last_error());
    Report result;
    host.fill_report(&result.value);
    const auto& r = result.value;
    require(r.trades_len == 1 && r.equity_curve_len == 3,
            "NOT COMPARED: expected 1 row and 3 points, got " + std::to_string(r.trades_len)
            + " and " + std::to_string(r.equity_curve_len));
    const auto& row = r.trades[0];
    require(row.open_at_end, "NOT COMPARED: expected an open row, got a filled exit");
    const double move = (125 - 100) * units;
    const double profit = move - paid - estimate;
    require(row.commission == paid && row.entry_commission == paid,
            "expected paid fee " + std::to_string(paid) + ", got " + std::to_string(row.commission));
    require(row.pnl == profit && row.pnl_pct == profit / (400 + paid) * 100,
            "profit and return must allow for the exit at the mark");
    require(r.metrics.all.commission_paid == paid && r.net_profit == -paid
                && r.metrics.all.net_profit == -paid && r.metrics.equity.open_pl == move
                && r.equity_curve[2].equity == config.initial_capital + move - paid,
            "the account must charge the entry once and no exit");
}
} // namespace

int main() {
    return test_main("test_open_report_entry_fee", [] {
        for (double units : {4.0, -4.0}) {
            check(units, NativeFeeKind::CashPerExecution, 3, 3, 3);
            check(units, NativeFeeKind::CashPerUnit, 0.5, 2, 2);
            check(units, NativeFeeKind::Percent, 1, 4, 5);
        }
    });
}
