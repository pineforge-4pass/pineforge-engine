#include <pineforge/order_money.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/price_grid.hpp>

#include "engine_value_invalid.hpp"
#include "order_account_turn.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pineforge::order_machine {
namespace {

using order_action::SizeStep;

double mark(double price, const Market& market) {
    return order_action::nearest_tick(price, market.tick, 0, market.unit).mark;
}

double initial(const Terms& terms, Steps direction) {
    return direction > 0 ? terms.long_margin : terms.short_margin;
}

double margin(const Terms& terms, double rate, Steps direction) {
    return terms.point_value * rate * initial(terms, direction);
}

// An order that isn't paid for: what it needs, and what a position leaves free of these funds. One that takes them
// all can leave some last bits of the subtraction, and they are nothing.
Unpaid beside_position(double needed, double funds, double free) {
    return {needed, std::abs(free) <= 1e-12 * std::abs(funds) ? 0.0 : free};
}

// The money that a highest price reaches for. The price has ten digits at most, so its product is good for nine.
double nine_digits(double amount) {
    if (!(amount > 0)) return amount;
    const double places = 8 - std::floor(std::log10(amount)), scale = std::pow(10.0, std::abs(places));
    const double cut = places < 0 ? std::round(amount / scale) * scale : std::round(amount * scale) / scale;
    return std::isfinite(cut) ? cut : amount;
}

// The highest price up to which `free` carries these steps, at this margin and rate of exchange.
double highest(double free, const Terms& terms, double fraction, double fx, Steps steps, const Market& market) {
    constexpr double endless = std::numeric_limits<double>::infinity();
    const double rate = terms.point_value * fx * fraction;
    if (steps <= 0 || !rate) return endless;
    const auto how = terms.arithmetic;
    const double units = money_units(steps, market.step, how);
    const double turned = 1 / fx;
    // With a rate that is no number above zero the search below would not end.
    if (fx == 1 || !(turned > 0) || how == order_action::Arithmetic::Plain)
        return order_action::opening_price_limit(free, units, rate, how);
    // A script's account in another currency is asked in its own money, with the rate the other way
    // round (recorded): one unit costs price / (1 / fx), and what the money has for one is cut to ten
    // digits. The highest price is the last number that costs no more.
    const double most = order_action::opening_price_limit(free, units, terms.point_value * fraction, how);
    if (!(most > 0) || !std::isfinite(most)) return most;
    const auto carried = [&](double price) { return price / turned <= most; };
    double price = most * turned;
    while (!carried(price)) price = std::nextafter(price, 0.0);
    for (double next = price; carried(next); next = std::nextafter(next, endless)) price = next;
    return price;
}

struct BookMark {
    Steps position;
    double open, fees, units;

    double equity(double closed) const { return closed + (open - fees); }
    double need(double price, const Terms& terms, double fx, double fraction) const {
        return units * price * terms.point_value * fx * fraction;
    }
    // Round the requirement only: what is missing keeps every digit. The
    // cut moves it by half a unit at most, so with a whole unit to spare
    // nothing is missing either way, and no more than that is read.
    double shortage(double price, const Terms& terms, double fx, double fraction,
                    double equity) const {
        const double required = need(price, terms, fx, fraction);
        return (required + 1 <= equity ? required : terms.money(required)) - equity;
    }
};

template<class Basis>
BookMark weighted_mark(const Basis& basis, const Terms& terms, double fx, double price) {
    if (!basis.position) return {0, 0, basis.fees, 0};
    const double open = position_profit(basis.average, price, basis.signed_units,
                                        terms.point_value, fx);
    return {basis.position, open, basis.fees, std::abs(basis.signed_units)};
}

// What is settled and the open lots at this mark, added as the terms say.
double marked_equity(const BookMark& book, const decltype(Account::State::lots)& lots,
                     const Terms& terms, double fx, double price, double settled) {
    if (!terms.lot_by_lot()) return book.equity(settled);
    if (auto* work = order_action::TradeWork::active) work->lot_sums += lots.size();
    for (const auto& lot : lots)
        settled = Account::with_lot(settled, lot.price, price, along(lot.side(), lot.size), lot.charge,
                                    terms.point_value, fx);
    return settled;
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
                                         price, terms.point_value, rate, units, terms.arithmetic);
}

// A public quote includes the ceiling even without an order.
std::optional<double> quote_limit(const Terms& terms, double equity, double fraction, double fx,
                                  Steps held, Steps waiting, const Market& market) {
    if (!terms.oldest_first) return std::nullopt;
    // A call that trades at once has met its price already.
    return highest(equity, terms, terms.call_waits ? fraction : 0, fx, held - waiting, market);
}

std::optional<double> order_limit(const Terms& terms, double equity, double fraction, double fx,
                                  Steps held, Steps waiting, const Market& market) {
    if (!waiting) return std::nullopt;
    return quote_limit(terms, equity, fraction, fx, held, waiting, market);
}

// The opening fee of a cut has left the lot but is still paid. A call that is found here
// trades at `fill`.
template<class Limit>
Due assess(const BookMark& book, const Market& market, const SizeStep& grid, const Terms& terms,
           double fx, double price, double fill, Steps waiting, double marked, double paid,
           Limit limit, const Account::ObserveEquity& observe = {}) {
    // Between two lots of a fill it can be the lowest count, and std::abs() has no answer to that.
    const Steps held = along(book.position > 0 ? Side::Buy : Side::Sell, book.position);
    const double fraction = terms.maintenance(book.position);
    const double rate = terms.point_value * fx * fraction;
    // Even the cut of the last lot can leave a call waiting. A lot's
    // exit carries no ceiling; only a single FIFO order gets one.
    const auto ceiling = [&](double equity) -> std::optional<double> {
        return limit(terms, equity, fraction, fx, held, waiting, market);
    };
    if (!rate && !observe) return {waiting, ceiling(0)};

    // The last cut removes the open result before its gain or loss posts.
    // A flat book contributes zero units but still has an equity reading.
    const double equity = marked - paid;
    if (observe) observe(equity);
    if (!held || !rate) return {waiting, ceiling(0)};
    // Terms::required uses the same absolute quantity as the average above.
    double missing = book.shortage(price, terms, fx, fraction, equity);
    if (missing > 0.0 && price != 0) { // at 0 a unit needs no margin, so no sale restores money
        // A call cut to whole steps can leave a part of one uncovered. A rounded need could
        // make a whole step of that part, and another call. The need itself doesn't. The last
        // bits of the two sums could, so no more than those is no shortage. Four is an allowance
        // here, no bound: each of the need's five factors rounds, and each lot and close in the equity.
        double close = 0;
        if (!terms.call_whole_unit) {
            const double need = book.need(price, terms, fx, fraction);
            close = order_action::last_bits(std::max(std::abs(need), std::abs(equity)));
            missing = need - equity <= close ? 0.0 : need - equity;
        }
        const auto declared = terms.declared(book.position);
        double worth = price * terms.point_value * fx;
        double restore = 0;
        // Count the shortfall on the requested grid.
        const auto whole = [&](double money) {
            restore = terms.money(money * declared.unit / declared.number) / worth;
            return order_action::margin_steps(restore, grid, terms.call_multiple, terms.call_whole_unit);
        };
        double steps = whole(missing);
        const bool due = steps > 0; // neither the cost nor the last bits alone make a call
        // What the call costs is missing as well. A cost of each unit comes off what the unit
        // gives back, and where nothing is left of that, everything goes.
        if (terms.call_covers_cost && due) {
            const double fee = std::abs(commission(terms, fx, fill, 1));
            double lost = position_profit(fill, price, std::copysign(1.0, book.position),
                                          terms.point_value, fx);
            (terms.fee_kind == Terms::PerOrder ? missing : lost) += fee;
            worth = std::max(0.0, std::abs(worth) - lost * declared.unit / declared.number);
            // At a better price a step gives back more than the next look counts for it, so the
            // part of one that is cut off here can be a whole one there.
            close += std::max(0.0, -lost) * grid / terms.call_multiple;
            steps = whole(missing);
        }
        // A call that lies so close below its next step sells that one too. So the next look
        // finds no call in what this one leaves.
        if (due && !terms.call_whole_unit && whole(missing + close) > steps) ++steps;
        const auto count = order_action::steps_in(steps, grid.decimal(), market.step.decimal());
        constexpr Steps maximum = std::numeric_limits<Steps>::max();
        waiting = !std::isfinite(restore) || !count || *count > maximum
            ? maximum : static_cast<Steps>(*count);
        // Count at most what is held at this look, by the units that the money takes.
        waiting = std::min(waiting, terms.most_called(held, market.step));
        return {waiting, ceiling(equity), true, {}, equity, book.need(price, terms, fx, fraction)};
    }
    return {waiting, ceiling(equity)};
}

