// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/sizes.hpp>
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
inline constexpr char close_entry_prefix[] = "Close entry(s) order ";

// A closed trade shows a close by its target, regardless of the call site.
inline std::string close_name(const std::string& target) {
    return target.empty() ? close_all_id : close_entry_prefix + target;
}

inline pineforge::QuantityIntent wish(double qty, double percent, const pineforge::order_action::SizeStep& step) {
    using pineforge::QuantityIntent;
    if (!std::isnan(qty) && pineforge::order_action::asked_step_count(qty, step) >= 1)
        return QuantityIntent::units(std::abs(qty));
    if (!std::isnan(percent))
        return QuantityIntent::fraction(percent, 100);
    return QuantityIntent::all();
}

// The target selects lots. The call number identifies the order.
inline Call close_event(const CloseCall& call, bool) {
    Call event;
    event.key = close_id(call.number);
    event.lot_id = event.key;
    event.function = Function::Close;
    event.ref = call.ref;
    event.text = call.text;
    event.from = call.immediately ? om::From::ThisPoint : om::From::NextPoint; // asked at the bar's close
    return event;
}

inline Call close_all_event(const CloseCall& call, bool) {
    return {close_all_id, close_all_id, Function::Close, call.ref,
            call.immediately ? om::From::ThisPoint : om::From::NextPoint, {}, call.text};
}

inline void send_close(Desk& machine, const Settings& settings,
                       const CloseCall& call, Call event) {
    // An empty scope covers every lot, including for a partial close.
    const om::Scope scope{call.entry_id};
    for (const auto& lot : machine.lots()) { // without a lot the call checks nothing
        if (!scope.includes(lot.id)) continue;
        check_share(call.percent, call.qty, settings.step, "strategy.close");
        // FIFO drops the sign of a size, as an exit does. ANY stops at it.
        if (settings.close_by_id && call.qty < 0) check_size(call.qty, "strategy.close");
    }
    const auto made = machine.close(std::move(event), scope, wish(call.qty, call.percent, settings.step),
                                    settings.close_by_id);
    check_made(machine, made.front(), scope,
               made.front().key == close_all_id ? "strategy.close_all" : "strategy.close");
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
