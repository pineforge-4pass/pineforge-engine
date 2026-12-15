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

inline om::Call close_event(const CloseCall& call, bool bar_closing, const std::string& id) {
    om::Call event;
    event.key = id;
    event.lot_id = id;
    event.function = Function::Close;
    event.ref = call.ref;
    event.text = call.text;
    event.from = om::close_start(call.immediately, bar_closing);
    return event;
}

} // namespace detail

// The generator spells close_all as an unsized close with no target.
inline om::Call close_event(const CloseCall& call, bool bar_closing) {
    const auto& key = call.entry_id.empty() && std::isnan(call.qty) && std::isnan(call.percent)
        ? close_all_id : close_id(call.number);
    return detail::close_event(call, bar_closing, key);
}

inline void send_close(om::Machine& machine, const Settings& settings,
                       const CloseCall& call, om::Call event) {
    // Rule 7: an empty scope covers every lot, including for a partial close.
    machine.close(std::move(event), {call.entry_id}, wish(call.qty, call.percent, settings.step),
                  settings.close_by_id);
}

inline void close(om::Machine& machine, const Settings& settings, const Moment& moment,
                  const CloseCall& call) {
    // Rule 5: a direct close always uses its own number.
    send_close(machine, settings, call, detail::close_event(call, moment.bar_closing, close_id(call.number)));
}

inline void close_all(om::Machine& machine, const Settings& settings, const Moment& moment,
                      const CloseCall& call) {
    const CloseCall whole{{}, 0, none, none, call.immediately, call.text, call.ref};
    send_close(machine, settings, whole, close_event(whole, moment.bar_closing));
}

} // namespace pine::orders
