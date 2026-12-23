#pragma once

#include "pine_value_admission.hpp"

#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_ta_length.hpp>

#include <cmath>
#include <string>

namespace pineforge::source {

// Risk limits apply even before trading starts. NaN adds no drawdown or
// daily loss limit; zero or less stops the run. A declared position size
// must be finite and positive.
// A drawdown or daily loss of positive infinity is no limit, in cash and in percent.
inline void admit_pine_risk_max_drawdown(double value, bool /*percent*/) {
    if (std::isinf(value) && value < 0)
        throw_strategy_value_invalid(value_field::risk_max_drawdown,
                                     StrategyValueReason::nonfinite);
    if (value <= 0)
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_invalid_argument,
            {{"function", "strategy.risk.max_drawdown"},
             {"argument", "value"}, {"rule", "must_be_positive"}},
            run_error_bar_prefix() +
                "Invalid value of the 'value' argument in 'strategy.risk.max_drawdown'. "
                "It must be > 0.");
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

// A call with a missing count allows one fill per day. Only omitting the call leaves it unlimited.
inline int admit_pine_risk_max_intraday_filled_orders(int count) {
    if (is_na(count)) return 1;
    if (count <= 0)
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_invalid_argument,
            {{"function", "strategy.risk.max_intraday_filled_orders"},
             {"argument", "RE10001"}, {"rule", "must_be_positive"}},
            run_error_bar_prefix() +
                "Invalid value of the 'count' argument (" + std::to_string(count) +
                ") in the 'strategy.risk.max_intraday_filled_orders' function. It must be > 0.");
    return count;
}

inline void admit_pine_risk_max_position_size(double value) {
    if (std::isinf(value))
        throw_strategy_value_invalid(value_field::risk_max_position_size,
                                     StrategyValueReason::nonfinite);
    if (!(value > 0.0))
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_invalid_argument,
            {{"function", "strategy.risk.max_position_size"},
             {"argument", "RE10001"}, {"rule", "must_be_positive"}},
            run_error_bar_prefix() +
                "Invalid value of the 'contracts' argument in 'strategy.risk.max_position_size'. "
                "It must be > 0.");
}

inline void admit_pine_risk_max_cons_loss_days(int count) {
    if (ta_number(count) < 1)
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_invalid_argument,
            {{"function", "strategy.risk.max_cons_loss_days"},
             {"argument", "RE10001"}, {"rule", "must_be_positive"}},
            run_error_bar_prefix() +
                "Invalid value of the 'count' argument in 'strategy.risk.max_cons_loss_days'. "
                "It must be at least 1.");
}

// Assertion of the admission invariant, immediately before a retained
// snapshot's direct restore. Ordinary capture copies already-admitted values;
// this release-active check also refuses a hand-built invalid retained snapshot
// through the existing typed failure path. Check all doubles before any write.
inline void assert_admitted_pine_replay_risk_config(const PineReplayRiskConfig& snapshot) {
    for (bool percent : {false, true}) {
        if (const auto& amount = snapshot.drawdown.amounts[percent])
            admit_pine_risk_max_drawdown(*amount, percent);
        if (const auto& amount = snapshot.intraday_loss.amounts[percent])
            admit_pine_risk_max_intraday_loss(*amount, percent);
    }
    // Zero in a snapshot means no position cap was declared.
    if (snapshot.max_position_size != 0.0)
        admit_pine_risk_max_position_size(snapshot.max_position_size);
}

} // namespace pineforge::source
