#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"
/*
 * test_trail_activation_tick_bar.cpp — a trailing stop's ACTIVATION
 * (trail_points / trail_price) is tested against the bar's prices ROUNDED TO
 * THE NEAREST TICK, as on TradingView. It is the trigger rule of a stop and of
 * a limit (test_stop_tick_rounding.cpp), and it holds for the trail's arming,
 * too, while the trail's running best (peak / trough) stays the raw print.
 *
 * The prices below are made up. A short goes in at the open of a 15-minute
 * bar (8.235 -> 8.23), and
 *   strategy.exit("X", "E", trail_points = close * 0.008 / syminfo.mintick,
 *                 trail_offset = 0)            re-issued every bar, or
 *   trail_points = 6.60 / 6.20 fixed           (all of them up to 7 ticks)
 * takes it out at the activation: 8.23 - 0.07 = 8.16. The bar that decides
 * (O 8.18 H 8.21 L 8.165 C 8.20) has a raw low above that level, so a test on
 * raw prices would wait for the later bar whose low is 8.16. On its nearest
 * tick the low is 8.16 and reaches the activation; with offset 0 the trail
 * exits one-shot at the level. A low of 8.167 is nearer to 8.17 and reaches
 * nothing. Re-issuing trail_points from the current close changes nothing: the
 * fixed ones leave on the same bar at the same price.
 *
 * HALF A TICK. A half cent has no exact double, so the quotient decides, not
 * the decimal text. 8.165 / 0.01 is 816.4999999999999, just short of the half,
 * and goes down to 8.16, as the open goes down to 8.23. 8.195 / 0.01 is 819.5
 * and goes up to 8.20: such a low leaves a level of 8.19 alone.
 */

