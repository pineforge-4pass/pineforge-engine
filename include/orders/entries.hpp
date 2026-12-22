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

// The limit on the position, in units and, if the book can hold it, in steps.
inline om::OrderSize position_limit(const Settings& settings) {
    const double units = std::min(maximum_units, std::abs(settings.most_units));
    return {units, entry_room(units, settings.step)};
}

template<class Label = KeepLabel>
inline om::Outcome::Why place_entry(Desk& machine, const Settings& settings,
                                    const OrderCall& call, SizedOrder size,
                                    std::optional<om::OrderSize> limit, Label label = {}) {
    // The desk knows the position and the order this call corrects. It cuts the
    // size to the limit, if any, then adds what the entry closes of the other side.
    const auto result = machine.send({call.id, call.id, Function::Entry, call.ref,
                                      om::From::NextPoint, call.group, call.text, {}},
                                     call.side, size, terms(call.limit, call.stop),
                                     settings.entries, limit, label);
    return result.front().why;
}

inline om::Outcome::Why entry(Desk& machine, const Settings& settings, const Moment& moment,
                              const OrderCall& call, double margin = 0) {
    return place_entry(machine, settings, call, entry_size(machine, settings, moment, call, margin),
                       position_limit(settings));
}

} // namespace pine::orders
