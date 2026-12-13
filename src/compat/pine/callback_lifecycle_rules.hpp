#pragma once
// The pending view still reads the trail rounding rule. Only tests
// change it, between runs in a single thread.

namespace pineforge::source::detail {

enum class PineCallbackLifecycleRule : int {
    // trail_points become whole ticks with a mintick-scaled tolerance,
    // ceil(trail_points - c * mintick), instead of the constant 5e-5 ticks
    // (compat::pine::trail_points_to_ticks).
    TrailPointsMintickTolerance = 0,
};

inline constexpr int kPineCallbackLifecycleRuleCount = 1;

void set_pine_callback_lifecycle_rule(PineCallbackLifecycleRule rule, bool on) noexcept;
bool pine_callback_lifecycle_rule(PineCallbackLifecycleRule rule) noexcept;

}  // namespace pineforge::source::detail
