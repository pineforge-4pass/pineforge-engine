#pragma once

#include <pineforge/order_action.hpp>

namespace pineforge::order_action {

// New orders already move the working balance by their signed amount.
// Replacement moves the projection by the change in magnitude instead.
// Keep just the difference between these balances for one evaluation.
class PositionProjection {
public:
    double position(double working) const noexcept { return working + adjustment_; }
    double adjustment() const noexcept { return adjustment_; }

    void replace(Transact previous, Transact next) noexcept {
        const auto correction = [](Transact amount) {
            const double units = amount.signed_units;
            return (std::abs(units) - units)
                + (std::copysign(1.0, units) - 1.0) * amount.roundoff;
        };
        adjustment_ += correction(next) - correction(previous);
    }

    // Successful cancellation starts the next projection at the
    // holding, even when other orders are still waiting to execute.
    void cancel(double held, double working) noexcept { adjustment_ = held - working; }

private:
    double adjustment_ = 0.0;
};

} // namespace pineforge::order_action
