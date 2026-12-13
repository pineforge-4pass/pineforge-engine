// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <orders/closes.hpp>

#include <cmath>
#include <utility>
#include <vector>

namespace pine::orders {

inline void exit(om::Machine& machine, const Settings& settings, const ExitCall& call) {
    om::Call event;
    event.key = call.id;
    event.lot_id = call.id;
    event.function = Function::Exit;
    event.ref = call.ref;
    if (!call.group.empty())
        event.group = {om::Group::Reduce, call.group};

    // Only the machine knows which price each lot will reach first.
    const double tick = settings.tick;
    std::vector<om::Leg> legs;
    if (!std::isnan(call.limit))
        legs.push_back({om::Price::Limit, on_grid(call.limit, tick), false, 0, call.limit_text});
    if (!std::isnan(call.profit))
        legs.push_back({om::Price::Limit, call.profit * tick, true, 0, call.limit_text});
    if (!std::isnan(call.stop))
        legs.push_back({om::Price::Stop, on_grid(call.stop, tick), false, 0, call.stop_text});
    if (!std::isnan(call.loss))
        legs.push_back({om::Price::Stop, call.loss * tick, true, 0, call.stop_text});

    const bool points = !std::isnan(call.trail_points);
    if (points || !std::isnan(call.trail_price)) {
        // The machine compares raw starts to decide whether a trail continues.
        const double start = points ? call.trail_points * tick : call.trail_price;
        const double offset = std::isnan(call.trail_offset) ? 0 : std::floor(call.trail_offset) * tick;
        legs.push_back({om::Price::Trail, start, points, offset, call.trail_text});
    }

    // An empty list ends the earlier exit in this scope.
    machine.exit(std::move(event), {call.from_entry}, wish(call.qty, call.percent, settings.step),
                 std::move(legs));
}

} // namespace pine::orders
