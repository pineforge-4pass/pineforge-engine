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
    // expectation corrected: the entry's fee alone -> both fees, because the row
    // carries what a full close would.
    require(row.commission == paid + estimate && row.entry_commission == paid,
            "expected both fees " + std::to_string(paid + estimate) + ", got "
            + std::to_string(row.commission));
    require(row.pnl == profit && row.pnl_pct == profit / (400 + paid) * 100,
            "profit and return must allow for the exit at the mark");
    // expectation corrected: minus the entry's fee -> the row's profit, because
    // a program's end rows count like closed trades.
    require(r.metrics.all.commission_paid == paid + estimate && r.net_profit == profit
                && r.metrics.all.net_profit == profit && r.metrics.all.num_trades == 1,
            "the totals must count the row");
    // The curve holds the open profit before any fee: an entry's fee is
    // booked with its close.
    require(r.metrics.equity.open_pl == move && r.equity_curve[1].equity == config.initial_capital
                && r.equity_curve[2].equity == config.initial_capital + move,
            "the curve must leave out the fee of an open entry");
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
