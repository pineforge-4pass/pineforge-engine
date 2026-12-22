#include <pineforge/order_money.hpp>
#include <pineforge/order_action.hpp>

#include "engine_value_invalid.hpp"
#include "order_account_turn.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pineforge::order_machine {
namespace {

using order_action::money_round;
using order_action::SizeStep;
using order_action::step_units;

double mark(double price, const Market& market) {
    return order_action::nearest_tick(price, market.tick, 0).mark;
}

double margin(const Terms& terms, double rate, Steps direction) {
    return terms.point_value * rate * (direction > 0 ? terms.long_margin : terms.short_margin);
}

double highest(double free, double rate, Steps steps, const Market& market) {
    if (steps <= 0 || !rate) return std::numeric_limits<double>::infinity();
    return order_action::opening_price_limit(free, book_units(steps, market.step), rate);
}

struct BookMark {
    Steps position;
    double open, fees, units;

    double equity(double closed) const { return closed + (open - fees); }
    // Round the requirement only: what is missing keeps every digit. The
    // cut moves it by half a unit at most, so with a whole unit to spare
    // nothing is missing either way, and no more than that is read.
    double shortage(double price, const Terms& terms, double fx, double fraction,
                    double equity) const {
        const double required = units * price * terms.point_value * fx * fraction;
        return (required + 1 <= equity ? required : money_round(required)) - equity;
    }
};

template<class Basis>
BookMark weighted_mark(const Basis& basis, const Terms& terms, double fx, double price) {
    if (!basis.position) return {0, 0, basis.fees, 0};
    const double open = position_profit(basis.average, price, basis.signed_units,
                                        terms.point_value, fx);
    return {basis.position, open, basis.fees, std::abs(basis.signed_units)};
}

struct LiquidationBasis {
    double equity, cost, units, direction, slope;
};

template<class Basis>
std::optional<LiquidationBasis> liquidation_basis(const Basis& basis, const Terms& terms,
                                                  double fx, double closed) {
    const double fraction = terms.maintenance(basis.position);
    const double rate = terms.point_value * fx * fraction;
    if (!basis.position || !(rate > 0) || !std::isfinite(rate)) return std::nullopt;

    const double direction = std::copysign(1.0, basis.position);
    return LiquidationBasis{closed - basis.fees, direction * basis.entries.weighted,
                            std::abs(basis.signed_units), direction, fraction - direction};
}

// The fee is that of the whole fill. Each trade bears its share of it.
double commission(const Terms& terms, double rate, double price, double units) {
    static_assert(static_cast<CommissionType>(Terms::Percent) == CommissionType::PERCENT
               && static_cast<CommissionType>(Terms::PerOrder) == CommissionType::CASH_PER_ORDER
               && static_cast<CommissionType>(Terms::PerUnit) == CommissionType::CASH_PER_CONTRACT);
    return order_action::fill_commission(static_cast<CommissionType>(terms.fee_kind), terms.fee,
                                         price, terms.point_value, rate, units);
}

// A public quote includes the ceiling even when there is no order.
std::optional<double> quote_limit(const Terms& terms, double equity, double rate,
                                  Steps held, Steps waiting, const Market& market) {
    if (!terms.oldest_first) return std::nullopt;
    return highest(equity, rate, held - waiting, market);
}

std::optional<double> order_limit(const Terms& terms, double equity, double rate,
                                  Steps held, Steps waiting, const Market& market) {
    if (!waiting) return std::nullopt;
    return quote_limit(terms, equity, rate, held, waiting, market);
}

// The opening fee of a cut has left the lot but is still paid.
template<class Limit>
Due assess(const BookMark& book, const Market& market, const SizeStep& grid, const Terms& terms,
           double fx, double price, Steps waiting, double marked, double paid,
           Limit limit, const Account::ObserveEquity& observe = {}) {
    const Steps held = std::abs(book.position);
    const double fraction = terms.maintenance(book.position);
    const double rate = terms.point_value * fx * fraction;
    // Even the cut of the last lot can leave a call waiting. A lot's
    // exit carries no ceiling; only a single FIFO order gets one.
    const auto ceiling = [&](double equity) -> std::optional<double> {
        return limit(terms, equity, rate, held, waiting, market);
    };
    if (!rate && !observe) return {waiting, ceiling(0)};

    // The last cut removes the open result before its gain or loss posts.
    // A flat book contributes zero units but still has an equity reading.
    const double equity = marked - paid;
    if (observe) observe(equity);
    if (!held || !rate) return {waiting, ceiling(0)};
    // Terms::required uses the same absolute quantity as the average above.
    const double missing = book.shortage(price, terms, fx, fraction, equity);
    if (missing > 0.0) {
        const auto [number, unit] = terms.declared(book.position);
        const double restore = money_round(missing * unit / number) / (price * terms.point_value * fx);
        // Count the shortfall on the requested grid. Cancel equal decimal
        // factors before scaling so a book on that grid keeps its count.
        const double steps = order_action::margin_steps(restore, grid, terms.call_multiple);
        const auto& requested = grid.decimal();
        const auto& stored = market.step.decimal();
        long double count = steps * (static_cast<long double>(requested.digits) / stored.digits);
        for (int p = requested.power; p < stored.power; ++p) count /= 10;
        for (int p = stored.power; p < requested.power; ++p) count *= 10;
        const auto cut = std::round(count);
        constexpr Steps maximum = std::numeric_limits<Steps>::max();
        waiting = !std::isfinite(restore) || cut >= static_cast<double>(maximum)
            ? maximum : static_cast<Steps>(cut);
        // Count at most what is held at this look.
        waiting = std::min(waiting, held);
        return {waiting, ceiling(equity), true};
    }
    return {waiting, ceiling(equity)};
}

// The side of the order behind a posting.
Side order_side(const Booked& lot) { return lot.opened ? lot.side() : other_side(lot.side()); }

} // namespace

