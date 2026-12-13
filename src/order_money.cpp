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
    return (price - entry) * units * terms.point_value * rate;
}

// The fee is that of the whole fill. Each lot bears its share of it.
double commission(const Terms& terms, const Market& market, double rate, double price,
                  const Booked& lot) {
    const double units = lot.whole * market.step;
    double fee = terms.fee;
    if (terms.fee_kind == Terms::PerUnit) fee *= units;
    else if (terms.fee_kind == Terms::Percent)
        fee = terms.fee / 100 * units * price * terms.point_value * rate;
    return fee * (static_cast<double>(std::abs(lot.steps)) / lot.whole);
}

// The opening fee of a cut has left the lot but is still paid.
Due assess(const Account& account, const Market& market, const Terms& terms, double fx,
           double price, Steps waiting, double paid) {
    Steps position = 0;
    for (const auto& lot : account.state().lots) position += lot.steps;
    const Steps held = std::abs(position);
    const double rate = margin(terms, fx, position);
    if (!held || !rate) return {waiting, std::numeric_limits<double>::infinity()};

    const double equity = account.equity(price) - paid;
    const double need = money_round(held * market.step * price * rate);
    const double missing = money_round(need - equity);
    if (missing > 0) {
        const double steps = std::floor(missing / (price * rate) / market.step);
        const double cut = steps ? 4 * steps : std::round(1 / market.step);
        waiting = cut >= held ? held : static_cast<Steps>(cut);
    }
    return {waiting, highest(equity, rate, held - waiting, market), missing > 0};
}

} // namespace

double Account::equity(double price) const {
    price = mark(price, market_);
    // First the booked money, then the open lots: the last bit decides
    // whether a margin call is due.
    double open = 0;
    for (const auto& lot : state_.lots)
        open += result(lot.price, price, lot.steps * market_.step, terms_, rate_) - lot.fee;
    return terms_.capital + (state_.gain - state_.loss) + open;
}

Allowed Account::asked(const Asked& call) {
    const Steps direction = call.side == Side::Buy ? 1 : -1;
    const double rate = margin(terms_, rate_, direction);
    if (!rate) return {call.units};

    const double here = mark(call.here, market_);
    const double funds = equity(here);
    const Steps along = direction * call.held;
    const Steps same = std::max<Steps>(0, along);
    const auto cost = [&](Steps steps) { return steps * market_.step * here * rate; };
    Steps units = call.units;
    if (call.entry && money_round(cost(same + call.own)) > funds) units -= call.own;
    if (!units) return {};
    if (money_round(cost(std::abs(along + units))) > funds) return {0, true};

    const Steps opening = units - std::max<Steps>(0, -along);
    if (opening <= 0) return {units};
    const double ceiling = highest(funds - cost(same), rate, opening, market_);
    // The stop of a stop-limit only arms its limit.
    const Price quote = call.price.kind == Price::StopLimit
        ? Price{Price::Limit, call.price.limit} : call.price;
    const double level = quote.reached(call.side, here) ? here : quote.level;
    const double slip = quote.kind == Price::Limit ? 0 : market_.slippage;
    if (mark(level + direction * slip, market_) > ceiling) return {0, true};
    return {units, false, ceiling};
}

Due Account::booked(const Booked& lot, Steps waiting) {
    const double price = mark(lot.price, market_);
    const double fee = commission(terms_, market_, rate_, price, lot);
    auto& lots = state_.lots;
    double paid = 0, profit = 0;
    if (lot.opened) {
        lots.push_back({lot.lot, lot.steps, price, 0});
    } else {
        const auto held = std::find_if(lots.begin(), lots.end(),
            [&](const Lot& item) { return item.number == lot.lot; });
        paid = held->fee * (static_cast<double>(lot.steps) / held->steps);
        profit = result(held->price, price, lot.steps * market_.step, terms_, rate_);
        held->steps -= lot.steps;
        held->fee -= paid;
        if (!held->steps) lots.erase(held);
    }

    // Look between moving this lot's units and posting its own money.
    const Due due = assess(*this, market_, terms_, rate_, price, waiting, paid);
    if (lot.opened) {
        lots.back().fee = fee;
    } else {
        const double net = profit - paid - fee;
        if (net > 0) state_.gain += net;
        else state_.loss -= net;
    }
    return due;
}

Due Account::look(double price, Steps waiting) {
    if (state_.lots.empty()) return {};
    return assess(*this, market_, terms_, rate_, mark(price, market_), waiting, 0);
}

} // namespace pineforge::order_machine
