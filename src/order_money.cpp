#include <pineforge/order_money.hpp>
#include <pineforge/order_action.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace pineforge::order_machine {
namespace {

using order_action::money_round;

double mark(double price, const Market& market) {
    return order_action::nearest_tick(price, market.tick, 0).mark;
}

double margin(const Terms& terms, double rate, Steps direction) {
    return terms.point_value * rate * (direction > 0 ? terms.long_margin : terms.short_margin);
}

double highest(double free, double rate, Steps steps, const Market& market) {
    if (steps <= 0 || !rate) return std::numeric_limits<double>::infinity();
    return order_action::price_budget(free, steps * market.step, rate, market.step);
}

double result(double entry, double price, double units, const Terms& terms, double rate) {
    return (price - entry) * units * terms.point_value * rate; // Derived, not measured: the grouping of the tick count, the tick and the point value has no TradingView reading.
}

// The fee is that of the whole fill. Each trade bears its share of it.
double commission(const Terms& terms, const Market& market, double rate, double price,
                  Steps whole) {
    const double units = whole * market.step;
    if (terms.fee_kind == Terms::PerUnit) return terms.fee * units;
    if (terms.fee_kind == Terms::Percent)
        return terms.fee / 100 * units * price * terms.point_value * rate;
    return terms.fee;
}

// The opening fee of a cut has left the lot but is still paid.
Due assess(const std::vector<Account::Lot>& lots, const Market& market, const Terms& terms,
           double fx, double price, Steps waiting, double closed, double paid,
           const Account::ObserveEquity& observe = {}) {
    Steps position = 0;
    double entries = 0, fees = 0;
    for (const auto& lot : lots) {
        position += lot.steps;
        entries += std::abs(lot.steps) * market.step * lot.price;
        fees += lot.fee;
    }
    const Steps held = std::abs(position);
    const double rate = margin(terms, fx, position); // Derived, not measured: other margin rates.
    // Even the cut of the last lot can leave a call waiting. A lot's
    // exit carries no ceiling; only a single FIFO order gets one.
    const auto ceiling = [&](double equity) -> std::optional<double> {
        if (!terms.oldest_first) return std::nullopt;
        return highest(equity, rate, held - waiting, market);
    };
    if (!rate && !observe) return {waiting, ceiling(0)};

    // The booked prices and the mark are tick products. Average in fill
    // order before taking the move: adding lot profits can break a tie.
    const double units = held * market.step;
    // The last cut removes the open result before its gain or loss posts.
    // A flat book contributes zero units but still has an equity reading.
    const double average = entries / std::max(units, market.step);
    const double open = result(average, price, position * market.step, terms, fx); // Derived, not measured: other point values and currency rates.
    const double equity = closed + (open - fees) - paid;
    if (observe) observe(equity);
    if (!held || !rate) return {waiting, ceiling(0)};
    // At a cent per tick the requirement divides the total tick count
    // by 100, even though the mark above multiplies by 0.01.
    const double ticks = std::floor(price / market.tick + 0.5);
    const double ticks_per_point = 1 / market.tick; // Derived, not measured: other tick sizes.
    const double need = money_round(units * ticks / ticks_per_point * rate); // Derived, not measured: the grouping of the tick count, the tick and the point value has no TradingView reading.
    if (equity < need) {
        const double missing = money_round(need - equity);
        const double steps = std::floor(missing / (price * rate) / market.step); // Derived, not measured: the grouping of the tick count, the tick and the point value has no TradingView reading.
        const double cut = steps ? 4 * steps : std::round(1 / market.step);
        waiting = cut >= held ? held : static_cast<Steps>(cut);
        return {waiting, ceiling(equity), true};
    }
    return {waiting, ceiling(equity)};
}

} // namespace

double Account::equity(double price) const {
    price = mark(price, market_);
    // At the call each lot contributes its own result and paid fee.
    double open = 0;
    for (const auto& lot : state_.lots)
        open += result(lot.price, price, lot.steps * market_.step, terms_, rate_) - lot.fee;
    return closed_equity() + open;
}

