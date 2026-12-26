// The Pine adapter's trigger-threshold projection measured against the kernel
// price grid (NativePriceGrid::QuantizeFillsAndTriggers). Every price here is
// made up.
//
// The adapter is NOT lowered onto the grid and keeps NativePriceGrid::None
// with its own source_trigger_threshold. Of the two reasons against it the
// first is gone:
//   B1 the grid's trigger mode was not usable on a sub-tick feed: the matcher
//      reported a cursor print that is inside the QUANTIZED region but short
//      of the RAW level, and the core re-validated every activation with the
//      raw compare, so the run failed closed with "native working-request
//      preparation failed". Under QuantizeFillsAndTriggers the tick-quantized
//      print IS the reached price, and the core re-validates on the same grid
//      arithmetic now (native_order::ActivationGrid): section 6.
//   B2 TradingView's tick quantization is a property of the ORDER KIND — stop
//      and limit legs and a trail's activation are tested on the quantized
//      path; a trail's stop (best - offset), the running best, stop-limit
//      entries and the calc_on_order_fills cursors on the raw path — whereas
//      NativeRunSpec::price_grid is a property of the RUN and the matcher
//      hands one GridThreshold to every trigger kind, the trail stop included.
//      A per-kind grid mask would spell that inconsistency into the kernel,
//      which is not generic. One part of this row was NOT the per-kind rule:
//      best - offset landed one ULP under its ladder point on 14% of (best,
//      offset) pairs, so the raw compare held through an exact touch while the
//      grid's nanotick guard fired it — a level the kernel spelled wrong on
//      both paths. A stop a whole number of ticks from a best on the run's
//      ladder now IS that ladder point: section 4's TrailUlp scene exits on the
//      bar that touches it, and section 5 pins the two paths agreeing.
// Two further effects are adapter-side: the grid pre-rounds
// facts.default_resolved_price, which TradingView's directional snap needs raw
// (35.035 -> 35.03), and a raw level makes a re-issued leg bit-equal to its
// source level, so the adapter would keep a request that it replaces today.
//
// Three grid exactness defects of the kernel are pinned here with cases that
// failed before they were mended:
//   G1 the HalfUp threshold was the product (index +/- 0.5) * tick, which is
//      not the binary64 boundary of grid_round_half_up: a tie print rounds
//      away from zero and lies OUTSIDE a `<=` region, and a decimal half tick
//      lands ULPs to either side of that product, so the verdict on such a
//      print could go against the kernel's own rounding;
//   G2 grid_index_up/down applied the 1e-9 nanotick guard to a level that IS a
//      ladder price, which misindexes from k = 16,782,232 on (a 5-decimal
//      instrument above 167.82, an 8-decimal one above 0.2395);
//   G3 the limit cap re-spelled a ladder level as k * tick, one ULP past a
//      decimal literal, so on the grid the kernel booked a buy-limit
//      fill that its own limit-or-better check then refused: 41,570 of
//      300,001 two-decimal levels could never fill. The cap of a ladder level
//      is now the level itself; the half-up fill basis keeps its k * tick
//      spelling (SizePrice::Signal pins it) and the cap clamps it back.
//
// Sections:
//   1. kernel: HalfUp boundary == grid_round_half_up, sweeps + half cents
//   2. kernel: a ladder level maps to its own index, both spellings
//   3. kernel: a buy limit on a decimal literal fills at its level under the grid
//   4. adapter: TradingView's per-kind rule on prints between two ticks. The
//      expected trades follow from the rule: a fill stands on the grid, at its
//      tick number times the tick.
//   5. the trail stop of section 4's TrailUlp scene was a level one ULP off its
//      ladder point: both paths reach it now.
//   6. the grid's trigger mode on a sub-tick cursor print (B1): it fills.
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/native_matching.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;
namespace no = pineforge::native_order;
namespace nm = pineforge::native_matching;

namespace {

int checks = 0;
int failures = 0;
const char* scenario = "setup";

void check(bool ok, const char* expr, int line) {
    ++checks;
    if (ok) return;
    ++failures;
    std::printf("  FAIL  [%s] %s:%d  %s\n", scenario, __FILE__, line, expr);
}
#define CHECK(expr) check((expr), #expr, __LINE__)

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr std::int64_t kT = 1700000000000LL;
// A native host takes canonical slot labels only: a minute-aligned stamp.
constexpr std::int64_t kNativeT = 1736121600000LL;

bool same_bits(double actual, double expected) {
    if (nm::double_bits(actual) == nm::double_bits(expected)) return true;
    std::printf("  actual=%.17g expected=%.17g\n", actual, expected);
    return false;
}

double decimal_literal(double value, int decimals) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", decimals, value);
    return std::strtod(buf, nullptr);
}

