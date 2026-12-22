#pragma once

// Failures at order admission and sizing. An overflow in the account itself
// does not prevent a fill, a mark or settlement.

#include <pineforge/run_failure.hpp>

#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace pineforge {

#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
namespace internal {
double fixture_execution_value(const char* site, double value);
}
#endif

enum class EngineValueStage { sizing, margin, fee, slippage, relative_price, risk, settlement };
enum class EngineValueReason { nonfinite, invalid_unicode, numeric_overflow };

inline const char* engine_value_stage_name(EngineValueStage stage) noexcept {
    switch (stage) {
        case EngineValueStage::sizing: return "sizing";
        case EngineValueStage::margin: return "margin";
        case EngineValueStage::fee: return "fee";
        case EngineValueStage::slippage: return "slippage";
        case EngineValueStage::relative_price: return "relative_price";
        case EngineValueStage::risk: return "risk";
        case EngineValueStage::settlement: return "settlement";
    }
    return "sizing";
}

inline const char* engine_value_reason_name(EngineValueReason reason) noexcept {
    switch (reason) {
        case EngineValueReason::nonfinite: return "nonfinite";
        case EngineValueReason::invalid_unicode: return "invalid_unicode";
        case EngineValueReason::numeric_overflow: return "numeric_overflow";
    }
    return "nonfinite";
}

/// `field` names the rejected input to the order, for example "sizing.basis".
template<class Failure = coded<std::runtime_error>>
[[noreturn]] inline void throw_engine_command_value_invalid(
        const char* field, EngineValueStage stage, EngineValueReason reason) {
    throw Failure(
        RunFailureCode::engine_command_value_invalid,
        RunFailureArgs{{"field", field},
                       {"stage", engine_value_stage_name(stage)},
                       {"reason", engine_value_reason_name(reason)}},
        "the engine derived an invalid execution value");
}

/// The call-site form every G producer uses, so one build can COUNT instead of
/// fail. Normal build: throws engine_command_value_invalid and never returns.
/// Counting ("tripwire") build, compiled with -DPINEFORGE_VALUE_TRIPWIRE: writes
/// one line `EN132_TRIPWIRE engine <field> <stage> <reason>` to stderr and
/// RETURNS, so the caller's code that follows runs exactly as it ran before the
/// producer existed (the old silent branch). Call sites therefore keep their old
/// branch after the call; a producer that throws unconditionally is wrong.
template<class Failure = coded<std::runtime_error>>
inline void engine_command_value_invalid_or_count(
        const char* field, EngineValueStage stage, EngineValueReason reason) {
#ifdef PINEFORGE_VALUE_TRIPWIRE
    std::fprintf(stderr, "EN132_TRIPWIRE engine %s %s %s\n", field,
                 engine_value_stage_name(stage), engine_value_reason_name(reason));
#else
    throw_engine_command_value_invalid<Failure>(field, stage, reason);
#endif
}

}  // namespace pineforge
