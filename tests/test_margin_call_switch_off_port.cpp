/*
 * Zero margin leaves the entire short available for the limit or trail.
 */

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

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

namespace {

template <typename T, typename = void>
struct HasMarginCallSetter : std::false_type {};
template <typename T>
struct HasMarginCallSetter<T, std::void_t<decltype(&T::set_margin_call_enabled)>> : std::true_type {};
template <typename T, typename = void>
struct HasMarginCallGetter : std::false_type {};
template <typename T>
struct HasMarginCallGetter<T, std::void_t<decltype(&T::margin_call_enabled)>> : std::true_type {};
static_assert(!HasMarginCallSetter<source::PineStrategyHost>::value);
static_assert(!HasMarginCallGetter<source::PineStrategyHost>::value);

static constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

static bool near(double a, double b, double tol = 1e-6) {
    return std::fabs(a - b) < tol;
}

static Bar mk_bar(int64_t ts, double o, double h, double l, double c,
                  double v = 1.0) {
    Bar b;
    b.open = o; b.high = h; b.low = l; b.close = c; b.volume = v; b.timestamp = ts;
    return b;
}

// The closed-trade reads the legacy sources took through this wrapper.
class MCEngine : public pineforge::source::PineStrategyHost {
public:
    std::string exit_comment(int i) const { return closed_trade_exit_comment(i); }
    double exit_price(int i) const { return closed_trade_exit_price(i); }
    double trade_size(int i) const { return closed_trade_size(i); }
};

static int margin_call_rows(const MCEngine& eng) {
    int count = 0;
    for (int i = 0; i < eng.trade_count(); ++i) {
        if (eng.exit_comment(i) == std::string("Margin call")) ++count;
    }
    return count;
}

// ---------------------------------------------------------------------------
// Q1: tests/test_margin_call_intrabar_chronology.cpp

namespace intrabar_chronology {

class ChronologyShortProbe : public MCEngine {
public:
    enum class ExitKind { TpLimit, SlStop };

    ChronologyShortProbe(ExitKind kind, double exit_level,
                         double exit_qty_percent = 100.0)
        : kind_(kind), exit_level_(exit_level),
          exit_qty_percent_(exit_qty_percent) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 9373.54;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = config.margin_short = 0.0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 0.0001);
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar& /*bar*/) override {
        if (pine_bar_index() == 0) {
            // Market short queued at the signal bar; fills at bar1 open.
            strategy_entry("S", false, kNaN, kNaN, /*qty=*/2.5105);
        } else if (pine_bar_index() == 1) {
            // Armed while the position is live; rests for the event bar.
            const double limit =
                kind_ == ExitKind::TpLimit ? exit_level_ : kNaN;
            const double stop =
                kind_ == ExitKind::SlStop ? exit_level_ : kNaN;
            strategy_exit("X", "S", limit, stop, kNaN, kNaN, kNaN,
                          exit_qty_percent_, "", kNaN, "");
        }
    }

private:
    ExitKind kind_;
    double exit_level_;
    double exit_qty_percent_;
};

static std::vector<Bar> seed_bars(const Bar& event_bar) {
    return {
        mk_bar(1000, 3706.26, 3706.26, 3706.26, 3706.26, 1.0),  // 0: signal
        mk_bar(2000, 3706.26, 3706.26, 3706.26, 3706.26, 1.0),  // 1: fill+arm
        event_bar,                                              // 2: event
    };
}

// HIGH-first event bar (|3721.62-3712| = 9.62 < |3712-3660| = 52): the
// path is O -> H -> L -> C, so the adverse high (path position 1.0) comes
// strictly before the TP limit 3664.69 on the H->L leg (position ~1.92).
static Bar high_first_event_bar() {
    return mk_bar(3000, 3712.0, 3721.62, 3660.0, 3665.0, 1.0);
}

// Ported from tests/test_margin_call_intrabar_chronology.cpp:281.
static void test_zero_margin_full_limit_exit() {
    std::vector<Bar> bars = seed_bars(high_first_event_bar());

    ChronologyShortProbe eng(ChronologyShortProbe::ExitKind::TpLimit,
                             /*exit_level=*/3664.69,
                             /*exit_qty_percent=*/100.0);
    eng.run(bars.data(), (int)bars.size());

    CHECK(eng.trade_count() == 1);
    CHECK(margin_call_rows(eng) == 0);
    CHECK(near(eng.trade_size(0), -2.5105, 1e-9));
}

}  // namespace intrabar_chronology

// ---------------------------------------------------------------------------
// Q2: tests/test_margin_call_trail_exit_chronology.cpp

namespace trail_exit_chronology {

// The trailing exit is the strategy's own shape: trail_points in ticks with
// an EXPLICIT trail_offset = 0 (TV's exit-at-activation trail). 5830 ticks
// at mintick 0.01 puts the activation at 3879.36 - 58.30 = 3821.06 — the
// tape's own trail-exit price.
class TrailChronologyShortProbe : public MCEngine {
public:
    explicit TrailChronologyShortProbe(double trail_offset = 0.0)
        : trail_offset_(trail_offset) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 8330.26;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = config.margin_short = 0.0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 0.0001);
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar& /*bar*/) override {
        if (pine_bar_index() == 0) {
            strategy_entry("S", false, kNaN, kNaN, /*qty=*/2.119);
        } else if (pine_bar_index() == 1) {
            // Armed while the position is live; rests for the event bar.
            strategy_exit("X", "S", /*limit=*/kNaN, /*stop=*/kNaN,
                          /*trail_points=*/5830.0,
                          /*trail_offset=*/trail_offset_,
                          /*trail_price=*/kNaN);
        }
    }

