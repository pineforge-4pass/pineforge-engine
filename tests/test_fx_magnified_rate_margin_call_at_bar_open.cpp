/*
 * test_fx_magnified_rate_margin_call_at_bar_open.cpp -- a margin call caused
 * by the rate alone, on a magnified chart, fills at the next chart bar's open
 * (red-first row 4 of the account-currency conversion ruling, rule R2 with R1).
 *
 * When only the served rate moves, the open position is re-marked at the
 * first price of the chart bar whose factor changed, and the margin call is
 * filled there: at that chart bar's open price, booked at the new factor and
 * sized by the existing margin-call quantity rule. On a magnified chart the
 * child bar in which the rate stepped is not that point: a step inside a
 * chart bar reaches the account at the next chart bar's first price.
 *
 * Scenario (three one-minute children per chart bar, prices flat at 100
 * throughout, capital 10000, fixed quantity 100, long margin 100 %, quantity
 * step 0.0001, no commission, point value 1):
 *   chart bar 0, children 0-2    the script enters long 100
 *   chart bar 1, children 3-5    the entry fills at 100 (margin 10000 of
 *                                10000 equity at rate 1.0)
 *   chart bar 2, children 6-8    the served rate steps 1.0 -> 1.001 at child
 *                                7's open, inside this chart bar
 *   chart bar 3, children 9-11   first chart bar whose factor is 1.001
 *   chart bar 4, children 12-14
 *
 * Hand computation, at chart bar 3's open (child 9, price 100):
 *   equity   = 10000 (no price move)
 *   required = 100 * 100 * 1.001 * 100 % = 10010, a deficit of 10
 *   units    = 10 / (100 * 1.001) = 0.0999000999..., floored to the quantity
 *              step 0.0999, times the margin-call multiple 4 = 0.3996
 * so one margin-call row: 0.3996 at 100, dated at chart bar 3's open
 * (9 minutes). Nothing is filled at child 7, where the step fell.
 *
 * Why it is red on main: the source layer refuses a magnified run with a
 * timestamped rate series (PineStrategyHost::prepare_native_begin, feature
 * fx_series_bar_magnifier), so no margin call is booked; and the kernel's own
 * rate-roll check point (NativeExecutionConsumer::fx_roll_margin_check_at,
 * kind FxRoll) is the child point where the step falls, 7 minutes.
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
        default_qty_value_ = 100.0;
        commission_value_ = 0.0;
        margin_long_ = 100.0;
        margin_short_ = 100.0;
        qty_step_ = 0.0001;
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        if (calcs_++ == 0) strategy_entry("L", true, kNaN, kNaN, 100.0);
    }

private:
    int calcs_ = 0;
};

void a_rate_only_margin_call_fills_at_the_next_chart_bar_open() {
    std::vector<Bar> bars;
    for (int i = 0; i < 15; ++i) bars.push_back(flat_at(i, 100.0));

    const std::int64_t fx_ts[] = {0, 7 * kMinute};
    const double fx_rate[] = {1.0, 1.001};

    Host host;
    FX_CHECK(host.set_account_currency_fx_series(fx_ts, fx_rate, 2));
    run_magnified(host, bars, "3");
    require_completed(host);
    FX_CHECK(host.trade_count() == 1);
    if (host.trade_count() != 1) return;
    const Trade row = host.get_trade(0);
    if (row.exit_time != 9 * kMinute) {
        std::printf("  margin call dated %lld ms, expected %lld ms\n",
                    static_cast<long long>(row.exit_time),
                    static_cast<long long>(9 * kMinute));
    }
    FX_CHECK(row.exit_comment == std::string("Margin call"));
    FX_CHECK(row.exit_time == 9 * kMinute);
    near("exit price", row.exit_price, 100.0);
    near("liquidated quantity", row.qty, 0.3996);
}

}  // namespace

int main() {
    std::printf("-- a margin call caused by the rate alone fills at the next chart bar's"
                " open on a magnified chart\n");
    a_rate_only_margin_call_fills_at_the_next_chart_bar_open();
    return finish("magnified rate-only margin call at the chart bar open");
}