// A fee by units keeps their sign: an order of units below zero gets it back.
order_action::CommissionBasis order_ticket(const Terms& terms, double rate, double price, double units) {
    return order_action::commission_basis(commission(terms, rate, price, units), units);
}

// A fill can arrive with a ticket already quoted (including a supplied
// execution charge). An independent exit instead buys its own ticket.
double closing_charge(order_action::CommissionBasis order, double units,
                      const std::optional<Terms>& independent, double rate, double price) {
    if (independent)
        order = order_ticket(*independent, rate, price, units);
    return order_action::commission_share(order, units);
}

// A projection can borrow an already accumulated prefix. Only the suffix
// and the new opening (last) need to be read at their booked prices.
double booked_average(EntryValue entries, double units, std::size_t count,
        const std::function<std::pair<double, double>(std::size_t)>& read,
        double price, double opening) {
    for (std::size_t i = 0; i < count; ++i) {
        const auto [at, qty] = read(i);
        if (qty) entries.add(at, qty);
    }
    if (opening) entries.add(price, opening);
    return entries.average(units);
}

// The size counts on the lot's own side.
void Account::BookBasis::add(const Lot& lot, double size) {
    position += lot.steps;
    entries.add(lot.price, along(lot.side(), size));
    fees += lot.entry_fee(size);
}

void Account::BookBasis::finish(const SizeStep& step) {
    signed_units = position ? step_units(position, step) : 0.0;
    average = booked_average(entries, signed_units, 0, {}, 0, 0);
}

void Account::rebuild_basis() {
    forget_equity();
    // A cut can change the first term. Subtracting it from the old sum
    // would not reproduce the surviving lots' left-to-right fold.
    const auto& step = market_.step;
    basis_ = {};
    for (const auto& lot : state_.lots)
        basis_.add(lot, step_units(lot.units(), step));
    basis_.finish(step);
}

double Account::equity(double price) const {
    price = mark(price, market_);
    if (price == quote_.price && std::signbit(price) == std::signbit(quote_.price))
        return quote_.equity;
    const auto book = weighted_mark(basis_, terms_, rate_, price);
    quote_ = {price, book.equity(closed_equity())};
    return quote_.equity;
}