// The side of the order behind a posting.
Side order_side(const Booked& lot) { return lot.opened ? lot.side() : other_side(lot.side()); }

} // namespace

// A fee by units keeps their sign: an order of units below zero gets it back. It is rounded
// here, and so is a fee in percent. A fee per order counts as it is declared, and a lot that
// takes all of it has to round it.
order_action::CommissionBasis order_ticket(const Terms& terms, double rate, double price, double units) {
    auto ticket = order_action::commission_basis(commission(terms, rate, price, units), units, terms.arithmetic);
    ticket.rounded = terms.fee_kind != Terms::PerOrder;
    return ticket;
}

// A projection can borrow an already accumulated prefix. Only the suffix
// and the new opening (last) need to be read at their booked prices.
double booked_average(EntryValue entries, double units, std::size_t count,
        const std::function<std::pair<double, double>(std::size_t)>& read,
        double price, double opening, order_action::Arithmetic how) {
    for (std::size_t i = 0; i < count; ++i) {
        const auto [at, qty] = read(i);
        if (qty) entries.add(at, qty);
    }
    if (opening) entries.add(price, opening);
    return entries.average(units, how);
}

// The size counts on the lot's own side.
void Account::BookBasis::add(const Lot& lot) {
    entries.add(lot.price, along(lot.side(), lot.size));
    fees += lot.charge;
    paid += std::abs(lot.price * lot.size);
    charged += std::abs(lot.charge);
}

void Account::measure(Lot& lot) const {
    if (auto* work = order_action::TradeWork::active) ++work->lot_sizes;
    lot.size = lot.steps ? terms_.units(lot.units(), market_.step) : 0;
    lot.charge = terms_.lot_by_lot() ? lot.entry_fee(lot.size) : 0;
}

void Account::hold(Steps position) {
    basis_.position = position;
    basis_.signed_units = position ? terms_.units(position, market_.step) : 0.0;
}

const Account::BookBasis& Account::basis() const {
    if (added_up_) return basis_;
    if (auto* work = order_action::TradeWork::active) work->lot_sums += state_.lots.size();
    // A cut can change the first term. Subtracting it from the old sum
    // would not reproduce the surviving lots' left-to-right fold.
    BookBasis sums;
    sums.position = basis_.position;
    sums.signed_units = basis_.signed_units;
    for (const auto& lot : state_.lots) sums.add(lot);
    sums.average = sums.entries.average(sums.signed_units, terms_.arithmetic);
    basis_ = sums;
    added_up_ = true;
    return basis_;
}

// Added from the oldest lot on, as in the sums above.
double Account::open_fees() const {
    if (!terms_.lot_by_lot()) return state_.fees.value_or(0);
    if (added_up_) return basis_.fees;
    if (auto* work = order_action::TradeWork::active) work->lot_sums += state_.lots.size();
    double fees = 0;
    for (const auto& lot : state_.lots) fees += lot.charge;
    return fees;
}

void Account::restore(State state) {
    forget_equity();
    state_ = std::move(state);
    counted_rate_ = std::numeric_limits<double>::quiet_NaN();
    unread_ = 0;
    Steps position = 0;
    double fees = 0;
    for (auto& lot : state_.lots) {
        measure(lot);
        position = wrapped_sum(position, lot.steps);
        fees += lot.entry_fee(lot.size);
    }
    if (!terms_.lot_by_lot() && !state_.fees) state_.fees = fees;
    hold(position);
    added_up_ = false;
}

double Account::sum_at(double mark, double fx) const {
    order_action::count_work(&order_action::TradeWork::balances);
    // An account that adds lot by lot needs none of the sums.
    const auto book = terms_.lot_by_lot() ? BookMark{} : weighted_mark(basis(), terms_, fx, mark);
    return marked_equity(book, state_.lots, terms_, fx, mark, closed_equity());
}

double Account::sees(double price) const noexcept { return mark(price, market_); }

double Account::equity(double price) const {
    price = mark(price, market_);
    if (price == quote_.price && std::signbit(price) == std::signbit(quote_.price))
        return quote_.equity;
    quote_ = {price, sum_at(price, rate_)};
    return quote_.equity;
}

double Account::equity_at(double price, double fx) const {
    return fx == rate_ ? equity(price) : sum_at(mark(price, market_), fx);
}

// Each of the two sums rounds a few times for every lot, by at most 2^-53 of all that
// it adds. This is twice what they can lie apart.
double Account::doubt(double mark) const {
    if (!terms_.lot_by_lot()) return 0;
    const auto& sums = basis();
    const double value = (sums.paid + std::abs(mark * sums.signed_units))
        * std::abs(terms_.point_value * rate_);
    return 0x1p-51 * (state_.lots.size() + 10.0) * (std::abs(closed_equity()) + sums.charged + value);
}

Account::Range Account::equity_range(double price) const {
    price = mark(price, market_);
    const double middle = weighted_mark(basis(), terms_, rate_, price).equity(closed_equity());
    const double spread = doubt(price);
    return {middle - spread, middle + spread};
}

Account::Balance Account::balance(double price) const {
    const auto book = weighted_mark(basis(), terms_, rate_, mark(price, market_));
    return {closed_equity(), book.fees, book.open};
}

bool Account::values(const Machine::Prints& marks, Values& result) const {
    const auto& sums = basis();
    const double settled = closed_equity();
    const double fraction = terms_.maintenance(sums.position);
    const double rate = terms_.point_value * rate_ * fraction;
    // The way counts its marks in ticks, the account in the chart's units.
    const bool in_units = market_.unit > 0 && market_.unit < market_.tick;
    for (std::size_t i = 0; i < marks.size(); ++i) {
        const double price = in_units ? mark(marks[i], market_) : marks[i];
        const auto book = weighted_mark(sums, terms_, rate_, price);
        const double equity = book.equity(settled) - doubt(price);
        if (!std::isfinite(equity) || (book.position && rate
            && book.shortage(price, terms_, rate_, fraction, equity) > 0)) return false;
        result[i] = {price, {settled, book.fees, book.open}, equity};
    }
    return true;
}

