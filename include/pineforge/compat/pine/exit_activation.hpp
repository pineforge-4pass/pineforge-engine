#pragma once

#include <pineforge/leg_activation.hpp>

#include <cstdint>
#include <limits>
#include <optional>

namespace pineforge::compat::pine {

enum class LimitContinuationCause : std::int32_t { LaterSameOpen, FirstHighRecross };

struct LimitContinuation {
    LimitContinuationCause cause = LimitContinuationCause::LaterSameOpen;
    std::uint64_t observed_fill_sequence = 0;
};

// Immutable source placement evidence.  It is retained with the adapter
// snapshot, so rebinding an exit never reinterprets a later owner/price.
struct ExitPlacementEvidence {
    std::int64_t position_cycle = 0;
    int entry_bar = -1;
    int direction = 0;
    double cursor_price = 0.0;
    double stop_level = std::numeric_limits<double>::quiet_NaN();
    double limit_level = std::numeric_limits<double>::quiet_NaN();
    std::optional<LimitContinuation> limit_continuation;
};

class ExitActivationPolicy {
public:
    ExitActivationPolicy() = default;
    explicit ExitActivationPolicy(ExitPlacementEvidence evidence);
    const std::optional<ExitPlacementEvidence>& evidence() const noexcept { return evidence_; }
    bool holds_stop() const noexcept;
    bool holds_limit() const noexcept;
private:
    std::optional<ExitPlacementEvidence> evidence_;
};

} // namespace pineforge::compat::pine

namespace pineforge { using PineExitActivationPolicy = compat::pine::ExitActivationPolicy; }
