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

inline constexpr double maximum_units = 1'000'000'000'000;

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

using pineforge::order_action::rounded_money;
using om::whole_step_size;

inline double whole_step_units(double units, const pineforge::order_action::SizeStep& step) {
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

// The units cash buys. A percent fee checks the unit cost it has raised first.
inline double purchase(const Settings& settings, double cash,
                       pineforge::order_action::UnitCost cost) {
    if (std::isfinite(settings.digits)) cost.total = detail::checked_grossed_unit(cost.total);
    return cost.units(cash);
}

// The declared money over the cost of one unit, before the cut to whole steps.
template<class Convert>
inline double declared_quotient(const Settings& settings, double bare, double equity,
                                Convert convert) {
    const double limit = settings.margin_long == 0 && settings.margin_short == 0 ? 100.0 : infinity;
    const double unit = detail::rounded_money(bare * settings.factor, settings.digits)
                      + settings.fee_per_unit;
    // The percentage is divided by 100 before it meets the equity, and that product is
    // rounded. An amount of cash counts as it is written, with all of its digits.
    const double money = settings.size_kind == SizeKind::PercentOfEquity
        ? pineforge::order_action::budget_after_fee(
              equity * (std::min(settings.size, limit) / 100), settings.fee_per_order)
        : settings.size;
    return convert(money, pineforge::order_action::UnitCost{bare, unit});
}

// A share of negative equity buys nothing if either margin is positive.
// With both margins zero, a negative unit price fails before the share does.
// Then the share is cut by magnitude: below one step it has no units, and
// from one step on it stops the script.
template<class UnitPrice>
inline bool negative_share(const Settings& settings, const Moment& moment, double qty,
                           const char* function, UnitPrice unit_price) {
    if (std::isfinite(qty) || settings.size_kind != SizeKind::PercentOfEquity || !(moment.equity < 0))
        return false;
    if (settings.margin_long > 0 || settings.margin_short > 0) return true;
    const double bare = pineforge::order_action::sizing_unit_value(
        unit_price(), settings.point_value, moment.rate);
    const double share = std::abs(declared_quotient(settings, bare, moment.equity,
        [&settings](double cash, pineforge::order_action::UnitCost cost) {
            return purchase(settings, cash, cost);
        }));
    if (detail::whole_step_units(share, settings.step) == 0) return true;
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
    return declared_quotient(settings, bare, equity, convert);
}

// Below a million units, one step of a whole-account order is worth at
// least a thousand times the tenth digit of the money, as on an ordinary grid.
inline constexpr int size_digits = 6;

// The book count already floors the shortest decimal at 1e-8. Dropping
// further decimal places from that integer cannot round the size up.
inline om::Steps missing_size_step(om::Steps count) noexcept {
    for (int i = 0; i < size_digits; ++i) count /= 10;
    om::Steps step = 1;
    while (count && step < 100'000'000) {
        step *= 10;
        count /= 10;
    }
    return step;
}

inline om::OrderSize cut_size(double quantity, const QuantityStep& step) {
    const double magnitude = std::abs(quantity);
    auto size = detail::whole_step_size(magnitude, step);
    if (!step.declared) {
        if (size.steps) {
            *size.steps -= *size.steps % missing_size_step(*size.steps);
            size.units = om::book_units(*size.steps, step);
        } else {
            // Even a whole-unit size this large can overflow the book.
            size = detail::whole_step_size(std::floor(magnitude), step);
        }
    }
    size.units *= sign(quantity);
    return size;
}

inline double cut_units(double quantity, const QuantityStep& step) {
    return cut_size(quantity, step).units;
}

// A size above 1,000,000,000,000 units after the cut to whole steps stops the script.
inline void check_size(double units, const char* function) {
    if (units >= 0 && units <= maximum_units) return;
    throw pineforge::coded<std::runtime_error>(
        pineforge::RunFailureCode::pine_invalid_argument,
        {{"function", function}, {"argument", "RE10024"}, {"rule", "must_be_positive"}},
        "RE10024: quantity must be between 0 and 1,000,000,000,000 units after the cut to whole steps.");
}

// A share of 0 percent or less, or above 100, stops the script. A missing one
// counts as not given.
inline void check_share(double percent, const char* function) {
    if (!std::isfinite(percent) || (percent > 0 && percent <= 100)) return;
    throw pineforge::coded<std::runtime_error>(
        pineforge::RunFailureCode::pine_invalid_argument,
        {{"function", function}, {"argument", "RE10025"},
         {"rule", percent > 0 ? "must_not_exceed_100" : "must_be_positive"}},
        pineforge::run_error_bar_prefix() + "Invalid value of the 'qty_percent' argument in '"
            + function + (percent > 0 ? "'. It must not be above 100." : "'. A positive value is required."));
}

// Check what a call has made to end a position. A close under FIFO is one order,
// already cut to what is held. A close under ANY and an exit make an order for
// each held lot, and the call's own size applies to each.
inline void check_made(const Desk& machine, const om::Outcome& made, const om::Scope& scope,
                       const char* function) {
    const auto check = [&](om::Steps steps) {
        check_size(om::book_units(steps, machine.quantity_step()), function);
    };
    // A fresh order has a new place, the last in the queue.
    if (made.place != made.before) return check(machine.orders().back().steps);
    for (const auto& lot : machine.lots()) {
        if (!scope.includes(lot.id)) continue;
        // An exit without units or without a price has no order.
        for (const auto& x : lot.exits)
            if (x.terms.key == made.key && x.made && !x.work.empty()) check(x.plan);
    }
}

// Recorded on TradingView: an entry or plain order of 1e100 to 1e307 units is dropped
// and the script runs on, one of 1e20 units stops it. Nothing between is recorded.
inline constexpr double dropped_units = 1e100;

inline SizedOrder order_size(const Settings& settings, const Moment& moment,
                             om::Side side, const om::Price& price, double qty,
                             const char* function, const om::PriceSteps* grid = nullptr,
                             double margin = 0) {
    // A share of an equity that is no finite number is no size. Ask this first.
    if (!std::isfinite(qty) && settings.size_kind == SizeKind::PercentOfEquity
        && !std::isfinite(moment.equity))
        check_size(none, function);
    double basis = moment.price;
    const auto unit_price = [&] {
        basis = size_price(settings, moment, side, price, grid);
        return basis;
    };
    if (negative_share(settings, moment, qty, function, unit_price))
        return {{0, 0}, basis};

    const double quantity = std::isfinite(qty) ? qty
        : settings.size_kind == SizeKind::Units ? settings.size
        : money_quotient(settings, unit_price(),
                         moment.equity, moment.rate,
                         [&settings](double cash, pineforge::order_action::UnitCost cost) {
                             return purchase(settings, cash, cost);
                         });
    // Without a step count the book refuses the order.
    if (std::isfinite(quantity) && quantity >= dropped_units) return {{quantity, std::nullopt}, basis};
    const auto size = cut_size(quantity, settings.step);
    check_size(std::isfinite(quantity) ? size.units : quantity, function);
    return {size, basis};
}

inline double own_units(const Settings& settings, const Moment& moment, om::Side side,
                        const om::Price& price, double qty, const om::PriceSteps* grid = nullptr) {
    return order_size(settings, moment, side, price, qty, "strategy.entry", grid).units;
}

} // namespace pine::orders