// The need and the equity are straight lines over the price, so what both ends can spare is
// left on the way too. The need can be rounded to ten digits, and the sums lose some last bits:
// all of it together is less than a billionth of what meets here.
bool Account::spares(const Value& low, const Value& high) const {
    const double rate = terms_.point_value * rate_ * terms_.maintenance(basis_.position);
    if (!basis_.position || !rate) return true;
    const auto enough = [&](const Value& value) {
        const auto& [settled, fees, open] = value.balance;
        const double need = std::abs(basis_.signed_units * value.price * rate);
        return value.equity - need
            > 1e-9 * (need + std::abs(settled) + std::abs(fees) + std::abs(open));
    };
    return enough(low) && enough(high);
}

void Account::keep(const Value& value) {
    count(value.price);
    if (!terms_.lot_by_lot()) quote_ = {value.price, value.equity};
}

bool Account::counts_only() const {
    return state_.lots.empty() || (terms_.maintenance(1) == 0 && terms_.maintenance(-1) == 0
        && std::isfinite(terms_.point_value * rate_));
}

void Account::keep_margin(const Value& value) {
    take(value.price);
    if (!counts_only() && !terms_.lot_by_lot()) quote_ = {value.price, value.equity};
}

std::optional<double> Account::liquidation_price() const {
    const auto book = liquidation_basis(basis(), terms_, rate_, closed_equity());
    if (!book) return std::nullopt;

    // The unrounded quote uses the booked totals, scaling each by point value then rate.
    return solve_margin_level(book->equity - book->direction * book->cost * terms_.point_value * rate_,
                              book->units * terms_.point_value * rate_, book->slope);
}

std::optional<double> Account::liquidation_tick() const {
    const auto book = liquidation_basis(basis(), terms_, rate_, closed_equity());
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
    return funds - terms_.money(terms_.units(same, market_.step) * price * margin(terms_, rate_, direction));
}

double Account::price_ceiling(double funds, double fx, Side side, Steps net) const {
    const Steps direction = side == Side::Buy ? 1 : -1;
    return highest(funds, terms_, initial(terms_, net < 0 ? -direction : direction), fx, std::abs(net), market_);
}

Allowed Account::asked(const Asked& call) const {
    const Steps direction = call.side == Side::Buy ? 1 : -1;
    const Steps along = direction * call.held;
    const Steps same = std::max<Steps>(0, along);
    // No price can fund the requested steps, including any that would
    // close the other side, nor a position too large to count.
    // An entry can be cut; a plain order cannot.
    if (!trade_steps(call.units, same)) return {0, !call.entry};

    const double rate = margin(terms_, rate_, direction);

    const double here = mark(call.here, market_);
    const double funds = equity(here);
    // The side that would be left open can be shut, whatever the price. Units below zero, from
    // the limit on the position, open there all the same.
    const Steps left = difference(along, -call.units);
    if (call.units > 0 && left && terms_.shut(left < 0 ? -direction : direction, funds)) return {0, true};
    // With nonpositive funds a free side keeps the whole request, including a reversal.
    if (funds <= 0 && !rate) return {call.units};

    const auto cost = [&](Steps steps, double factor) {
        return terms_.money(terms_.units(steps, market_.step) * here * factor);
    };
    constexpr double endless = std::numeric_limits<double>::infinity();
    Steps units = call.units;
    std::optional<Steps> priced;
    double entry_cost = 0;
    std::optional<Unpaid> lost; // the units of its own that an entry has lost
    if (call.entry) {
        // What an entry opens counts with the other side closed, by itself or by an earlier
        // call. If it opens nothing on its side, all that it would leave held counts.
        const Steps closes = std::clamp<Steps>(units, 0, units - call.own);
        priced = units > closes ? same + (units - closes) : std::abs(left);
        entry_cost = cost(*priced, rate);
        if (entry_cost > funds) {
            units = closes;
            const double free = available_at_call(call.side, call.held, here, funds);
            if (call.own > 0) lost = beside_position(entry_cost - (funds - free), funds, free);
        }
    }
    if (!units) return {0, false, endless, lost};

    // The higher rate prices the cost. The side left open sets the ceiling.
    const Steps net = difference(along, -units);
    const double staying = net < 0 ? margin(terms_, rate_, -direction) : rate;
    const double dearer = std::max(rate, staying);
    // The mark and grid belong to this quote. A cut can change the count,
    // and a partial cover can leave the dearer side open.
    const Steps required = std::abs(net);
    const double net_cost = priced == required && rate == dearer ? entry_cost : cost(required, dearer);
    // How many of the units left open are new there? Units below zero can add to the other side.
    const Side open_side = net < 0 ? other_side(call.side) : call.side;
    const Steps added = required - std::max<Steps>(0, net < 0 ? -along : along);
    const auto bought = [&](double money, double price, Steps steps) {
        return call.bought && added > 0 && buys(money, open_side, price, steps);
    };
    // The free money pays for the new ones. Without any it's a cut, and the whole equity has
    // to carry what is left.
    const double free = added > 0 ? available_at_call(open_side, call.held, here, funds) : funds;
    const auto refused = [&](double needed) {
        return Allowed{0, true, endless, lost ? *lost : beside_position(needed, funds, free)};
    };
    if (net_cost > funds && !bought(funds, here, required)) return refused(net_cost - (funds - free));

    const Steps paid = added > 0 ? added : required;
    const double ceiling = price_ceiling(free, rate_, open_side, paid);
    // Quote the limit where the stop can first arm it. Only the limit trades.
    double at = here;
    Price quote = call.price;
    if (quote.kind == Price::StopLimit) {
        if (!quote.reached(call.side, here, market_.tick)) at = quote.level;
        quote = {Price::Limit, call.price.limit};
    }
    const double start = quote.reached(call.side, at, market_.tick) ? at : quote.level;
    const bool limit = quote.kind == Price::Limit;
    const double price = mark(market_.fill_price(start, call.side, limit, quote.level), market_);
    // The ceiling is already rounded. Compare the actual tick price (derived for the tie).
    if (!(price > ceiling)) return {units, false, ceiling};
    // Without rounding the quotient can lie a last bit below a price that the money carries:
    // 16.47 is 3 times 5.49, and a third of it is 5.4899999999999993. The price here has its
    // answer already.
    const bool carried = terms_.lot_by_lot()
        && (price == here || bought(free, price, paid)
            || terms_.units(paid, market_.step) * price * staying <= free);
    if (carried) return {units, false, price};
    return refused(terms_.money(terms_.units(paid, market_.step) * price * staying));
}

