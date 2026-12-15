// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/quantity_intent.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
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

inline Call close_event(const CloseCall& call, bool bar_closing, const std::string& id) {
    Call event;
    event.key = id;
    event.lot_id = id;
    event.function = Function::Close;
    event.ref = call.ref;
    event.text = call.text;
    event.from = close_start(call.immediately, bar_closing);
    return event;
}

} // namespace detail

// A written close keeps its number even when it targets every lot.
// The generator sends close_all without a place, a target or a size.
inline Call close_event(const CloseCall& call, bool bar_closing, std::uint64_t place = 0) {
    if (!place && call.entry_id.empty() && std::isnan(call.qty) && std::isnan(call.percent))
        return detail::close_event(call, bar_closing, close_all_id);
    return detail::close_event(call, bar_closing, close_id(call.number));
}

inline void send_close(Desk& machine, const Settings& settings,
                       const CloseCall& call, Call event) {
    // Rule 7: an empty scope covers every lot, including for a partial close.
    machine.close(std::move(event), {call.entry_id}, wish(call.qty, call.percent, settings.step),
                  settings.close_by_id);
}

inline void close(Desk& machine, const Settings& settings, const Moment& moment,
                  const CloseCall& call) {
    // Rule 5: a direct close always uses its own number.
    send_close(machine, settings, call, detail::close_event(call, moment.bar_closing, close_id(call.number)));
}

inline void close_all(Desk& machine, const Settings& settings, const Moment& moment,
                      const CloseCall& call) {
    const CloseCall whole{{}, 0, none, none, call.immediately, call.text, call.ref};
    send_close(machine, settings, whole, close_event(whole, moment.bar_closing));
}

} // namespace pine::orders
