// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/sizes.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace pine::orders {

inline SizedOrder entry_size(const Desk& machine, const Settings& settings, const Moment& moment,
                             const OrderCall& call, double margin) {
    return order_size(settings, moment, call.side, terms(call.limit, call.stop), call.qty,
                      "strategy.entry", &machine.price_steps(), margin);
}

// A limit needs only a count. As for an order, a count that prints
// as zero gives no room. On overflow the largest count is a lower
// bound; only if it prints as zero do we need the actual quotient.
inline std::optional<om::Steps> entry_room(
        double limit, const pineforge::order_action::SizeStep& step) noexcept {
    if (!(limit >= step)) return 0;
    const auto count = pineforge::order_action::whole_steps(limit, step);
    if (om::book_units(count.value_or(std::numeric_limits<om::Steps>::max()), step)) return count;
    if (count) return 0;
    return om::whole_step_size(limit, step).steps;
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
    auto room = entry_room(limit, settings.step);
    if (room) {
        *room -= held;
    } else {
        // A fine grid can fit the remaining order but not the full limit.
        const double left = limit - om::book_units(held, settings.step);
        if (size.units > left) room = entry_room(left, settings.step);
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
