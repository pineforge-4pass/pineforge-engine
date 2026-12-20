// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_host.hpp>

#include <cmath>
#include <iomanip>
#include <initializer_list>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;

struct Fill {
    double units;  // Positive opens a lot, negative reduces it.
    double price;
};

struct Host final : NativeStrategyHost {
    std::vector<Fill> fills;
    using BacktestEngine::gross_loss;

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        const auto i = context.coordinate.interval_index;
        if (i < 0 || static_cast<std::size_t>(i) >= fills.size()) return;
        const double units = fills[i].units;
        if (units > 0)
            (void)submit({native_order::Transact{units}, "open", ""});
        else
            (void)submit({native_order::Reduce{native_order::ExplicitUnits{-units}}, "cut", ""});
    }
};

bool check(const char* name, std::initializer_list<Fill> fills, double fee,
           int wins, int losses, double want) {
    NativeRunSpec spec;
    spec.identity = {"booked-loss", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:LOT";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000000;
    spec.price_tick = 0.01;
    spec.point_value = spec.account_fx = 1;
    spec.quantity_grid = 1;
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = fee;
    Host host;
    host.fills = fills;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << "NOT COMPARED " << name << ": setup " << int(setup.status)
                  << '/' << int(NativeSetupStatus::Applied) << '\n';
        return false;
    }
    // The first bar submits the opening order. Each subsequent open fills one order.
    std::vector<Bar> bars(host.fills.size() + 1);
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const double p = host.fills[i ? i - 1 : 0].price;
        bars[i] = {p, p, p, p, 1, 1704067200000LL + static_cast<int>(i) * 60000};
    }
    host.run(bars.data(), static_cast<int>(bars.size()));
    ReportC report{};
    host.fill_report(&report);
    const auto all = report.metrics.all;
    BacktestEngine::free_report(&report);
    if (host.last_run_status() || !host.last_error().empty() || host.live_position_size() != 0
        || all.num_trades != wins + losses || all.num_wins != wins || all.num_losses != losses) {
        std::cerr << "NOT COMPARED " << name << ": status " << host.last_run_status()
                  << "/0 error '" << host.last_error() << "'/'' held " << host.live_position_size()
                  << "/0 trades " << all.num_trades << '/' << wins + losses << " wins "
                  << all.num_wins << '/' << wins << " losses " << all.num_losses << '/' << losses << '\n';
        return false;
    }
    const double live = host.gross_loss();
    if (all.gross_loss != want || live != want) {
        std::cerr << std::setprecision(17) << "FAIL " << name << ": got " << all.gross_loss
                  << '/' << live << " want " << want << '/' << want << '\n';
        return false;
    }
    if (losses == 0 && !std::isnan(all.profit_factor)) {
        std::cerr << "FAIL " << name << ".profit_factor: got " << all.profit_factor << " want NaN\n";
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Each whole loss is 33.05. Subtracting net from the 400 win would lose precision.
    bool ok = check("whole", {{1, 100}, {-1, 500}, {1, 100}, {-1, 66.95},
                              {1, 100}, {-1, 66.95}}, 0, 1, 2, 66.1);
    // Each rise of 2 covers the exit fee of 1 and its share of the opening fee.
    ok &= check("three-wins", {{3, 100}, {-1, 102}, {-1, 102}, {-1, 102}}, 1, 3, 0, 0);
    // The first cut releases the fee less the last unit's share. Its row quotes
    // 0.01333333333 instead; the later large win hides that difference in net.
    constexpr double released = 0.02 - 0.006666666667;
    ok &= check("mixed", {{3, 100000}, {-2, 99999}, {-1, 150000}},
                0.02, 1, 1, 2 + released + 0.02);
    return ok ? 0 : 1;
}
