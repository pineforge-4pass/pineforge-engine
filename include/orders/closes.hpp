// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/sizes.hpp>
#include <pineforge/quantity_intent.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace pine::orders {

// The id of a close by its number, and what stands in front of the number.
inline constexpr char close_id_front[] = "Close entry(s) order strategy.close_";
inline std::string close_id(std::size_t number) { return close_id_front + std::to_string(number); }

inline const std::string close_all_id = "Close position order";
inline constexpr char close_entry_prefix[] = "Close entry(s) order ";

// A closed trade shows a close by its target, regardless of the call site.
inline std::string close_name(const std::string& target) {
    return target.empty() ? close_all_id : close_entry_prefix + target;
}

inline pineforge::QuantityIntent wish(double qty, double percent, const om::OrderSize& size,
                                      const QuantityStep& step) {
    using pineforge::QuantityIntent;
    // Too many steps for a count: ask for what came back. Out of bounds that is no size to ask
    // for, so the call takes all that is held, and check_made stops the script.
    if (size.units && !om::whole_step_size(std::abs(qty), step).steps) {
        if (!within_bounds(bounded_units(size, step))) return QuantityIntent::all();
        return QuantityIntent::units(step.declared ? size.units : std::abs(qty));
    }
    if (step_count(qty, step))
        return QuantityIntent::units(std::abs(qty));
    if (!std::isnan(percent))
        return QuantityIntent::fraction(percent, 100).at_least_one_step();
    return QuantityIntent::all();
}

// The target selects lots. The call number identifies the order.
inline Call close_event(const CloseCall& call) {
    Call event;
    event.key = close_id(call.number);
    event.lot_id = event.key;
    event.function = Function::Close;
    event.ref = call.ref;
    event.text = call.text;
    event.from = call.immediately ? om::From::ThisPoint : om::From::NextPoint; // asked at the bar's close
    return event;
}

inline Call close_all_event(const CloseCall& call) {
    return {close_all_id, close_all_id, Function::Close, call.ref,
            call.immediately ? om::From::ThisPoint : om::From::NextPoint, {}, call.text};
}

inline om::Outcome::What send_close(Desk& machine, const Settings& settings,
                                    const CloseCall& call, Call event) {
    const om::Scope scope{call.entry_id}; // an empty one covers every lot, including for a partial close
    // FIFO drops the sign of a size, as an exit does. ANY stops at it, if the cut leaves a step.
    const double qty = settings.close_by_id ? call.qty : std::abs(call.qty);
    const auto size = cut_size(qty, settings.step);
    const double own = bounded_units(size, settings.step);
    if (machine.has_named(scope.id)) { // without a lot the call checks nothing
        check_share(call.percent, call.qty, settings.step, "strategy.close");
        // Too many steps can come back below zero, under FIFO too.
        if (own < 0) check_size(own, "strategy.close");
    }
    const auto last = machine.state().tail;
    const auto made = machine.close(std::move(event), scope, wish(qty, call.percent, size, settings.step),
                                    settings.close_by_id);
    check_made(machine, made.front(), scope, own, last,
               made.front().key == close_all_id ? "strategy.close_all" : "strategy.close");
    return made.front().what;
}

inline void close(Desk& machine, const Settings& settings, const CloseCall& call) {
    send_close(machine, settings, call, close_event(call));
}

inline void close_all(Desk& machine, const Settings& settings, const CloseCall& call) {
    const CloseCall whole{{}, 0, none, none, call.immediately, call.text, call.ref};
    send_close(machine, settings, whole, close_all_event(whole));
}

} // namespace pine::orders
