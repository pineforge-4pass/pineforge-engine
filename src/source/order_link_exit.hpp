// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/exits.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace pineforge::source {

// Count after the lot has supplied the entry price. A limit and a stop
// return to price units for a second count; a start is already complete.
inline double counted_exit_level(double tick, order_machine::PriceSteps steps,
                                 order_machine::Price price, order_machine::Side side) {
    const internal::PriceGrid grid{tick, steps.unit};
    const bool rising = price.reached_above(side);
    const auto cut = [](double x) -> std::int64_t {
        if (x >= 0x1p63) return std::numeric_limits<std::int64_t>::max();
        if (x <= -0x1p63) return std::numeric_limits<std::int64_t>::min();
        return static_cast<std::int64_t>(x);
    };
    const auto move = static_cast<std::uint64_t>(cut(steps.move));
    const auto count = [&](double level) {
        const double x = level / grid.tick;
        const auto whole = cut(x);
        auto ticks = static_cast<std::uint64_t>(whole);
        if (x != std::trunc(x)) {
            // Use the grid's difference test, including below zero.
            ticks = static_cast<std::uint64_t>(
                cut(grid.directional_ticks(level, rising, steps.move, steps.band)));
        } else if (rising && x != static_cast<double>(whole)) {
            // Recorded on TradingView (2026-12-15): a count beyond the 64-bit range
            // is cut, then takes one more step away from the market on a rising level.
            ticks += x > 0 ? std::uint64_t{1} : -std::uint64_t{1};
        }
        const auto units = ticks * move;
        // Decode the high half without an out-of-range signed conversion.
        return units < (std::uint64_t{1} << 63) ? static_cast<std::int64_t>(units)
                                                : -1 - static_cast<std::int64_t>(~units);
    };
    auto units = count(price.level);
    if (price.kind != order_machine::Price::Trail) {
        const double scale = std::round(1.0 / grid.step());
        units = count(scale > 0 ? static_cast<double>(units) / scale : units * grid.step());
    }
    // The machine compares chart ticks in the spelling count * tick.
    return static_cast<double>(units) / steps.move * grid.tick;
}

inline std::vector<pine::orders::Leg> exit_legs(const pine::orders::ExitCall& call, double tick) {
    namespace om = order_machine;
    std::vector<pine::orders::Leg> legs;
    // Rule 12a: keep both terms for the lot, including a supplied
    // distance whose product has no level.
    const auto add = [&](om::Price::Kind kind, double price, double ticks, std::size_t text,
                         double offset = 0) {
        if (!std::isnan(price)) legs.push_back({kind, price, false, offset, text});
        if (std::isnan(ticks)) return;
        const double distance = ticks * tick;
        legs.push_back({kind, std::isfinite(distance) ? distance : pine::orders::none,
                        true, offset, text});
    };
    add(om::Price::Limit, call.limit, call.profit, call.limit_text);
    add(om::Price::Stop, call.stop, call.loss, call.stop_text);
    const double offset = pine::orders::trail_offset_ticks(call.trail_offset) * tick;
    add(om::Price::Trail, call.trail_price, call.trail_points, call.trail_text,
        std::isfinite(offset) ? offset : pine::orders::none);
    return legs;
}

inline void submit_exit(pine::orders::Desk& machine, const pine::orders::Settings& settings,
                        const pine::orders::ExitCall& call) {
    pine::orders::exit(machine, settings, call, exit_legs(call, settings.tick));
}

} // namespace pineforge::source
