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

}  // namespace

int main() {
    std::printf("-- run-up and drawdown take each bar's excursion at that bar's factor\n");
    excursions_take_each_bar_at_its_own_factor();
    return finish("excursions at each bar's factor");
}
