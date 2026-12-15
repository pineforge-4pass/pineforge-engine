// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <pineforge/order_action.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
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

// Scientific notation keeps the shortest digits separate from the scale,
// even when the price and the quantity step are many powers of ten apart.
struct SizeDecimal {
    std::string digits;
    int power = 0;

    explicit SizeDecimal(double value) {
        char text[32];
        const auto end = std::to_chars(text, text + sizeof text, value,
                                       std::chars_format::scientific).ptr;
        const auto e = std::find(text, end, 'e');
        std::from_chars(e + (e[1] == '+' ? 2 : 1), end, power);
        digits.assign(text, e);
        if (digits.size() > 1) digits.erase(1, 1);
        power -= static_cast<int>(digits.size()) - 1;
    }
};

inline double whole_step_units(double units, double step) {
    if (!(units >= step) || !std::isfinite(units)) return 0;
    SizeDecimal amount(units);
    const SizeDecimal grid(step);
    const int places = static_cast<int>(amount.digits.size()) + amount.power - grid.power;
    amount.digits.resize(places, '0');

    // The scaled amount can exceed 64 bits. Only the remainder needs to
    // fit: the step has at most 17 significant digits in binary64.
    std::uint64_t divisor = 0;
    for (char digit : grid.digits) divisor = divisor * 10 + (digit - '0');
    std::uint64_t remainder = 0;
    for (char digit : amount.digits)
        remainder = (remainder * 10 + (digit - '0')) % divisor;

    // Subtract in decimal so three steps of 0.1 read back as 0.3.
    for (auto digit = amount.digits.rbegin(); remainder; ++digit) {
        int value = *digit - '0' - static_cast<int>(remainder % 10);
        remainder /= 10;
        if (value < 0) {
            value += 10;
            ++remainder;
        }
        *digit = static_cast<char>('0' + value);
    }
    amount.digits += 'e';
    amount.digits += std::to_string(grid.power);
    double result = 0;
    std::from_chars(amount.digits.data(), amount.digits.data() + amount.digits.size(), result);
    return result;
}

} // namespace detail

inline double own_units(const Settings& settings, const Moment& moment, om::Side side,
                        const om::Price& price, double qty, const om::PriceSteps* grid = nullptr) {
    if (std::isfinite(qty)) return qty;
    if (settings.size_kind == SizeKind::Units) return settings.size;

    using pineforge::order_action::money_round;
    double unit = size_price(settings, moment, side, price, grid) * settings.point_value * moment.rate;
    double money = settings.size;
    if (settings.size_kind == SizeKind::PercentOfEquity) {
        const double share = settings.margins_off ? std::min(100.0, settings.size) : settings.size;
        money = moment.equity * share / 100;
        switch (settings.fee_kind) {
        case FeeKind::Percent:
            // TradingView adds a percent fee to the price and rounds the sum; without a fee the price stays ticks x tick.
            if (settings.fee > 0)
                unit = detail::checked_grossed_unit(money_round(unit * (1 + settings.fee/100)));
            break;
        case FeeKind::PerUnit: unit += settings.fee; break;
        case FeeKind::PerOrder: money -= settings.fee; break;
        }
    }
    money = money_round(money);
    return money > 0 ? detail::whole_step_units(money / unit, settings.step) : 0;
}

} // namespace pine::orders
