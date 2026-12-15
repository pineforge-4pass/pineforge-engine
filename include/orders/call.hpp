// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/order_machine.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

namespace pine::orders {
namespace om = pineforge::order_machine;

// Zero is a supplied value, including when it ends a waiting order.
inline constexpr double none = std::numeric_limits<double>::quiet_NaN();
inline constexpr double infinity = std::numeric_limits<double>::infinity();

enum class SizeKind { Units, PercentOfEquity, Cash };
enum class FeeKind { Percent, PerOrder, PerUnit };
enum Function : std::uint8_t { Entry = 1, Order, Close, Exit };

struct Settings {
    double step, tick, point_value;
    std::size_t entries = 1;
    SizeKind size_kind = SizeKind::Units;
    double size = 1;
    FeeKind fee_kind = FeeKind::Percent;
    double fee = 0;
    double slippage = 0;  // In ticks.
    bool margins_off = false;
    bool longs = true, shorts = true;
    double most_units = infinity;
    bool close_by_id = false;
    double slack = om::Market{}.slack;  // A level this far past a tick lies on it.
    double unit = 0;  // The price step, 1 / pricescale; 0 = the tick is the price step.
};

struct Moment {
    double price;
    double equity;
    double rate = 1;  // Account currency per unit of the symbol's currency.
    bool bar_closing;
};

// Rule 14: entries and plain orders share the same named groups.
inline om::Group oca_group(const std::string& name, int type) {
    if (name.empty()) return {};
    if (type == 1) return {om::Group::Cancel, name};
    if (type == 2) return {om::Group::Reduce, name};
    return {};
}

struct OrderCall {
    std::string id;
    om::Side side;
    double qty = none, limit = none, stop = none;
    om::Group group = {};
    std::size_t text = 0;
    std::size_t ref = 0;
};

struct CloseCall {
    std::string entry_id;
    std::size_t number = 0;  // Identifies the call in the script, even when it runs in a loop.
    double qty = none, percent = none;
    bool immediately = false;
    std::size_t text = 0, ref = 0;
};

struct ExitCall {
    std::string id, from_entry;
    double qty = none, percent = none;
    double limit = none, stop = none, trail_price = none;
    double profit = none, loss = none, trail_points = none, trail_offset = none;
    std::string group;
    // Each price shares one number between its comment and alert message.
    std::size_t limit_text = 0, stop_text = 0, trail_text = 0;
    std::size_t ref = 0;
};

// Prices as the script gave them. The machine puts them on the tick.
inline om::Price terms(double limit, double stop) {
    if (std::isnan(stop)) {
        if (std::isnan(limit)) return {};
        return {om::Price::Limit, limit};
    }
    if (std::isnan(limit)) return {om::Price::Stop, stop};
    return {om::Price::StopLimit, stop, limit};
}

} // namespace pine::orders