void Account::count_percent(Lot& lot, double price, double value) const {
    // Both amounts use this look's rate. Spread the booked fee over the
    // original units so selling part of the lot cannot change the quotient.
    // The cost keeps its sign: on a negative one a loss is a rise.
    double percent;
    if (terms_.arithmetic == order_action::Arithmetic::TenDigits) {
        // Every look comes by here, so the count of these units is not worked out anew, and
        // nothing is divided for a lot of just as many.
        const double fee = lot.fee.amount == 0 || lot.fee.count == terms_.extreme_count
            ? lot.fee.amount : lot.fee.share_for_count(terms_.extreme_count);
        percent = order_action::trade_return_percent(lot.price, price, terms_.extreme_units,
                                                     lot.side() == Side::Buy, fee, 0, terms_.point_value, rate_, 0);
    } else {
        const double units = lot.fee.count / order_action::scaled_quantity_count(1);
        const double fee = units ? lot.fee.amount / units : 0;
        const double cost = lot.price * terms_.point_value * rate_ + fee;
        if (cost == 0) return;
        percent = (value - fee) / cost * 100;
    }
    lot.run_up_percent = std::max(lot.run_up_percent, percent);
    lot.drawdown_percent = std::max(lot.drawdown_percent, -percent);
}

void Account::count(Lot& lot, double price) {
    if (auto* work = order_action::TradeWork::active) ++work->lot_looks;
    const double move = along(lot.side(), price - lot.price);
    const double value = move * terms_.point_value * rate_;
    lot.best = std::max(lot.best, value);
    lot.worst = std::min(lot.worst, value);
    count_percent(lot, price, value);
    see(price);
    // Where nobody reads, the mark stays at the first lot.
    if (unread_) unread_ = std::min(unread_, static_cast<std::size_t>(&lot - state_.lots.data()));
}