Account::Balance Account::balance(double price) const {
    const auto book = weighted_mark(basis_, terms_, rate_, mark(price, market_));
    return {closed_equity(), book.fees, book.open};
}

bool Account::values(const Machine::Prints& marks, Values& result) const {
    const double settled = closed_equity();
    const double fraction = terms_.maintenance(basis_.position);
    const double rate = terms_.point_value * rate_ * fraction;
    for (std::size_t i = 0; i < marks.size(); ++i) {
        const double price = marks[i];
        const auto book = weighted_mark(basis_, terms_, rate_, price);
        const double equity = book.equity(settled);
        if (!std::isfinite(equity) || (book.position && rate
            && book.shortage(price, terms_, rate_, fraction, equity) > 0)) return false;
        result[i] = {price, {settled, book.fees, book.open}, equity};
    }
    return true;
}

void Account::keep(const Value& value) {
    count(value.price);
    quote_ = {value.price, value.equity};
}

bool Account::counts_only() const {
    return state_.lots.empty() || (terms_.maintenance(1) == 0 && terms_.maintenance(-1) == 0
        && std::isfinite(terms_.point_value * rate_));
}

void Account::keep_margin(const Value& value) {
    if (counts_only()) count(value.price);
    else keep(value);
}

std::optional<double> Account::liquidation_price() const {
    const auto book = liquidation_basis(basis_, terms_, rate_, closed_equity());
    if (!book) return std::nullopt;

    // The unrounded quote uses the booked totals, scaling each by point value then rate.
    return solve_margin_level(book->equity - book->direction * book->cost * terms_.point_value * rate_,
                              book->units * terms_.point_value * rate_, book->slope);
}

std::optional<double> Account::liquidation_tick() const {
    const auto book = liquidation_basis(basis_, terms_, rate_, closed_equity());
    if (!book) return std::nullopt;

    // Divide before subtracting: cutting the quote from totals can miss a whole tick.
    const double equity = book->equity / (book->units * (terms_.point_value * rate_));
    const double average = book->cost / book->units;
    const auto level = solve_margin_level(equity - book->direction * average, 1.0, book->slope);
    const double tick = market_.tick;
    if (!level || !(tick > 0)) return level;

    const double ticks = *level / tick;
    return (book->direction > 0 ? std::floor(ticks) : std::ceil(ticks)) * tick;
}

double Account::available_at_call(Side side, Steps held, double price, double funds) const {
    const Steps direction = side == Side::Buy ? 1 : -1;
    const Steps same = std::max<Steps>(0, direction * held);
    return funds - money_round(book_units(same, market_.step) * price * margin(terms_, rate_, direction));
}

double Account::price_ceiling(double funds, double fx, Side side, Steps net) const {
    const Steps direction = side == Side::Buy ? 1 : -1;
    const Steps open = net < 0 ? -direction : direction;
    const double limit = highest(funds, margin(terms_, fx, open), std::abs(net), market_);
    return net ? std::min(limit, terms_.free_side_limit(open)) : limit;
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
    double funds = equity(here);
    // With nonpositive funds a free side keeps the whole request, including a reversal.
    // What it opens needs no money, but a price within its side's limit (derived).
    if (funds <= 0 && !rate) {
        if (call.units <= opposite) return {call.units};
        funds = std::numeric_limits<double>::infinity();
    }

    const Steps same = std::max<Steps>(0, along);
    const auto cost = [&](Steps steps, double factor) {
        return money_round(book_units(steps, market_.step) * here * factor);
    };
    Steps units = call.units;
    std::optional<Steps> priced;
    double entry_cost = 0;
    if (call.entry) {
        priced = same + call.own;
        entry_cost = cost(*priced, rate);
        if (entry_cost > funds) units -= call.own;
    }
    if (!units) return {};

    // The higher rate prices the cost. The side left open sets the ceiling.
    const Steps net = units - opposite;
    const double staying = net < 0 ? margin(terms_, rate_, call.held) : rate;
    const double dearer = std::max(rate, staying);
    // The mark and grid belong to this quote. A cut can change the count,
    // and a partial cover can leave the dearer side open.
    const Steps required = std::abs(along + units);
    const double net_cost = priced == required && rate == dearer ? entry_cost : cost(required, dearer);
    if (net_cost > funds) return {0, true};

    const double ceiling = price_ceiling(available_at_call(call.side, call.held, here, funds),
                                         rate_, call.side, net);
    // Quote the limit where the stop can first arm it. Only the limit trades.
    double at = here;
    Price quote = call.price;
    if (quote.kind == Price::StopLimit) {
        if (!quote.reached(call.side, here, market_.tick)) at = quote.level;
        quote = {Price::Limit, call.price.limit};
    }
    const double level = quote.reached(call.side, at, market_.tick) ? at : quote.level;
    const double slip = quote.kind == Price::Limit ? 0 : market_.slippage;
    double price = mark(level + direction * slip, market_);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    if (quote.kind != Price::Limit)
        price = internal::fixture_execution_value("slippage.admission", price);
#endif
    // The ceiling is already rounded. Compare the actual tick price (derived for the tie).
    if (price > ceiling) return {0, true};
    return {units, false, ceiling};
}

