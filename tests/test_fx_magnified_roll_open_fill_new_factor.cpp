/*
 * test_fx_magnified_roll_open_fill_new_factor.cpp -- a fill at the first
 * price of the chart bar where the factor changes books at the new factor
 * (red-first row 5 of the account-currency conversion ruling, rule R3).
 *
 * When the served rate steps exactly at a chart bar's open, that open is the
 * roll instant. A fill at that instant (the roll bar's first price) books at
 * the NEW factor, not at the previous chart bar's: the point at the open is
 * already in force there.
 *
 * Scenario (three one-minute children per chart bar, no commission, point
 * value 1, margin off):
 *   chart bar 0, children 0-2   flat 100   the script enters long 10
 *   chart bar 1, children 3-5   flat 100   the entry fills at 100; the script
 *                                          closes the position
 *   chart bar 2, children 6-8   flat 110   the close fills at the open, 110
 *   served rate: 1.0 from the first child, 2.0 from chart bar 2's open
 *   (child 6), the very instant of the close fill.
 *
 * Hand computation: the roll bar's factor is 2.0 and the fill sits at its
 * open:
 *   P&L = (110 - 100) * 10 * 2.0 = 200.
 * The previous chart bar's factor would give (110 - 100) * 10 * 1.0 = 100.
 *
 * Why it is red on main: the source layer refuses a magnified run with a
 * timestamped rate series (PineStrategyHost::prepare_native_begin, feature
 * fx_series_bar_magnifier), so no trade is booked. On an unmagnified chart
 * main already books such a fill at the new factor (the rate lookup
 * BacktestEngine::supplied_account_currency_fx_at counts a point from its own
 * instant on); this row keeps that true once magnified runs convert.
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
        if (calc == 1) strategy_close("L");
    }

private:
    int calcs_ = 0;
};

void a_fill_at_the_roll_bar_open_books_at_the_new_factor() {
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) bars.push_back(flat_at(i, 100.0));
    for (int i = 6; i < 9; ++i) bars.push_back(flat_at(i, 110.0));

    const std::int64_t fx_ts[] = {0, 6 * kMinute};
    const double fx_rate[] = {1.0, 2.0};

    Host host;
    FX_CHECK(host.set_account_currency_fx_series(fx_ts, fx_rate, 2));
    run_magnified(host, bars, "3");
    require_completed(host);
    FX_CHECK(host.trade_count() == 1);
    if (host.trade_count() != 1) return;
    const Trade row = host.get_trade(0);
    near("entry price", row.entry_price, 100.0);
    near("exit price", row.exit_price, 110.0);
    near("booked factor", booked_factor(row), 2.0);
    near("pnl", row.pnl, (110.0 - 100.0) * 10.0 * 2.0);
}

}  // namespace

int main() {
    std::printf("-- a fill at the roll bar's open books at the new factor on a magnified"
                " chart\n");
    a_fill_at_the_roll_bar_open_books_at_the_new_factor();
    return finish("magnified roll-bar open fill at the new factor");
}
