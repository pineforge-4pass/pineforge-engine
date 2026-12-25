// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <orders/closes.hpp>

#include <cmath>
#include <utility>

namespace pine::orders {

// Count trail_offset in whole ticks, dropping any fraction. A missing one counts as zero.
// A negative one puts the stop beyond the best price; without an end it still names a price.
inline double trail_offset_ticks(double offset) {
    return offset <= -1 ? std::fmax(-0x1p62, std::ceil(offset)) : std::floor(std::fmax(0.0, offset));
}

inline void exit(Desk& machine, const Settings& settings, const ExitCall& call,
                 om::storage::Held<Leg> legs) {
    Call event;
    event.key = call.id;
    event.lot_id = call.id;
    event.function = Function::Exit;
    event.ref = call.ref;
    if (!call.group.empty())
        event.group = {settings.lowers, call.group};

    // Send the plan even without prices: it still claims units.
    const om::Scope scope{call.from_entry};
    const double qty = std::abs(call.qty); // an exit drops the sign of its size
    const auto size = cut_size(qty, settings.step);
    const auto last = machine.state().tail;
    const auto made = machine.exit(std::move(event), scope, wish(qty, call.percent, size, settings.step),
                                   std::move(legs));
    check_made(machine, made.front(), scope, bounded_units(size, settings.step), last, "strategy.exit");
}

} // namespace pine::orders