void Account::count_percent(Lot& lot, double value) const {
    // Both amounts use this look's rate. Spread the booked fee over the
    // original units so selling part of the lot cannot change the quotient.
    const double units = lot.fee.count / order_action::scaled_quantity_count(1);
    const double fee = units ? lot.fee.amount / units : 0;
    // The cost keeps its sign: on a negative one a loss is a rise.
    const double cost = lot.price * terms_.point_value * rate_ + fee;
    if (cost == 0) return;
    const double percent = (value - fee) / cost * 100;
    lot.run_up_percent = std::max(lot.run_up_percent, percent);
    lot.drawdown_percent = std::max(lot.drawdown_percent, -percent);
}

void Account::count(Lot& lot, double price) {
    if (auto* work = order_action::TradeWork::active) ++work->lot_looks;
    const double move = along(lot.side(), price - lot.price);
    const double value = move * terms_.point_value * rate_;
    lot.best = std::max(lot.best, value);
    lot.worst = std::min(lot.worst, value);
    count_percent(lot, value);
    // Where nobody reads, the mark stays at the first lot.
    if (unread_) unread_ = std::min(unread_, static_cast<std::size_t>(&lot - state_.lots.data()));
}

void Account::observe_lot(Ticket owner, double price) {
    for (auto& lot : state_.lots)
        if (lot.number == owner) return count(lot, mark(price, market_));
}

// A look goes to every lot held, so an older lot has seen each price that a
// younger one has seen. The lots that a price can still move are the youngest.
// Every step from the price to the percentage keeps the order of two prices, or
// turns it for all of them alike. So nothing between two prices that a lot has
// been counted at can pass what it has kept from those two.
void Account::count(double price) {
    forget_equity();
    auto& lots = state_.lots;
    if (rate_ != counted_rate_) {
        for (auto& lot : lots) {
            lot.lowest = std::numeric_limits<double>::infinity();
            lot.highest = -lot.lowest;
        }
        counted_rate_ = rate_;
    }
    for (auto lot = lots.rbegin(); lot != lots.rend(); ++lot) {
        if (lot->lowest <= price && price <= lot->highest) break;
        lot->lowest = std::min(lot->lowest, price);
        lot->highest = std::max(lot->highest, price);
        count(*lot, price);
    }
    state_.last = price;
}

Due Account::booked(const Booked& lot, Steps waiting) {
    return booked(lot, waiting, {});
}

Due Account::booked(const Booked& lot, Steps waiting, const ObserveEquity& observe) {
    return booked(lot, waiting, observe, {});
}

Due Account::booked(const Booked& lot, Steps waiting, const ObserveEquity& observe,
                    const ObserveLot& after_lot) {
    return booked(lot, waiting, observe, after_lot,
                  [this](const Closed& cut) { settled_.push_back(cut); });
}

std::vector<Account::Closed> Account::closed() {
    std::vector<Closed> rows;
    rows.reserve(settled_.size());
    for (const auto& cut : settled_) rows.push_back(cut);
    settled_.clear();
    return rows;
}

