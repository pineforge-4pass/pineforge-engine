// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <orders/closes.hpp>

#include <cmath>
#include <utility>
#include <vector>

namespace pine::orders {

// Recorded on TradingView (2026-12-15): trail_offset counts in whole ticks,
// a fraction is dropped. A negative or missing one is zero.
inline double trail_offset_ticks(double offset) {
    return std::floor(std::fmax(0.0, offset));
}

inline void exit(Desk& machine, const Settings& settings, const ExitCall& call,
                 std::vector<Leg> legs) {
    Call event;
    event.key = call.id;
    event.lot_id = call.id;
    event.function = Function::Exit;
    event.ref = call.ref;
    if (!call.group.empty())
        event.group = {om::Group::Reduce, call.group};

    // Send the plan even without prices: it still claims units.
    machine.exit(std::move(event), {call.from_entry}, wish(call.qty, call.percent, settings.step),
                 std::move(legs));
}

} // namespace pine::orders
