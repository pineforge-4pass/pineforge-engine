/*
 * Recorded on TradingView: the chart bar's open FX rate holds for the whole
 * bar; a change takes effect at the next chart open.
 *
 * The stop fills in the last child bar after several rate changes, each
 * strictly inside a different child bar.
 *
 * Scenario (five one-minute children per chart bar, no commission, point
 * value 1, margin off):
 *   chart bar 0, children 0-4    flat 100    the script enters long 10
 *   chart bar 1, children 5-9    flat 100    the entry fills at 100; the
 *                                            script places a stop exit at 95
 *   chart bar 2, children 10-14  10-13 flat 100, child 14 falls 100 -> 94
 *                                            -> 96: the stop fills at 95
 *   chart bar 3, children 15-19  flat 96
 *   served rate: 1.0 from the first child; 1.5 from the middle of child 11,
 *   2.0 from the middle of child 12, 2.5 from the middle of child 13 -- three
 *   steps inside chart bar 2, all before the fill.
 *
 * Hand computation: chart bar 2 opens at child 10, where the rate is 1.0:
 *   P&L = (95 - 100) * 10 * 1.0 = -50.
 * The other bases give -75 (1.5), -100 (2.0) and -125 (2.5, the rate at the
 * fill's own child).
 *
 * Why it is red on main: the source layer refuses a magnified run with a
 * timestamped rate series (PineStrategyHost::prepare_native_begin, feature
 * fx_series_bar_magnifier), so no trade is booked; and the kernel converts a
 * fill at the rate in force at its child's own instant (execution_fx in
 * NativeExecutionConsumer::consume_matched_request), 2.5 here.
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
    explicit Host(double fee_percent = 0.0) {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 10.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = fee_percent;
        margin_long_ = 0.0;
        margin_short_ = 0.0;
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int calc = calcs_++;
        if (calc == 0) strategy_entry("L", true, kNaN, kNaN, 10.0);
        if (calc == 1) strategy_exit("X", "L", kNaN, 95.0);
    }

private:
    int calcs_ = 0;
};

void a_fill_after_several_steps_books_at_the_open_factor() {
    std::vector<Bar> bars;
    for (int i = 0; i < 14; ++i) bars.push_back(flat_at(i, 100.0));
    bars.push_back(bar_at(14, 100.0, 100.0, 94.0, 96.0));
    for (int i = 15; i < 20; ++i) bars.push_back(flat_at(i, 96.0));

    const std::int64_t half = kMinute / 2;
    const std::int64_t fx_ts[] = {0, 11 * kMinute + half, 12 * kMinute + half,
                                  13 * kMinute + half};
    const double fx_rate[] = {1.0, 1.5, 2.0, 2.5};

    Host host;
    FX_CHECK(host.set_account_currency_fx_series(fx_ts, fx_rate, 4));
    run_magnified(host, bars, "5");
    require_completed(host);
    FX_CHECK(host.trade_count() == 1);
    if (host.trade_count() != 1) return;
    const Trade row = host.get_trade(0);
    near("entry price", row.entry_price, 100.0);
    near("exit price", row.exit_price, 95.0);
    near("booked factor", booked_factor(row), 1.0);
    near("pnl", row.pnl, (95.0 - 100.0) * 10.0 * 1.0);
}

// TradingView applies the last change before the next chart open to both
// the closing fill and its commission. The opening fee stays at its own rate.
void next_open_uses_the_last_rate() {
    std::vector<Bar> bars;
    for (int i = 0; i < 10; ++i) bars.push_back(flat_at(i, 100.0));
    for (int i = 10; i < 20; ++i) bars.push_back(flat_at(i, 95.0));
    const std::int64_t stamps[]{0, 6 * kMinute, 8 * kMinute};
    const double rates[]{0.86, 0.8551, 0.8510};
    Host host(1.0);
    FX_CHECK(host.set_account_currency_fx_series(stamps, rates, 3));
    run_magnified(host, bars, "5");
    require_completed(host);
    if (host.trade_count() != 1) {
        std::fprintf(stderr, "NOT COMPARED: expected one close, got %d\n", host.trade_count());
        FX_CHECK(false);
        return;
    }
    const auto row = host.get_trade(0);
    FX_CHECK(row.exit_time == 10 * kMinute);
    near("gross conversion", (row.pnl + row.commission) / -50.0, 0.8510);
    near("exit fee conversion", (row.commission - 8.60) / 9.50, 0.8510);
}

}  // namespace

int main() {
    std::printf("-- a fill after several rate steps inside one magnified chart bar books"
                " at the chart bar's open factor\n");
    a_fill_after_several_steps_books_at_the_open_factor();
    next_open_uses_the_last_rate();
    return finish("magnified fill after several steps");
}
