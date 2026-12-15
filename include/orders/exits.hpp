// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <orders/closes.hpp>

#include <cmath>
#include <utility>
#include <vector>

namespace pine::orders {

inline double trail_offset_ticks(double offset) {
    if (offset == infinity) return none;
    // Recorded on TradingView: a finite negative offset gives zero ticks.
    // Recorded on TradingView: a positive offset counts only whole ticks.
    return std::isnan(offset) || offset < 0 ? 0 : std::floor(offset);
}

inline void exit(om::Machine& machine, const Settings& settings, const ExitCall& call,
                 std::vector<om::Leg> legs) {
    om::Call event;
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
