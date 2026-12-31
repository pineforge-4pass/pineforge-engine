// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/exits.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace pineforge::source {

template<class Prices>
inline order_machine::storage::Held<pine::orders::Leg> exit_legs(
        const Prices& call, double tick, std::size_t limit_text, std::size_t stop_text, std::size_t trail_text) {
    namespace om = order_machine;
    // Absolute prices fit in the two local slots. No distances or trailing offset to work out.
    if (std::isnan(call.profit) && std::isnan(call.loss)
        && std::isnan(call.trail_price) && std::isnan(call.trail_points)) {
        om::storage::Held<pine::orders::Leg> given;
        if (!std::isnan(call.limit)) given.push_back({om::Price::Limit, call.limit, false, 0, limit_text});
        if (!std::isnan(call.stop)) given.push_back({om::Price::Stop, call.stop, false, 0, stop_text});
        return given;
    }
    // A price and a distance of each kind.
    std::array<pine::orders::Leg, 6> legs;
    std::size_t count = 0;
    // Keep both terms for the lot, including a supplied
    // distance whose product has no level.
    // An infinite price goes out as written: "In strategy.exit it counts like a huge one."
    // "What doesn't fit is held at the largest or the smallest whole number." The machine
    // counts it so. With one price step per tick, positive infinity is then reached at
    // once on either side and negative infinity never is.
    const auto add = [&](om::Price::Kind kind, double price, double ticks, std::size_t text,
                         double offset = 0) {
        if (!std::isnan(price)) legs[count++] = {kind, price, false, offset, text};
        if (std::isnan(ticks)) return;
        legs[count++] = {kind, ticks * tick, true, offset, text};
    };
    add(om::Price::Limit, call.limit, call.profit, limit_text);
    add(om::Price::Stop, call.stop, call.loss, stop_text);
    const double offset = pine::orders::trail_offset_ticks(call.trail_offset) * tick;
    add(om::Price::Trail, call.trail_price, call.trail_points, trail_text,
        std::isfinite(offset) ? offset : pine::orders::none);
    om::storage::Held<pine::orders::Leg> given;
    given.assign(legs.data(), legs.data() + count);
    return given;
}

inline order_machine::storage::Held<pine::orders::Leg> exit_legs(const pine::orders::ExitCall& call,
                                                                double tick) {
    return exit_legs(call, tick, call.limit_text, call.stop_text, call.trail_text);
}

inline void submit_exit(pine::orders::Desk& machine, const pine::orders::Settings& settings,
                        const pine::orders::ExitCall& call) {
    pine::orders::exit(machine, settings, call, exit_legs(call, settings.tick));
}

} // namespace pineforge::source
