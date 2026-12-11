#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace pineforge::order_action {

struct Reduce { double units; };

// One signed amount. Keep the rounding error of an addition so that closing
// a large position cannot erase the smaller quantity that should open.
struct Transact {
    double signed_units;
    double roundoff = 0.0;

    static Transact sum(double left, double right) noexcept {
        const double total = left + right;
        const double right_high = total - left;
        return {total, (left - (total - right_high)) + (right - right_high)};
    }

    // The FIFO walk has already charged the close, including any lot-grid
    // adjustment. Only a crossing of the book can open the remaining flow.
    double opening_magnitude(double remaining) const noexcept {
        return std::max(0.0, remaining + (signed_units < 0.0 ? -roundoff : roundoff));
    }
};

// A pure quantity transition. The plan has no identity, queue lifetime,
// accounting, policy or validity promise; callers apply it synchronously to
// the authoritative position after their own preconditions pass.
class Plan {
public:
    double before() const noexcept { return before_; }
    double after() const noexcept { return after_; }
    double close_units() const noexcept { return close_units_; }
    double open_units() const noexcept { return open_units_; }
    bool no_effect() const noexcept { return before_ == after_; }

private:
    friend std::optional<Plan> plan(double, Reduce) noexcept;
    friend std::optional<Plan> plan(double, Transact) noexcept;
    Plan(double before, double after, double close_units, double open_units) noexcept
        : before_(before), after_(after), close_units_(close_units),
          open_units_(open_units) {}
    const double before_;
    const double after_;
    const double close_units_;
    const double open_units_;
};

inline bool finite(double value) noexcept { return std::isfinite(value); }

inline std::optional<Plan> plan(double signed_position, Reduce request) noexcept {
    if (!finite(signed_position) || !finite(request.units) || request.units < 0.0)
        return std::nullopt;
    const double exposure = std::abs(signed_position);
    const double close = std::min(request.units, exposure);
    const double signed_close = signed_position > 0.0 ? -close
                              : signed_position < 0.0 ? close : 0.0;
    // The transition is deliberately one binary64 operation. A nonzero
    // requested reduction that cannot change the representable position is
    // refused instead of silently claiming execution.
    const double after = signed_position + signed_close;
    if (!finite(after) || !finite(close) || !finite(signed_close))
        return std::nullopt;
    if (request.units > 0.0 && signed_position != 0.0 && after == signed_position)
        return std::nullopt;
    return Plan(signed_position, after, close, 0.0);
}

inline std::optional<Plan> plan(double signed_position, Transact request) noexcept {
    if (!finite(signed_position) || !finite(request.signed_units))
        return std::nullopt;
    const double total = signed_position + request.signed_units;
    const double after = request.roundoff == 0.0 ? total : total + request.roundoff;
    if (!finite(after)) return std::nullopt;
    if (request.signed_units != 0.0 && after == signed_position)
        return std::nullopt; // nonzero request was absorbed by binary64

    double close = 0.0;
    double open = request.signed_units;
    if (signed_position != 0.0 && request.signed_units != 0.0
        && ((signed_position > 0.0) != (request.signed_units > 0.0))) {
        close = std::min(std::abs(signed_position), std::abs(request.signed_units));
        const double remaining = close < std::abs(signed_position) ? 0.0
            : request.opening_magnitude(std::abs(request.signed_units) - close);
        open = request.signed_units < 0.0 ? -remaining : remaining;
    }
    if (!finite(close) || close < 0.0 || !finite(open)) return std::nullopt;
    return Plan(signed_position, after, close, open);
}

} // namespace pineforge::order_action
