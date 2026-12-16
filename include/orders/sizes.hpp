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
    const auto levels = om::on_tick(price, side, settings.tick,
                                    grid ? *grid : om::PriceSteps{settings.unit});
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

inline om::OrderSize whole_step_size(double units, double step) {
    if (!(units >= step) || !std::isfinite(units)) return {0, 0};
    // An overflowing count is out of range, not a request for zero.
    double overflow = infinity;
    const auto steps = SizeDecimal(units).whole<om::Steps>(SizeDecimal(step), &overflow);
    const double count = steps ? static_cast<double>(*steps) : overflow;
    return {pineforge::order_action::step_units(count, step), steps};
}

inline double whole_step_units(double units, double step) {
    return whole_step_size(units, step).units;
}

} // namespace detail

inline int sign(double value) noexcept {
    return (value > 0) - (value < 0);
}

// Equity at or below zero leaves no money for a percent-of-equity size.
inline bool unfunded(const Settings& settings, const Moment& moment, double qty) {
    return !std::isfinite(qty) && settings.size_kind == SizeKind::PercentOfEquity
        && moment.equity <= 0;
}

// Below zero equity a share of equity is a negative size. A side that needs
// margin buys none of it. Without margin the size stops the script; a negative
// unit price fails before the share is considered.
template<class UnitPrice>
inline bool negative_share(const Settings& settings, const Moment& moment, double qty,
                           double margin, const char* function, UnitPrice unit_price) {
    if (std::isfinite(qty) || settings.size_kind != SizeKind::PercentOfEquity || !(moment.equity < 0))
        return false;
    if (margin > 0) return true;
    pineforge::order_action::sizing_unit_value(unit_price(), settings.point_value, moment.rate);
    throw pineforge::coded<std::runtime_error>(
        pineforge::RunFailureCode::pine_invalid_argument,
        {{"function", function}, {"argument", "RE10141"}, {"rule", "must_be_positive"}},
        "Cannot create an order with negative quantity. "
        "Current qty_type is percent_of_equity and equity is less than 0.");
}

template<class Convert>
inline double money_quotient(const Settings& settings, double price, double equity,
                             double rate, Convert convert) {
    const double bare = pineforge::order_action::sizing_unit_value(price, settings.point_value, rate);
    // Only positive equity supplies a percentage budget, before any ticket fee.
    if (unfunded(settings, {price, equity, rate, false}, none)) return 0.0;
    // Cash is already the base amount. Multiplying it by 100 first
    // could overflow, and dividing a percentage first changes ties.
    const double budget = settings.size_kind == SizeKind::PercentOfEquity
        ? equity * settings.size / 100 : settings.size;
    const double unit = detail::rounded_money(bare * settings.factor, settings.digits)
                      + settings.fee_per_unit;
    const double money = detail::rounded_money(budget) - settings.fee_per_order;
    return convert(money, pineforge::order_action::UnitCost{bare, unit});
}

inline double cut_units(double quantity, double step) {
    return sign(quantity) * detail::whole_step_units(std::abs(quantity), step);
}

inline om::OrderSize order_size(const Settings& settings, const Moment& moment,
                                om::Side side, const om::Price& price, double qty,
                                const char* function, const om::PriceSteps* grid = nullptr,
                                double margin = 0) {
    // The requested side's margin decides a share of negative equity.
    if (negative_share(settings, moment, qty, margin, function,
                       [&] { return size_price(settings, moment, side, price, grid); }))
        return {0, 0};
    // Any other size below zero equity buys nothing on a side that needs margin.
    if (margin > 0 && moment.equity < 0) return {0, 0};

    const auto purchase = [&settings](double cash, pineforge::order_action::UnitCost cost) {
        if (std::isfinite(settings.digits)) cost.total = detail::checked_grossed_unit(cost.total);
        return cost.units(cash);
    };
    const double quantity = std::isfinite(qty) ? qty
        : settings.size_kind == SizeKind::Units ? settings.size
        : money_quotient(settings, size_price(settings, moment, side, price, grid),
                         moment.equity, moment.rate, purchase);
    auto size = detail::whole_step_size(std::abs(quantity), settings.step);
    size.units *= sign(quantity);
    // Recorded on TradingView (2026-12-15): a size above 1,000,000,000,000 units after the cut to whole steps stops the script.
    constexpr double maximum_units = 1'000'000'000'000;
    if (!std::isfinite(quantity) || size.units < 0 || size.units > maximum_units)
        throw pineforge::coded<std::runtime_error>(
            pineforge::RunFailureCode::pine_invalid_argument,
            {{"function", function}, {"argument", "RE10024"}, {"rule", "must_be_positive"}},
            "RE10024: quantity must be between 0 and 1,000,000,000,000 units after the cut to whole steps.");
    return size;
}

inline double own_units(const Settings& settings, const Moment& moment, om::Side side,
                        const om::Price& price, double qty, const om::PriceSteps* grid = nullptr) {
    return order_size(settings, moment, side, price, qty, "strategy.entry", grid).units;
}

} // namespace pine::orders
