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

// A program's buy and hold is the capital times the move from the first open to
// the last close, whatever the program trades: capital * (last / first - 1).
void hold(ReportMode mode) {
    // Neither the program's own trades nor the size step, the value of a point
    // or the account's rate move the benchmark: 1000 * (75 / 80 - 1).
    // expectation corrected: -180 and -18% -> -62.5 and -6.25%, because it
    // starts at the first open and not at the first fill.
    const auto two = figures(mode, {80, 95, 110, 120, 75}, [](Host& host) {
        if (host.calculations == 2 || host.calculations == 4) put(host, tx(2));
        if (host.calculations == 3 || host.calculations == 5) put(host, flat());
    }, 3, 0.5, 2);
    REQUIRE(two.all.num_trades == 2);
    near(two.equity.buy_hold_return, -62.5);
    near(two.equity.buy_hold_return_pct, -6.25);

    // The whole capital is held, not whole units of it: 1000 * (330 / 250 - 1).
    // expectation corrected: 90 and 9% -> 320 and 32%, because no cash stays idle.
    const auto cash = figures(mode, {250, 300, 310, 330}, round_trip);
    REQUIRE(cash.all.num_wins == 1);
    near(cash.equity.buy_hold_return, 320);
    near(cash.equity.buy_hold_return_pct, 32);

    // From 100 to 110 is a tenth of the capital, with a trade and without one.
    for (const bool trades : {true, false}) {
        const auto tenth = figures(mode, {100, 105, 95, 110},
                                   trades ? std::function<void(Host&)>(round_trip)
                                          : std::function<void(Host&)>());
        REQUIRE(tenth.all.num_trades == (trades ? 1 : 0));
        near(tenth.equity.buy_hold_return, 100);
        near(tenth.equity.buy_hold_return_pct, 10);
    }
}

// A program's group without a trade has no average and no ratio.
void averages(ReportMode mode) {
    const auto loss = figures(mode, {80, 100, 90}, round_trip).all;
    REQUIRE(loss.num_losses == 1 && loss.num_wins == 0);
    // expectation corrected: 0 -> not a number, here and below, because there
    // is no win to average, and later no trade at all.
    CHECK(std::isnan(loss.ratio_avg_win_avg_loss));
    CHECK(std::isnan(loss.avg_bars_in_wins));
    CHECK(loss.avg_bars_in_losses == 2);

    const auto empty = figures(mode, {80, 90}).all;
    REQUIRE(empty.num_trades == 0);
    CHECK(std::isnan(empty.avg_bars_in_trade));
    CHECK(std::isnan(empty.ratio_avg_win_avg_loss));

    const auto win = figures(mode, {80, 100, 110}, round_trip).all;
    REQUIRE(win.num_wins == 1 && win.num_losses == 0);
    CHECK(std::isnan(win.ratio_avg_win_avg_loss));
    CHECK(std::isnan(win.profit_factor));
    CHECK(std::isnan(win.avg_bars_in_losses));
    CHECK(win.avg_bars_in_wins == 2);
}
} // namespace

int main() {
    for (const auto mode : {ReportMode::FULL, ReportMode::SUMMARY_ONLY}) {
        test("first open to last close", [=] { hold(mode); });
        test("empty trade groups", [=] { averages(mode); });
    }
    return failures ? 1 : 0;
}
