// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_host.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

namespace {
using namespace pineforge;

struct Split final : NativeStrategyHost {
    double held_loss = -1;
    using BacktestEngine::gross_loss;
    using BacktestEngine::gross_profit;

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        const auto i = context.coordinate.interval_index;
        if (i == 0) (void)submit({native_order::Transact{3}, "open", ""});
        if (i == 3) held_loss = gross_loss();
        if (i >= 1 && i <= 3)
            (void)submit({native_order::Reduce{native_order::ExplicitUnits{1}}, "cut", ""});
    }
};
} // namespace

int main() {
    using namespace pineforge;
    NativeRunSpec spec;
    spec.identity = {"split-fee", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:SPLIT";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000;
    spec.price_tick = spec.point_value = spec.account_fx = 1;
    spec.quantity_grid = 1;
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 1;
    Split host;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << "NOT COMPARED: setup " << int(setup.status) << '/'
                  << int(NativeSetupStatus::Applied) << '\n';
        return 1;
    }
    Bar bars[5];
    for (int i = 0; i < 5; ++i) {
        const double price = i < 2 ? 100 : 102;
        bars[i] = {price, price, price, price, 1, 1704067200000LL + i * 60000};
    }
    host.run(bars, 5);
    ReportC report{};
    host.fill_report(&report);
    const auto all = report.metrics.all;
    const double net = report.net_profit;
    BacktestEngine::free_report(&report);
    if (host.last_run_status() || !host.last_error().empty() || host.live_position_size() != 0
        || all.num_trades != 3 || all.num_wins != 3 || all.num_losses != 0) {
        std::cerr << "NOT COMPARED: status " << host.last_run_status() << "/0 error '"
                  << host.last_error() << "'/'' held " << host.live_position_size()
                  << "/0 trades " << all.num_trades << "/3 wins " << all.num_wins
                  << "/3 losses " << all.num_losses << "/0\n";
        return 1;
    }
    // Three moves of 2 pay one entry and three exits. The last open unit
    // carries one third of the entry fee until the final sale.
    if (all.gross_loss != 0 || all.gross_loss_pct != 0 || !std::isnan(all.profit_factor)
        || all.gross_profit != 2 || all.net_profit != 2 || net != 2 || all.commission_paid != 4
        || host.gross_profit() != 2 || host.gross_loss() != 0
        || !(std::abs(host.held_loss - 0.3333333333) < 1e-15)) {
        std::cerr << std::setprecision(17) << "FAIL: gross loss " << all.gross_loss
                  << "/0 pct " << all.gross_loss_pct << "/0 factor " << all.profit_factor
                  << "/NaN gross profit " << all.gross_profit << "/2 net " << all.net_profit
                  << "/2 report net " << net << "/2 paid " << all.commission_paid
                  << "/4 live profit " << host.gross_profit() << "/2 loss " << host.gross_loss()
                  << "/0 held loss " << host.held_loss << "/0.3333333333\n";
        return 1;
    }
}
