// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

pf_metrics_t figures(ReportMode mode, std::initializer_list<double> prices,
                     std::function<void(Host&)> orders = {}, double point = 1,
                     double rate = 1, double step = 1) {
    Host host;
    auto setup = spec("report-figures");
    setup.report_policy = NativeReportPolicy::KernelRecorded;
    setup.initial_capital = 1000;
    setup.point_value = point;
    setup.account_fx = rate;
    setup.quantity_grid = step;
    host.calculation = std::move(orders);
    REQUIRE(host.set_report_mode_v1(mode) == PF_REPORT_MODE_ACCEPTED);
    REQUIRE(host.set_equity_report_mode(mode) == 0);
    run(host, setup, prices);
    completed(host);
    ReportC report{};
    host.fill_report(&report);
    CHECK(host.last_error().empty());
    CHECK(host.equity_report_mode() == mode);
    CHECK(report.equity_curve_len == (mode == ReportMode::FULL ? int64_t(prices.size()) : 0));
    if (mode == ReportMode::SUMMARY_ONLY) CHECK(!report.trades && !report.equity_curve);
    const auto result = report.metrics;
    BacktestEngine::free_report(&report);
    return result;
}

void round_trip(Host& host) {
    if (host.calculations == 2) put(host, tx(1));
    if (host.calculations == 3) put(host, flat());
}

void hold(ReportMode mode) {
    // The second entry and the strategy's own sale must not move the benchmark.
    // Each pair costs 285. Three pairs lose 20 * 6 * 3 * 0.5.
    const auto two = figures(mode, {80, 95, 110, 120, 75}, [](Host& host) {
        if (host.calculations == 2 || host.calculations == 4) put(host, tx(2));
        if (host.calculations == 3 || host.calculations == 5) put(host, flat());
    }, 3, 0.5, 2);
    REQUIRE(two.all.num_trades == 2);
    near(two.equity.buy_hold_return, -180);
    near(two.equity.buy_hold_return_pct, -18);

    // Three units cost 900; the remaining 100 earns nothing.
    const auto cash = figures(mode, {250, 300, 310, 330}, round_trip);
    REQUIRE(cash.all.num_wins == 1);
    near(cash.equity.buy_hold_return, 90);
    near(cash.equity.buy_hold_return_pct, 9);
}

void averages(ReportMode mode) {
    const auto loss = figures(mode, {80, 100, 90}, round_trip).all;
    REQUIRE(loss.num_losses == 1 && loss.num_wins == 0);
    CHECK(loss.ratio_avg_win_avg_loss == 0);
    CHECK(loss.avg_bars_in_wins == 0);
    CHECK(loss.avg_bars_in_losses == 2);

    const auto empty = figures(mode, {80, 90}).all;
    REQUIRE(empty.num_trades == 0);
    CHECK(empty.avg_bars_in_trade == 0);
    CHECK(std::isnan(empty.ratio_avg_win_avg_loss));

    const auto win = figures(mode, {80, 100, 110}, round_trip).all;
    REQUIRE(win.num_wins == 1 && win.num_losses == 0);
    CHECK(std::isnan(win.ratio_avg_win_avg_loss));
    CHECK(std::isnan(win.profit_factor));
    CHECK(win.avg_bars_in_wins == 2);
}
} // namespace

int main() {
    for (const auto mode : {ReportMode::FULL, ReportMode::SUMMARY_ONLY}) {
        test("first fill and unspent cash", [=] { hold(mode); });
        test("empty trade groups", [=] { averages(mode); });
    }
    return failures ? 1 : 0;
}
