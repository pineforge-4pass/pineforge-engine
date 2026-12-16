#include <pineforge/order_money.hpp>
#include <pineforge/order_action.hpp>

#include "engine_value_invalid.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pineforge::order_machine {
namespace {

using order_action::money_round;
using order_action::step_units;

constexpr double restore_multiple = 4.0; // Multiply after cutting to whole steps.

double mark(double price, const Market& market) {
    return order_action::nearest_tick(price, market.tick, 0).mark;
}

double margin_share(const Terms& terms, Steps direction) {
    return direction > 0 ? terms.long_margin : terms.short_margin;
}

double margin(const Terms& terms, double rate, Steps direction) {
    return terms.point_value * rate * margin_share(terms, direction);
}

double highest(double free, double rate, Steps steps, const Market& market) {
    if (steps <= 0 || !rate) return std::numeric_limits<double>::infinity();
    return order_action::opening_price_limit(free, step_units(steps, market.step), rate);
}

struct BookMark {
    Steps position;
    double open, fees;

    double equity(double closed) const { return closed + (open - fees); }
};

// Weight booked prices by units in fill order, then divide once.
// Summing lot profits instead can move equity across a funding tie.
BookMark weighted_mark(const std::vector<Account::Lot>& lots, const Market& market,
                       const Terms& terms, double fx, double price) {
    Steps position = 0;
    EntryValue entries;
    double fees = 0;
    for (const auto& lot : lots) {
        position += lot.steps;
        const double size = step_units(std::abs(lot.steps), market.step);
        entries.add(lot.price, size);
        fees += lot.entry_fee(size);
    }
    if (!position) return {0, 0, fees};
    const double units = step_units(position, market.step);
    const double open = position_profit(
        entries.average(std::abs(units)), price, units, terms.point_value, fx);
    return {position, open, fees};
}

// The fee is that of the whole fill. Each trade bears its share of it.
double commission(const Terms& terms, double rate, double price, double units) {
    static_assert(static_cast<CommissionType>(Terms::Percent) == CommissionType::PERCENT
               && static_cast<CommissionType>(Terms::PerOrder) == CommissionType::CASH_PER_ORDER
               && static_cast<CommissionType>(Terms::PerUnit) == CommissionType::CASH_PER_CONTRACT);
    return order_action::fill_commission(static_cast<CommissionType>(terms.fee_kind), terms.fee,
                                         price, terms.point_value, rate, units);
}

// The opening fee of a cut has left the lot but is still paid.
Due assess(const std::vector<Account::Lot>& lots, const Market& market, const Terms& terms,
           double fx, double price, Steps waiting, double closed, double paid,
           const Account::ObserveEquity& observe = {}) {
    const auto book = weighted_mark(lots, market, terms, fx, price);
    const Steps position = book.position;
    const Steps held = std::abs(position);
    const double rate = margin(terms, fx, position);
    // Even the cut of the last lot can leave a call waiting. A lot's
    // exit carries no ceiling; only a single FIFO order gets one.
    const auto ceiling = [&](double equity) -> std::optional<double> {
        if (!terms.oldest_first) return std::nullopt;
        return highest(equity, rate, held - waiting, market);
    };
    if (!rate && !observe) return {waiting, ceiling(0)};

    // The last cut removes the open result before its gain or loss posts.
    // A flat book contributes zero units but still has an equity reading.
    const double equity = book.equity(closed) - paid;
    if (observe) observe(equity);
    if (!held || !rate) return {waiting, ceiling(0)};
    const double required = terms.required(position, market.step, price, fx);
    const double missing = order_action::margin_shortfall(required, equity);
    if (missing > 0.0) {
        const double fraction = margin_share(terms, position);
        const double unit_margin = order_action::margin_per_unit(price, terms.point_value, fx, fraction);
        const double cut = order_action::margin_steps(missing / unit_margin, market.step, restore_multiple);
        // Cap the order at issue. Only bound the conversion to
        // the largest count the book can represent here.
        constexpr Steps maximum = std::numeric_limits<Steps>::max();
        waiting = cut >= static_cast<double>(maximum) ? maximum : static_cast<Steps>(cut);
        return {waiting, ceiling(equity), true};
    }
    return {waiting, ceiling(equity)};
}

} // namespace

double Account::equity(double price) const {
    const auto book = weighted_mark(state_.lots, market_, terms_, rate_, mark(price, market_));
    return book.equity(closed_equity());
}

std::optional<double> Account::liquidation_price() const {
    // Keep the booked cost intact. Dividing it by the position and
    // multiplying back can move the level across a tick.
    Steps position = 0;
    double units = 0.0, cost = 0.0, fees = 0.0;
    for (const auto& lot : state_.lots) {
        position += lot.steps;
        const double size = step_units(std::abs(lot.steps), market_.step);
        units += size;
        cost += lot.price * size;
        fees += lot.entry_fee(size);
    }
    const double rate = margin(terms_, rate_, position);
    if (!position || !(rate > 0) || !std::isfinite(rate)) return std::nullopt;

    const double direction = std::copysign(1.0, position);
    const double slope = margin_share(terms_, position) - direction;
    const double base = closed_equity() - fees;
    return solve_margin_level(base - direction * cost * terms_.point_value * rate_,
                              units * terms_.point_value * rate_, slope);
}