// The tick number of a print, as TradingView counts it: floor(p / tick + 0.5) in
// double precision.
double census_index(double p, double tick) { return std::floor(p / tick + 0.5); }

// The kernel's verdict for "the quantized print p reaches the level".
bool kernel_reaches(double p, double level, double tick, bool le) {
    return nm::in_region(p, nm::grid_region_threshold(level, le, nm::GridThreshold{tick}), le);
}

// --- 1. the HalfUp threshold is the binary64 boundary of the rounding ------
void kernel_half_up_boundary_matches_its_rounding() {
    scenario = "G1 half-up boundary";
    // expectation corrected: -1 -> -2, because "Nearest tick, ties away from zero"
    // (src/native_matching.hpp) holds below zero as well, as in 1.16.0.
    CHECK(nm::grid_round_half_up(-1.5, 1.0) == -2.0);
    CHECK(kernel_reaches(-1.5, -2.0, 1.0, true));
    CHECK(!kernel_reaches(-1.5, -1.0, 1.0, false));
    struct Sweep { double tick; double lo, hi; int decimals; };
    // decimals: the tick's decimal places; a binary tick (0.25, 2^-5) has an
    // exact half tick, so both spellings coincide and the tie itself is the
    // whole question.
    const Sweep sweeps[] = {
        {0.01, 5.0, 5000.0, 2},
        {0.25, 1000.0, 7000.0, 2},
        {0.03125, 50.0, 200.0, 5},
        {1e-5, 0.5, 2.0, 5},
        {1e-8, 1e-6, 1e-3, 8},
    };
    for (const auto& s : sweeps) {
        const long k_lo = static_cast<long>(std::floor(s.lo / s.tick));
        const long k_hi = static_cast<long>(std::floor(s.hi / s.tick));
        const long step = std::max(1L, (k_hi - k_lo) / 3000);
        int disagree = 0;
        for (long k = k_lo; k <= k_hi; k += step) {
            for (int spelling = 0; spelling < 2; ++spelling) {
                double p = (static_cast<double>(k) + 0.5) * s.tick;
                if (spelling == 1) p = decimal_literal(p, s.decimals + 1);
                const double lower = decimal_literal(k * s.tick, s.decimals);
                const double upper = decimal_literal((k + 1) * s.tick, s.decimals);
                // A sell stop on the lower point is reached iff the print
                // rounds down; a buy stop on the upper point iff it rounds up.
                // Judged on the ladder INDEX grid_round_half_up rounds to: the
                // two spellings of one ladder point differ by an ULP.
                const double rounded_index = std::round(p / s.tick);
                const bool rounds_down = rounded_index <= static_cast<double>(k);
                const bool rounds_up = rounded_index >= static_cast<double>(k + 1);
                if (kernel_reaches(p, lower, s.tick, true) != rounds_down) ++disagree;
                if (kernel_reaches(p, upper, s.tick, false) != rounds_up) ++disagree;
                // and the kernel's rounding is TradingView's
                CHECK(std::round(p / s.tick) == census_index(p, s.tick));
            }
        }
        CHECK(disagree == 0);
        if (disagree) std::printf("  tick %g: %d verdicts disagree with grid_round_half_up\n", s.tick, disagree);
    }

    // Half a cent has no double of its own. Divided by the tick, its double lies at the half
    // or a last bit beside it, so some of these go down and some go up.
    // expectation corrected: the old prints and their ticks -> those below, because the prices are made up.
    struct Pinned { double print; double rounds_to; };
    const Pinned pinned[] = {
        {9.005, 9.01}, {9.025, 9.03}, {9.035, 9.04}, {9.045, 9.05}, {9.055, 9.06},
        {9.065, 9.06}, {9.085, 9.09}, {9.095, 9.10}, {9.105, 9.11}, {9.145, 9.14},
        {9.155, 9.15}, {9.235, 9.23}, {9.245, 9.24},
    };
    for (const auto& row : pinned) {
        CHECK(same_bits(census_index(row.print, 0.01) * 0.01,
                        std::round(row.rounds_to / 0.01) * 0.01));
        const double lower = decimal_literal(std::floor(row.print / 0.01) * 0.01, 2);
        const double upper = decimal_literal(lower + 0.01, 2);
        const bool down = row.rounds_to < row.print;
        CHECK(kernel_reaches(row.print, lower, 0.01, true) == down);
        CHECK(kernel_reaches(row.print, upper, 0.01, false) == !down);
    }

    // Threshold form, stated directly on a binary tick: the ge side keeps its
    // exact half tick (401.5 rounds to 402, inside), the le side ends one ULP
    // below it (the tie rounds away, outside).
    const nm::GridThreshold half{0.25};
    CHECK(same_bits(nm::grid_region_threshold(100.50, false, half), 100.375));
    CHECK(same_bits(nm::grid_region_threshold(100.50, true, half),
                    std::nextafter(100.625, -kInf)));
    // An inactive grid is the raw level, bit for bit.
    CHECK(same_bits(nm::grid_region_threshold(214.38, true, {}), 214.38));
}