private:
    double trail_offset_;
};

static std::vector<Bar> seed_bars(const Bar& event_bar) {
    return {
        mk_bar(1000, 3879.36, 3879.36, 3879.36, 3879.36, 1.0),  // 0: signal
        mk_bar(2000, 3879.36, 3879.36, 3879.36, 3879.36, 1.0),  // 1: fill+arm
        event_bar,                                              // 2: event
    };
}

// The tape bar. |3960 - 3886.31| = 73.69 < |3886.31 - 3810| = 76.31, so the
// open is nearer the high: path O -> H -> L -> C. The adverse high sits at
// path position 1.0, the trail fills on the H->L leg at ~1.926.
static Bar tape_event_bar() {
    return mk_bar(3000, 3886.31, 3960.0, 3810.0, 3873.57, 1.0);
}

// Ported from tests/test_margin_call_trail_exit_chronology.cpp:205.
static void test_zero_margin_full_trailing_exit() {
    std::vector<Bar> bars = seed_bars(tape_event_bar());

    TrailChronologyShortProbe eng;
    eng.run(bars.data(), (int)bars.size());

    CHECK(eng.trade_count() == 1);
    CHECK(margin_call_rows(eng) == 0);
    CHECK(near(eng.trade_size(0), -2.119, 1e-9));
    CHECK(near(eng.exit_price(0), 3821.06));
}

}  // namespace trail_exit_chronology

// ---------------------------------------------------------------------------
// Q3: tests/test_margin_call_1x_long_entry_fill.cpp

namespace long_entry_fill {

// The legacy tolerance of this source.
static bool near(double a, double b, double tol = 1e-9) {
    return std::fabs(a - b) < tol;
}

// The exemplar shape: default-sized (percent=100) SHORT opened @3000, then a
// default-sized LONG reversal signalled on bar2 (close C) together with its
// stop bracket, filling at bar3's open. Commission 0, qty_step 0.0001.
class ReversalProbe : public MCEngine {
public:
    explicit ReversalProbe(double stop_level)
        : stop_level_(stop_level) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = config.margin_short = 0.0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 0.0001);
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar& /*bar*/) override {
        if (pine_bar_index() == 0) strategy_entry("S", false);
        if (pine_bar_index() == 2) {
            strategy_entry("L", true);
            strategy_exit("X", "L", kNaN, stop_level_, kNaN, kNaN, kNaN,
                          100.0, "");
        }
    }

private:
    double stop_level_;
};

// bar3 opens one mintick ABOVE the bar2 signal close 2997.49 -> the frozen
// 3.3389 long admits inside the lot-floor remainder but overshoots the
// post-close equity by 0.0195 (sub-lot -> one-contract fallback).
static std::vector<Bar> reversal_bars(double o3, double l3, double c3) {
    return {
        mk_bar(1000, 3000, 3000, 3000, 3000),        // 0: short signal
        mk_bar(2000, 3000, 3000, 2995, 3000),        // 1: S fills @3000
        mk_bar(3000, 3000, 3000, 2996, 2997.49),     // 2: reversal signal
        mk_bar(4000, o3, o3, l3, c3),                // 3: fill + same-bar stop
        mk_bar(5000, c3, c3, c3, c3),                // 4
    };
}

// Ported from tests/test_margin_call_1x_long_entry_fill.cpp:341.
static void test_zero_margin_full_stop_exit() {
    ReversalProbe eng(/*stop=*/2967.51);
    auto bars = reversal_bars(2997.50, 2960.0, 2965.0);
    eng.run(bars.data(), (int)bars.size());

    CHECK(eng.trade_count() == 2);
    CHECK(margin_call_rows(eng) == 0);
    CHECK(near(eng.trade_size(1), 3.3389));        // full stop close
    CHECK(near(eng.exit_price(1), 2967.51));
}

}  // namespace long_entry_fill

// ---------------------------------------------------------------------------
// Q4: tests/test_margin_call_gap_open.cpp

namespace gap_open {

// Zero margin leaves the entire short open through the gap.
class ShortProbe : public MCEngine {
public:
    explicit ShortProbe(double qty_step = 0.0) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = config.margin_short = 0.0;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", qty_step);
        set_syminfo_mintick(0.01);
    }
    void on_source_bar(const Bar& /*bar*/) override {
        if (pine_bar_index() == 0) strategy_entry("S", false, kNaN, kNaN, kNaN);
    }
};

// Ported from tests/test_margin_call_gap_open.cpp:281.
static void test_zero_margin_gap_open() {
    std::vector<Bar> bars = {
        mk_bar(1000, 100.0, 100.0,  99.0, 100.0, 1.0),
        mk_bar(2000, 104.0, 130.0, 103.0, 128.0, 1.0),
        mk_bar(3000, 128.0, 128.5, 127.0, 128.0, 1.0),
    };
    ShortProbe eng;
    eng.run(bars.data(), (int)bars.size());
    CHECK(eng.trade_count() == 0);
}

}  // namespace gap_open

}  // namespace

int main() {
    std::printf("=== test_margin_call_switch_off_port ===\n");

    intrabar_chronology::test_zero_margin_full_limit_exit();
    trail_exit_chronology::test_zero_margin_full_trailing_exit();
    long_entry_fill::test_zero_margin_full_stop_exit();
    gap_open::test_zero_margin_gap_open();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return (tests_failed > 0) ? 1 : 0;
}
