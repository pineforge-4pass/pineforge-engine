/*
 * test_fx_magnified_unserved_rate_factor_one.cpp -- while the served rate is
 * not available (na), the conversion factor is 1, also for a magnified chart
 * bar whose first served point arrives inside it (red-first row 8 of the
 * account-currency conversion ruling, rule R6 with R1).
 *
 * A served rate series can start after the run's first bar: before its first
 * point the rate is na and the account does not convert (factor 1). A chart
 * bar that opens in that stretch keeps factor 1 for every fill inside it,
 * even after the first served point arrives in one of its children. The
 * first served rate is not carried back over the na stretch.
 *
 * Scenario (three one-minute children per chart bar, no commission, point
 * value 1, margin off, no scalar rate supplied):
 *   chart bar 0, children 0-2   flat 100     the script enters long 10
 *   chart bar 1, children 3-5   flat 100     the entry fills at 100; the
 *                                            script places a limit exit at 110
 *   chart bar 2, children 6-8   6 and 7 flat 100, child 8 rises 100 -> 112
 *                                            -> 111: the limit fills at 110
 *   chart bar 3, children 9-11  flat 111
 *   served rate: the first and only point is 2.0 at child 7's open; before it
 *   the rate is na.
 *
 * Hand computation: chart bar 2 opens at child 6, where no served point is in
 * force, so its factor is 1:
 *   P&L = (110 - 100) * 10 * 1 = 100.
 * Converting at the first served rate gives (110 - 100) * 10 * 2.0 = 200.
 *
 * Why it is red on main: the source layer refuses a magnified run with a
 * timestamped rate series (PineStrategyHost::prepare_native_begin, feature
 * fx_series_bar_magnifier), so no trade is booked; and the kernel converts
 * the fill at the rate in force at its child's own instant (execution_fx in
 * NativeExecutionConsumer::consume_matched_request), 2.0 here. On an
 * unmagnified chart main already converts at 1 before the first point (the
 * fallback of BacktestEngine::supplied_account_currency_fx_at when no scalar
 * rate was supplied).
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

void a_chart_bar_opened_without_a_served_rate_converts_at_one() {
    std::vector<Bar> bars;
    for (int i = 0; i < 8; ++i) bars.push_back(flat_at(i, 100.0));
    bars.push_back(bar_at(8, 100.0, 112.0, 100.0, 111.0));
    for (int i = 9; i < 12; ++i) bars.push_back(flat_at(i, 111.0));

    const std::int64_t fx_ts[] = {7 * kMinute};
    const double fx_rate[] = {2.0};

    Host host;
    FX_CHECK(host.set_account_currency_fx_series(fx_ts, fx_rate, 1));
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
    std::printf("-- a magnified chart bar that opens before the first served rate converts"
                " at factor 1\n");
    a_chart_bar_opened_without_a_served_rate_converts_at_one();
    return finish("magnified chart bar without a served rate converts at 1");
}
