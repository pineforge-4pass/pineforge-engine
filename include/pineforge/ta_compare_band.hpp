#pragma once
// Absolute-band float comparison used by the TA builtins.
//
// Two finite doubles at most 1e-10 apart compare EQUAL (inclusive at exactly
// 1e-10), independent of magnitude, and strict `<` / `>` are suppressed inside
// the band. As recorded on TradingView, both relational operators and
// builtins use this absolute tolerance. It applies to the difference
// between the stored doubles, which can differ from the decimal step.
// For example, on a 15-minute chart at m = 11.5, comparing a = m + d to
// b = m answers a > b for d = 1e-8 / 1e-9 / 1e-10 (the double diff at 11.5
// sits one ulp ABOVE 1e-10) and EQUAL for d = 1e-11 .. 1e-14; d = 1e-10 at
// m = 1, 1000, 100000 answers a > b (diffs 1.0000000827e-10, 1.00044e-10,
// 1.0186e-10 — all above the band, so it is not relative to |a|); a fixed
// relative diff 1e-11 is EQUAL at m = 0.01 (1e-13) and 1 (1e-11) but a > b
// at m = 100 (1e-9), 1e4 and 1e6; 1e-10 vs 0 is EQUAL (inclusive edge),
// 1.1e-10 vs 0 is a > b, 0.9e-10 vs 0 EQUAL; 25.08-25.065 vs 25.04-25.025
// (diff 3.55e-15) and 0.1+0.2 vs 0.3 are EQUAL. The builtins that decide on
// two derived doubles (ta.dmi's up > down, ta.percentrank's src[i] <= src)
// use these helpers to resolve ties. For example, on a synthetic 15-minute
// bar, up = 25.08-25.065 and down = 25.04-25.025 are both 0.015 in decimal.
// As recorded on TradingView, ta.dmi treats the two moves as equal:
// plusDM and minusDM are both 0. A strict IEEE comparison would give
// the entire 0.015 move to one side.
//
// A source frontend uses the same predicate for float comparisons in
// scripts. The deprecated `pine_float_*` names for these helpers are in
// <pineforge/source/pine_float_compare.hpp>.
//
// A non-finite operand makes both == and != false. Ordered comparisons keep
// the sign of an infinity and use the band only between finite values.
// A NaN makes every ordered comparison false.
#include <cmath>

namespace pineforge {

inline constexpr double kFloatCompareBand = 1e-10;

inline bool float_band_eq(double a, double b) {
    return std::fabs(a - b) <= kFloatCompareBand;
}

inline bool float_band_ne(double a, double b) {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) > kFloatCompareBand;
}

inline bool float_band_gt(double a, double b) {
    if (std::isnan(a) || std::isnan(b)) return false;
    return a > b && !float_band_eq(a, b);
}

inline bool float_band_lt(double a, double b) {
    if (std::isnan(a) || std::isnan(b)) return false;
    return a < b && !float_band_eq(a, b);
}

inline bool float_band_ge(double a, double b) {
    return a >= b || (std::isfinite(a) && std::isfinite(b)
                      && std::fabs(a - b) <= kFloatCompareBand);
}

inline bool float_band_le(double a, double b) {
    return a <= b || (std::isfinite(a) && std::isfinite(b)
                      && std::fabs(a - b) <= kFloatCompareBand);
}

}  // namespace pineforge