Due Account::booked(const Booked& lot, Steps waiting, const ObserveEquity& observe,
                    const ObserveLot& after_lot, const ObserveCut& settle) {
    if (!terms_.oldest_first) return book_cuts(lot, waiting, observe, after_lot, settle);
    return book_lots(lot, waiting, market_.step, observe, after_lot, settle,
                     [&](const auto& close, const auto& open) {
        // The oldest lot goes first here, so this list can end other lots than
        // the machine. The first posting of a fill brings the whole order. What
        // it has left opens a lot: with the posting of the opening, if one follows.
        auto& lots = state_.lots;
        const Side side = order_side(lot);
        Steps left = left_ ? *std::exchange(left_, std::nullopt) : lot.units() + lot.rest;
        while (left && !lots.empty() && lots.front().side() != side) {
            const Steps units = std::min(left, lots.front().units());
            close(lots.begin(), units);
            left = difference(left, units);
        }
        if (lot.rest) left_ = left;
        else if (left) open(left);
    });
}

Due Account::book_cuts(const Booked& lot, Steps waiting, const ObserveEquity& observe,
                       const ObserveLot& after_lot, const ObserveCut& settle) {
    return AccountTurn::book_cuts(*this, lot, waiting, market_.step, observe, after_lot, settle);
}

Due AccountTurn::book_cuts(Account& account, const Booked& lot, Steps waiting, const SizeStep& grid,
                           const Account::ObserveEquity& observe, const Account::ObserveLot& after_lot,
                           const Account::ObserveCut& settle) {
    return account.book_lots(lot, waiting, grid, observe, after_lot, settle,
                             [&](const auto& close, const auto& open) {
        if (lot.opened) return open(lot.units());
        auto& lots = account.state_.lots;
        for (const auto& cut : lot.taken) {
            const auto held = std::find_if(lots.begin(), lots.end(),
                [&](const Account::Lot& item) { return item.number == cut.lot; });
            close(held, cut.steps);
        }
    });
}

template<class Spend>
Due Account::book_lots(const Booked& lot, Steps waiting, const SizeStep& grid, const ObserveEquity& observe,
                       const ObserveLot& after_lot, const ObserveCut& settle, Spend spend) {
    // The fill already sets the price for both books. Only new marks go on the tick.
    // A new rate at the last price is no look of its own.
    const double price = lot.price;
    if (price != state_.last) count(price);
    const auto& step = market_.step;
    const double whole = step_units(lot.whole, step);
    const auto ticket = order_ticket(terms_, rate_, price, whole);
    const auto units_for = [&](Steps count) {
        return count == lot.whole ? whole : step_units(count, step);
    };
    auto& lots = state_.lots;
    BookMark book;
    const auto assess_lots = [&](Steps pending, double paid) {
        book = weighted_mark(basis_, terms_, rate_, price);
        return assess(book, market_, grid, terms_, rate_, price, pending,
                      book.equity(closed_equity()), paid, quote_limit, observe);
    };
    Due due{waiting};
    const auto open = [&](Steps units) {
        const double size = units_for(units);
        forget_equity();
        lots.push_back({lot.opened ? lot.lot : lot.place, along(order_side(lot), units), price, {}});
        lots.back().below = units < 0;
        const double prior_fees = basis_.fees;
        basis_.add(lots.back(), size);
        basis_.finish(step);
        auto next = assess_lots(due.steps, 0);
        next.sent |= due.sent;
        due = next;
        forget_equity();
        lots.back().fee = ticket.portion(size);
        // Margin saw the new lot before its fee. It is last in the same sum.
        const auto& fee = lots.back().fee;
        const double charged = fee.share_for_count(fee.count);
        basis_.fees = prior_fees + charged;
        if (after_lot) after_lot({closed_equity(), book.fees + charged, book.open});
    };
    const auto close = [&](auto held, Steps units) {
        const Side side = held->side();
        const double size = units_for(units);
        const Steps before = held->units(), after = difference(before, units);
        const double paid = order_action::released_entry_fee(held->fee,
            before == units ? size : step_units(before, step), step_units(after, step));
        // The trade quotes its own share. Only the account uses the
        // difference between the charges before and after this cut.
        const auto entry = held->fee.portion(size);
        const double entry_fee = entry.amount;
        const double profit = position_profit(held->price, price, along(side, size),
                                              terms_.point_value, rate_);
        const double exit_fee = closing_charge(ticket, size, {}, rate_, price);
        const double net = order_action::after_fees(profit, paid, exit_fee);
        const double unit_count = order_action::scaled_quantity_count(1);
        const double entry_unit = entry.count == unit_count ? entry_fee : held->fee.share_for_count(unit_count);
        // The slice ends at this fill. Only its opening fee counts in the
        // money extrema. The rest of the lot keeps both pairs of extrema.
        settle({held->number, along(side, units), held->price, price, entry_fee, exit_fee,
                order_action::after_fees(profit, entry_fee, exit_fee),
                held->run_up(size, entry_unit), held->drawdown(size, entry_unit),
                held->run_up_percent, held->drawdown_percent, side});
        held->steps = along(side, after);
        held->below = after < 0;
        const auto place = static_cast<std::size_t>(held - lots.begin());
        if (after) {
            unread_ = std::min(unread_, place);
        } else {
            lots.erase(held);
            unread_ -= place < unread_;
        }
        rebuild_basis();

        // Margin sees earlier trades and this slice's opening fee.
        auto next = assess_lots(due.steps, paid);
        // Every look sets the money of a call that has no order yet. One that
        // finds nothing missing keeps the call's size.
        next.sent |= due.sent;
        due = next;
        book_result(net);
        // Posting the slice changes settled equity, not the surviving lots.
        if (after_lot) after_lot({closed_equity(), book.fees, book.open});
    };
    spend(close, open);
    return due;
}

