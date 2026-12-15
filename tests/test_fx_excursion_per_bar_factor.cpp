/*
 * test_fx_excursion_per_bar_factor.cpp -- a trade's run-up and drawdown in
 * account currency are the maximum over bars of that bar's price excursion
 * times that bar's factor (red-first row 7 of the account-currency conversion
 * ruling, rule R4).
 *
 * The cash extreme is tracked bar by bar, each bar at its own factor. It is
 * not the price extreme converted at the exit (or readout) rate, and the two
 * differ whenever a rate step lies between the extreme and the exit.
 *
 * Scenario (one-minute chart, no magnifier, long 10, no commission, point
 * value 1, margin off):
 *   bar 0  flat 100                         the script enters long 10
 *   bar 1  flat 100                         the entry fills at the open, 100
 *   bar 2  open 100 high 120 low 90 close 100       factor 1.0
 *   bar 3  open 100 high 108 low 97 close 100       factor 2.0; the script
 *                                                   closes the position
 *   bar 4  flat 100                         the close fills at the open, 100
 *   served rate: 1.0 from bar 0, 2.0 from bar 3's open.
 *
 * Hand computation (excursion = price move x 10 x the bar's factor):
 *   run-up   = max(bar 2: (120 - 100) * 10 * 1.0 = 200,
 *                  bar 3: (108 - 100) * 10 * 2.0 = 160,
 *                  exit:  (100 - 100) * 10 * 2.0 =   0) = 200
 *   drawdown = max(bar 2: (100 - 90) * 10 * 1.0 = 100,
 *                  bar 3: (100 - 97) * 10 * 2.0 =  60,
 *                  exit:  0)                            = 100
 * The exit-rate basis gives run-up 200 * 2.0 = 400 and drawdown
 * 100 * 2.0 = 200.
 *
 * Why it is red on main: the kernel keeps each lot's extreme in price units
 * only (NativeExecutionConsumer::apply_excursion) and converts it once, at
 * the closing execution's rate (BacktestEngine::build_close_trade_with_costs,
 * runup * pv * fx and drawdown * pv * fx), so main reports 400 and 200.
 */

#include <cstdint>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"
#include "fx_chart_bar_factor_fixture.hpp"

using namespace pineforge;
using namespace fx_rows;

namespace {

class Host : public pineforge::source::PineStrategyHost {
public:
    Host() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 10.0;
        commission_value_ = 0.0;
        margin_long_ = 0.0;
        margin_short_ = 0.0;
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int calc = calcs_++;
        if (calc == 0) strategy_entry("L", true, kNaN, kNaN, 10.0);
        if (calc == 3) strategy_close("L");
    }

private:
    int calcs_ = 0;
};

void excursions_take_each_bar_at_its_own_factor() {
    std::vector<Bar> bars;
    bars.push_back(flat_at(0, 100.0));
    bars.push_back(flat_at(1, 100.0));
    bars.push_back(bar_at(2, 100.0, 120.0, 90.0, 100.0));
    bars.push_back(bar_at(3, 100.0, 108.0, 97.0, 100.0));
    bars.push_back(flat_at(4, 100.0));
    bars.push_back(flat_at(5, 100.0));

    const std::int64_t fx_ts[] = {0, 3 * kMinute};
    const double fx_rate[] = {1.0, 2.0};

    Host host;
    FX_CHECK(host.set_account_currency_fx_series(fx_ts, fx_rate, 2));
    run_plain(host, bars);
    require_completed(host);
    FX_CHECK(host.trade_count() == 1);
    if (host.trade_count() != 1) return;
    const Trade row = host.get_trade(0);
    near("entry price", row.entry_price, 100.0);
    near("exit price", row.exit_price, 100.0);
    near("run-up", row.max_runup, (120.0 - 100.0) * 10.0 * 1.0);
    near("drawdown", row.max_drawdown, (100.0 - 90.0) * 10.0 * 1.0);
}

class SplitHost final : public source::PineStrategyHost {
public:
    SplitHost() {
        initial_capital_ = 10000;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 1;
        margin_long_ = margin_short_ = 0;
        process_orders_on_close_ = false;
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true, kNaN, kNaN, 2.0);
        if (pine_bar_index() == 2) strategy_close("L", "", 1.0);
        if (pine_bar_index() == 3 && trade_count() == 1) {
            up = closed_trade_max_runup_percent(0);
            down = closed_trade_max_drawdown_percent(0);
        }
    }

    double up = kNaN, down = kNaN;
};

// TradingView keeps each extreme at its own rate. Both the closed unit
// and the survivor bear their own opening fee. A gain below that fee
// gives zero run-up; the same fee adds to the loss.
void split_excursions(double high, double expected_up) {
    SplitHost host;
    const std::vector<Bar> bars{flat_at(0, 100), flat_at(1, 100),
        bar_at(2, 100, high, 95, 100), flat_at(3, 100), flat_at(4, 100)};
    const std::int64_t times[]{0, 3 * kMinute};
    const double rates[]{2, 1};
    FX_CHECK(host.set_account_currency_fx_series(times, rates, 2));
    run_plain(host, bars);
    require_completed(host);
    if (host.trade_count() != 1 || host.report_trade_count() != 2) {
        std::fprintf(stderr, "NOT COMPARED: expected one close and two rows, got %d and %d\n",
                     host.trade_count(), host.report_trade_count());
        FX_CHECK(false);
        return;
    }
    for (int i = 0; i < 2; ++i) {
        const auto row = host.get_report_trade(i);
        FX_CHECK(row.open_at_end == (i == 1));
        FX_CHECK(row.qty == 1);
        near("unit run-up after opening fee", row.max_runup, expected_up);
        near("unit drawdown including opening fee", row.max_drawdown, 12);
    }
    // With no fee, zero cost gave zero excursions and a loss on negative
    // cost gave positive run-up. The price alone does not decide the cost.
    // The closed trade's cost includes the opening fee but excludes the exit fee
    // (TradingView s141r4). Each unit here carries half the opening fee of four.
    // TradingView reading: s141r4 used $1 cost for two shares at $0 with a $1 opening fee, even after closing. Here each unit costs 100 + 2.
    near("closed run-up percent", host.up, expected_up / 102 * 100);
    // TradingView reading: s141r4 showed 17330% closed drawdown on that $1 cost, excluding the $1 exit fee. Here the divisor stays 102.
    near("closed drawdown percent", host.down, 12.0 / 102 * 100);
}

}  // namespace

int main() {
    std::printf("-- run-up and drawdown take each bar's excursion at that bar's factor\n");
    excursions_take_each_bar_at_its_own_factor();
    split_excursions(104, 6);    // Gain 8 less 2 paid at entry.
    split_excursions(100.5, 0);  // Gain 1 cannot cover the opening fee.
    return finish("excursions at each bar's factor");
}