std::optional<double> Account::liquidation_price() const {
    // Solve assess's need = equity before rounding. Only closed trades
    // contribute fees to the level; the look itself also charges open fees.
    Steps position = 0;
    double open_at_zero = 0;
    for (const auto& lot : state_.lots) {
        position += lot.steps;
        open_at_zero += result(lot.price, 0, lot.steps * market_.step, terms_, rate_);
    }
    const double rate = margin(terms_, rate_, position);
    if (!position || !(rate > 0) || !std::isfinite(rate)) return std::nullopt;

    // Per unit, one price point adds rate to need and a signed point to equity.
    const double point = terms_.point_value * rate_;
    const double slope = rate - (position > 0 ? point : -point);
    if (slope == 0) return std::nullopt;
    const double level = (closed_equity() + open_at_zero)
        / (std::abs(position) * market_.step * slope);
    if (!std::isfinite(level)) return std::nullopt;
    return level;
}

Allowed Account::asked(const Asked& call) {
    const Steps direction = call.side == Side::Buy ? 1 : -1;
    const double rate = margin(terms_, rate_, direction);
    const Steps along = direction * call.held;
    const Steps opposite = std::max<Steps>(0, -along);

    const double here = mark(call.here, market_);
    const double funds = equity(here);
    // Rule 19: skip the entry clip and both tests only at a zero own rate
    // with nonpositive funds. Otherwise rule 19b prices the remainder.
    if (funds <= 0 && !rate) return {call.units};

    const Steps same = std::max<Steps>(0, along);
    const auto cost = [&](Steps steps) { return steps * market_.step * here * rate; };
    Steps units = call.units;
    if (call.entry && money_round(cost(same + call.own)) > funds) units -= call.own;
    if (!units) return {};

    // Positive: free money pays for new units. Negative: the whole
    // equity must carry the units left on the other side.
    const Steps net = units - opposite;
    const double price_rate = net < 0 ? margin(terms_, rate_, call.held) : rate;
    const double dearer = std::max(rate, price_rate);
    if (money_round(std::abs(along + units) * market_.step * here * dearer) > funds)
        return {0, true};

    const double ceiling = highest(funds - cost(same), price_rate, std::abs(net), market_);
    // Quote the limit where the stop can first arm it. Only the limit trades.
    double at = here;
    Price quote = call.price;
    if (quote.kind == Price::StopLimit) {
        if (!quote.reached(call.side, here)) at = quote.level;
        quote = {Price::Limit, call.price.limit};
    }
    const double level = quote.reached(call.side, at) ? at : quote.level;
    const double slip = quote.kind == Price::Limit ? 0 : market_.slippage;
    if (mark(level + direction * slip, market_) > ceiling) return {0, true};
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
    const double fee = commission(terms_, market_, rate_, price, lot.whole);
    const auto share = [&](Steps units) {
        return fee * (static_cast<double>(units) / lot.whole);
    };
    auto& lots = state_.lots;
    if (lot.opened) {
        lots.push_back({lot.lot, lot.steps, price, 0});
        const Due due = assess(lots, market_, terms_, rate_, price, waiting, closed_equity(), 0, observe);
        lots.back().fee = share(std::abs(lot.steps));
        return due;
    }

    Due due{waiting};
    const auto close = [&](auto held, Steps units) {
        const Steps steps = lot.steps > 0 ? units : -units;
        const double paid = held->fee * (static_cast<double>(steps) / held->steps);
        const double profit = steps * market_.step * terms_.point_value
            * (price - held->price) * rate_;
        const double exit_fee = share(units);
        const double net = profit - paid - exit_fee;
        const double size = units * market_.step;
        // The slice ends at this fill. Only its opening fee counts in the
        // money extrema. The rest of the lot keeps both pairs of extrema.
        closed_.push_back({held->number, steps, held->price, price, paid, exit_fee, net,
                           std::max(0.0, held->best * size - paid),
                           std::min(0.0, held->worst * size - paid),
                           held->best_move, held->worst_move});
        held->steps -= steps;
        held->fee -= paid;
        if (!held->steps) lots.erase(held);

        // Each look sees earlier trades, but not this trade's own result or closing fee.
        auto next = assess(lots, market_, terms_, rate_, price, due.steps, closed_equity(), paid, observe);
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
