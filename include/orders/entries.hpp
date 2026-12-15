// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/sizes.hpp>

#include <algorithm>

namespace pine::orders {

inline void refuse_entry(Desk& machine, const std::string& id) {
    machine.refuse_call(id, Function::Entry);
}

inline om::Outcome::Why entry(Desk& machine, const Settings& settings, const Moment& moment,
                              const OrderCall& call) {
    const auto price = terms(call.limit, call.stop);
    const bool buy = call.side == om::Side::Buy;
    const bool allowed = buy ? settings.longs : settings.shorts;
    const double position = machine.projected() * settings.step;
    const double same_side = std::max(0.0, buy ? position : -position);
    const double room = std::max(0.0, settings.most_units - same_side);

    // Zero own units can still close the other side or withdraw an older order.
    const double units = own_units(settings, moment, call.side, price, call.qty, &machine.price_steps());
    const auto result = machine.entry({call.id, call.id, Function::Entry, call.ref,
                                       om::From::NextPoint, call.group, call.text, {}},
                                      call.side, allowed ? std::min(units, room) : 0.0,
                                      settings.entries, price);
    return result.front().why;
}

} // namespace pine::orders
