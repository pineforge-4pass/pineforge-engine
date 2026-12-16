// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/quantity_intent.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace pine::orders {

inline std::string close_id(std::size_t number) {
    return "Close entry(s) order strategy.close_" + std::to_string(number);
}

inline const std::string close_all_id = "Close position order";

// Rules 5 and 8: replacement and cancellation use the same working id.
inline std::string close_key(std::optional<std::size_t> number,
                             const std::string& target = {}, om::Ticket tail = 0) {
    if (number) return close_id(*number);
    if (target.empty()) return close_all_id;
    return close_id(0) + "#" + std::to_string(tail);
}

// The close and any lot it opens show the target, regardless of the call site.
inline std::string close_name(const std::string& target) {
    return target.empty() ? close_all_id : "Close entry(s) order " + target;
}

inline pineforge::QuantityIntent wish(double qty, double percent, double step) {
    using pineforge::QuantityIntent;
    if (!std::isnan(qty) && pineforge::order_action::asked_step_count(qty, step) >= 1)
        return QuantityIntent::units(std::abs(qty));
    if (!std::isnan(percent))
        return QuantityIntent::fraction(percent, 100);
    return QuantityIntent::all();
}

// The target selects lots. The call number identifies the order.
inline Call close_event(const CloseCall& call, bool bar_closing) {
    Call event;
    event.key = close_key(call.number);
    event.lot_id = event.key;
    event.function = Function::Close;
    event.ref = call.ref;
    event.text = call.text;
    event.from = close_start(call.immediately, bar_closing);
    return event;
}

// A direct position close has a replacement key and a separate request label.
inline Call close_all_event(const CloseCall& call, bool bar_closing) {
    return {close_key(std::nullopt), "__close__", Function::Close, call.ref,
            close_start(call.immediately, bar_closing), {}, call.text};
}

inline void send_close(Desk& machine, const Settings& settings,
                       const CloseCall& call, Call event) {
    // An empty scope covers every lot, including for a partial close.
    machine.close(std::move(event), {call.entry_id}, wish(call.qty, call.percent, settings.step),
                  settings.close_by_id);
}

inline void close(Desk& machine, const Settings& settings, const Moment& moment,
                  const CloseCall& call) {
    send_close(machine, settings, call, close_event(call, moment.bar_closing));
}

inline void close_all(Desk& machine, const Settings& settings, const Moment& moment,
                      const CloseCall& call) {
    const CloseCall whole{{}, 0, none, none, call.immediately, call.text, call.ref};
    send_close(machine, settings, whole, close_all_event(whole, moment.bar_closing));
}

} // namespace pine::orders