Due Account::look(double price, Steps waiting) {
    return look_with_balance(price, waiting).due;
}

namespace {
template<class Basis, class Limit>
Account::LookResult marked_balance(const Account::State& state, const Basis& basis,
                                   const Market& market, const SizeStep& grid,
                                   const Terms& terms, double rate, double price,
                                   std::optional<Steps> waiting, double closed, Limit limit) {
    const auto book = weighted_mark(basis, terms, rate, price);
    const double equity = book.equity(closed);
    return {!waiting || state.lots.empty() ? Due{} : assess(book, market, grid, terms, rate, price,
                                                          *waiting, equity, 0, limit),
            {closed, book.fees, book.open}, equity};
}
} // namespace

Account::LookResult Account::look_with_balance(double price, Steps waiting) {
    price = mark(price, market_);
    count(price);
    auto result = marked_balance(state_, basis_, market_, market_.step, terms_, rate_, price,
                                 waiting, closed_equity(), quote_limit);
    quote_ = {price, result.equity};
    return result;
}

Account::LookResult AccountTurn::balance(Account& account, double price, std::optional<Steps> waiting) {
    return balance(account, price, waiting, account.market_.step);
}

Account::LookResult AccountTurn::balance(Account& account, double price, std::optional<Steps> waiting,
                                         const SizeStep& grid) {
    price = mark(price, account.market_);
    account.count(price);
    auto result = marked_balance(account.state_, account.basis_, account.market_, grid, account.terms_,
                                 account.rate_, price, waiting, account.closed_equity(), order_limit);
    account.quote_ = {price, result.equity};
    return result;
}

Account::LookResult AccountTurn::margin(Account& account, double price, Steps waiting, const SizeStep& grid) {
    // The native link reads equity only when a call is sent. Still visit
    // every lot for excursions and record the last tick even when flat.
    if (account.counts_only()) {
        account.count(mark(price, account.market_));
        if (account.state_.lots.empty()) return {};
        return {{waiting, order_limit(account.terms_, 0, 0, 0, waiting, account.market_)}, {}, 0};
    }
    return balance(account, price, waiting, grid);
}

} // namespace pineforge::order_machine
