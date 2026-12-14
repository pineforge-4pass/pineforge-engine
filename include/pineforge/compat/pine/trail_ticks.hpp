#pragma once
// A trail's start is a price placed by order_machine::on_tick (order machine rule 12a).
// Only its offset is floored in ticks.
#include <cmath>

namespace pineforge::compat::pine {

// Pinned with `lab tv` on NYSE:F 15m:
//   trail_offset 0.3 / (syminfo.mintick * 10)  (= 2.9999999999999996)
//     -> 2 ticks (synthetic trough 19.80: fill 19.82
//     = trough + 2t; a tolerant floor would trail 3t and print 19.83)
inline double trail_offset_to_ticks(double trail_offset) {
    return std::floor(trail_offset);  // exact; NaN stays NaN
}

// TradingView's recorded trail_points readings (NYSE:F 15m and the
// callback-lifecycle *-trailpts-* tapes), kept as written before 4a62bf63 so the
// private trail tests that check them still build. The machine no longer calls
// these; its trail start follows order machine rule 12a.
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
// low — and the inclusive segment test reads it as "not reached" (NYSE:F
// synthetic 15m bar O 20.10 H 20.12 L 19.85 C 19.85: the trail fills
// there at 19.85; a raw comparison would miss the touch and gap-fill
// the next open at 19.84). Materialize a level within a millionth of a tick
// of the grid as the grid point, spelled the way tick_grid_price
// (engine.hpp) spells it so it compares EQUAL to a feed print bit for bit;
// a genuinely sub-tick level (best 35.035 - 1 tick = 35.025) stays raw
// and takes the directional fill snap downstream.
inline double snap_trail_level_to_tick_grid(double price, double mintick) {
    if (std::isnan(price) || !(mintick > 0.0)) return price;
    const double r = price / mintick;
    const double k = std::floor(r + 0.5);
    if (std::abs(r - k) > 1e-6) return price;
    const double inv = 1.0 / mintick;
    const double inv_int = std::floor(inv + 0.5);
    if (inv_int > 0.0 && std::abs(inv - inv_int) <= 1e-6 * inv_int) {
        return k / inv_int;
    }
    return k * mintick;
}

}  // namespace pineforge::compat::pine
