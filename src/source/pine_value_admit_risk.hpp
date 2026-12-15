#pragma once

#include "pine_value_admission.hpp"

#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_ta_length.hpp>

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
    if (value <= 0)
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_invalid_argument,
            {{"function", "strategy.risk.max_intraday_loss"},
             {"argument", "value"}, {"rule", "must_be_positive"}},
            run_error_bar_prefix() +
                "Invalid value of the 'value' argument in 'strategy.risk.max_intraday_loss'. "
                "It must be > 0.");
}

inline void admit_pine_risk_max_position_size(double value) {
    if (std::isinf(value))
        throw_strategy_value_invalid(value_field::risk_max_position_size,
                                     StrategyValueReason::nonfinite);
}

inline void admit_pine_risk_max_cons_loss_days(int count) {
    if (ta_number(count) < 1)
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_invalid_argument,
            {{"function", "strategy.risk.max_cons_loss_days"},
             {"argument", "count"}, {"rule", "must_be_positive"}},
            run_error_bar_prefix() +
                "Invalid value of the 'count' argument in 'strategy.risk.max_cons_loss_days'. "
                "It must be at least 1.");
}

// Assertion of the admission invariant, immediately before a retained
// snapshot's direct restore. Ordinary capture copies already-admitted values;
// this release-active check also refuses a hand-built invalid retained snapshot
// through the existing typed failure path. Check all doubles before any write.
inline void assert_admitted_pine_replay_risk_config(const PineReplayRiskConfig& snapshot) {
    admit_pine_risk_max_drawdown(snapshot.max_drawdown, snapshot.max_drawdown_percent);
    for (bool percent : {false, true}) {
        if (const auto& amount = snapshot.intraday_loss.amounts[percent])
            admit_pine_risk_max_intraday_loss(*amount, percent);
    }
    admit_pine_risk_max_position_size(snapshot.max_position_size);
}

} // namespace pineforge::source