// The best price is the position's and not a lot's: it stays when the oldest lot goes.
void Account::see(double price) noexcept {
    if (state_.lots.empty()) return;
    double& best = state_.best_price;
    const bool better = state_.lots.front().side() == Side::Buy ? price > best : price < best;
    if (better || std::isnan(best)) best = price;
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
    take(price);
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

// Closes these cuts in their order. Of the lots before a cut some may have left already.
template<class Lots, class Close>
static void close_cuts(const Cuts& cuts, Lots& lots, const Close& close) {
    std::size_t gone = 0;
    for (const auto& cut : cuts) {
        const auto taken = [&](const Account::Lot& item) { return item.number == cut.lot; };
        auto held = lots.begin() + std::min(cut.index - std::min(cut.index, gone), lots.size());
        if (held == lots.end() || !taken(*held)) held = std::find_if(lots.begin(), lots.end(), taken);
        assert(held != lots.end());
        const auto before = lots.size();
        close(held, cut.steps);
        gone += before - lots.size();
    }
}

Due Account::booked(const Booked& lot, Steps waiting, const ObserveEquity& observe,
                    const ObserveLot& after_lot, const ObserveCut& settle, const Cuts* named) {
    if (!terms_.oldest_first) return book_cuts(lot, waiting, observe, after_lot, settle);
    return book_lots<Closed>(lot, waiting, market_.step, observe, after_lot, settle,
                             [&](const auto& close, const auto& open) {
        // The oldest lot goes first here, so this list can end other lots than
        // the machine. The first posting of a fill brings the whole order. What
        // it has left opens a lot: with the posting of the opening, if one follows.
        auto& lots = state_.lots;
        const Side side = order_side(lot);
        const bool first = !left_;
        Steps left = first ? wrapped_sum(lot.units(), lot.rest) : *std::exchange(left_, std::nullopt);
        const auto take = [&](auto held, Steps units) {
            close(held, units);
            left = wrapped_difference(left, units);
        };
        if (named) {
            if (first) close_cuts(*named, lots, take);
        } else {
            while (left && !lots.empty() && lots.front().side() != side)
                take(lots.begin(), std::min(left, lots.front().units()));
        }
        if (lot.rest) left_ = left;
        else if (left) open(left);
    });
}

Due Account::book_cuts(const Booked& lot, Steps waiting, const ObserveEquity& observe,
                       const ObserveLot& after_lot, const ObserveCut& settle) {
    return AccountTurn::book_cuts(*this, lot, waiting, market_.step, observe, after_lot, settle);
}

namespace {
// An opening is one lot. Of the cuts the preferred lots come first, then the others,
// each in lot order.
template<class Lots>
auto named_lots(const Booked& lot, Lots& lots) {
    return [&lot, &lots](const auto& close, const auto& open) {
        if (lot.opened) return open(lot.units());
        close_cuts(lot.taken, lots, close);
    };
}

// Adds what a cut has posted to the rows, if there are any. Where each lot holds its fee, a
// row also says what all lots still hold behind its cut. Each of these sums starts at the
// oldest lot, because the order of an addition decides its last bit, so none follows from the
// one before it. In a fill of many cuts eight of them share a walk over the lots.
class PostedRows {
    using Lots = decltype(Account::State::lots);
    static constexpr std::size_t together = 8;
    CutRows<Account::Posted>* rows_;
    const storage::Shared& pool_;
    const Lots& lots_;
    std::array<Account::Posted, together> cuts_; // as many as size_ says, without their sums
    std::array<std::size_t, together> places_;
    std::array<double, together> before_; // what the lot of a cut held until then
    std::size_t size_ = 0;
    std::size_t first_ = 0; // the lots in front of this one hold nothing

    [[gnu::noinline]] void walk();
public:
    PostedRows(CutRows<Account::Posted>* rows, const storage::Shared& pool, const Lots& lots)
        : rows_(rows), pool_(pool), lots_(lots) {}
    explicit operator bool() const { return rows_; }
    void operator()(double entry, double entry_fee, double exit_fee, double profit, double booked,
                    double open_fees) {
        rows_->emplace_back(pool_, entry, entry_fee, exit_fee, profit, booked, open_fees);
    }
    void wait(const Account::Posted& cut, std::size_t place, double before) {
        cuts_[size_] = cut;
        places_[size_] = place;
        before_[size_] = before;
        if (++size_ == together) walk();
    }
    // Behind the last cut, while every lot still has its place.
    void add_up() {
        if (size_) walk();
    }
};

void PostedRows::walk() {
    std::array<double, together> sums{};
    const auto add = [&](std::size_t from, std::size_t to) {
        for (; from < to; ++from)
            for (double& sum : sums) sum += lots_[from].charge;
    };
    const auto [low, high] = std::minmax_element(places_.begin(), places_.begin() + size_);
    while (first_ < *low && lots_[first_].charge == 0) ++first_;
    if (auto* work = order_action::TradeWork::active) work->lot_sums += lots_.size() - first_;
    add(first_, *low);
    for (std::size_t i = *low; i <= *high; ++i) {
        // Behind the last of these cuts a lot holds what it does now, before its own more.
        double held = lots_[i].charge;
        for (std::size_t cut = size_; cut--;) {
            sums[cut] += held;
            if (places_[cut] == i) held = before_[cut];
        }
    }
    add(*high + 1, lots_.size());
    for (std::size_t cut = 0; cut < size_; ++cut) {
        cuts_[cut].open_fees = sums[cut];
        rows_->push_back(cuts_[cut], pool_);
    }
    size_ = 0;
}
} // namespace

Due AccountTurn::book_cuts(Account& account, const Booked& lot, Steps waiting, const SizeStep& grid,
                           const Account::ObserveEquity& observe, const Account::ObserveLot& after_lot,
                           const Account::ObserveCut& settle) {
    return account.book_lots<Account::Closed>(lot, waiting, grid, observe, after_lot, settle,
                                              named_lots(lot, account.state_.lots));
}

Due AccountTurn::post(Account& account, const Booked& lot, Steps waiting, const SizeStep& grid,
                      CutRows<Account::Posted>* rows, const storage::Shared& pool,
                      const Account::ObserveEquity& observe) {
    PostedRows posted(rows, pool, account.state_.lots);
    return account.book_lots<Account::Posted>(lot, waiting, grid, observe, {}, posted,
                                              named_lots(lot, account.state_.lots));
}

// Where the oldest lot goes first the account's list can hold other lots than the machine.
bool AccountTurn::can_count_in(const Account& account, const SizeStep& unit) {
    const auto& now = account.market_.step;
    const auto& lots = account.state_.lots;
    return std::all_of(lots.begin(), lots.end(), [&](const Account::Lot& lot) {
        return recount(recount(lot.steps, now, unit), unit, now) == lot.steps;
    });
}

void AccountTurn::count_in(Machine& machine, Account& account, const SizeStep& unit) {
    const auto now = account.market_.step;
    machine.count_in(unit);
    account.market_.step = unit;
    account.fee_answer_ = {}; // its question names no step
    for (auto& lot : account.state_.lots) {
        lot.steps = recount(lot.steps, now, unit);
        account.measure(lot);
    }
    account.hold(recount(account.basis_.position, now, unit));
    account.added_up_ = false;
    account.forget_equity();
}

// Margin sees earlier trades, and of this lot the opening fee that it has paid.
template<class Book>
void Account::look_after_lot(Book& book, Due& due, double price, double paid, const SizeStep& grid,
                             const ObserveEquity& observe) {
    book = weighted_mark(basis(), terms_, rate_, price);
    auto next = assess(book, market_, grid, terms_, rate_, price, price, due.steps,
                       marked_equity(book, state_.lots, terms_, rate_, price, closed_equity()), paid,
                       quote_limit, observe);
    // Every look sets the money of a call that has no order yet. One that
    // finds nothing missing keeps the call's size.
    next.keep(due);
    due = next;
    forget_equity();
}

// Row is what `settle` gets of a cut. With Posted rows the caller follows the best and
// worst result of each lot, and an empty lot stands until every cut of the fill has posted.
template<class Row, class Settle, class Spend>
Due Account::book_lots(const Booked& lot, Steps waiting, const SizeStep& grid,
                       const ObserveEquity& observe, const ObserveLot& after_lot, Settle& settle,
                       Spend spend) {
    constexpr bool posted = std::is_same_v<Row, Posted>;
    // The fill already sets the price for both books. Only new marks go on the tick.
    // A new rate at the last price is no look of its own.
    const double price = lot.price;
    if (price != state_.last) {
        if constexpr (posted) take(price);
        else count(price);
    }
    const auto& step = market_.step;
    const double whole = terms_.units(lot.whole, step);
    const auto ticket = fee_for(price, lot.whole, rate_);
    const auto units_for = [&](Steps count) {
        return count == lot.whole ? whole : terms_.units(count, step);
    };
    auto& lots = state_.lots;
    const bool by_lot = terms_.lot_by_lot(), looks = terms_.looks_after_each_lot;
    // Most orders are one lot. A fee of zero is each lot's own.
    const auto takes_all = [&](double size) { return size == ticket.whole_size || ticket.amount == 0; };
    std::optional<order_action::OrderFee> shares; // of any other order, without rounding
    Steps unshared = 0;
    const auto next_share = [&](Steps units, double size) {
        if (!shares) {
            unshared = lot.whole;
            shares.emplace(order_action::order_fee(
                ticket, false, static_cast<CommissionType>(terms_.fee_kind), terms_.fee, price,
                terms_.point_value, rate_, lot.taken.empty() ? whole : units_for(lot.rest), lot.taken.size(),
                [&](std::size_t cut) { return units_for(lot.taken[cut].steps); }));
        }
        unshared = wrapped_difference(unshared, units);
        const double share = shares->share(size, !unshared);
        fee_left_ = shares->left;
        return share;
    };
    BookMark book{};
    Due due{waiting};
    bool adds = false; // this fill opens a lot
    const auto open = [&](Steps units) {
        const double size = units_for(units);
        adds = true;
        forget_equity();
        auto& added = lots.emplace_back();
        added.number = lot.opened ? lot.lot : lot.place;
        added.steps = along(order_side(lot), units);
        added.price = price;
        added.below = units < 0;
        added.size = size;
        hold(wrapped_sum(basis_.position, added.steps));
        // Sums that stand go on with the last lot.
        if (added_up_) {
            basis_.add(added);
            basis_.average = basis_.entries.average(basis_.signed_units, terms_.arithmetic);
        }
        if (looks) look_after_lot(book, due, price, 0, grid, observe);
        added.fee = !by_lot || takes_all(size) ? ticket.portion(size) : order_action::CommissionBasis::booked(
            fee_left_, size, order_action::scaled_quantity_count(size), terms_.arithmetic);
        // Margin saw the new lot before its fee. It is last in the same sum.
        const double fee = added.entry_fee(size);
        if (by_lot) added.charge = fee;
        else state_.fees = state_.fees.value_or(0) + fee;
        if (added_up_) {
            basis_.fees += added.charge;
            basis_.charged += std::abs(added.charge);
        }
        if (looks && after_lot) after_lot({{closed_equity(), book.fees + added.charge, book.open}, fee == 0});
    };
    // The first empty lot that still stands, and the place behind the last one.
    std::size_t spent = lots.size(), behind = 0;
    const auto close = [&](auto held, Steps units) {
        const Side side = held->side();
        const double size = units_for(units), charged = held->charge;
        const Steps after = wrapped_difference(held->units(), units);
        const auto place = static_cast<std::size_t>(held - lots.begin());
        const auto entry = held->fee.portion(size);
        const double share = entry.amount;
        // A cut changes the units of its lot and what they bear of the fee, and no more.
        held->steps = along(side, after);
        held->below = lies_below(side, held->steps);
        if (by_lot && after) held->fee = held->fee.behind_cut(share, terms_.units(after, step));
        measure(*held);
        hold(wrapped_difference(basis_.position, along(side, units)));
        added_up_ = false;
        // Where the losses hold the fees, the trade's share leaves them with its result.
        const double left = by_lot ? 0 : state_.fees.value_or(0) - share;
        // Without a tick both prices count as they are.
        const double profit = position_profit(internal::accounting_price(held->price, market_.tick, market_.unit),
                                              internal::accounting_price(price, market_.tick, market_.unit),
                                              along(side, size), terms_.point_value, rate_);
        const double exit_fee = !by_lot ? order_action::commission_share(ticket, size)
            : takes_all(size) ? ticket.amount : next_share(units, size);
        const double net = order_action::after_fees(profit, share, exit_fee, terms_.arithmetic);
        if constexpr (posted) {
            if (!after) {
                spent = std::min(spent, place);
                behind = std::max(behind, place + 1);
            }
            unread_ = std::min(unread_, place);
            if (settle) {
                if (by_lot && lot.taken.size() > 2)
                    settle.wait({held->price, share, exit_fee, net, net, 0}, place, charged);
                else settle(held->price, share, exit_fee, net, net, by_lot ? open_fees() : left);
            }
        } else {
            const double each = terms_.extreme_units, times = terms_.extreme_times(size);
            const double each_fee = entry.count == terms_.extreme_count
                ? share : (by_lot ? entry : held->fee).share_for_count(terms_.extreme_count);
            // The slice ends at this fill. Only its opening fee counts in the
            // money extrema. The rest of the lot keeps both pairs of extrema.
            if (auto* work = order_action::TradeWork::active) ++work->extremes;
            Closed cut{held->number, along(side, units), held->price, price, share, exit_fee, net,
                       held->run_up(times, each, each_fee), held->drawdown(times, each, each_fee),
                       held->run_up_percent, held->drawdown_percent, side, net};
            forget_equity();
            if (after) unread_ = std::min(unread_, place);
            else {
                lots.erase(held);
                unread_ -= place < unread_;
            }
            cut.open_fees = by_lot ? basis().fees : left;
            settle(cut);
        }
        if (looks) look_after_lot(book, due, price, by_lot ? share : 0, grid, observe);
        book_result(net);
        if (by_lot) state_.fees.reset();
        else state_.fees = left;
        // Posting the slice changes settled equity, not the surviving lots.
        if (looks && after_lot) after_lot({{closed_equity(), book.fees, book.open}, false});
    };
    spend(close, open);
    if constexpr (posted) settle.add_up();
    if (spent < behind) {
        auto from = lots.begin() + spent;
        const auto to = lots.begin() + behind;
        // Mostly one lot ends, and that is the one between the two places.
        if (behind - spent > 1) from = std::remove_if(from, to, [](const Lot& item) { return !item.steps; });
        lots.erase(from, to);
    }
    // The fill that opens the position is the first price it sees. Only now are the lots
    // gone that this fill has closed.
    if (lots.empty()) state_.best_price = std::numeric_limits<double>::quiet_NaN();
    else if (adds && lots.size() == 1) state_.best_price = price;
    return due;
}

Due Account::look(double price, Steps waiting) {
    return look_with_balance(price, waiting).due;
}

void Account::pass(double price) { take(mark(price, market_)); }

namespace {
template<class Basis, class Limit>
Account::LookResult marked_balance(const Account::State& state, const Basis& basis,
                                   const Market& market, const SizeStep& grid,
                                   const Terms& terms, double rate, double price, double fill,
                                   std::optional<Steps> waiting, double closed, Limit limit) {
    const auto book = weighted_mark(basis, terms, rate, price);
    const double equity = marked_equity(book, state.lots, terms, rate, price, closed);
    return {!waiting || state.lots.empty() ? Due{} : assess(book, market, grid, terms, rate, price, fill,
                                                          *waiting, equity, 0, limit),
            {closed, book.fees, book.open}, equity};
}
} // namespace

Account::LookResult Account::look_with_balance(double price, Steps waiting) {
    price = mark(price, market_);
    count(price);
    auto result = marked_balance(state_, basis(), market_, market_.step, terms_, rate_, price, price,
                                 waiting, closed_equity(), quote_limit);
    quote_ = {price, result.equity};
    return result;
}

Account::LookResult AccountTurn::balance(Account& account, double price, std::optional<Steps> waiting) {
    price = mark(price, account.market_);
    account.count(price);
    return balance(account, price, price, waiting, account.market_.step);
}

// The account has taken this price already.
Account::LookResult AccountTurn::balance(Account& account, double price, double fill,
                                         std::optional<Steps> waiting, const SizeStep& grid) {
    auto result = marked_balance(account.state_, account.basis(), account.market_, grid, account.terms_,
                                 account.rate_, price, fill, waiting, account.closed_equity(), order_limit);
    account.quote_ = {price, result.equity};
    return result;
}

bool AccountTurn::passes(const Machine& machine, Account& account, double price) {
    if (machine.may_have_margin() || !account.counts_only()) return false;
    account.take(mark(price, account.market_));
    return true;
}

Account::LookResult AccountTurn::margin(Account& account, double price, double fill, Steps waiting,
                                        const SizeStep& grid) {
    // The native link reads equity only when a call is sent, and the engine
    // follows the excursions. Record the last tick even when flat.
    price = mark(price, account.market_);
    account.take(price);
    if (account.counts_only()) {
        if (account.state_.lots.empty()) return {};
        return {{waiting, order_limit(account.terms_, 0, 0, 1, 0, waiting, account.market_)}, {}, 0};
    }
    // The least that the equity can be may tell that nothing is missing. Where it
    // can't, every lot is added.
    const auto& terms = account.terms_;
    if (terms.lot_by_lot() && !waiting) {
        const double rate = account.rate_;
        const auto book = weighted_mark(account.basis(), terms, rate, price);
        if (book.shortage(price, terms, rate, terms.maintenance(book.position),
                          account.equity_range(price).least) <= 0)
            return {{0, std::nullopt}, {}, 0};
    }
    return balance(account, price, fill, waiting, grid);
}

std::optional<double> Limits::Loss::reached(double from, double left) const {
    const double lost = from - left;
    if (sum && from > sum_above && lost >= *sum) return sum;
    if (!percent || lost < share(from)) return {};
    return share(from);
}

double Limits::Loss::room(double from, double left) const {
    double most = std::numeric_limits<double>::infinity();
    if (sum && from > sum_above) most = *sum;
    if (percent) most = std::min(most, share(from));
    return most - (from - left);
}

Deal::Refusal Limits::refuses(Side side, Steps opening, Steps held, std::size_t lots,
                              const SizeStep& unit) const {
    if (!opening) return Deal::None;
    if (auto* work = order_action::TradeWork::active) ++work->limits;
    if (stopped() && !terms_.left_to_calls) return Deal::Stopped;
    if (!(side == Side::Buy ? terms_.buys : terms_.sells)) return Deal::Direction;
    if (terms_.units) {
        // The cap in the book's present steps. One beyond every count never binds.
        const Steps most = counted_size(*terms_.units, unit).steps.value_or(std::numeric_limits<Steps>::max());
        if (opening > most - held) return Deal::Units;
    }
    if (terms_.lots && lots >= *terms_.lots) return Deal::Lots;
    return Deal::None;
}

Deal::Refusal Limits::refuses(const Machine& book, Steps change) const {
    const Side side = change < 0 ? Side::Sell : Side::Buy;
    const Steps own = along(side, book.held());
    // It opens what the other side leaves of it, and a turned book holds no lot of its side.
    const Steps opening = std::abs(change) + std::min<Steps>(0, own);
    return refuses(side, std::max<Steps>(0, opening), std::max<Steps>(0, own),
                   own < 0 ? 0 : book.lots().size(), book.quantity_step());
}

void Limits::start_day(std::int64_t day, double left, std::int64_t until) {
    until_ = until;
    if (state_.day == day) return;
    // Every day that ends counts, also behind a limit already reached. What there is before the
    // first day is what that one is measured from. A count that binds the calls stands still.
    const bool stands = terms_.left_to_calls && full(Kind::LossDays);
    if (!stands && (!state_.day || terms_.days_end_with_open_lots || std::isfinite(left)))
        state_.losses.end_day(left);
    begin_day(day);
}

void Limits::begin_day(std::int64_t day) {
    state_.day = day;
    state_.day_open.reset();
    state_.fills = 0;
}

double Limits::day_end(const Account& account, double last) const {
    // While nothing is held, no price counts, and before the first bar there is none.
    if (terms_.days_end_with_open_lots) return account.equity(account.held() ? last : 0);
    return account.state().gain - account.state().loss;
}

void Limits::note(Kind kind, double equity) {
    if (!looks_for(kind, stopped())) return;
    if (const auto found = asks(kind, equity)) due_.push_back(*found);
}

void Limits::closed(double equity) {
    if (terms_.drawdown_at != Moment::Close) return;
    raise_peak(equity);
    note(Kind::Drawdown, equity);
}

void Limits::filled(double equity) {
    const bool counting = !full(Kind::DayFills);
    if (state_.fills < std::numeric_limits<std::uint64_t>::max()) ++state_.fills;
    mark(equity);
    // Where a stop binds the calls alone, a margin call in the round of this fill still trades. So
    // the count has its place among the others here, and next() stops the day.
    if (terms_.left_to_calls && counting && full(Kind::DayFills))
        due_.push_back(*reached(Kind::DayFills, equity));
}

void Limits::between_lots(double equity) {
    if (terms_.day_loss_at == Moment::Price) note(Kind::DayLoss, equity);
}

void Limits::at_price(double equity, bool moved) {
    if (terms_.day_loss_at != Moment::Price) return;
    // The first look of a day says what its loss is measured from, and it asks at once.
    const bool first = !state_.day_open;
    open_day(equity);
    if (first || moved) note(Kind::DayLoss, equity);
}

void Limits::open_day(double equity) {
    if (state_.day && !state_.day_open) state_.day_open = equity;
}

void Limits::raise_peak(double equity) {
    if (!state_.peak || equity > *state_.peak) state_.peak = equity;
}

// The first equity of a day is what the day opened with, the highest of the run its peak. The
// run's first look or fill gives the first one, whenever the drawdown is asked.
void Limits::mark(double equity) {
    if (!std::isfinite(equity)) return;
    if (at_points(Kind::DayLoss)) open_day(equity);
    if (at_points(Kind::Drawdown) || !state_.peak) raise_peak(equity);
}

std::optional<Limits::Reached> Limits::reached(Kind kind, double equity) const {
    const std::int64_t day = state_.day.value_or(0);
    const auto lost = [&](const std::optional<Loss>& most, const std::optional<double>& from)
            -> std::optional<Reached> {
        if (!most || !from) return {};
        const auto limit = most->reached(*from, equity);
        if (!limit) return {};
        return Reached{kind, *limit, *from - equity, day};
    };
    switch (kind) {
    case Kind::Drawdown: return lost(terms_.drawdown, state_.peak);
    case Kind::DayLoss: return lost(terms_.day_loss, state_.day_open);
    case Kind::LossDays:
        if (!full(kind)) return {};
        return Reached{kind, *terms_.loss_days, static_cast<double>(state_.losses.count()), day};
    case Kind::DayFills:
        if (!full(kind)) return {};
        return Reached{kind, static_cast<double>(*terms_.day_fills), static_cast<double>(state_.fills), day};
    }
    return {};
}

std::optional<Limits::Reached> Limits::asks(Kind kind, double equity) {
    if (stopped(kind)) return {};
    const auto found = reached(kind, equity);
    if (found) state_.stops[static_cast<std::size_t>(kind)] = found->day;
    return found;
}

std::optional<Limits::Reached> Limits::next() {
    if (due_.empty()) return {};
    const auto first = due_.front();
    due_.erase(due_.begin());
    if (first.kind == Kind::DayFills && state_.day == first.day)
        state_.stops[static_cast<std::size_t>(first.kind)] = first.day;
    return first;
}

std::optional<Limits::Reached> Limits::look(double equity, bool tells) {
    if (tells && !due_.empty()) return next();
    if (!std::isfinite(equity)) return {};
    mark(equity);
    const auto stop = stopped();
    for (const auto kind : {Kind::Drawdown, Kind::DayLoss, Kind::LossDays, Kind::DayFills}) {
        if (!at_points(kind) || !looks_for(kind, stop)) continue;
        if (const auto found = asks(kind, equity)) return found;
    }
    return {};
}

bool Limits::idle(double least, double most) const {
    if (!due_.empty()) return false;
    // The first look of the run and of a day has its equity to count.
    if (!state_.peak || (at_points(Kind::Drawdown) && !(most <= *state_.peak))
        || (at_points(Kind::DayLoss) && state_.day && !state_.day_open)) return false;
    const auto stop = stopped();
    for (const auto kind : {Kind::Drawdown, Kind::DayLoss, Kind::LossDays, Kind::DayFills})
        if (at_points(kind) && looks_for(kind, stop) && reached(kind, least)) return false;
    return true;
}

// A quotient that misses a whole count of steps by its last bits alone is that
// count. Any other is cut down to whole steps.
std::optional<double> Budget::units(double unit_price, double equity, double* asked) const {
    if (of_equity && !std::isfinite(equity))
        engine_command_value_invalid_or_count("sizing.basis", EngineValueStage::sizing,
                                              EngineValueReason::nonfinite);
    const double money = of_equity ? order_action::rounded_by(equity * amount, step.arithmetic()) : amount;
    const double cash = money / (1.0 + fee_percent / 100.0);
    if (!std::isfinite(cash) || !std::isfinite(unit_price)) {
        engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                              EngineValueReason::nonfinite);
        return {};
    }
    if (!(cash > 0) || !(unit_price > 0)) return {};
    const double quantity = cash / unit_price;
    if (!std::isfinite(quantity)) {
        engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                              EngineValueReason::numeric_overflow);
        return {};
    }
    const double units = step ? counted_size(quantity, step).units : quantity;
    if (!(units > 0)) return {};
    if (asked) *asked = quantity;
    return units;
}

