#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

/*
 * test_margin_call_trail_exit_chronology.cpp — a margin call and a TRAIL exit
 * on one bar trade in the order of the bar's way, as on TradingView.
 *
 * A trail's fill price is not a resting level: the trail must arm first. So
 * its place on the way is where it fills, and a margin call at an adverse
 * extreme that comes earlier takes its slice first.
 *
 * The prices are made up: a short of 5 @ 2000 is carried in with 10270, and
 * the event bar is O 2005 / H 2040 / L 1960 / C 1990.
 *
 * Fixtures:
 *   A. HIGH-first bar, trail fills after the high -> slice 0.2548 @ 2040 and
 *      the trail closes the remainder 4.7452 @ 1970 on the H->L leg.
 *   B. LOW-first bar with the same deficit at the high -> the trail fills
 *      BEFORE the extreme on the path -> no slice.
 *   C. At zero margin the trail takes the full short.
 *   D. Arming pin: an EXPLICIT trail_offset=0 arms from the placement close
 *      exactly like an OMITTED trail_offset.
 */

#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);    \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

static bool near(double a, double b, double tol = 1e-6) {
    return std::fabs(a - b) < tol;
}

namespace {

static constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

static Bar mk_bar(int64_t ts, double o, double h, double l, double c, double v) {
    Bar b;
    b.open = o; b.high = h; b.low = l; b.close = c; b.volume = v; b.timestamp = ts;
    return b;
}

class MCEngine : public pineforge::source::PineStrategyHost {
public:
    std::string exit_comment(int i) const { return closed_trade_exit_comment(i); }
    double exit_price(int i) const { return closed_trade_exit_price(i); }
    double entry_price(int i) const { return closed_trade_entry_price(i); }
    // expectation corrected: short +quantity -> -quantity, because Pine size
    // encodes the side; the fill-derived magnitudes below are unchanged.
    double trade_size(int i) const { return closed_trade_size(i); }
    int exit_bar(int i) const { return closed_trade_exit_bar_index(i); }
    double position_size() const { return signed_position_size(); }
};

static int margin_call_rows(const MCEngine& eng) {
    int count = 0;
    for (int i = 0; i < eng.trade_count(); ++i) {
        if (eng.exit_comment(i) == std::string("Margin call")) ++count;
    }
    return count;
}

// The carried short: 5 contracts @ 2000, 1x margin, no commission.
// initial_capital 10270 leaves this deficit at the adverse high 2040:
//
//   equity(2040) = 10270 + (2000 - 2040) * 5 = 10070
//   q_min        = 5 - 10070 / 2040          = 0.06372549...
//   floor(0.0001)                            = 0.0637
//   4x                                       = 0.2548
//
// (Cut after the 4x it would be 0.2549.)
//
// The trailing exit has trail_points in ticks with an EXPLICIT trail_offset =
// 0, so it exits at the activation. 3000 ticks at mintick 0.01 puts that at
// 2000 - 30 = 1970.
class TrailChronologyShortProbe : public MCEngine {
public:
    explicit TrailChronologyShortProbe(double margin = 100.0,
                                       double trail_offset = 0.0)
        : trail_offset_(trail_offset) {
        initial_capital_ = 10270.0;
        default_qty_type_ = QtyType::FIXED;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        margin_long_ = margin_short_ = margin;
        process_orders_on_close_ = false;
        qty_step_ = 0.0001;
        syminfo_mintick_ = 0.01;
    }