// --- 2. a ladder price maps to its own index -------------------------------
// expectation corrected: a level that is a tick has that tick again, however fine the tick
// is, because "A level that is bit for bit one of the two spellings of its ladder point [...]
// has the index k" (src/native_matching.hpp). The rows are 1.16.0's.
void kernel_index_is_exact_on_the_ladder() {
    scenario = "G2 exact ladder index";
    struct Ladder { double tick; int decimals; long first_failure_before; };
    // first_failure_before: the first k the nanotick guard misindexed before,
    // from a measurement of both spellings, k to 2^26.
    const Ladder ladders[] = {
        {0.01, 2, 22653211L}, {0.25, 2, -1L}, {0.03125, 5, -1L},
        {1e-5, 5, 16782232L}, {1e-8, 8, 23955506L},
    };
    for (const auto& l : ladders) {
        const double inverse = std::floor(1.0 / l.tick + 0.5);
        int bad = 0;
        for (long k = 1; k <= (1L << 26); k += (k < 4096 ? 1 : k / 4096)) {
            const double product = static_cast<double>(k) * l.tick;
            const double quotient = static_cast<double>(k) / inverse;
            for (double level : {product, quotient}) {
                if (nm::grid_index_up(level, l.tick) != static_cast<double>(k)) ++bad;
                if (nm::grid_index_down(level, l.tick) != static_cast<double>(k)) ++bad;
                // and the directional rounding is a fixed point on the ladder
                if (nm::double_bits(nm::grid_round_directional(level, l.tick, true))
                    != nm::double_bits(level)) ++bad;
                if (nm::double_bits(nm::grid_round_directional(level, l.tick, false))
                    != nm::double_bits(level)) ++bad;
            }
        }
        CHECK(bad == 0);
        if (l.first_failure_before > 0) {
            const double level = static_cast<double>(l.first_failure_before) / inverse;
            CHECK(nm::grid_index_up(level, l.tick) == static_cast<double>(l.first_failure_before));
            CHECK(nm::grid_index_down(level, l.tick) == static_cast<double>(l.first_failure_before));
        }
    }
    // Off the ladder the nanotick guard still decides, unchanged.
    CHECK(nm::grid_index_up(100.003, 0.01) == 10001.0);
    CHECK(nm::grid_index_down(100.003, 0.01) == 10000.0);
    CHECK(nm::grid_index_up(100.00 + 1e-11, 0.01) == 10000.0);
    CHECK(same_bits(nm::grid_round_directional(2500.493, 0.01, false), 250049 * 0.01));
    // "the decimal one only when 1 / tick is an integer to within a band of 1e-6"
    CHECK(std::isnan(nm::grid_exact_index(11.44, 0.01000002)));
}

// "A print counts at its nearest tick with `HalfUp`, and with `Directional` at the next one
// up or down, as its order needs" (docs/pages/native-engine.md, "Price grid"). The raw price
// from which a level counts is the last one with such a tick: the number beyond it has none.
void a_raw_price_counts_as_its_own_tick() {
    scenario = "the last price that counts";
    int bad = 0;
    for (const double tick : {5.0, 0.25, 0.03, 0.01, 1.0 / 512, 1e-5, 1e-8}) {
        // Every count up to 16, then some up to 1e13.
        for (double size = 0; size < 1e13; size = size < 16 ? size + 1 : std::floor(size * 1.37)) {
            for (const double index : {size, -size}) {
                for (const bool half_up : {true, false}) {
                    for (const bool le : {true, false}) {
                        const auto counts = [&](double price) {
                            const double own = half_up ? std::round(price / tick)
                                : le ? nm::grid_index_down(price, tick) : nm::grid_index_up(price, tick);
                            return nm::in_region(own, index, le);
                        };
                        const double last = nm::grid_tick_threshold(index, le, {tick, half_up});
                        if (!counts(last) || counts(std::nextafter(last, le ? kInf : -kInf))) ++bad;
                    }
                }
            }
        }
    }
    CHECK(bad == 0);
}

