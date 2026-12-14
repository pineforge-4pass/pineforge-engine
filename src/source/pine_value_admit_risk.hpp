#pragma once

#include "pine_value_admission.hpp"

#include <pineforge/source/pine_adapter.hpp>

#include <cmath>

namespace pineforge::source {

// Risk statements apply live, including discarded earlier pre-roll
// evaluations. Version 5 rule 22 admits positive infinity for
// cash drawdown and both daily loss units. NaN still means absent.
inline void admit_pine_risk_max_drawdown(double value, bool percent) {
    if (std::isinf(value) && (percent || value < 0))
        throw_strategy_value_invalid(value_field::risk_max_drawdown,
                                     StrategyValueReason::nonfinite);
}

inline void admit_pine_risk_max_intraday_loss(double value, bool /*percent*/) {
    if (std::isinf(value) && value < 0)
        throw_strategy_value_invalid(value_field::risk_max_intraday_loss,
                                     StrategyValueReason::nonfinite);
}

inline void admit_pine_risk_max_position_size(double value) {
    if (std::isinf(value))
        throw_strategy_value_invalid(value_field::risk_max_position_size,
                                     StrategyValueReason::nonfinite);
}

// The adapter converts an unbounded losing-day count to the absent
// integer count before capture. Direction and fill counts are integers.

// Assertion of the admission invariant, immediately before a retained
// snapshot's direct restore. Ordinary capture copies already-admitted values;
// this release-active check also refuses a hand-built invalid retained snapshot
// through the existing typed failure path. Check all doubles before any write.
inline void assert_admitted_pine_replay_risk_config(const PineReplayRiskConfig& snapshot) {
    admit_pine_risk_max_drawdown(snapshot.max_drawdown, snapshot.max_drawdown_percent);
    admit_pine_risk_max_intraday_loss(snapshot.max_intraday_loss,
                                     snapshot.max_intraday_loss_percent);
    admit_pine_risk_max_position_size(snapshot.max_position_size);
}

} // namespace pineforge::source
