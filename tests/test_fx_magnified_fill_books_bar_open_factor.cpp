/*
 * test_fx_magnified_fill_books_bar_open_factor.cpp -- one conversion factor
 * per chart bar on a magnified chart (red-first row 1 of the account-currency
 * conversion ruling, rule R1).
 *
 * A chart bar has one account-currency factor: the rate in force at the chart
 * bar's open. A fill inside a magnified chart bar books at that factor,
 * whichever child bar it falls in, even when the served rate steps between
 * the chart bar's open and the fill; the step applies from the next chart
 * bar's first price.
 *
 * Scenario (three one-minute children per chart bar, no commission, point
 * value 1, margin off):
 *   chart bar 0, children 0-2   flat 100     the script enters long 10
 *   chart bar 1, children 3-5   flat 100     the entry fills at 100; the
 *                                            script places a limit exit at 110
 *   chart bar 2, children 6-8   6 and 7 flat 100, child 8 rises 100 -> 112
 *                                            -> 111: the limit fills at 110
 *   chart bar 3, children 9-11  flat 111
 *   served rate: 1.0 from the first child, 2.0 from child 7's open, which is
 *   inside chart bar 2 and before the fill.
 *
 * Hand computation: chart bar 2 opens at child 6, where the rate is 1.0, so
 * the exit books at factor 1.0:
 *   P&L = (110 - 100) * 10 * 1.0 = 100.
 * Booking at the child's own rate would give (110 - 100) * 10 * 2.0 = 200.
 *
 * Why it is red on main: the source layer refuses a magnified run that
 * carries a timestamped rate series (PineStrategyHost::prepare_native_begin,
 * feature fx_series_bar_magnifier), so no trade is booked; and the kernel
 * converts every fill at the rate in force at its child's own instant
 * (NativeExecutionConsumer::consume_matched_request, execution_fx), which is
 * 2.0 here.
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
        if (calc == 1) strategy_exit("X", "L", 110.0, kNaN);
    }

private:
    int calcs_ = 0;
};

void a_fill_after_a_step_inside_the_chart_bar_books_at_the_open_factor() {
    std::vector<Bar> bars;
    for (int i = 0; i < 8; ++i) bars.push_back(flat_at(i, 100.0));
    bars.push_back(bar_at(8, 100.0, 112.0, 100.0, 111.0));
    for (int i = 9; i < 12; ++i) bars.push_back(flat_at(i, 111.0));

    const std::int64_t fx_ts[] = {0, 7 * kMinute};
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
    near("booked factor", booked_factor(row), 1.0);
    near("pnl", row.pnl, (110.0 - 100.0) * 10.0 * 1.0);
}

}  // namespace

int main() {
    std::printf("-- a fill after a rate step inside a magnified chart bar books at the"
                " chart bar's open factor\n");
    a_fill_after_a_step_inside_the_chart_bar_books_at_the_open_factor();
    return finish("magnified fill books the chart bar's open factor");
}
