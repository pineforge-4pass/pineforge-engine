// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace pine::orders {

inline constexpr double maximum_units = 1'000'000'000'000;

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
        mark, settings.tick, buy ? settings.slippage : -settings.slippage, settings.unit);
    return quote.slipped;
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

// The units cash buys.
inline double purchase(double cash, pineforge::order_action::UnitCost cost) {
    return cost.units(cash);
}

// The declared money over the cost of one unit, before the cut to whole steps.
template<class Convert>
inline double declared_quotient(const Settings& settings, double bare, double equity,
                                Convert convert) {
    const double limit = settings.margin_long == 0 && settings.margin_short == 0 ? 100.0 : infinity;
    // Cash counts as it is written. For a share, divide the percentage by 100
    // first: the other order changes ties. Only its money is rounded.
    const double money = settings.size_kind == SizeKind::PercentOfEquity
        ? pineforge::order_action::budget_after_fee(
              equity * (std::min(settings.size, limit) / 100), settings.fee_per_order)
        : settings.size;
    const double unit = detail::rounded_money(bare * settings.factor, settings.digits)
                      + settings.fee_per_unit;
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
    const double share = std::abs(declared_quotient(settings, bare, moment.equity, purchase));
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
    if (unfunded(settings, {price, equity, rate}, none)) return 0.0;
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

// The whole steps of a size, by its shortest decimal digits. The count has 64 bits
// with a sign and comes back at the other end: 2^64 steps count as 0.
inline om::Steps step_count(double units, const pineforge::order_action::SizeStep& step) noexcept {
    if (!std::isfinite(units) || !(step > 0) || !std::isfinite(step)) return 0;
    const pineforge::order_action::SizeDecimal size(std::abs(units));
    const auto& grid = step.decimal();
    auto digits = size.digits;
    for (int p = size.power; p < grid.power; ++p) digits /= 10;
    std::uint64_t count = digits / grid.digits, rest = digits % grid.digits;
    for (int p = grid.power; p < size.power; ++p) {
        rest *= 10;
        count = count * 10 + rest / grid.digits;
        rest %= grid.digits;
    }
    return static_cast<om::Steps>(units < 0 ? 0 - count : count);
}

inline om::OrderSize cut_size(double quantity, const QuantityStep& step) {
    const double magnitude = std::abs(quantity);
    if (!(magnitude > 0)) return {0, 0}; // most exits name no size
    auto size = detail::whole_step_size(magnitude, step);
    if (!step.declared) {
        if (size.steps) {
            *size.steps -= *size.steps % missing_size_step(*size.steps);
            size.units = om::book_units(*size.steps, step);
        } else {
            // Even a whole-unit size this large can overflow the book.
            size = detail::whole_step_size(std::floor(magnitude), step);
        }
    } else if (!size.steps && step.declared != 1) {
        // Too many steps for 64 bits: what comes back is the size. With a step of 1 there
        // is nothing to divide, so the size is its own count and nothing comes back.
        const auto count = step_count(quantity, step);
        return {om::book_units(count, step), count};
    }
    size.units *= sign(quantity);
    return size;
}

// The size as a script reads it, in the units that its money takes.
inline double cut_units(double quantity, const QuantityStep& step) {
    const auto size = cut_size(quantity, step);
    if (!size.steps) return size.units;
    const QuantityStep::Step& grid = step;
    return std::copysign(om::money_units(*size.steps, grid, grid.arithmetic()), size.units);
}

// A size is held against the bounds as its count of steps times the step, in doubles.
// Where the book has no count for it, the size itself is.
inline double bounded_units(const om::OrderSize& size, double step) noexcept {
    return size.steps ? std::copysign(static_cast<double>(*size.steps) * step, size.units) : size.units;
}

inline bool within_bounds(double units) noexcept {
    return units >= 0 && units <= maximum_units;
}

// A size above 1,000,000,000,000 units after the cut to whole steps stops the script.
inline void check_size(double units, const char* function) {
    if (within_bounds(units)) return;
    throw pineforge::coded<std::runtime_error>(
        pineforge::RunFailureCode::pine_invalid_argument,
        {{"function", function}, {"argument", "RE10024"}, {"rule", "must_be_positive"}},
        "RE10024: quantity must be between 0 and 1,000,000,000,000 units after the cut to whole steps.");
}

// A share of 0 percent or less, or above 100, stops the script. A missing one
// counts as not given. Beside a size of a step or more the share isn't looked at.
inline void check_share(double percent, double qty, const QuantityStep& step, const char* function) {
    if (!std::isfinite(percent) || (percent > 0 && percent <= 100) || cut_units(qty, step) != 0) return;
    throw pineforge::coded<std::runtime_error>(
        pineforge::RunFailureCode::pine_invalid_argument,
        {{"function", function}, {"argument", "RE10025"},
         {"rule", percent > 0 ? "must_not_exceed_100" : "must_be_positive"}},
        pineforge::run_error_bar_prefix() + "Invalid value of the 'qty_percent' argument in '"
            + function + (percent > 0 ? "'. It must not be above 100." : "'. A positive value is required."));
}

// Check what a call has made to end a position. A close under FIFO is one order,
// already cut to what is held. A close under ANY and an exit make an order for
// each held lot, and the call's own size applies to each. Without a count for that
// size the plan is the whole lot, so look at the size itself too. `last` is the last
// number given before the call: an older exit under the same id had a call of its own.
inline void check_made(const Desk& machine, const om::Outcome& made, const om::Scope& scope,
                       double own, om::Ticket last, const char* function) {
    const auto check = [&](om::Steps steps) {
        check_size(static_cast<double>(steps) * machine.quantity_step(), function);
    };
    // A fresh order has a new place, the last in the queue.
    if (made.place != made.before) return check(machine.orders().back().steps);
    // A plan of a lot that opened below zero has its sign, and that stops no script (recorded).
    om::Steps most = 0;
    machine.each_named(scope.id, [&](std::size_t, const om::Lot& lot) {
        // An exit without units or without a price has no order.
        for (const auto& x : lot.exits) {
            if (!x.made || x.work.empty() || x.terms.key != made.key) continue;
            if (x.cover > last) check_size(own, function);
            if (x.plan == om::all_there_is) continue; // the whole lot in any unit, and no count
            most = std::max(most, std::abs(x.plan));
        }
    });
    check(most);
}

inline SizedOrder order_size(const Settings& settings, const Moment& moment,
                             om::Side side, const om::Price& price, double qty,
                             const char* function, const om::PriceSteps* grid = nullptr) {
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
        : money_quotient(settings, unit_price(), moment.equity, moment.rate, purchase);
    const auto size = cut_size(quantity, settings.step);
    check_size(std::isfinite(quantity) ? bounded_units(size, settings.step) : quantity, function);
    return {size, basis};
}

} // namespace pine::orders