// "Below zero count the size of the level in the same way, for the same direction of the
// price, and turn the sign" (docs/pages/native-engine.md, "Levels on the tick"). On the way
// up 18.4 has the tick 19, on the way down 18.
void levels_below_zero() {
    scenario = "levels below zero";
    const struct { double level, up, down; } rows[] = {
        {-18.4, -19, -18}, {-18.6, -19, -18}, {-18, -18, -18}, {-0.4, -1, 0}, {18.4, 19, 18},
    };
    for (const auto& row : rows) {
        CHECK(nm::grid_level_tick(row.level, 1, true) == row.up);
        CHECK(nm::grid_level_tick(row.level, 1, false) == row.down);
    }
    // Prices whose nearest tick is -19 or higher reach a sell limit or a buy stop at -18.4.
    // The tie of -19.5 goes to -20. A buy limit or a sell stop there takes -18 and lower.
    const nm::GridThreshold grid{1};
    CHECK(nm::grid_region_threshold(-18.4, false, grid) == std::nextafter(-19.5, kInf));
    CHECK(nm::grid_region_threshold(-18.4, true, grid) == -17.5);
}

void directional_edges() {
    scenario = "directional tick edges";
    const nm::GridThreshold grid{0.25};
    for (const bool buy : {false, true}) {
        const double direction = buy ? -1 : 1;
        const double inside = std::nextafter(100.0, 100.0 + direction);
        const double next = 100 + direction * grid.tick;
        const double near = 100 + direction * 2e-9 * grid.tick;
        CHECK(nm::grid_round_directional(inside, grid.tick, !buy) == 100);
        // expectation corrected: 100 -> the next tick, because "The allowance on the
        // directional forms is a billionth of a tick" (src/native_matching.hpp), as in 1.16.0.
        CHECK(nm::grid_round_directional(near, grid.tick, !buy) == next);
        CHECK(nm::grid_region_threshold(next, buy, grid) ==
              (buy ? std::nextafter(99.875, -kInf) : 100.125));
        // 100 is the tick 400. A limit there that the price has to pass by one tick.
        const auto reached = [&](double print) {
            return nm::in_region(print, nm::grid_tick_threshold(400 + direction, buy, grid), buy);
        };
        CHECK(!reached(100));
        CHECK(!reached(inside));
        CHECK(!reached(near));
        CHECK(reached(next));
    }
}

