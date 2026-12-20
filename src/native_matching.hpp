#pragma once

// Private R2 path geometry. Driver delivery and the consumer matcher include
// this header; it is not a public native API and does not own working-request
// state, fees, or settlement.

#include <pineforge/native_order.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/price_grid.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>

namespace pineforge {
inline namespace engine_script_run_v23 {
namespace native_matching {

// A rounded touch starts on the working tick. A gap can already offer
// a better chart price, and an existing seed can improve either one.
inline double first_trail_best(bool buy, double print, std::optional<double> start,
                               std::optional<double> seed) noexcept {
    const double level = start.value_or(print);
    const double prior = seed.value_or(print);
    return buy ? std::min({level, print, prior}) : std::max({level, print, prior});
}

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

// A declared tick supplies both the chart and the working order coordinates.
// A zero tick leaves the same geometry in raw prices.
struct GridThreshold : internal::PriceGrid {
    GridThreshold(double value = 0) noexcept : PriceGrid{value} {}
    GridThreshold(internal::PriceGrid grid) noexcept : PriceGrid(grid) {}

    double position(double price) const noexcept {
        return active() ? order_action::tick_index(price, tick) : price;
    }
};

inline bool grid_active(double tick) noexcept {
    return internal::PriceGrid{tick}.active();
}

inline double grid_exact_index(double price, double tick) noexcept {
    return internal::PriceGrid{tick}.exact_index(price);
}

inline double grid_index_up(double price, double tick) noexcept {
    return internal::PriceGrid{tick}.level_index(price, true);
}

inline double grid_index_down(double price, double tick) noexcept {
    return internal::PriceGrid{tick}.level_index(price, false);
}

inline double grid_ladder_price(double index, double tick) noexcept {
    return index * tick;
}

inline double grid_round_half_up(double price, double tick) noexcept {
    return order_action::nearest_tick(price, tick, 0).mark;
}

inline double grid_round_directional(double price, double tick, bool up) noexcept {
    return internal::PriceGrid{tick}.directional(price, up);
}

// A transaction can reduce a position without being a closing request.
// Use the declared intent, including when an owner supplies the price.
inline bool closes_only(const native_order::OrderIntent& intent) noexcept {
    const auto* sized = std::get_if<native_order::HostSized>(&intent);
    return std::holds_alternative<native_order::Reduce>(intent)
        || std::holds_alternative<native_order::Flatten>(intent)
        || (sized && sized->kind == native_order::HostSizedKind::Close);
}

inline double order_level(const internal::PriceGrid& grid, const native_order::Request& request,
                          double price, bool above) noexcept {
    if (closes_only(request.intent) && !std::holds_alternative<native_order::Trail>(request.trigger))
        return grid.exit_level(price, above);
    return grid.directional(price, above);
}

// The outermost price whose half-up ladder index is still inside the closed
// region (index <= for le, >= otherwise): the exact binary64 boundary of
// grid_round_half_up, not the product (index +/- 0.5) * tick. The product is
// not that boundary — a tie rounds up, and a decimal half tick
// lands one or two ULPs to either side
// of the product — so the nominal half tick is walked to the last price the
// rounding itself keeps inside. Bounded: a half tick is never more than a few
// ULPs from its nominal spelling.
inline double grid_half_up_boundary(double index, bool le, double tick) noexcept {
    double boundary = (le ? index + 0.5 : index - 0.5) * tick;
    if (!std::isfinite(boundary)) return boundary;
    const auto inside = [&](double price) noexcept {
        const double k = order_action::tick_index(price, tick);
        return le ? k <= index : k >= index;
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

// The dormant book is keyed by raw price. Wake it at the first print
// whose chart coordinate can reach the working tick.
inline double grid_region_threshold(
        double level, bool le, const GridThreshold& grid) noexcept {
    if (!std::isfinite(level) || !grid.active()) return level;
    return grid_half_up_boundary(grid.level_index(level, !le), le, grid.tick);
}

inline bool in_region(double price, double level, bool le) noexcept {
    return internal::PriceGrid::reached(price, level, !le);
}

inline bool region_reached(double reached, double level, bool le,
                           const GridThreshold& grid = {}) noexcept {
    if (!std::isfinite(reached) || !std::isfinite(level)) return false;
    return in_region(grid.position(reached), grid.position(level), le);
}

inline bool valid_segment(double from, double to, const GeometricHit& start, double level) noexcept {
    return std::isfinite(from) && std::isfinite(to) && std::isfinite(level)
        && std::isfinite(start.price) && start.t >= 0.0 && start.t <= 1.0;
}

// The level is already placed. Read the tick count without applying the
// directional allowance a second time to a rounded product.
inline std::optional<GeometricHit> first_region_entry(
        double from, double to, const GeometricHit& start, double level, bool le,
        bool include_current, const GridThreshold& grid = {}) noexcept {
    if (!valid_segment(from, to, start, level)) return std::nullopt;
    const double target = grid.position(level);
    if (include_current && in_region(grid.position(start.price), target, le))
        return GeometricHit{start.t, start.price, false};
    const auto crossing = t_for_price(grid.position(from), grid.position(to), target);
    if (!crossing || *crossing <= start.t || *crossing > 1.0) return std::nullopt;
    return GeometricHit{*crossing, level, true};
}

inline std::optional<GeometricHit> first_limit_entry(
        double from, double to, const GeometricHit& start, double level, bool buy,
        bool include_current, const GridThreshold& grid,
        std::uint32_t penetration_ticks,
        bool book_at_print = false) noexcept {
    if (!valid_segment(from, to, start, level)) return std::nullopt;
    const double target = order_action::limit_tick(
        grid.position(level), buy ? 1 : -1, penetration_ticks * grid.active());
    if (!std::isfinite(target)) return std::nullopt;
    const double current = grid.position(start.price);
    std::optional<GeometricHit> here;
    if (include_current && std::isfinite(current) && in_region(current, target, buy)) {
        if (!book_at_print && current == target) return GeometricHit{start.t, level, true};
        here = GeometricHit{start.t, start.price, false};
        if (book_at_print || start.t == 0.0) return here;
    }
    const double end = grid.position(to);
    if (!std::isfinite(end) || !in_region(end, target, buy)) return here;
    const auto crossing = t_for_price(grid.position(from), end, target);
    // A rescan at the same crossing still books the limit. Interpolating
    // the cursor price can put it one rounding step past the required depth.
    if (!crossing || *crossing > 1.0 || *crossing < start.t
        || (*crossing == start.t && (!include_current || start.t == 0.0))) return here;
    return GeometricHit{*crossing, level, true};
}

inline double protect_limit(double slipped, double limit, bool buy) noexcept {
    return buy ? std::min(slipped, limit) : std::max(slipped, limit);
}

inline bool checked_trail_stop(double best, double offset, bool buy, double* stop_out,
                               const GridThreshold& grid = {},
                               const native_order::OrderIntent* intent = nullptr) noexcept {
    if (stop_out) *stop_out = std::numeric_limits<double>::quiet_NaN();
    if (!std::isfinite(best) || !std::isfinite(offset) || offset < 0.0) return false;
    const double stop = intent && closes_only(*intent)
        ? grid.trail_stop(best, offset, buy)
        : grid.directional(grid.trail_level(best, offset, buy), buy);
    if (!std::isfinite(stop)) return false;
    // A whole tick of distance must be representable beyond the best.
    if (offset > 0 && (!grid.active() || offset >= grid.tick)) {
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

inline std::optional<GeometricHit> trail_stop_hit(
        double from, double to, const GeometricHit& start, double best, double offset, bool buy,
        const GridThreshold& grid = {}) noexcept {
    double stop = 0.0;
    if (!checked_trail_stop(best, offset, buy, &stop, grid)) return std::nullopt;
    return first_region_entry(from, to, start, stop, !buy, true, grid);
}

}  // namespace native_matching
}  // inline namespace engine_script_run_v23
}  // namespace pineforge
