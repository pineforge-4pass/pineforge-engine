#pragma once

// Private R2 path geometry. Driver delivery and the consumer matcher include
// this header; it is not a public native API and does not own working-request
// state, fees, or settlement.

#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/price_grid.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>

namespace pineforge {
inline namespace engine_script_run_v22 {
namespace native_matching {

struct GeometricHit {
    double t = 0.0;
    double price = 0.0;
    bool at_level = false;
};

inline std::uint64_t double_bits(double value) noexcept {
    static_assert(sizeof(double) == sizeof(std::uint64_t), "native binary64 width");
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

inline bool finite_positive(double v) noexcept {
    return std::isfinite(v) && v > 0.0;
}

inline double price_at(double from, double to, double t) noexcept {
    if (t == 0.0) return from;
    if (t == 1.0) return to;
    return from + t * (to - from);
}

inline std::optional<double> t_for_price(double from, double to, double price) noexcept {
    const double denom = to - from;
    if (denom == 0.0) {
        if (price == from) return 0.0;
        return std::nullopt;
    }
    const double t = (price - from) / denom;
    if (!std::isfinite(t)) return std::nullopt;
    return t;
}

// --- Instrument price grid (NativeRunSpec::price_grid) ---------------------
// Generic tick-ladder arithmetic. Every entry point is an identity on a
// nonfinite price or a nonpositive tick, so a host that leaves the grid unset
// keeps the kernel's unquantized prices.
//
// A ladder price is a fixed point of the grid. A level
// bit-identical to either binary64 spelling of its ladder point — k * tick,
// or k / n for a decimal tick 1 / n, which is what a decimal literal parses
// to — maps to index k without consulting the quotient's last bit.

inline bool grid_active(double tick) noexcept {
    return std::isfinite(tick) && tick > 0.0;
}

inline double grid_exact_index(double price, double tick) noexcept {
    return internal::PriceGrid{tick}.exact_index(price);
}

// Compare the price itself: division can put the next double on the
// integer index even though it lies strictly past the tick.
inline double grid_directional_index(double price, double tick, bool up) noexcept {
    const double exact = grid_exact_index(price, tick);
    if (!std::isnan(exact)) return exact;
    const double k = order_action::tick_index(price, tick);
    const double point = k * tick;
    if (up) return price > point ? k + 1 : k;
    return price < point ? k - 1 : k;
}

inline double grid_index_up(double price, double tick) noexcept {
    return grid_directional_index(price, tick, true);
}

inline double grid_index_down(double price, double tick) noexcept {
    return grid_directional_index(price, tick, false);
}

// A ladder point, spelled so no binary64 ULP hides it from the side it is
// reached from. A point has two spellings the exactness rule above already
// reads as one index -- k * tick, and k / n for a decimal tick 1 / n, which
// is what a price literal parses to -- and they can differ by one ULP. A
// level the kernel puts ON the ladder names the outer of the two on the
// reachable side (the higher for a `price <= level` region, the lower for a
// `price >= level` one), so a print that IS the point lies inside the region
// under either spelling.
inline double grid_ladder_price(double index, double tick, bool le) noexcept {
    const double product = index * tick;
    if (!grid_active(tick) || !std::isfinite(product)) return product;
    const double quotient = internal::decimal_tick_price(index, tick);
    if (!std::isfinite(quotient)) return product;
    return le ? std::max(product, quotient) : std::min(product, quotient);
}

// Nearest tick, ties toward the higher price. Spelled as the product on purpose: the
// sizing rule SizePrice::SignalOnTick pins this exact form.
inline double grid_round_half_up(double price, double tick) noexcept {
    if (!std::isfinite(price) || !grid_active(tick)) return price;
    return order_action::tick_index(price, tick) * tick;
}

// The tick on one named side of the price; a ladder price is its own tick.
inline double grid_round_directional(double price, double tick, bool up) noexcept {
    if (!std::isfinite(price) || !grid_active(tick)) return price;
    if (!std::isnan(grid_exact_index(price, tick))) return price;
    return (up ? grid_index_up(price, tick) : grid_index_down(price, tick)) * tick;
}

// Quantized-path trigger test. A zero tick leaves every raw level as its own
// threshold, so the default matcher arithmetic is unchanged by construction.
struct GridThreshold {
    double tick = 0.0;
    bool half_up = true;
};

// The outermost price whose half-up ladder index is still inside the closed
// region (index <= for le, >= otherwise): the exact binary64 boundary of
// grid_round_half_up, not the product (index +/- 0.5) * tick. The product is
// not that boundary — a tie print rounds up and so lies OUTSIDE
// a `<=` region, and a decimal half tick lands one or two ULPs to either side
// of the product — so the nominal half tick is walked to the last price the
// rounding itself keeps inside. Bounded: a half tick is never more than a few
// ULPs from its nominal spelling.
inline double grid_half_up_boundary(double index, bool le, double tick) noexcept {
    double boundary = (le ? index + 0.5 : index - 0.5) * tick;
    if (!std::isfinite(boundary)) return boundary;
    const auto inside = [&](double price) noexcept {
        const double k = order_action::tick_index(price, tick);
        return internal::PriceGrid::reached(k, index, !le);
    };
    const double inf = std::numeric_limits<double>::infinity();
    const double inward = le ? -inf : inf;    // toward the level
    const double outward = le ? inf : -inf;   // away from it
    for (int i = 0; i < 16 && !inside(boundary); ++i) boundary = std::nextafter(boundary, inward);
    for (int i = 0; i < 16; ++i) {
        const double candidate = std::nextafter(boundary, outward);
        if (!inside(candidate)) break;
        boundary = candidate;
    }
    return boundary;
}

// With directional rounding the adjacent tick itself is outside. The
// first print towards the level, past both spellings of that tick, is in.
inline double grid_index_threshold(double index, bool le, const GridThreshold& grid) noexcept {
    if (grid.half_up) return grid_half_up_boundary(index, le, grid.tick);
    const double outside = grid_ladder_price(le ? index + 1 : index - 1, grid.tick, !le);
    return std::nextafter(outside, index * grid.tick);
}

inline double grid_region_threshold(
        double level, bool le, const GridThreshold& grid) noexcept {
    if (!std::isfinite(level) || !grid_active(grid.tick)) return level;
    return grid_index_threshold(grid_directional_index(level, grid.tick, !le), le, grid);
}

// Region is price <= level when le is true, otherwise price >= level.
inline bool in_region(double price, double level, bool le) noexcept {
    return internal::PriceGrid::reached(price, level, !le);
}

// --- Trigger activation on the price grid ----------------------------------
// Under QuantizeFillsAndTriggers the tick-quantized print IS the reached
// price: the matcher's verdict is authoritative, and the core re-validates an
// activation (stop, stop-limit, trail arm, trail stop) with these same two
// functions on the same print, so a hit the matcher reports is never refused.
// Without a grid both are the raw compare and the raw print, bit for bit.
// Reached: the level itself always is (a crossing hit books the level, and a
// quantized path enters the region exactly there); any other print must lie
// inside the region the matcher tests, i.e. on the level's side of the same
// grid_region_threshold. A nonfinite print or level is never reached.
inline bool region_reached(double reached, double level, bool le,
                           const GridThreshold& grid = {}) noexcept {
    if (!std::isfinite(reached) || !std::isfinite(level)) return false;
    if (reached == level) return true;
    return in_region(reached, grid_region_threshold(level, le, grid), le);
}

// The quantized print of a reached activation. On a crossing (the print is
// the level) it is the level's own ladder point: the level when it is one,
// else the enclosing tick on the region's side, which is where a quantized
// path first stands inside the region under either rounding. Otherwise it is
// the print's tick: the nearest under HalfUp, the enclosing tick on the
// region's side under Directional. Identity without a grid.
inline double grid_reached_print(double reached, double level, bool le,
                                 const GridThreshold& grid = {}) noexcept {
    if (!std::isfinite(reached) || !grid_active(grid.tick)) return reached;
    if (reached == level) return grid_round_directional(level, grid.tick, !le);
    if (grid.half_up) return grid_round_half_up(reached, grid.tick);
    return grid_round_directional(reached, grid.tick, !le);
}

// A trail's running best on the quantized path: a sell trail's best is a high
// and extends upward, a buy trail's best is a low and extends downward, so
// the Directional tick is on the favourable side. Identity without a grid.
inline double grid_best_print(double price, bool buy, const GridThreshold& grid = {}) noexcept {
    if (!std::isfinite(price) || !grid_active(grid.tick)) return price;
    if (grid.half_up) return grid_round_half_up(price, grid.tick);
    return grid_round_directional(price, grid.tick, !buy);
}

// First remaining-suffix entry into a closed price region. include_current
// reports t_start when the cursor is already inside; otherwise the first
// later crossing uses the threshold as the modeled raw price.
inline std::optional<GeometricHit> first_region_entry(
        double from, double to, const GeometricHit& start, double level, bool le,
        bool include_current, const GridThreshold& grid = {}) noexcept {
    const double t_start = start.t;
    if (!std::isfinite(from) || !std::isfinite(to) || !std::isfinite(level)
        || !std::isfinite(t_start) || t_start < 0.0 || t_start > 1.0) {
        return std::nullopt;
    }
    // Only the region test moves onto the grid: the order's own level remains
    // the modeled price a crossing books.
    const double threshold = grid_region_threshold(level, le, grid);
    if (!std::isfinite(threshold)) return std::nullopt;
    // A reached threshold is the authoritative price of this cursor. Do not
    // reconstruct it from its rounded fraction on an activation/fill rescan.
    const double current = start.price;
    if (!std::isfinite(current)) return std::nullopt;
    if (include_current && in_region(current, threshold, le)) {
        return GeometricHit{t_start, current, false};
    }
    if (from == to) return std::nullopt;
    const auto t_cross = t_for_price(from, to, threshold);
    if (!t_cross) return std::nullopt;
    if (!(*t_cross > t_start) || *t_cross > 1.0) return std::nullopt;
    const double crossed = price_at(from, to, *t_cross);
    if (!in_region(crossed, threshold, le) && !in_region(threshold, threshold, le)) {
        return std::nullopt;
    }
    return GeometricHit{*t_cross, level, true};
}

// Position on the instrument tick ladder, exact for ladder points so a decimal
// literal k / n and k * tick share one coordinate.
inline double tick_position(double price, double tick) noexcept {
    const double exact = grid_exact_index(price, tick);
    return !std::isnan(exact) ? exact : (price / tick);
}

// Generic limit-order segment entry with optional tick penetration
// (NativeRunSpec::limit_fill_penetration_ticks). Zero penetration (or
// no price ladder) delegates to first_region_entry; positive
// penetration requires an intrabar path to reach at least `penetration_ticks`
// ticks beyond the plain `level` (or beyond the run's active `grid` threshold)
// while a crossing still books at `level`. Taking the print changes
// the booking price, never the threshold.
inline std::optional<GeometricHit> first_limit_entry(
        double from, double to, const GeometricHit& start, double level, bool buy,
        bool include_current, const GridThreshold& grid,
        std::uint32_t penetration_ticks, double price_tick,
        bool book_at_print = false) noexcept {
    const bool on_grid = grid_active(grid.tick);
    if (penetration_ticks == 0u || (!on_grid && !grid_active(price_tick))) {
        return first_region_entry(from, to, start, level, buy, include_current, grid);
    }
    const double t_start = start.t;
    const double current = start.price;
    if (!std::isfinite(from) || !std::isfinite(to) || !std::isfinite(level)
        || !std::isfinite(current) || !std::isfinite(t_start)
        || t_start < 0.0 || t_start > 1.0) {
        return std::nullopt;
    }
    // Use the same ladder coordinates for qualification and booking.
    // Without a trigger grid, a fractional tick stays fractional.
    const double base = on_grid ? grid_directional_index(level, grid.tick, !buy)
                                : tick_position(level, price_tick);
    const double target = order_action::limit_tick(base, buy ? 1 : -1, penetration_ticks);
    if (!std::isfinite(target)) return std::nullopt;
    const auto position = [&](double price) noexcept {
        if (!on_grid) return tick_position(price, price_tick);
        return grid.half_up ? std::round(price / grid.tick)
                            : grid_directional_index(price, grid.tick, !buy);
    };
    const auto reached = [&](double price) noexcept -> std::optional<GeometricHit> {
        if (!std::isfinite(price)) return std::nullopt;
        const double at = position(price);
        if (!std::isfinite(at) || !in_region(at, target, buy)) return std::nullopt;
        if (!book_at_print && at == target) return GeometricHit{t_start, level, true};
        return GeometricHit{t_start, price, false};
    };
    const auto here = include_current ? reached(current) : std::nullopt;
    if (here && (book_at_print || t_start == 0.0 || here->at_level)) return here;
    if (from == to || !reached(to)) return here;
    double t_cross = std::numeric_limits<double>::quiet_NaN();
    if (on_grid) {
        const auto crossed = t_for_price(from, to, grid_index_threshold(target, buy, grid));
        if (!crossed) return here;
        t_cross = *crossed;
    } else {
        const double from_pos = position(from);
        const double to_pos = position(to);
        if (!std::isfinite(from_pos) || !std::isfinite(to_pos)) {
            return here;
        }
        const double denom = to_pos - from_pos;
        if (denom == 0.0) return here;
        t_cross = (target - from_pos) / denom;
    }
    // A rescan at the same crossing still books the limit. Interpolating
    // the cursor price can put it one rounding step past the required depth.
    if (!std::isfinite(t_cross) || t_cross > 1.0 || t_cross < t_start
        || (t_cross == t_start && (!include_current || t_start == 0.0))) return here;
    return GeometricHit{t_cross, level, true};
}

inline double apply_slippage(double raw, double slip, bool buy) noexcept {
    return buy ? raw + slip : raw - slip;
}

inline double protect_limit(double slipped, double limit, bool buy) noexcept {
    return buy ? std::min(slipped, limit) : std::max(slipped, limit);
}

// A trail counts only whole ticks of offset. It drops the fraction, so less than one tick gives no distance.
inline bool checked_trail_stop(double best, double offset, bool buy, double* stop_out,
                               double ladder_tick = 0.0) noexcept {
    if (stop_out) *stop_out = std::numeric_limits<double>::quiet_NaN();
    if (!std::isfinite(best) || !std::isfinite(offset) || offset < 0.0) return false;
    const auto side = buy ? order_machine::Side::Buy : order_machine::Side::Sell;
    const double stop = order_machine::trail_stop(best, offset, side, ladder_tick);
    if (!std::isfinite(stop)) return false;
    if (internal::PriceGrid{ladder_tick}.has_distance(offset)) {
        if (buy && !(stop > best)) return false;
        if (!buy && !(stop < best)) return false;
    }
    if (stop_out) *stop_out = stop;
    return true;
}

inline bool trail_best_improves(double best, double price, bool buy) noexcept {
    if (!std::isfinite(best) || !std::isfinite(price)) return false;
    return buy ? price < best : price > best;
}

// Test the trail's working tick even when other orders use unrounded prints.
inline GridThreshold trail_grid(double ladder_tick, const GridThreshold& grid) noexcept {
    return {grid_active(ladder_tick) ? ladder_tick : grid.tick};
}

// The remaining path must move against the best. A reversal can start
// at the best itself, while a gap already past the stop takes its print.
inline std::optional<GeometricHit> trail_stop_hit(
        double from, double to, const GeometricHit& start, double best, double offset, bool buy,
        const GridThreshold& grid = {}, double ladder_tick = 0.0) noexcept {
    double stop = 0.0;
    const double adverse = grid_reached_print(
        buy ? std::fmax(start.price, to) : std::fmin(start.price, to), best, !buy, grid);
    if (!checked_trail_stop(best, offset, buy, &stop, ladder_tick)
        || (buy ? adverse <= best : adverse >= best)) return std::nullopt;
    // The ladder sets the stop price. The path grid sets when it is reached.
    return first_region_entry(from, to, start, stop, !buy, true, grid);
}

}  // namespace native_matching
}  // inline namespace engine_script_run_v22
}  // namespace pineforge
