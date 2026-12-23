/*
 * test_live_order_derived_port.cpp — the position and trail scalars of the
 * live-runtime C surface, with the bars, orders and expected values of
 * tests/test_live_order_derived.cpp.
 *
 *   A. strategy_position_avg_price, strategy_position_cycle_seq and
 *      strategy_trail_best_price on a live long (explicit-qty MARKET entry
 *      with an offset bracket), and the NULL-handle results of the
 *      pending-order and position exports.
 *   E. A short bracket's trail activation resolved like
 *      resolve_exit_path_fill, read through the host's
 *      pending_order_effective_levels, and the short's trail extreme
 *      through trail_best_price().
 *
 * Include order is load-bearing (same as src/c_abi.cpp): pineforge.h BEFORE
 * engine.hpp keeps the extern "C" prototypes visible.
 */
#include <pineforge/pineforge.h>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>
using namespace pineforge;
namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)
bool near(double a, double b, double eps = 1e-9) { return std::fabs(a - b) <= eps; }
Bar flat_bar(double p, int64_t ts) { return Bar{p, p, p, p, 1.0, ts}; }
const double kNaN = std::numeric_limits<double>::quiet_NaN();

// ---------------------------------------------------------------------------
// A. Explicit-qty MARKET entry + offset bracket.
// Bar 0: strategy.entry("L", qty=2) + strategy.exit("x", "L", profit=300t,
// loss=200t); mintick 0.01. The MARKET rests until bar 1's open (100).
class ExplicitBracketProbe final : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            // strategy_entry(id, is_long, limit, stop, qty, ...) on this branch.
            strategy_entry("L", true, kNaN, kNaN, 2.0);
            // strategy_exit(id, from_entry, limit, stop, trail_points,
            //   trail_offset, trail_price, qty_percent, comment, qty,
            //   oca_name, profit_ticks, loss_ticks)
            strategy_exit("x", "L", kNaN, kNaN, kNaN, kNaN, kNaN, 100.0, "",
                          kNaN, "", /*profit_ticks=*/300.0, /*loss_ticks=*/200.0);
        }
    }
};

// Ported from tests/test_live_order_derived.cpp:110.
void test_explicit_bracket() {
    std::vector<Bar> bars = {flat_bar(100, 0), flat_bar(100, 60'000)};
    ExplicitBracketProbe s1; s1.set_syminfo_mintick(0.01); s1.run(bars.data(), 2);
    // Entry filled at bar 1's open = 100; only the bracket rests.

    // C ABI: the position scalars through the exports; NULL handle -> -1 / NaN / 0.
    pf_strategy_t h = &s1;
    double qty = 0; int close_only = -1, partition = -1;
    double stop = kNaN, limit = kNaN, trail = kNaN;
    CHECK(near(strategy_position_avg_price(h), 100.0));
    CHECK(strategy_position_cycle_seq(h) == s1.position_cycle_seq());
    // expectation corrected: NaN -> 100, because the best price since the fill needs no
    // trailing leg. The file this is ported from: long: max(fill, bar.high).
    CHECK(near(strategy_trail_best_price(h), 100.0));
    CHECK(near(s1.trail_best_price(), 100.0));
    CHECK(strategy_pending_order_fill_qty(nullptr, 0, 100.0, &qty, &close_only, &partition) == -1);
    CHECK(strategy_pending_order_level_resolved(nullptr, 0) == -1);
    CHECK(strategy_pending_order_effective_levels(nullptr, 0, &stop, &limit, &trail) == -1);
    CHECK(std::isnan(strategy_position_avg_price(nullptr)));
    CHECK(std::isnan(strategy_trail_best_price(nullptr)));
    CHECK(strategy_position_cycle_seq(nullptr) == -1);
}

// ---------------------------------------------------------------------------
// E. Trail activation resolved like resolve_exit_path_fill
// (engine_path_resolve.cpp): activation = snap_trail_level_to_tick_grid(entry
// + ticks * mintick) for a long, ticks = ceil(trail_points - 5e-5). A short
// bracket resolves the offsets with the sign flipped.
class TrailProbe final : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("S", false, kNaN, kNaN, 1.0);
            strategy_exit("t", "S", kNaN, kNaN, /*trail_points=*/50.0,
                          /*trail_offset=*/10.0, kNaN, 100.0, "", kNaN, "",
                          /*profit_ticks=*/300.0, /*loss_ticks=*/200.0);
        }
    }
};

// Ported from tests/test_live_order_derived.cpp:296.
void test_trail_activation_short() {
    std::vector<Bar> bars = {flat_bar(100, 0), flat_bar(100, 60'000)};
    TrailProbe s; s.set_syminfo_mintick(0.01); s.run(bars.data(), 2);
    CHECK(s.pending_order_count() == 1);
    CHECK(s.pending_order_level_resolved(0) == 1);
    double stop = 0, limit = 0, trail = 0;
    CHECK(s.pending_order_effective_levels(0, &stop, &limit, &trail) == 0);
    // Short: dir = -1 -> limit = 100 - 3 = 97, stop = 100 + 2 = 102,
    // trail activation = 100 - 50 * 0.01 = 99.5.
    CHECK(near(limit, 97.0) && near(stop, 102.0) && near(trail, 99.5));
    // expectation corrected: NaN -> 100, because it counts from the fill and not from the
    // trail's start at 99.5. The file this is ported from: short: min(fill, bar.low).
    CHECK(near(s.trail_best_price(), 100.0));
}
}  // namespace

int main() {
    test_explicit_bracket();
    test_trail_activation_short();
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