// --- 3. a decimal-literal limit fills at its level under the grid ---------
struct Host final : NativeStrategyHost {
    std::function<void(Host&)> begin;
    void on_native_run_begin() override { if (begin) begin(*this); }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

NativeRunSpec grid_spec(const char* key, NativePriceGrid grid,
                        NativeGridRounding rounding = NativeGridRounding::HalfUp) {
    NativeRunSpec s;
    s.identity = {key, 1};
    // Reads its whole event record once the run has ended (V19-B).
    s.event_retention = NativeEventRetention::Full;
    s.input_tf = "1"; s.script_tf = "1";
    s.tickerid = "TEST:GRID"; s.timezone = "UTC"; s.session = "24x7";
    s.initial_capital = 100000; s.point_value = 1; s.account_fx = 1;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution; s.fee_value = 0;
    s.price_grid = grid;
    s.grid_rounding = rounding;
    return s;
}

struct Fill { double raw; double resolved; };
struct Run { std::vector<Fill> fills; std::string error; };

Run execute(const NativeRunSpec& s, const no::Request& request, const Bar& bar) {
    Host h;
    h.begin = [&](Host& x) { CHECK(x.submit(request).status == no::SubmitStatus::Accepted); };
    Run out;
    if (h.configure_native(s).status != NativeSetupStatus::Applied) {
        CHECK(false);
        return out;
    }
    h.run(&bar, 1);
    for (const auto& row : h.native_events(0)) {
        if (!row.command) continue;
        if (const auto* e = std::get_if<no::ExecutionAppliedEvent>(&*row.command))
            out.fills.push_back({e->raw_price, e->resolved_price});
    }
    out.error = h.last_error();
    if (!out.error.empty()) std::printf("  run error: %s\n", out.error.c_str());
    return out;
}

void kernel_books_the_ladder_level_it_reached() {
    scenario = "G3 ladder level fills";
    // 2500.49 is a two-decimal literal whose k * 0.01 spelling sits one ULP
    // above it; every price on this bar is on the ladder.
    const double level = 2500.49;
    CHECK(250049 * 0.01 > level);
    const Bar bar{2500.60, 2500.70, 2500.40, 2500.50, 1.0, kNativeT};
    no::Request buy{no::Transact{1.0}, "buy", ""};
    buy.trigger = no::Limit{level, false};
    no::Request sell{no::Transact{-1.0}, "sell", ""};
    sell.trigger = no::Limit{2500.61, false};
    for (auto grid : {NativePriceGrid::QuantizeFills, NativePriceGrid::QuantizeFillsAndTriggers}) {
        for (auto rounding : {NativeGridRounding::HalfUp, NativeGridRounding::Directional}) {
            const auto got = execute(grid_spec("ladder-buy", grid, rounding), buy, bar);
            CHECK(got.error.empty());
            CHECK(got.fills.size() == 1);
            if (got.fills.size() == 1) {
                // expectation corrected: 250049 * 0.01 -> the level as written, because "A
                // crossing starts from the order's level as it was written" and that price is
                // its own bound (docs/pages/native-engine.md, "Price grid"), as in 1.16.0.
                CHECK(same_bits(got.fills[0].raw, level));
                CHECK(same_bits(got.fills[0].resolved, level));
            }
            // A sell limit keeps limit-or-better the other way: it books its
            // own ladder point, never under the level.
            const auto sold = execute(grid_spec("ladder-sell", grid, rounding), sell, bar);
            CHECK(sold.error.empty());
            CHECK(sold.fills.size() == 1);
            if (sold.fills.size() == 1) {
                CHECK(sold.fills[0].resolved >= 2500.61);
                CHECK(std::round(sold.fills[0].resolved / 0.01) == 250061.0);
            }
        }
    }
    // The grid still rounds an off-ladder level onto the tick: a buy limit at
    // 2500.493 is reached (the quantized low 2500.40 is under it) and books
    // the tick on its own side, and the directional fill basis agrees.
    no::Request off{no::Transact{1.0}, "off", ""};
    off.trigger = no::Limit{2500.493, false};
    const auto rounded = execute(grid_spec("ladder-off", NativePriceGrid::QuantizeFills), off, bar);
    CHECK(rounded.error.empty());
    CHECK(rounded.fills.size() == 1);
    if (rounded.fills.size() == 1) {
        // expectation corrected: 250049 * 0.01 -> 2500.493, because `QuantizeFills` "compares
        // raw prices like `None`" (docs/pages/native-engine.md, "Price grid"), as in 1.16.0.
        CHECK(same_bits(rounded.fills[0].raw, 2500.493));
        CHECK(same_bits(rounded.fills[0].resolved, 250049 * 0.01));
    }
    // expectation corrected: 250049 * 0.01 -> 2500.493, because `None` "rounds nothing": the
    // raw level is booked as presented (the same page), as in 1.16.0.
    const auto raw = execute(grid_spec("ladder-none", NativePriceGrid::None), off, bar);
    CHECK(raw.error.empty());
    CHECK(raw.fills.size() == 1);
    if (raw.fills.size() == 1) CHECK(same_bits(raw.fills[0].resolved, 2500.493));
}

// --- 4. the adapter's TradingView rule, order kind by order kind ------------
Bar mk(int index, double o, double h, double l, double c) {
    Bar bar;
    bar.open = o; bar.high = h; bar.low = l; bar.close = c;
    bar.volume = 1.0;
    bar.timestamp = kT + static_cast<std::int64_t>(index) * 60000;
    return bar;
}

enum class Shape {
    SubTickSellStop,   // long, sell stop 9.04: low 9.045 -> 9.05 skips, 8.90 fills
    SubTickBuyStop,    // short, buy stop 9.04: high 9.0351 -> 9.04 fills
    SubTickSellLimit,  // long, sell limit 9.06: high 9.055 -> 9.06 fills
    TrailActivation,   // short, trail_points 8 offset 0: low 9.065 -> 9.06 arms and exits
    TrailUlp,          // long, offset trail: the stop is 1499.92, and a low of 1499.92 reaches it
};

class GridProbe final : public pineforge::source::PineStrategyHost {
public:
    explicit GridProbe(Shape shape) : shape_(shape) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.margin_long = 0.0;
        config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }

