// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/quantity_intent.hpp>

#include <cmath>
#include <cstddef>
#include <string>
#include <utility>

namespace pine::orders {

inline std::string close_id(std::size_t number) {
    return "Close entry(s) order strategy.close_" + std::to_string(number);
}

inline const std::string close_all_id = "Close position order";

inline pineforge::QuantityIntent wish(double qty, double percent, double step) {
    using pineforge::QuantityIntent;
    if (!std::isnan(qty) && pineforge::order_action::asked_step_count(qty, step) >= 1)
        return QuantityIntent::units(qty);
    if (!std::isnan(percent))
        return QuantityIntent::fraction(percent, 100);
    return QuantityIntent::all();
}

namespace detail {

inline void send_close(om::Machine& machine, const Settings& settings, const Moment& moment,
                       const CloseCall& call, const std::string& id, om::Scope scope,
                       pineforge::QuantityIntent quantity) {
    om::Call event;
    event.key = id;
    event.lot_id = id;
    event.function = Function::Close;
    event.ref = call.ref;
    event.text = call.text;
    event.from = om::close_start(call.immediately, moment.bar_closing);
    machine.close(std::move(event), std::move(scope), quantity, settings.close_by_id);
}

} // namespace detail

inline void close(om::Machine& machine, const Settings& settings, const Moment& moment,
                  const CloseCall& call) {
    detail::send_close(machine, settings, moment, call, close_id(call.number),
                       {call.entry_id}, wish(call.qty, call.percent, settings.step));
}

inline void close_all(om::Machine& machine, const Settings& settings, const Moment& moment,
                      const CloseCall& call) {
    detail::send_close(machine, settings, moment, call, close_all_id,
                       {}, pineforge::QuantityIntent::all());
}

} // namespace pine::orders