    void on_source_bar(const Bar& /*bar*/) override {
        if (bar_index_ == 0) {
            strategy_entry("S", false, kNaN, kNaN, /*qty=*/5.0);
        } else if (bar_index_ == 1) {
            // Armed while the position is live; rests for the event bar.
            strategy_exit("X", "S", /*limit=*/kNaN, /*stop=*/kNaN,
                          /*trail_points=*/3000.0,
                          /*trail_offset=*/trail_offset_,
                          /*trail_price=*/kNaN);
        }
    }

private:
    double trail_offset_;
};

static std::vector<Bar> seed_bars(const Bar& event_bar) {
    return {
        mk_bar(1000, 2000.0, 2000.0, 2000.0, 2000.0, 1.0),  // 0: signal
        mk_bar(2000, 2000.0, 2000.0, 2000.0, 2000.0, 1.0),  // 1: fill+arm
        event_bar,                                          // 2: event
    };
}

// |2040 - 2005| = 35 < |2005 - 1960| = 45, so the open is nearer the high:
// path O -> H -> L -> C. The adverse high sits at path position 1.0, the
// trail fills on the H->L leg at 1.875.
static Bar high_first_event_bar() {
    return mk_bar(3000, 2005.0, 2040.0, 1960.0, 1990.0, 1.0);
}

// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are
// made up.

// ---- A: slice at the high, trail closes the remainder ---------------------

static void test_trail_exit_slices_at_adverse_extreme_first() {
    std::printf("test_trail_exit_slices_at_adverse_extreme_first\n");
    std::vector<Bar> bars = seed_bars(high_first_event_bar());

    TrailChronologyShortProbe eng;
    eng.run(bars.data(), (int)bars.size());

    CHECK(eng.trade_count() == 2);
    CHECK(margin_call_rows(eng) == 1);
    CHECK(eng.exit_comment(0) == std::string("Margin call"));
    CHECK(near(eng.trade_size(0), -0.2548, 1e-9));
    CHECK(near(eng.exit_price(0), 2040.0));
    CHECK(near(eng.entry_price(0), 2000.0));
    CHECK(eng.exit_bar(0) == 2);
    CHECK(eng.exit_comment(1) != std::string("Margin call"));
    CHECK(near(eng.trade_size(1), -4.7452, 1e-9));
    CHECK(near(eng.exit_price(1), 1970.0));
    CHECK(near(eng.position_size(), 0.0));
}

// ---- B: a trail that fills BEFORE the extreme stays quiet -----------------

static void test_trail_exit_before_extreme_stays_quiet() {
    std::printf("test_trail_exit_before_extreme_stays_quiet\n");
    // LOW-first bar: |2040 - 1980| = 60 > |1980 - 1960| = 20, so the path
    // is O -> L -> H -> C and the trail fills at 1970 on the O->L leg
    // (position 0.5), before the adverse high at position 2.0. The
    // deficit at that high is the SAME as fixture A — only the chronology
    // differs, and it must keep the slice suppressed.
    std::vector<Bar> bars = seed_bars(
        mk_bar(3000, 1980.0, 2040.0, 1960.0, 2000.0, 1.0));

    TrailChronologyShortProbe eng;
    eng.run(bars.data(), (int)bars.size());

    CHECK(eng.trade_count() == 1);
    CHECK(margin_call_rows(eng) == 0);
    CHECK(near(eng.trade_size(0), -5.0, 1e-9));
    CHECK(near(eng.exit_price(0), 1970.0));
    CHECK(near(eng.position_size(), 0.0));
}

// ---- C: zero margin leaves the full size for the trail --------------------

static void test_trail_chronology_disabled_emulator_stays_quiet() {
    std::printf("test_trail_chronology_disabled_emulator_stays_quiet\n");
    std::vector<Bar> bars = seed_bars(high_first_event_bar());

    TrailChronologyShortProbe eng(/*margin=*/0.0);
    eng.run(bars.data(), (int)bars.size());

    CHECK(eng.trade_count() == 1);
    CHECK(margin_call_rows(eng) == 0);
    CHECK(near(eng.trade_size(0), -5.0, 1e-9));
    CHECK(near(eng.exit_price(0), 1970.0));
}

// ---- D: the explicit zero arms from the placement close like the omitted --

// Both cells share this fixture: the exit is issued on bar 1 at its close
// 1960 (the running extreme restarts there), already past the 1970
// activation for a short, and bar 2 opens ABOVE that level and never trades
// down to it. Only a carried armed state can fill there. As on TradingView a
// placement-armed zero-offset trail fills at the open that gaps through its
// level (test_zero_offset_trail_rides), and the explicit zero carries that
// state exactly as the omitted offset does.
static void test_zero_offset_arms_from_the_placement_close_like_omitted() {
    std::printf("test_zero_offset_arms_from_the_placement_close_like_omitted\n");
    std::vector<Bar> bars = {
        mk_bar(1000, 2000.0, 2000.0, 2000.0, 2000.0, 1.0),
        mk_bar(2000, 2000.0, 2000.0, 1950.0, 1960.0, 1.0),
        mk_bar(3000, 1980.0, 1985.0, 1975.0, 1982.0, 1.0),
        mk_bar(4000, 1982.0, 1986.0, 1976.0, 1983.0, 1.0),
    };

    // Explicit zero: armed at the placement close 1960, the open 1980 gaps
    // through the level -> the open print, bar 2.
    TrailChronologyShortProbe explicit_zero(/*margin=*/100.0,
                                            /*trail_offset=*/0.0);
    explicit_zero.run(bars.data(), (int)bars.size());
    CHECK(explicit_zero.trade_count() == 1);
    if (explicit_zero.trade_count() == 1) {
        CHECK(near(explicit_zero.exit_price(0), 1980.0));
        CHECK(explicit_zero.exit_bar(0) == 2);
    }
    CHECK(near(explicit_zero.position_size(), 0.0));

    // Omitted offset: the carried extreme keeps the activation armed, so
    // the exit fills at bar 2's open.
    TrailChronologyShortProbe omitted(/*margin=*/100.0,
                                      /*trail_offset=*/kNaN);
    omitted.run(bars.data(), (int)bars.size());
    CHECK(omitted.trade_count() == 1);
    if (omitted.trade_count() == 1) {
        CHECK(near(omitted.exit_price(0), 1980.0));
        CHECK(omitted.exit_bar(0) == 2);
    }
    CHECK(near(omitted.position_size(), 0.0));
}

}  // namespace

int main() {
    std::printf("=== test_margin_call_trail_exit_chronology ===\n");

    test_trail_exit_slices_at_adverse_extreme_first();
    test_trail_exit_before_extreme_stays_quiet();
    test_trail_chronology_disabled_emulator_stays_quiet();
    test_zero_offset_arms_from_the_placement_close_like_omitted();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return (tests_failed > 0) ? 1 : 0;
}
