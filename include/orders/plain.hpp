// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <orders/sizes.hpp>

namespace pine::orders {

template<class Label = KeepLabel>
inline om::Outcome::Why order(Desk& machine, const Settings& settings, const Moment& moment,
                              const OrderCall& call, double margin = 0, Label label = {}) {
    const auto price = terms(call.limit, call.stop);
    // Even a quantity below one step replaces the older order with this id.
    const auto size = order_size(settings, moment, call.side, price, call.qty, "strategy.order",
                                 &machine.price_steps(), margin);
    const auto result = machine.send({call.id, call.id, Function::Order, call.ref,
                                       om::From::NextPoint, call.group, call.text, {}},
                                      call.side, size, price, {}, {}, label);
    return result.front().why;
}

inline void cancel(Desk& machine, const std::string& id) {
    machine.cancel(id);
}

inline void cancel_all(Desk& machine) {
    machine.cancel_all();
}

} // namespace pine::orders
