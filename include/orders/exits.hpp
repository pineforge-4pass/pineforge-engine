// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <orders/closes.hpp>

#include <cmath>
#include <utility>
#include <vector>

namespace pine::orders {

// Count trail_offset in whole ticks, dropping any fraction.
// A negative or missing offset counts as zero.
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
    const om::Scope scope{call.from_entry};
    const auto made = machine.exit(std::move(event), scope, wish(call.qty, call.percent, settings.step),
                                   std::move(legs));
    check_made(machine, made.front(), scope, "strategy.exit");
}

} // namespace pine::orders
