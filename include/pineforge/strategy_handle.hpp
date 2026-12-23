#pragma once

/*
 * strategy_handle.hpp: the strategy behind a handle of the C interface.
 *
 * It only declares the strategy. A file that calls one of its functions also
 * includes <pineforge/engine.hpp>.
 */

namespace pineforge {

inline namespace engine_script_run_v23 {

class BacktestEngine;

/// What a pf_strategy_t points at.
using StrategyHandle = BacktestEngine;

/// The strategy behind `handle`, null for a null handle. A handle becomes a
/// strategy here and nowhere else.
inline StrategyHandle* as_strategy(void* handle) noexcept {
    return static_cast<StrategyHandle*>(handle);
}

}  // inline namespace engine_script_run_v23
}  // namespace pineforge