// The need and the equity are straight lines over the price, so the quiet prices lie
// between two edges. The question of the look itself is then put to both and to here.
PriceBand Account::call_band(double here) const {
    const double fraction = terms_.maintenance(basis_.position);
    if (!basis_.position || !fraction) return {};
    // Its edges are the same for every price between them.
    if (called_ && called_->holds(here)) return *called_;
    const auto& sums = basis();
    const double settled = closed_equity();
    const auto book = liquidation_basis(sums, terms_, rate_, settled);
    if (!book) return {here, here};

    // An edge is drawn in by two whole units of money and by 1e-9 of all the sums that meet
    // there. A rounded need moves by half a unit at most and by 5e-10 of itself, a plain one
    // not at all, and the other sums lose a few last bits for each lot.
    constexpr double least = 2, hair = 1e-9;
    const double money = terms_.point_value * rate_;
    const double exposure = book->units * money, cost = book->direction * book->cost * money;
    const double spare = book->equity - cost - least
        - hair * (std::abs(settled) + std::abs(sums.fees) + std::abs(cost));
    // The look sees the price on its tick. Beyond the widest price a sum may no longer be finite.
    constexpr double widest = 1e100;
    const double half = marks_on_tick() ? order_action::print_reach(market_.tick, market_.unit) : 0;
    PriceBand band{-widest, widest};
    // The value of the position and its need grow with the price, and the hair with them.
    for (const double grain : {-hair * (1 + fraction), hair * (1 + fraction)}) {
        const double slope = book->slope + grain;
        const double edge = spare / (exposure * slope);
        if (slope < 0) band.below = std::max(band.below, edge + half);
        else band.above = std::min(band.above, edge - half);
    }
    const double at = mark(here, market_);
    Values seen;
    if (!values({at, mark(band.below, market_), mark(band.above, market_), at}, seen)) return {here, here};
    called_ = band;
    return band;
}