Allowed Account::asked(const Asked& call, Steps available) {
    // No price can fund the requested steps, including any that would
    // close the other side. An entry can be cut; a plain order cannot.
    if (call.units > available) return {0, !call.entry};

    const Steps direction = call.side == Side::Buy ? 1 : -1;
    const double rate = margin(terms_, rate_, direction);
    const Steps along = direction * call.held;
    const Steps opposite = std::max<Steps>(0, -along);

    const double here = mark(call.here, market_);
    const double funds = equity(here);
    // With nonpositive funds a free side keeps the whole request, including a reversal.
    if (funds <= 0 && !rate) return {call.units};

    const Steps same = std::max<Steps>(0, along);
    const auto cost = [&](Steps steps) { return step_units(steps, market_.step) * here * rate; };
    Steps units = call.units;
    if (call.entry && money_round(cost(same + call.own)) > funds) units -= call.own;
    if (!units) return {};

    // The higher rate prices the cost. The side left open sets the ceiling.
    const Steps net = units - opposite;
    const double staying = net < 0 ? margin(terms_, rate_, call.held) : rate;
    const double dearer = std::max(rate, staying);
    if (money_round(step_units(std::abs(along + units), market_.step) * here * dearer) > funds)
        return {0, true};

    const double ceiling = highest(funds - cost(same), staying, std::abs(net), market_);
    // Quote the limit where the stop can first arm it. Only the limit trades.
    double at = here;
    Price quote = call.price;
    if (quote.kind == Price::StopLimit) {
        if (!quote.reached(call.side, here)) at = quote.level;
        quote = {Price::Limit, call.price.limit};
    }
    const double level = quote.reached(call.side, at) ? at : quote.level;
    const double slip = quote.kind == Price::Limit ? 0 : market_.slippage;
    double price = mark(level + direction * slip, market_);
    if (quote.kind != Price::Limit) {
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        price = internal::fixture_execution_value("slippage.admission", price);
#endif
        checked_slippage_fill_price(price);
    }
    // The ceiling is already rounded. Compare the actual tick price.
    if (price > ceiling) return {0, true};
    return {units, false, ceiling};
}

void Account::count(double price) {
    for (auto& lot : state_.lots) {
        const double move = (price - lot.price) * (lot.steps > 0 ? 1 : -1);
        lot.best_move = std::max(lot.best_move, move);
        lot.worst_move = std::min(lot.worst_move, move);
        const double value = move * terms_.point_value * rate_;
        lot.best = std::max(lot.best, value);
        lot.worst = std::min(lot.worst, value);
    }
    state_.last = price;
}

Due Account::booked(const Booked& lot, Steps waiting) {
    return booked(lot, waiting, {});
}

Due Account::booked(const Booked& lot, Steps waiting, const ObserveEquity& observe) {
    const double price = mark(lot.price, market_);
    if (price != state_.last) count(price);
    const double whole = step_units(lot.whole, market_.step);
    const auto ticket = order_action::commission_basis(commission(terms_, rate_, price, whole), whole);
    auto& lots = state_.lots;
    if (lot.opened) {
        const double size = step_units(std::abs(lot.steps), market_.step);
        double opening_fee = order_action::commission_share(ticket, size);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        opening_fee = internal::fixture_execution_value("fee.opening", opening_fee);
#endif
        checked_execution_fee(opening_fee);
        lots.push_back({lot.lot, lot.steps, price, {}});
        const Due due = assess(lots, market_, terms_, rate_, price, waiting, closed_equity(), 0, observe);
        lots.back().fee = ticket.portion(size);
        return due;
    }

    Due due{waiting};
    const auto exit = ticket.portion(step_units(std::abs(lot.steps), market_.step));
    const auto close = [&](auto held, Steps units) {
        const Steps steps = lot.steps > 0 ? units : -units;
        const double size = step_units(units, market_.step);
        const double paid = held->entry_fee(size);
        const double profit = position_profit(held->price, price, steps > 0 ? size : -size,
                                              terms_.point_value, rate_);
        const double exit_fee = order_action::commission_share(exit, size);
        const double net = order_action::after_fees(profit, paid, exit_fee);
        const double entry_unit = held->entry_fee(1);
        // The slice ends at this fill. Only its opening fee counts in the
        // money extrema. The rest of the lot keeps both pairs of extrema.
        closed_.push_back({held->number, steps, held->price, price, paid, exit_fee, net,
                           held->run_up(size, entry_unit), held->drawdown(size, entry_unit),
                           held->best_move, held->worst_move});
        held->steps -= steps;
        if (!held->steps) lots.erase(held);

        // Margin sees earlier trades and this slice's opening fee.
        auto next = assess(lots, market_, terms_, rate_, price, due.steps, closed_equity(), paid);
        next.sent |= due.sent;
        due = next;
        if (net > 0) state_.gain += net;
        else state_.loss -= net;
    };
    if (terms_.oldest_first) {
        Steps left = std::abs(lot.steps);
        while (left) {
            const Steps units = std::min(left, std::abs(lots.front().steps));
            close(lots.begin(), units);
            left -= units;
        }
    } else {
        for (const auto& cut : lot.taken) {
            const auto held = std::find_if(lots.begin(), lots.end(),
                [&](const Lot& item) { return item.number == cut.lot; });
            close(held, cut.steps);
        }
    }
    return due;
}

Due Account::look(double price, Steps waiting) {
    price = mark(price, market_);
    count(price);
    if (state_.lots.empty()) return {};
    return assess(state_.lots, market_, terms_, rate_, price, waiting, closed_equity(), 0);
}

} // namespace pineforge::order_machine
