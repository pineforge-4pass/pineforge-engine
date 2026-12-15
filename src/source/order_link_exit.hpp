// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/exits.hpp>

#include <cmath>
#include <vector>

namespace pineforge::source {

inline std::vector<order_machine::Leg> exit_legs(const pine::orders::ExitCall& call, double tick) {
    namespace om = order_machine;
    using pine::orders::infinity;
    using pine::orders::trail_offset_ticks;

    // An overflowing profit replaces the whole bracket. A raw infinity
    // still denotes a passed limit, and an absent distance stays absent.
    const double profit = call.profit * tick;
    if (std::isfinite(call.profit) && !std::isfinite(profit))
        return {{om::Price::Market, 0, false, 0, call.limit_text}};

    // Rule 12a: send the price first. Each lot compares it with its own distance.
    std::vector<om::Leg> legs;
    if (std::isfinite(call.limit))
        legs.push_back({om::Price::Limit, call.limit, false, 0, call.limit_text});
    // Recorded on TradingView: positive infinite profit gives a passed limit.
    if (call.limit == infinity || call.profit == infinity)
        legs.push_back({om::Price::Limit, om::Leg::passed, true, 0, call.limit_text});
    else if (std::isfinite(profit))
        legs.push_back({om::Price::Limit, profit, true, 0, call.limit_text});

    if (call.stop == infinity)
        legs.push_back({om::Price::Stop, om::Leg::passed, true, 0, call.stop_text});
    else if (std::isfinite(call.stop))
        legs.push_back({om::Price::Stop, call.stop, false, 0, call.stop_text});
    // Recorded on TradingView: positive infinite loss supplies no distance.
    const double loss = call.loss * tick;
    if (std::isfinite(loss))
        legs.push_back({om::Price::Stop, loss, true, 0, call.stop_text});

    // The machine compares both raw starts to decide whether a trail continues.
    const double offset = trail_offset_ticks(call.trail_offset) * tick;
    if (std::isfinite(call.trail_price))
        legs.push_back({om::Price::Trail, call.trail_price, false, offset, call.trail_text});
    if (std::isfinite(call.trail_points))
        legs.push_back({om::Price::Trail, call.trail_points * tick, true, offset, call.trail_text});
    // Recorded on TradingView: a positive infinite trail price is already reached.
    if (call.trail_price == infinity)
        legs.push_back({om::Price::Trail, om::Leg::passed, true, offset, call.trail_text});
    return legs;
}

inline void submit_exit(order_machine::Machine& machine, const pine::orders::Settings& settings,
                        const pine::orders::ExitCall& call) {
    pine::orders::exit(machine, settings, call, exit_legs(call, settings.tick));
}

} // namespace pineforge::source