void Account::work_out_fee(double price, Steps units, double fx) const {
    auto* const work = order_action::TradeWork::active;
    if (work) ++work->fees;
    // As many units as in the last answer have the same size, and it is counted already.
    double size = fee_answer_.fee.whole_size, count = fee_answer_.fee.count;
    if (units != fee_answer_.units || std::isnan(size)) {
        if (work) ++work->fee_sizes;
        size = terms_.units(units, market_.step);
        count = order_action::scaled_quantity_count(size);
    }
    const double amount = commission(terms_, fx, price, size);
    const auto how = terms_.arithmetic;
    // A lot that takes all of a rounded fee takes it as it is. Without rounding every fee is one.
    const bool whole = terms_.fee_kind != Terms::PerOrder || how == order_action::Arithmetic::Plain;
    using Basis = order_action::CommissionBasis;
    fee_answer_ = {price, fx, units, whole ? Basis::booked(amount, size, count, how)
                                           : Basis{amount, count, false, how}};
}

bool Account::affords(Side side, double price, Steps units) const {
    const Steps own = along(side, held()); // on the order's side
    // More than the book can count is refused for that, not for the money.
    if (own > 0 && !trade_steps(units, own)) return true;
    const double share = own + units > 0 ? terms_.initial(side) : 0;
    // At a price of zero or below an opening needs no money, whatever the account holds.
    if (!(share > 0) || price <= 0) return true;
    const double worth = terms_.units(own + units, market_.step) * price * terms_.point_value * rate_;
    const double fee = fee_for(price, units, rate_).amount;
    const double need = terms_.money(worth * share);
    // A bound answers first. Where it can't, every lot is added.
    const auto [least, most] = equity_range(price);
    if (need <= least - fee) return true;
    return !(need > most - fee) && need <= equity(price) - fee;
}

