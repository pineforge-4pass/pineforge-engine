#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"
/*
 * An older plain exit touches the chart's high or low on its NEAREST TICK, as
 * on TradingView, even though the raw price doesn't reach its level. It does
 * so with calc_on_order_fills as without it. All prices are made up; no feed
 * and no corpus is loaded.
 *
 * HIGH. A short from 9.60 has a stop of 9.677, which stands on the tick of
 * 9.68. The raw high of 9.675 lies below both, but it counts as 9.68: the exit
 * is there, on that bar. A long's LIMIT at the same level leaves on the same
 * bar at the same price. A stop of 9.69 is one tick away and trades on the
 * next bar.
 * The nearest tick is not the next one outward: a high of 9.655 counts as
 * 9.65, so a stop of 9.657, which stands on 9.66, waits for the next bar.
 *
 * LOW. The raw low of 9.2148 lies above 9.213 and counts as 9.21, the tick on
 * which a long's stop and a short's limit of 9.213 stand: both trade there. A
 * stop of 9.20 isn't reached and leaves the trade to the END at the next open.
 *
 * HALF A TICK. A half cent has no exact double, so the quotient decides, not
 * the decimal text: 9.675 / 0.01 is 967.5 and goes up, 9.655 / 0.01 is
 * 965.4999999999999 and goes down.
 */
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;
static int passed = 0, failed = 0;
#define CHECK(x) do { if (x) ++passed; else { \
    ++failed; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); \
} } while (0)

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
bool near(double a, double b) { return std::abs(a-b) < 1e-8; }

class TickProbe : public pineforge::source::PineStrategyHost {
public:
    TickProbe(bool is_long, double qty, double stop, double limit,
              int end_bar, bool coof = true)
        : long_(is_long), qty_(qty), stop_(stop), limit_(limit), end_(end_bar) {
        initial_capital_ = 100000.0;
        margin_long_ = margin_short_ = 100.0;
        pyramiding_ = 0;
        qty_step_ = 1.0;
        syminfo_.pointvalue = 1.0;
        set_syminfo_mintick(.01);
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = .01;
        slippage_ = 0;
        calc_on_order_fills_ = coof;
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar& bar) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT)
            strategy_entry("E", long_, kNaN, kNaN, qty_, "SEED");
        if (position_side_ != PositionSide::FLAT) {
            strategy_exit("X", "E", limit_, stop_, kNaN, kNaN, kNaN, 100, "X");
            if (extra_order_)
                strategy_order("Idle", true, 1, kNaN, 1000.0);
        }
        if (trade_count() == 1) {
            ++observed_after_exit;
            exit_seen_bar = bar_index_;
            last_seen_raw_high = bar.high;
            last_seen_raw_low = bar.low;
        }
        if (bar_index_ == end_) strategy_close_all("END");
    }
    void extra_order() { extra_order_ = true; }
    const TradeLedger& rows() const { return trades_; }
    double remaining() const { return position_qty_; }
    int observed_after_exit = 0;
    int exit_seen_bar = -1;
    double last_seen_raw_high = kNaN, last_seen_raw_low = kNaN;
private:
    bool long_;
    double qty_, stop_, limit_;
    int end_;
    bool extra_order_ = false;
};

std::vector<Bar> upper_bars(double touch = 9.675) {
    return {
        {9.58,9.61,9.57,9.60,1,1000},
        {9.60,9.62,9.56,9.61,1,2000},
        {9.61,touch,9.60,9.64,1,3000},
        {9.64,9.70,9.62,9.65,1,4000},
        {9.65,9.66,9.61,9.62,1,5000},
    };
}
std::vector<Bar> lower_bars() {
    return {
        {9.30,9.42,9.30,9.41,1,1000},
        {9.40,9.45,9.36,9.37,1,2000},
        {9.37,9.38,9.30,9.31,1,3000},
        {9.31,9.33,9.2148,9.25,1,4000},
        {9.35,9.50,9.32,9.48,1,5000},
    };
}
void check(TickProbe& e, const std::vector<Bar>& bars, double qty,
           double entry, int64_t exit_time, double exit, const char* comment) {
    e.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(e.last_error().empty());
    CHECK(near(e.remaining(),0.0));
    CHECK(e.rows().size()==1);
    if (e.rows().size()!=1) return;
    const auto& t=e.rows()[0];
    CHECK(t.entry_time==2000);
    CHECK(near(t.entry_price,entry));
    CHECK(near(t.qty,qty));
    CHECK(t.exit_time==exit_time);
    CHECK(near(t.exit_price,exit));
    CHECK(t.exit_comment==comment);
    const double direction=t.is_long?1:-1;
    CHECK(near(t.pnl,direction*(exit-entry)*qty-(entry+exit)*qty*.0001));
}

// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are
// made up.
void upper_controls() {
    for (bool coof : {false,true}) {
        TickProbe short_stop(false,1000,9.677,kNaN,3,coof);
        check(short_stop,upper_bars(),1000,9.60,3000,9.68,"X");
    }
    TickProbe long_limit(true,1000,kNaN,9.677,3);
    check(long_limit,upper_bars(),1000,9.60,3000,9.68,"X");
    TickProbe next_tick(false,1000,9.69,kNaN,3);
    check(next_tick,upper_bars(),1000,9.60,4000,9.69,"X");
    // The nearest tick of this high is the one below it, not the next one outward.
    TickProbe inner_tick(false,1000,9.657,kNaN,3);
    check(inner_tick,upper_bars(9.655),1000,9.60,4000,9.66,"X");
}
void lower_controls() {
    TickProbe stop(true,100,9.213,kNaN,3);
    check(stop,lower_bars(),100,9.40,4000,9.21,"X");
    TickProbe limit(false,100,kNaN,9.213,3);
    check(limit,lower_bars(),100,9.40,4000,9.21,"X");
    TickProbe next_tick(true,100,9.20,kNaN,3);
    check(next_tick,lower_bars(),100,9.40,5000,9.35,"END");
}
void narrow_scope_and_liveness() {
    // A far strategy.order beside the stop changes nothing: the stop books
    // on the touch bar at the chart tick, as it does alone. TradingView
    // has no competing chart-tick exclusion.
    TickProbe competing(false,1000,9.677,kNaN,3);
    competing.extra_order();
    check(competing,upper_bars(),1000,9.60,3000,9.68,"X");

    TickProbe e(false,1000,9.677,kNaN,3);
    auto input=upper_bars();
    input.resize(3); // final bar is the raw extreme that causes the new fill
    check(e,input,1000,9.60,3000,9.68,"X");
    CHECK(e.observed_after_exit==2); // fill recalc then ordinary close
    CHECK(e.exit_seen_bar==2);
    CHECK(near(e.last_seen_raw_high,9.675));
    CHECK(near(e.last_seen_raw_low,9.60));
    // Reusing the handle has no persisted chart-boundary or cursor state.
    e.observed_after_exit=0;
    check(e,input,1000,9.60,3000,9.68,"X");
    CHECK(e.observed_after_exit==2);
}
}
int main() {
    upper_controls();
    lower_controls();
    narrow_scope_and_liveness();
    std::printf("%d passed, %d failed\n",passed,failed);
    return failed==0?0:1;
}
