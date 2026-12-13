#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"
/*
 * test_trail_activation_tick_bar.cpp — round 7 family K,
 * design-trail-activation-tick-bar: TradingView tests a trailing stop's
 * ACTIVATION (trail_points / trail_price) against the bar's OHLC QUANTIZED
 * to the tick — the round-6 stop / limit trigger rule (test_stop_tick_
 * rounding.cpp) extended to the trail's arming — while the trail's running
 * best (peak / trough) stays the raw print (round 5; stopround-xt-L-trail).
 *
 * Pinned with three `lab tv` tapes on NYSE:F 15m; synthetic prices below
 * illustrate the same fixed-quantity rule without quoting their records.
 * Consider a short entered at a 15-minute bar's
 * open (8.065 -> 8.06) with
 *   strategy.exit("XS", "S", trail_points = close * 0.008 / syminfo.mintick,
 *                 trail_offset = 0)            re-issued every bar, or
 *   trail_points = 6.60 / 6.54 fixed           (all ceil to 7 ticks),
 * exits at the activation on the same bar. Activation = 8.06 - 0.07 =
 * 7.99; a bar (O 8.01 H 8.02 L 7.994 C 8.005) has a raw low of
 * 7.994 — above the level, so a raw-only test delays the exit until
 * a later bar's low reaches 7.99 — and a tick-quantized low of 7.99:
 * floor(799.4 + 0.5) = 799, which reaches the activation; with
 * offset 0 the trail exits one-shot at the level. Re-issuing trail_points
 * from the current close is irrelevant (the fixed tapes are identical).
 *
 * The fixture inputs below retain their original bar ordering;
 * the numerical illustration above is synthetic and independent of them.
 *
 * R5 lane P9: the one-bar rows below used to call the TradingView exit-path
 * resolver (`resolve_exit_path_fill`, a tests-only copy since lane N10).
 * They now run tests/trail_exit_product_probe.hpp — the adapter's own
 * lowering and the kernel consumer's walk, the one fill simulation the
 * repository ships — and read the fill back from the kernel's public event
 * record. The product spells the quantized activation as the adapter's
 * half-tick threshold — on a one-shot limit (source_trigger_threshold) and,
 * since lane E5's tapes, on a trailing leg's arm (source_trail_arm_level) —
 * so the tick twin below is only the arithmetic that names the quantized
 * print the rule reads.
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
// The fixture's first bar timestamp.
constexpr int64_t k0415_1430Z = 1744727400000LL;

Bar mk(double o, double h, double l, double c, int64_t ts = 0) {
    Bar b{};
    b.open = o; b.high = h; b.low = l; b.close = c;
    b.volume = 100000.0; b.timestamp = ts;
    return b;
}

// NYSE:F 15-minute fixture input; the illustration above uses synthetic prices.
std::vector<Bar> f15_0415() {
    std::vector<Bar> bars = {
        mk(9.51, 9.525, 9.46, 9.5),        // 14:30  signal bar
        mk(9.495, 9.5, 9.44, 9.465),       // 14:45  entry @ open 9.495 -> 9.49
        mk(9.465, 9.485, 9.42, 9.425),     // 15:00
        mk(9.425, 9.455, 9.425, 9.435),    // 15:15
        mk(9.435, 9.46, 9.42, 9.425),      // 15:30
        mk(9.43, 9.45, 9.415, 9.445),      // 15:45  low 9.415 -> tick 9.41: TV exits @9.41
        mk(9.445, 9.46, 9.43, 9.445),      // 16:00
        mk(9.445, 9.46, 9.43, 9.435),      // 16:15
        mk(9.44, 9.45, 9.42, 9.435),       // 16:30
        mk(9.435, 9.44, 9.41, 9.415),      // 16:45  low 9.41: the engine's old exit
    };
    for (std::size_t i = 0; i < bars.size(); ++i) {
        bars[i].timestamp = k0415_1430Z + static_cast<int64_t>(i) * kQuarter;
    }
    return bars;
}

// NYSE:F strategy() of the pins: 100 shares fixed, no commission / slippage,
// one position, orders processed at the next bar's open. Bar 0 enters short;
// while short, strategy.exit("X", "E", trail_points = <mode>, trail_offset =
// 0) is re-issued every bar — trail_points either fixed (fixed_points_) or
// close * 0.008 / mintick (the probe's form).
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
        margin_long_ = 100.0;
        margin_short_ = 100.0;
        pyramiding_ = 0;
        slippage_ = 0;
        process_orders_on_close_ = false;
        margin_call_enabled_ = false;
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

void expect_short_exit(const Probe& eng, int exit_bar, double exit_px) {
    CHECK(eng.position_side_ == PositionSide::FLAT);
    CHECK(eng.trade_count() == 1);
    if (eng.trade_count() != 1) return;
    const Trade& t = eng.get_trade(0);
    CHECK(t.is_long == false);
    CHECK(t.entry_time == k0415_1430Z + 1 * kQuarter);
    CHECK_NEAR(t.entry_price, 9.49, 1e-9);
    CHECK(t.exit_time == k0415_1430Z + exit_bar * kQuarter);
    CHECK_NEAR(t.exit_price, exit_px, 1e-9);
    CHECK_NEAR(t.qty, 100.0, 1e-9);
    if (t.exit_time != k0415_1430Z + exit_bar * kQuarter) {
        std::printf("        got exit bar %lld @%.5f (expected bar %d @%.5f)\n",
                    (long long)((t.exit_time - k0415_1430Z) / kQuarter),
                    t.exit_price, exit_bar, exit_px);
    }
}

// ── engine: the three tapes ───────────────────────────────────────────

void test_reissued_trail_points_exits_on_the_quantized_low() {
    std::printf("-- f15-trail-0415-reissue: trail_points = close*0.008/mintick, offset 0 -> 15:45Z @9.41 --\n");
    Probe eng;
    auto bars = f15_0415();
    eng.run(bars.data(), (int)bars.size());
    // 9.465 * 0.8 = 7.572 -> 8 ticks -> 9.41; 9.425 * 0.8 = 7.54 -> 8 -> 9.41.
    // Bar 5 (15:45Z): raw low 9.415 > 9.41, tick low 9.41 <= 9.41 -> exit.
    expect_short_exit(eng, 5, 9.41);
}

void test_fixed_760_exits_on_the_quantized_low() {
    std::printf("-- f15-trail-0415-fixed760: trail_points 7.60 -> 8 ticks -> 15:45Z @9.41 --\n");
    Probe eng;
    eng.fixed_points_ = 7.60;
    auto bars = f15_0415();
    eng.run(bars.data(), (int)bars.size());
    expect_short_exit(eng, 5, 9.41);
}

void test_fixed_754_exits_on_the_quantized_low() {
    std::printf("-- f15-trail-0415-fixed754: trail_points 7.54 -> 8 ticks -> 15:45Z @9.41 --\n");
    Probe eng;
    eng.fixed_points_ = 7.54;
    auto bars = f15_0415();
    eng.run(bars.data(), (int)bars.size());
    expect_short_exit(eng, 5, 9.41);
}

// Control: an activation one tick FURTHER (9 ticks -> 9.40) is reached by
// neither the quantized 15:45Z low (9.41) nor the 16:45Z low (9.41): the
// quantized compare does not over-fire, the position is still open at the
// end of the window.
void test_activation_below_the_quantized_low_does_not_fire() {
    std::printf("-- control: trail_points 9 -> 9.40 is below every quantized low -> no exit --\n");
    Probe eng;
    eng.fixed_points_ = 9.0;
    auto bars = f15_0415();
    eng.run(bars.data(), (int)bars.size());
    CHECK(eng.position_side_ == PositionSide::SHORT);
    CHECK(eng.trade_count() == 0);
}

}  // namespace

int main() {
    test_reissued_trail_points_exits_on_the_quantized_low();
    test_fixed_760_exits_on_the_quantized_low();
    test_fixed_754_exits_on_the_quantized_low();
    test_activation_below_the_quantized_low_does_not_fire();
    std::printf("trail_activation_tick_bar: %d passed, %d failed\n",
                tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
