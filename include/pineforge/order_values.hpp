#pragma once

// The few values of the order machine (order_machine.hpp) that the header of a host
// names. They stand apart from it, so that a strategy does not read the whole machine.

#include <pineforge/order_action.hpp>
#include <pineforge/price_grid.hpp>

#include <cmath>
#include <cstdint>

namespace pineforge::order_machine {

class Account; // order_money.hpp
class Machine; // order_machine.hpp

// The default of the run parameter max_unfilled_orders: the most working
// orders and standing exit instructions at once. A working order leaves the
// book when it trades, is cancelled or is replaced, so none of them has filled
// any part. A change of the default moves only this constant.
inline constexpr std::uint64_t kDefaultMaxUnfilledOrders = 100000;

inline bool whole_price_count(double x) {
    return std::isfinite(x) && x >= 1 && x == std::round(x);
}

// Keep the whole counts when the symbol supplies them.
struct PriceSteps {
    double unit = 0;
    double move = 0;
    double scale = 0;
    bool wraps = false; // the run says what a price past every count does: internal::PriceGrid

    internal::PriceGrid grid(double tick) const noexcept {
        return {tick, unit, move, scale, wraps};
    }
};

struct RunGrid {
    double tick;
    double step;
    PriceSteps prices;
};

// A pair specifies the tick by division. Otherwise keep the tick's exact spelling.
inline RunGrid fill_run_grid(double tick, double step, double scale = 0, double move = 0) noexcept {
    if (!(step > 0) || !std::isfinite(step)) step = order_action::quantity_unit;
    if (whole_price_count(scale) && whole_price_count(move))
        return {move / scale, step, {1.0 / scale, move, scale}};
    if (tick == 0.0) return {tick, step, {}};
    // An invalid tick falls back to SymInfo's default minimum of one cent.
    if (tick < 0 || !std::isfinite(tick)) tick = 0.01;
    else if (whole_price_count(move)) {
        // The move counts price steps in the supplied tick.
        const double inferred = move / tick;
        if (std::isfinite(inferred)) return {tick, step, {tick / move, move, inferred}};
    }
    const double unit = whole_price_count(scale) && whole_price_count(tick * scale) ? 1.0 / scale : 0;
    const auto counts = internal::PriceGrid{tick, unit}.counts();
    return {tick, step, {unit, counts.move, counts.scale}};
}

inline double position_profit(double average, double price, double signed_units,
                              double point_value, double fx) {
    // Adding zero clears the minus sign when a short earns zero.
    return (price - average) * signed_units * point_value * fx + 0.0;
}

} // namespace pineforge::order_machine