#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                  \
    do {                                                                       \
        double _a = (a), _b = (b);                                             \
        if (!(std::fabs(_a - _b) <= (tol))) {                                  \
            std::printf("  FAIL  %s:%d  %s == %.10f, expected %.10f\n",        \
                        __FILE__, __LINE__, #a, _a, _b);                       \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr int64_t kQuarter = 15 * 60 * 1000;
// The first bar's time, made up like the prices.
constexpr int64_t kFirstBar = 2'000'000 * kQuarter;

Bar mk(double o, double h, double l, double c, int64_t ts = 0) {
    Bar b{};
    b.open = o; b.high = h; b.low = l; b.close = c;
    b.volume = 100000.0; b.timestamp = ts;
    return b;
}

std::vector<Bar> timed(std::vector<Bar> bars) {
    for (std::size_t i = 0; i < bars.size(); ++i) {
        bars[i].timestamp = kFirstBar + static_cast<int64_t>(i) * kQuarter;
    }
    return bars;
}

// Entry 8.23, level 8.16. Both half cents go down.
std::vector<Bar> bars_half_down() {
    return timed({
        mk(8.26, 8.29, 8.24, 8.25),        // 0  signal bar
        mk(8.235, 8.25, 8.20, 8.21),       // 1  entry @ open 8.235 -> 8.23
        mk(8.21, 8.23, 8.17, 8.18),        // 2  low one tick above the level
        mk(8.18, 8.21, 8.18, 8.20),        // 3
        mk(8.20, 8.22, 8.167, 8.18),       // 4  low 8.167 -> tick 8.17: no exit
        mk(8.18, 8.21, 8.165, 8.20),       // 5  low 8.165 -> tick 8.16: exit @8.16
        mk(8.20, 8.22, 8.18, 8.21),        // 6
        mk(8.21, 8.22, 8.19, 8.19),        // 7
        mk(8.19, 8.21, 8.17, 8.18),        // 8
        mk(8.18, 8.20, 8.16, 8.17),        // 9  the first raw low at the level
    });
}

// Entry 8.26, level 8.19. Both half cents go up.
std::vector<Bar> bars_half_up() {
    return timed({
        mk(8.28, 8.30, 8.26, 8.27),        // 0  signal bar
        mk(8.255, 8.27, 8.23, 8.24),       // 1  entry @ open 8.255 -> 8.26
        mk(8.24, 8.26, 8.195, 8.22),       // 2  low 8.195 -> tick 8.20: no exit
        mk(8.22, 8.24, 8.194, 8.21),       // 3  low 8.194 -> tick 8.19: exit @8.19
    });
}

// 100 shares fixed, no commission / slippage, one position, orders processed
// at the next bar's open. Bar 0 enters short; while short, strategy.exit("X",
// "E", trail_points = <mode>, trail_offset = 0) is re-issued every bar —
// trail_points either fixed (fixed_points_) or close * 0.008 / mintick.
class Probe : public pineforge::source::PineStrategyHost {
public:
    Probe() {
        initial_capital_ = 10000.0;
        syminfo_.pointvalue = 1.0;
        syminfo_mintick_ = 0.01;
        qty_step_ = 1.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 100.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        margin_long_ = 0.0;
        margin_short_ = 0.0;
        pyramiding_ = 0;
        slippage_ = 0;
        process_orders_on_close_ = false;
    }
    double fixed_points_ = kNaN;   // NaN -> close * 0.008 / mintick
    double trail_offset_ = 0.0;

    void on_source_bar(const Bar& bar) override {
        if (bar_index_ == 0) strategy_entry("E", false);
        if (position_side_ != PositionSide::FLAT) {
            const double points = std::isnan(fixed_points_)
                ? bar.close * 0.008 / syminfo_mintick_
                : fixed_points_;
            strategy_exit("X", "E", kNaN, kNaN, points, trail_offset_);
        }
    }
    using BacktestEngine::position_side_;
};

void expect_short_exit(const Probe& eng, double entry_px, int exit_bar, double exit_px) {
    CHECK(eng.position_side_ == PositionSide::FLAT);
    CHECK(eng.trade_count() == 1);
    if (eng.trade_count() != 1) return;
    const Trade& t = eng.get_trade(0);
    CHECK(t.is_long == false);
    CHECK(t.entry_time == kFirstBar + 1 * kQuarter);
    CHECK_NEAR(t.entry_price, entry_px, 1e-9);
    CHECK(t.exit_time == kFirstBar + exit_bar * kQuarter);
    CHECK_NEAR(t.exit_price, exit_px, 1e-9);
    CHECK_NEAR(t.qty, 100.0, 1e-9);
    if (t.exit_time != kFirstBar + exit_bar * kQuarter) {
        std::printf("        got exit bar %lld @%.5f (expected bar %d @%.5f)\n",
                    (long long)((t.exit_time - kFirstBar) / kQuarter),
                    t.exit_price, exit_bar, exit_px);
    }
}

// expectation corrected: the prices of the old bars -> those below, because the prices are made up.

void test_reissued_trail_points_exits_on_the_quantized_low() {
    std::printf("-- trail_points = close*0.008/mintick, offset 0 -> bar 5 @8.16 --\n");
    Probe eng;
    auto bars = bars_half_down();
    eng.run(bars.data(), (int)bars.size());
    // 8.21 * 0.8 = 6.568 -> 7 ticks -> 8.16; 8.18 * 0.8 = 6.544 -> 7 -> 8.16.
    // Bar 5: raw low 8.165 > 8.16, tick low 8.16 <= 8.16 -> exit.
    expect_short_exit(eng, 8.23, 5, 8.16);
}

void test_fixed_660_exits_on_the_quantized_low() {
    std::printf("-- trail_points 6.60 -> 7 ticks -> bar 5 @8.16 --\n");
    Probe eng;
    eng.fixed_points_ = 6.60;
    auto bars = bars_half_down();
    eng.run(bars.data(), (int)bars.size());
    expect_short_exit(eng, 8.23, 5, 8.16);
}

// A part of a tick counts as a whole one, also below its half: with 6 ticks the
// level would be 8.17, and bar 2 would reach it.
void test_fixed_620_exits_on_the_quantized_low() {
    std::printf("-- trail_points 6.20 -> 7 ticks -> bar 5 @8.16 --\n");
    Probe eng;
    eng.fixed_points_ = 6.20;
    auto bars = bars_half_down();
    eng.run(bars.data(), (int)bars.size());
    expect_short_exit(eng, 8.23, 5, 8.16);
}

// A half that goes up is a tick away from the level. The entry's own half goes
// up as well: from 8.25 the level would be 8.18, and no bar would reach it.
void test_a_half_that_goes_up_waits_for_the_next_low() {
    std::printf("-- low 8.195 counts as 8.20 -> no exit on bar 2, bar 3 @8.19 --\n");
    Probe eng;
    auto bars = bars_half_up();
    eng.run(bars.data(), (int)bars.size());
    expect_short_exit(eng, 8.26, 3, 8.19);
}

// Control: an activation one tick FURTHER (8 ticks -> 8.15) is reached by
// neither bar 5's quantized low (8.16) nor bar 9's low (8.16): the quantized
// compare does not over-fire, the position is still open at the end of the
// window.
void test_activation_below_the_quantized_low_does_not_fire() {
    std::printf("-- control: trail_points 8 -> 8.15 is below every quantized low -> no exit --\n");
    Probe eng;
    eng.fixed_points_ = 8.0;
    auto bars = bars_half_down();
    eng.run(bars.data(), (int)bars.size());
    CHECK(eng.position_side_ == PositionSide::SHORT);
    CHECK(eng.trade_count() == 0);
}

}  // namespace

int main() {
    test_reissued_trail_points_exits_on_the_quantized_low();
    test_fixed_660_exits_on_the_quantized_low();
    test_fixed_620_exits_on_the_quantized_low();
    test_a_half_that_goes_up_waits_for_the_next_low();
    test_activation_below_the_quantized_low_does_not_fire();
    std::printf("trail_activation_tick_bar: %d passed, %d failed\n",
                tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
