// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace pine::orders {

namespace detail {
double checked_size_price(double price);
double checked_grossed_unit(double unit);
}

inline double size_price(const Settings& settings, const Moment& moment, om::Side side,
                         const om::Price& price, const om::PriceSteps* grid = nullptr) {
    // Without a separate price step the tick itself is 1 / pricescale.
    const double slack = settings.unit == 0
        ? 0.01 * settings.tick * settings.tick : settings.slack;
    const auto levels = grid && settings.unit != 0
        ? om::on_tick(price, side, settings.tick, *grid)
        : om::on_tick(price, side, settings.tick, slack, settings.unit);
    const bool buy = side == om::Side::Buy;
    double mark = moment.price;
    if (levels.kind == om::Price::Stop || levels.kind == om::Price::StopLimit)
        mark = buy ? std::max(mark, levels.level) : std::min(mark, levels.level);
    if (levels.kind == om::Price::Limit || levels.kind == om::Price::StopLimit) {
        const double limit = levels.kind == om::Price::Limit ? levels.level : levels.limit;
        return buy ? std::min(mark, limit) : std::max(mark, limit);
    }
    const auto quote = pineforge::order_action::nearest_tick(
        mark, settings.tick, buy ? settings.slippage : -settings.slippage);
    return detail::checked_size_price(quote.slipped);
}

namespace detail {

using pineforge::order_action::SizeDecimal;
using pineforge::order_action::rounded_money;

inline double whole_step_units(double units, double step) {
    if (!(units >= step) || !std::isfinite(units)) return 0;
    const auto count = SizeDecimal(units).whole<double>(SizeDecimal(step));
    // An overflowing count is out of range, not a request for zero.
    return pineforge::order_action::step_units(count.value_or(infinity), step);
}

} // namespace detail

inline int sign(double value) noexcept {
    return (value > 0) - (value < 0);
}

// Rule 18b and rule 18c. Price the magnitude, then sign the quantity.
template<class Convert>
inline double money_quotient(const Settings& settings, double price, double equity,
                             double rate, Convert convert, const char* function) {
    if (settings.size_kind == SizeKind::PercentOfEquity && equity < 0) {
        if (settings.share_limit == 100)
            throw pineforge::coded<std::runtime_error>(
                pineforge::RunFailureCode::pine_invalid_argument,
                {{"function", function}, {"argument", "RE10141"}, {"rule", "must_be_positive"}},
                "RE10141: Cannot create an order with negative quantity. "
                "Current qty_type is percent_of_equity and equity is less than 0.");
        return 0.0;
    }
    // Cash is already the base amount. Multiplying it by 100 first
    // could overflow, and dividing a percentage first changes ties.
    const double budget = settings.size_kind == SizeKind::PercentOfEquity
        ? equity * settings.size / 100 : settings.size;
    const double bare = std::abs(price) * settings.point_value * rate;
    const double unit = detail::rounded_money(bare * settings.factor, settings.digits)
                      + settings.fee_per_unit;
    const double money = detail::rounded_money(budget) - settings.fee_per_order;
    return sign(price) * convert(money, pineforge::order_action::UnitCost{bare, unit});
}

inline double cut_units(double quantity, double step) {
    return sign(quantity) * detail::whole_step_units(std::abs(quantity), step);
}

inline double order_units(const Settings& settings, const Moment& moment,
                          om::Side side, const om::Price& price, double qty,
                          const char* function, const om::PriceSteps* grid = nullptr) {
    const auto purchase = [&settings](double cash, pineforge::order_action::UnitCost cost) {
        if (std::isfinite(settings.digits)) cost.total = detail::checked_grossed_unit(cost.total);
        return cost.units(cash);
    };
    const double quantity = std::isfinite(qty) ? qty
        : settings.size_kind == SizeKind::Units ? settings.size
        : money_quotient(settings, size_price(settings, moment, side, price, grid),
                         moment.equity, moment.rate, purchase, function);
    const double units = cut_units(quantity, settings.step);
    // Recorded on TradingView (2026-12-15): a size above 1,000,000,000,000 units after the cut to whole steps stops the script.
    constexpr double maximum_units = 1'000'000'000'000;
    if (!std::isfinite(quantity) || units < 0 || units > maximum_units)
        throw pineforge::coded<std::runtime_error>(
            pineforge::RunFailureCode::pine_invalid_argument,
            {{"function", function}, {"argument", "RE10024"}, {"rule", "must_be_positive"}},
            "RE10024: quantity must be between 0 and 1,000,000,000,000 units after the cut to whole steps.");
    return units;
}

inline double own_units(const Settings& settings, const Moment& moment, om::Side side,
                        const om::Price& price, double qty, const om::PriceSteps* grid = nullptr) {
    return order_units(settings, moment, side, price, qty, "strategy.entry", grid);
}

} // namespace pine::orders