    // The signed physical position left at the end of the run.
    double signed_units() const noexcept {
        return position_qty_ * (position_side_ == PositionSide::SHORT ? -1.0 : 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = bar_index_;
        switch (shape_) {
        case Shape::SubTickSellStop:
            if (bar == 0) strategy_entry("L", true);
            if (bar >= 1) strategy_exit("X", "L", kNaN, 9.04, kNaN, kNaN, kNaN, 100.0, "stop");
            break;
        case Shape::SubTickBuyStop:
            if (bar == 0) strategy_entry("S", false);
            if (bar >= 1) strategy_exit("X", "S", kNaN, 9.04, kNaN, kNaN, kNaN, 100.0, "stop");
            break;
        case Shape::SubTickSellLimit:
            if (bar == 0) strategy_entry("L", true);
            if (bar >= 1) strategy_exit("X", "L", 9.06, kNaN, kNaN, kNaN, kNaN, 100.0, "limit");
            break;
        case Shape::TrailActivation:
            if (bar == 0) strategy_entry("S", false);
            if (bar >= 1) strategy_exit("T", "S", kNaN, kNaN, /*trail_points=*/8.0,
                                        /*trail_offset=*/0.0, kNaN, 100.0, "trail");
            break;
        case Shape::TrailUlp:
            if (bar == 0) strategy_entry("L", true);
            if (bar >= 1) strategy_exit("T", "L", kNaN, kNaN, /*trail_points=*/5.0,
                                        /*trail_offset=*/15.0, kNaN, 100.0, "trail");
            break;
        }
    }

private:
    Shape shape_;
};

std::vector<Bar> feed(Shape shape) {
    std::vector<Bar> bars;
    auto push = [&](double o, double h, double l, double c) {
        bars.push_back(mk(static_cast<int>(bars.size()), o, h, l, c));
    };
    switch (shape) {
    // Every scene enters at the opening of bar 1.
    case Shape::SubTickSellStop:
        // A sell stop at 9.04 SKIPS the bar whose low is 9.045 (-> 9.05) and
        // fills on the next one @9.04.
        push(9.10, 9.10, 9.10, 9.10);    // 0: entry placed
        push(9.10, 9.20, 9.07, 9.15);    // 1: L fills @9.10, stop 9.04 placed
        push(9.15, 9.16, 9.045, 9.08);   // 2: low 9.045 -> 9.05: no fill
        push(9.08, 9.09, 8.90, 8.95);    // 3: fills @9.04
        push(8.95, 8.97, 8.93, 8.95);    // 4
        break;
    case Shape::SubTickBuyStop:
        // A buy stop at 9.04 fills on the bar whose high is 9.0351 (-> 9.04)
        // @9.04; a raw compare would not.
        push(9.00, 9.00, 9.00, 9.00);    // 0: entry placed
        push(9.00, 9.02, 8.95, 8.98);    // 1: S fills @9.00, stop 9.04 placed
        push(8.98, 9.0351, 8.97, 9.01);  // 2: high 9.0351 -> 9.04: fills @9.04
        push(9.01, 9.02, 9.00, 9.01);    // 3
        break;
    case Shape::SubTickSellLimit:
        // A sell limit at 9.06 fills on the bar whose high is 9.055 (-> 9.06).
        push(9.00, 9.00, 9.00, 9.00);    // 0: entry placed
        push(9.00, 9.03, 8.96, 9.01);    // 1: L fills @9.00, limit 9.06 placed
        push(9.01, 9.055, 8.99, 9.02);   // 2: high 9.055 -> 9.06: fills @9.06
        push(9.02, 9.03, 9.00, 9.01);    // 3
        break;
    case Shape::TrailActivation:
        // A short @9.14 with trail_points 8 (activation 9.06) and offset 0
        // exits one-shot @9.06 on the bar whose raw low is 9.065 (-> 9.06).
        push(9.14, 9.14, 9.14, 9.14);    // 0: entry placed
        push(9.14, 9.16, 9.11, 9.13);    // 1: S fills @9.14, trail placed
        push(9.13, 9.15, 9.065, 9.10);   // 2: low 9.065 -> 9.06 reaches 9.06: exit @9.06
        push(9.10, 9.12, 9.09, 9.10);    // 3
        break;
    case Shape::TrailUlp:
        // Every price is on the grid. Activation 1500.05 (5 ticks), offset 15
        // ticks: from the best 1500.07 the subtraction 1500.07 - 15 * 0.01
        // gives 1499.9199999999998, one ULP UNDER the ladder point 1499.92. A
        // stop a whole number of ticks from a best on the ladder IS the ladder
        // point, so a low printing exactly 1499.92 reaches it: bar 3, not 4.
        push(1500.00, 1500.00, 1500.00, 1500.00);   // 0: entry placed
        push(1500.00, 1500.03, 1499.98, 1500.02);   // 1: L fills @1500.00, trail placed
        push(1500.02, 1500.07, 1500.01, 1500.05);   // 2: arms; best 1500.07
        push(1500.05, 1500.06, 1499.92, 1499.95);   // 3: low 1499.92 == the stop's ladder point
        push(1499.95, 1499.96, 1499.80, 1499.85);   // 4: through the stop
        push(1499.85, 1499.86, 1499.84, 1499.85);   // 5
        break;
    }
    return bars;
}

struct Row {
    std::int64_t entry_time;
    std::int64_t exit_time;
    double entry_price;
    double exit_price;
    double qty;
    double pnl;
    int is_long;
};

struct Observed {
    std::vector<Row> rows;
    double position_units = 0.0;
};

Observed observe(Shape shape) {
    Observed out;
    GridProbe probe(shape);
    const auto bars = feed(shape);
    probe.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(probe.last_error().empty());
    ReportC report{};
    probe.fill_report(&report);
    for (int i = 0; i < report.trades_len; ++i) {
        const TradeC& t = report.trades[i];
        out.rows.push_back({t.entry_time, t.exit_time, t.entry_price, t.exit_price,
                            t.qty, t.pnl, t.is_long});
    }
    BacktestEngine::free_report(&report);
    out.position_units = probe.signed_units();
    return out;
}

// The one trade of a scene, over one unit.
struct Expected {
    const char* name;
    Shape shape;
    bool is_long;
    int entry_ticks; // the opening of bar 1
    int exit_bar;
    int exit_ticks;
};

// expectation corrected: the trades of the old bars -> those below, because the prices are made up.
constexpr Expected kScenarios[] = {
    {"sub-tick-sell-stop", Shape::SubTickSellStop, true, 910, 3, 904},
    {"sub-tick-buy-stop", Shape::SubTickBuyStop, false, 900, 2, 904},
    {"sub-tick-sell-limit", Shape::SubTickSellLimit, true, 900, 2, 906},
    {"trail-activation", Shape::TrailActivation, false, 914, 2, 906},
    {"trail-ulp", Shape::TrailUlp, true, 150000, 3, 149992},
};

void compare(const Expected& expected) {
    scenario = expected.name;
    const Observed got = observe(expected.shape);
    CHECK(got.position_units == 0);
    CHECK(got.rows.size() == 1);
    if (got.rows.size() != 1) return;
    const Row& trade = got.rows.front();
    // A fill stands on the grid: its tick number times the tick. The profit is the
    // difference of two such prices.
    const double entered = expected.entry_ticks * 0.01;
    const double left = expected.exit_ticks * 0.01;
    CHECK(trade.entry_time == kT + 60000);
    CHECK(trade.exit_time == kT + expected.exit_bar * 60000);
    CHECK(same_bits(trade.entry_price, entered));
    CHECK(same_bits(trade.exit_price, left));
    CHECK(same_bits(trade.qty, 1.0));
    CHECK(same_bits(trade.pnl, expected.is_long ? left - entered : entered - left));
    CHECK(trade.is_long == expected.is_long);
}

// --- 5. the divergence that was a mis-spelled level -----------------------
// The grid used to fire TrailUlp's stop one bar before the raw path did. That
// is not B2's per-kind rule, although TradingView keeps a trail stop on the raw
// path and the grid quantizes every kind: `best - ticks * tick` simply did not
// name the ladder point it stands for. TradingView books the exit on the bar
// whose low IS that ladder point. With the run's declared tick handed to the
// same geometry, the raw path reaches the stop on the same bar as the grid.
void trail_reach_at_the_best() {
    scenario = "trailing stop at the best";
    for (const bool buy : {true, false}) {
        const double sign = buy ? 1 : -1;
        const double best = 100.125;
        double stop = 0;
        CHECK(nm::checked_trail_stop(best, 0, buy, &stop, 0.25));
        // expectation corrected: the tick beside it -> the best, because of a zero offset
        // "the stop IS the best" (src/native_matching.hpp, checked_trail_stop), as in 1.16.0.
        CHECK(stop == best);

        // Only a price strictly past the best ends the ride, on a grid one that counts as
        // the next tick (the same file, grid_stop_threshold): 100 +/- 0.10 still rounds to
        // the best's tick, 100 +/- 0.25 is the next one.
        const double past = nm::grid_stop_threshold(100, 100, buy, nm::GridThreshold{0.25});
        CHECK(!nm::in_region(100, past, !buy));
        CHECK(!nm::in_region(100 + sign * 0.10, past, !buy));
        CHECK(nm::in_region(100 + sign * 0.25, past, !buy));
    }
}

void grid_fires_the_trail_stop_one_tick_early() {
    scenario = "trail-ulp kernel twin";
    // TrailUlp, bar 3, the H -> L leg: best 1500.07, offset TrailTicks{15}
    // resolved as 15 * 0.01, a long's sell trail.
    const double best = 1500.07;
    const double offset = 15.0 * 0.01;
    double raw = 0.0;
    CHECK(nm::checked_trail_stop(best, offset, /*buy=*/false, &raw));
    // With no ladder named, the subtraction is still the level, one ULP under
    // the point it stands for: that is the defect, stated.
    CHECK(raw < 1499.92);
    CHECK(same_bits(std::nextafter(1499.92, -kInf), raw));
    // expectation corrected: the ladder point is unreachable on the raw path
    // -> the run's own tick names it, because a stop a whole number of ticks
    // from a best on the ladder IS that ladder point.
    double stop = 0.0;
    CHECK(nm::checked_trail_stop(best, offset, /*buy=*/false, &stop, /*ladder_tick=*/0.01));
    CHECK(same_bits(stop, 1499.92));
    // The 1499.92 low reaches the stop on bar 3.
    CHECK(nm::in_region(1499.92, stop, /*le=*/true));
    // Without the ladder the stop still holds through the touch.
    CHECK(!nm::in_region(1499.92, raw, /*le=*/true));
    // 1499.924 is nearest to 1499.92. It reaches that stop on the grid alone.
    CHECK(!nm::in_region(1499.924, stop, /*le=*/true));
    CHECK(kernel_reaches(1499.924, stop, 0.01, /*le=*/true));
    // The same grid AGREES with the adapter on every resting stop / limit of
    // section 4: those are the kinds TradingView tests on the quantized path.
    // expectation corrected: the old prints and levels -> those below, because the prices are made up.
    CHECK(!kernel_reaches(9.045, 9.04, 0.01, true));       // sub-tick-sell-stop skips
    CHECK(kernel_reaches(9.0351, 9.04, 0.01, false));      // sub-tick-buy-stop fills
    CHECK(kernel_reaches(9.055, 9.06, 0.01, false));       // sub-tick-sell-limit fills
    CHECK(kernel_reaches(9.065, 9.06, 0.01, true));        // trail activation reached
    // What is left of B2 here is the per-kind rule of section 4, not this row:
    // the trail stop's ULP was a level defect on both paths and is closed for
    // both. The remaining grid-vs-adapter differences stay what they were.
}

// --- 6. the trigger mode on a sub-tick cursor print (B1) -------------------
// The tick-quantized print IS the reached price, and the core re-validates on
// the same grid arithmetic. A buy stop at 100.50 on a 0.25 ladder; the bar
// OPENS at 100.40, whose nearest tick is 100.50. The grid matcher reports that
// cursor print as inside the region and the core agrees (it used to end the
// run there), so the stop activates at the open and books
// the gapped open on the ladder: 100.50. The cursor still names the
// opening print, even when the next extreme rounds to the same tick.
void grid_trigger_mode_fills_on_a_subtick_cursor_print() {
    scenario = "B1 sub-tick cursor print";
    no::Request buy{no::Transact{1.0}, "buy-stop", ""};
    buy.trigger = no::Stop{100.50};
    const Bar bar{100.40, 100.45, 100.00, 100.10, 1.0, kNativeT};
    CHECK(same_bits(nm::grid_round_half_up(bar.open, 0.25), 100.50));
    auto quarter = [](const char* key, NativePriceGrid grid) {
        auto s = grid_spec(key, grid);
        s.price_tick = 0.25;
        return s;
    };
    {
        Host h;
        h.begin = [&](Host& x) { CHECK(x.submit(buy).status == no::SubmitStatus::Accepted); };
        CHECK(h.configure_native(quarter("b1-none", NativePriceGrid::None)).status
              == NativeSetupStatus::Applied);
        h.run(&bar, 1);
        CHECK(h.last_error().empty());
    }
    {
        Host h;
        h.begin = [&](Host& x) { CHECK(x.submit(buy).status == no::SubmitStatus::Accepted); };
        CHECK(h.configure_native(quarter("b1-grid", NativePriceGrid::QuantizeFillsAndTriggers)).status
              == NativeSetupStatus::Applied);
        h.run(&bar, 1);
        CHECK(h.last_error().empty());
        int fills = 0;
        for (const auto& row : h.native_events(0)) {
            if (!row.command) continue;
            if (const auto* e = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
                ++fills;
                CHECK(e->cursor.point.path_phase == NativePathPhase::Open);
                CHECK(same_bits(e->raw_price, 100.40));
                CHECK(same_bits(e->resolved_price, 100.50));
            }
        }
        CHECK(fills == 1);
    }
}

}  // namespace

int main() {
    kernel_half_up_boundary_matches_its_rounding();
    kernel_index_is_exact_on_the_ladder();
    a_raw_price_counts_as_its_own_tick();
    levels_below_zero();
    directional_edges();
    kernel_books_the_ladder_level_it_reached();
    for (const auto& expected : kScenarios) compare(expected);
    grid_fires_the_trail_stop_one_tick_early();
    trail_reach_at_the_best();
    grid_trigger_mode_fills_on_a_subtick_cursor_print();
    std::printf("%s adapter grid re-lowering witness: %d checks, %d failures\n",
                failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
