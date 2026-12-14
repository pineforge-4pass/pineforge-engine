// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <orders/closes.hpp>

#include <cmath>
#include <utility>
#include <vector>

namespace pine::orders {

// Clamp before scaling: even a very large negative count means no distance.
inline double trail_offset_ticks(double offset) {
    if (offset == infinity) return none;
    return std::isnan(offset) || offset < 0 ? 0 : std::floor(offset);
}

inline void exit(om::Machine& machine, const Settings& settings, const ExitCall& call) {
    om::Call event;
    event.key = call.id;
    event.lot_id = call.id;
    event.function = Function::Exit;
    event.ref = call.ref;
    if (!call.group.empty())
        event.group = {om::Group::Reduce, call.group};

    // Rule 12a: give the price first. A distance replaces it only
    // when the lot reaches that distance sooner.
    const double tick = settings.tick;
    std::vector<om::Leg> legs;
    // A passed distance works on either side, even for a lot that opens later.
    if (std::isfinite(call.limit))
        legs.push_back({om::Price::Limit, call.limit, false, 0, call.limit_text});
    if (call.limit == infinity || call.profit == infinity)
        legs.push_back({om::Price::Limit, om::Leg::passed, true, 0, call.limit_text});
    else if (std::isfinite(call.profit))
        legs.push_back({om::Price::Limit, call.profit * tick, true, 0, call.limit_text});
    if (call.stop == infinity)
        legs.push_back({om::Price::Stop, om::Leg::passed, true, 0, call.stop_text});
    else if (std::isfinite(call.stop))
        legs.push_back({om::Price::Stop, call.stop, false, 0, call.stop_text});
    if (std::isfinite(call.loss))
        legs.push_back({om::Price::Stop, call.loss * tick, true, 0, call.stop_text});

    // The machine compares both raw starts to decide whether a trail continues.
    const double offset = trail_offset_ticks(call.trail_offset) * tick;
    if (std::isfinite(call.trail_price))
        legs.push_back({om::Price::Trail, call.trail_price, false, offset, call.trail_text});
    if (std::isfinite(call.trail_points))
        legs.push_back({om::Price::Trail, call.trail_points * tick, true, offset, call.trail_text});
    if (call.trail_price == infinity)
        legs.push_back({om::Price::Trail, om::Leg::passed, true, offset, call.trail_text});

    // Send the plan even without prices: it still claims units.
    machine.exit(std::move(event), {call.from_entry}, wish(call.qty, call.percent, settings.step),
                 std::move(legs));
}

} // namespace pine::orders
