#pragma once
// A trail's start is a price placed by order_machine::on_tick.
// Only its offset is floored in ticks.
#include <cmath>
#include <pineforge/price_grid.hpp>

namespace pineforge::compat::pine {

// Floor the offset without a tolerance. With a tick size of 0.01,
// 0.3 / (0.01 * 10) gives 2.9999999999999996, which floors to 2 ticks.
// From a trough of 19.80, the fill is 19.80 + 2 * 0.01 = 19.82.
// A tolerant floor would use 3 ticks and give 19.83.
inline double trail_offset_to_ticks(double trail_offset) {
    return std::floor(trail_offset);  // exact; NaN stays NaN
}

// These helpers round trail_points up after subtracting a tolerance.
// Use 0.008 times the tick size for a positive, finite tick size.
// Otherwise, or when no tick size is given, subtract 0.00005.
// The trail start itself uses the order's price grid.
constexpr double kTrailPointsCeilEps = 5e-5;

inline double trail_points_to_ticks(double trail_points) {
    return std::ceil(trail_points - kTrailPointsCeilEps);  // NaN stays NaN
}

constexpr double kTrailPointsCeilMintickScale = 8e-3;

inline double trail_points_to_ticks(double trail_points, double mintick) {
    if (!(mintick > 0.0) || !std::isfinite(mintick))
        return trail_points_to_ticks(trail_points);
    return std::ceil(trail_points - kTrailPointsCeilMintickScale * mintick);
}

// The broker keeps trailing levels ON the tick grid: an activation level
// entry -/+ N ticks and a trailing level best -/+ K ticks are tick counts,
// and a bar extreme landing exactly on the level TOUCHES it. Built in
// doubles, 20.06 - 21 * 0.01 is 19.849999999999998 — one ulp under the 19.85
// low — and the inclusive segment test reads it as "not reached" (NYSE:US_EQ_B
// synthetic 15m bar O 20.10 H 20.12 L 19.85 C 19.85: the trail fills
// there at 19.85; a raw comparison would miss the touch and gap-fill
// the next open at 19.84). Materialize a level within a millionth of a tick
// of the grid as the grid point, spelled the way tick_grid_price
// (engine.hpp) spells it so it compares EQUAL to a feed print bit for bit;
// a genuinely sub-tick level (best 35.035 - 1 tick = 35.025) stays raw
// and takes the directional fill snap downstream.
inline double snap_trail_level_to_tick_grid(double price, double mintick) {
    constexpr double residue_in_ticks = 1e-6; // The on-grid touch above.
    return internal::PriceGrid{mintick}.nearby(price, residue_in_ticks);
}

}  // namespace pineforge::compat::pine
