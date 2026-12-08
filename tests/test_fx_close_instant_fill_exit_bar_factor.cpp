/*
 * test_fx_close_instant_fill_exit_bar_factor.cpp -- a trade's whole P&L books
 * at the factor of the chart bar it exits on, also when the exit fills at
 * that bar's close and the served rate steps at the next bar's open (extra
 * red-first row 9 of the account-currency conversion ruling, rule R5).
 *
 * A fill at a chart bar's close belongs to that bar: it books at that bar's
 * factor, the rate in force at the bar's open. The close instant is also the
 * next bar's open; a rate step placed there applies from the next bar's first
 * price and must not reach a fill of the bar that is closing.
 *
 * Scenario (one-minute chart, no magnifier, orders processed on the close,
 * long 10, no commission, point value 1, margin off):
 *   bar 0  flat 100   the script enters long 10; it fills at bar 0's close
 *   bar 1  flat 110   the script closes; it fills at bar 1's close, 110
 *   bar 2  flat 110
 *   served rate: 1.0 from bar 0, 2.0 from bar 2's open -- the instant bar 1
 *   closes.
 *
 * Hand computation: the exit bar is bar 1, whose factor is the rate at its
 * open, 1.0:
 *   P&L = (110 - 100) * 10 * 1.0 = 100.
 * The rate in force at the close instant would give (110 - 100) * 10 * 2.0
 * = 200.
 *
 * Why it is red on main: a fill on the close is a driver point dated at the
 * bar's close instant (NativeExecutionConsumer::deliver_confirmed_script,
 * close_time = calculation_time(base), the next period's open), and the
 * settlement converts at the rate in force at the fill's own instant
 * (execution_fx in NativeExecutionConsumer::consume_matched_request), which
 * already counts the step at that instant. Main books 200.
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
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar&) override {
        const int calc = calcs_++;
        if (calc == 0) strategy_entry("L", true, kNaN, kNaN, 10.0);
        if (calc == 1) strategy_close("L");
    }

private:
    int calcs_ = 0;
};

void a_close_fill_books_at_its_own_bar_factor() {
    std::vector<Bar> bars;
    bars.push_back(flat_at(0, 100.0));
    bars.push_back(flat_at(1, 110.0));
    bars.push_back(flat_at(2, 110.0));

    const std::int64_t fx_ts[] = {0, 2 * kMinute};
    const double fx_rate[] = {1.0, 2.0};

    Host host;
    FX_CHECK(host.set_account_currency_fx_series(fx_ts, fx_rate, 2));
    run_plain(host, bars);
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
    std::printf("-- a fill at a bar's close books at that bar's factor when the rate steps"
                " at the next bar's open\n");
    a_close_fill_books_at_its_own_bar_factor();
    return finish("close-instant fill at the exit bar's factor");
}
