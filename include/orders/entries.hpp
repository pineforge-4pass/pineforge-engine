// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/sizes.hpp>

#include <algorithm>
#include <cmath>

namespace pine::orders {

inline SizedOrder entry_size(const Desk& machine, const Settings& settings, const Moment& moment,
                             const OrderCall& call, double margin) {
    return order_size(settings, moment, call.side, terms(call.limit, call.stop), call.qty,
                      "strategy.entry", &machine.price_steps(), margin);
}

template<class Label = KeepLabel>
inline om::Outcome::Why place_entry(Desk& machine, const Settings& settings,
                                    const OrderCall& call, SizedOrder size, Label label = {}) {
    // Only the opening side consumes room. The desk credits a replaced
    // opening and adds the opposite balance after clipping the new size.
    const bool buy = call.side == om::Side::Buy;
    const auto position = machine.projected();
    const auto held = std::max<om::Steps>(0, buy ? position : -position);
    const double limit = std::min(maximum_units, std::abs(settings.most_units));
    auto room = om::whole_step_size(limit, settings.step).steps;
    if (room) {
        *room -= held;
    } else {
        // A fine grid can fit the remaining order but not the full limit.
        const double left = limit - om::book_units(held, settings.step);
        if (size.units > left) room = om::whole_step_size(left, settings.step).steps;
    }
    const auto result = machine.send({call.id, call.id, Function::Entry, call.ref,
                                      om::From::NextPoint, call.group, call.text, {}},
                                     call.side, size, terms(call.limit, call.stop),
                                     settings.entries, room, label);
    return result.front().why;
}

inline om::Outcome::Why entry(Desk& machine, const Settings& settings, const Moment& moment,
                              const OrderCall& call, double margin = 0) {
    return place_entry(machine, settings, call, entry_size(machine, settings, moment, call, margin));
}

} // namespace pine::orders