bool Account::shut(Side side, double price, Steps units) const {
    if (terms_.free_side_opens || units < 0) return false;
    const Steps left = difference(held(), -along(side, units)); // the position behind it
    return left && terms_.shut(left, equity(price));
}

std::optional<Unpaid> Account::unpaid(Deal::Refusal why, Side side, double price, Steps units,
                                      const std::optional<double>& highest) const {
    const bool too_high = why == Deal::TooHigh;
    if (!too_high && (why != Deal::Money || shut(side, price, units))) return {};
    // On the order's side: what was held, and what the order would have left.
    const Steps before = along(side, held()), behind = wrapped_sum(before, units);
    const Side open_side = behind < 0 ? other_side(side) : side;
    const Steps left = std::abs(behind), paid = std::max<Steps>(0, behind < 0 ? -before : before);
    const bool opens = left > paid;
    const auto cost = [&](double at, Steps steps) {
        return terms_.money(terms_.units(steps, market_.step) * at * terms_.point_value * rate_
                            * terms_.initial(open_side));
    };
    const Steps asked = opens ? left - paid : left;
    const double needed = cost(price, asked);
    if (too_high) return Unpaid{needed, highest ? nine_digits(cost(*highest, asked)) : 0};
    // The bounds of the equity lie a few last bits apart and need no walk over the lots.
    const auto [least, most] = equity_range(price);
    const double funds = least + (most - least) / 2 - fee_for(price, units, rate_).amount;
    return beside_position(needed, funds, opens ? funds - cost(price, paid) : funds);
}

bool Account::buys(Side side, double price, Steps units) const {
    return terms_.lot_by_lot()
        && buys(equity(price) - fee_for(price, units, rate_).amount, side, price, along(side, held()) + units);
}

bool Account::buys(double money, Side side, double price, Steps position) const {
    if (!terms_.lot_by_lot()) return false;
    const double unit = price * terms_.point_value * rate_;
    money /= terms_.initial(side);
    // A sum that is no number refuses this fill alone.
    if (!std::isfinite(unit) || !std::isfinite(money)) return false;
    const auto most = Budget{money, false, 0, market_.step}.units(unit, 0);
    return most && *most >= book_units(position, market_.step);
}

PriceBand Limits::band(const Account& account, double here) const {
    const auto stop = stopped();
    const auto stops = [&](Kind count) { return looks_for(count, stop) && full(count); };
    // The first look of the run and of a day has its equity to count, and one that
    // finds a full count has a stop to book.
    if (!due_.empty() || !state_.peak || (state_.day && !state_.day_open) || stops(Kind::LossDays)
        || stops(Kind::DayFills)) return {here, here};
    const auto asked = [&](Kind kind, const std::optional<Loss>& loss) {
        return loss && looks_for(kind, stop) ? &*loss : nullptr;
    };
    // No price asks a drawdown that waits for the next close.
    const auto* drawdown = at_points(Kind::Drawdown) ? asked(Kind::Drawdown, terms_.drawdown) : nullptr;
    return between(account, here, drawdown, asked(Kind::DayLoss, terms_.day_loss));
}

PriceBand Limits::between(const Account& account, double here, const Loss* drawdown,
                          const Loss* day_loss) const {
    const PriceBand none{here, here};
    const double now = account.equity_range(here).least, point = AccountTurn::point_worth(account);
    const double peak = state_.peak.value_or(now), base = state_.day_open.value_or(now);
    // What can be lost from here. A new highest equity leaves less of a drawdown, so
    // half of what is left of it goes to the way down and half to the way up.
    double down = std::numeric_limits<double>::infinity(), up = down;
    if (day_loss) down = day_loss->room(base, now);
    if (drawdown) {
        if (!(peak > 0 && peak >= now)) return none;
        const double half = drawdown->room(peak, now) / 2;
        down = std::min(down, half);
        up = peak - now + half;
    }
    // An edge comes in by a tick, since the account puts both prices on the nearest one,
    // and by a hair of 2^-40 of all the money up to it. All the roundings here and in a
    // look together stay below 2^-46 of that, or within the range of the equity.
    constexpr double hair = 0x1p-40;
    const auto [settled, fees, open] = account.balance(here);
    const double money = std::abs(settled) + std::abs(fees) + std::abs(open) + std::abs(point * here)
        + std::abs(peak) + std::abs(base);
    const auto points = [&](double sum) {
        return (sum * (1 - hair) - money * hair) / std::abs(point) - AccountTurn::tick(account);
    };
    const double lose = points(down), gain = points(up);
    const PriceBand edges = point < 0 ? PriceBand{here - gain, here + lose}
                                      : PriceBand{here - lose, here + gain};
    if (!std::isfinite(now) || !edges.holds(here)) return none;
    // The losses themselves decide at the lowest equity, beside the highest one as it
    // stands and as the best price would leave it. For a highest one in between they
    // allow no less than on the line from the one to the other. While nothing is held every price
    // leaves the same equity. Then no edge is a price to ask it at.
    const auto worth = [&](double edge) { return account.equity_range(point ? edge : here); };
    const double least = worth(point < 0 ? edges.above : edges.below).least;
    const double best = drawdown ? std::max(peak, worth(point < 0 ? edges.below : edges.above).most) : peak;
    if ((day_loss && day_loss->reached(base, least))
        || (drawdown && (drawdown->reached(peak, least) || drawdown->reached(best, least)))) return none;
    return edges;
}

} // namespace pineforge::order_machine
