// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/exits.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace pineforge::source {

// Count after the lot has supplied the entry price.
inline double counted_exit_level(double tick, order_machine::PriceSteps steps,
                                 order_machine::Price price, order_machine::Side side) {
    const auto grid = steps.grid(tick);
    const bool rising = price.reached_above(side);
    const bool start = price.kind == order_machine::Price::Trail;
    // Rule 12a(6): "In strategy.exit it counts like a huge one." "What doesn't fit is held at the largest or the smallest whole number."
    // An infinite price counts like a huge one, and only once: its count stops
    // at the end of the 64-bit range, and a rising level wraps past that end.
    // With one price step per tick, positive infinity is then reached at once
    // on either side and negative infinity never is.
    if (std::isinf(price.level))
        price.level = std::copysign(std::numeric_limits<double>::max(), price.level);
    else if (!start)
        return grid.exit_level(price.level, rising);
    const double counted = grid.directional(price.level, rising);
    // The price steps can wrap a huge start to exactly zero. Only a start of
    // zero ticks runs from the call, so that one stays at the smallest count.
    return start && counted == 0 && std::abs(price.level) > tick ? -0x1p63 * tick : counted;
}

inline std::vector<pine::orders::Leg> exit_legs(const pine::orders::ExitCall& call, double tick) {
    namespace om = order_machine;
    std::vector<pine::orders::Leg> legs;
    legs.reserve(6);
    // Keep both terms for the lot, including a supplied
    // distance whose product has no level.
    const auto add = [&](om::Price::Kind kind, double price, double ticks, std::size_t text,
                         double offset = 0) {
        if (!std::isnan(price)) legs.push_back({kind, price, false, offset, text});
        if (std::isnan(ticks)) return;
        legs.push_back({kind, ticks * tick, true, offset, text});
    };
    add(om::Price::Limit, call.limit, call.profit, call.limit_text);
    add(om::Price::Stop, call.stop, call.loss, call.stop_text);
    const double offset = pine::orders::trail_offset_ticks(call.trail_offset) * tick;
    add(om::Price::Trail, call.trail_price, call.trail_points, call.trail_text,
        std::isfinite(offset) ? offset : pine::orders::none);
    return legs;
}

inline void submit_exit(pine::orders::Desk& machine, const pine::orders::Settings& settings,
                        const pine::orders::ExitCall& call) {
    pine::orders::exit(machine, settings, call, exit_legs(call, settings.tick));
}

} // namespace pineforge::source
