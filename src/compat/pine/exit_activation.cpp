#include <pineforge/compat/pine/exit_activation.hpp>
#include <pineforge/run_failure.hpp>

#include <cmath>
#include <stdexcept>
#include <utility>

namespace pineforge::compat::pine {

ExitActivationPolicy::ExitActivationPolicy(ExitPlacementEvidence evidence)
    : evidence_(std::move(evidence)) {
    const auto& value = *evidence_;
    if (value.position_cycle <= 0 || value.entry_bar < 0
        || (value.direction != 1 && value.direction != -1)
        || !std::isfinite(value.cursor_price)) {
        throw coded<std::invalid_argument>(RunFailureCode::engine_invariant, {},
                                           "invalid Pine exit placement evidence");
    }
}

bool ExitActivationPolicy::holds_stop() const noexcept {
    return evidence_ && !std::isnan(evidence_->stop_level)
        && (evidence_->direction > 0 ? evidence_->cursor_price <= evidence_->stop_level
                                     : evidence_->cursor_price >= evidence_->stop_level);
}

bool ExitActivationPolicy::holds_limit() const noexcept {
    return evidence_ && !evidence_->limit_continuation
        && !std::isnan(evidence_->limit_level)
        && (evidence_->direction > 0 ? evidence_->cursor_price >= evidence_->limit_level
                                     : evidence_->cursor_price <= evidence_->limit_level);
}

} // namespace pineforge::compat::pine
