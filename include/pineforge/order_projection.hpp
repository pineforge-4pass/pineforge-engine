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

    static double replacement_change(Transact previous, Transact next) noexcept {
        const double whole = std::abs(next.signed_units) - std::abs(previous.signed_units);
        const double tail = std::copysign(1.0, next.signed_units) * next.roundoff
            - std::copysign(1.0, previous.signed_units) * previous.roundoff;
        return whole + tail;
    }

    void replace(Transact previous, Transact next) noexcept {
        const double signed_change = (next.signed_units - previous.signed_units)
            + (next.roundoff - previous.roundoff);
        adjustment_ += replacement_change(previous, next) - signed_change;
    }

    // Successful cancellation starts the next projection at the
    // holding, even when other orders are still waiting to execute.
    void cancel(double held, double working) noexcept { adjustment_ = held - working; }

private:
    double adjustment_ = 0.0;
};

// An amendment that fails its price check can leave the original
// instruction working. Its shape is independent of side and level.
struct PriceFields {
    bool limit;
    bool stop;

    bool matches(PriceFields other) const noexcept {
        return limit == other.limit && stop == other.stop;
    }
};

} // namespace pineforge::order_action
