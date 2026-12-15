// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/sizes.hpp>

#include <algorithm>
#include <cmath>
#include <optional>

namespace pine::orders {

inline om::Outcome::Why entry(Desk& machine, const Settings& settings, const Moment& moment,
                              const OrderCall& call, double margin = 0) {
    const auto price = terms(call.limit, call.stop);
    const bool buy = call.side == om::Side::Buy;
    const bool allowed = buy ? settings.longs : settings.shorts;
    // Subtract the projected steps from the limit in steps.
    // Converting the balance to units first can lose a step of room.
    std::optional<om::Steps> room;
    if (std::isfinite(settings.most_units)) {
        room = pineforge::order_action::whole_steps(settings.most_units, settings.step);
        if (room) {
            const auto position = machine.projected();
            *room -= std::max<om::Steps>(0, buy ? position : -position);
        }
    }

    // Zero own units can still close the other side or withdraw an older order.
    const auto size = order_size(settings, moment, call.side, price, call.qty, "strategy.entry",
                                 &machine.price_steps(), margin);
    const auto result = machine.entry({call.id, call.id, Function::Entry, call.ref,
                                       om::From::NextPoint, call.group, call.text, {}},
                                      call.side, allowed ? size : om::OrderSize{0, 0},
                                      settings.entries, price, room);
    return result.front().why;
}

} // namespace pine::orders
