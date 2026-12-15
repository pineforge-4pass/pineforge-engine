#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <cmath>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pineforge::QuantityIntent;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

Side opposite(Side side) { return side == Side::Buy ? Side::Sell : Side::Buy; }
Steps sign(Side side) { return side == Side::Buy ? 1 : -1; }

struct Trade {
    std::string key; // empty for a margin call
    Side side;
    Steps steps; // zero for a refusal
    double price;
};

void fills(const std::vector<Fill>& actual, std::initializer_list<Trade> expected) {
    CHECK(actual.size() == expected.size());
    auto it = actual.begin();
    for (const auto& want : expected) {
        CHECK(it->terms.key == want.key && it->margin == want.key.empty());
        CHECK(it->side == want.side && it->steps == want.steps);
        CHECK(it->refused == (want.steps == 0) && it->price == want.price);
        ++it;
    }
}

struct Desk final : Host {
    Account account;
    Machine m;
    Run run;
    std::vector<Fill> trades;

    explicit Desk(Terms terms, Market market = {1, 1})
        : account(market, terms), m(market, order_words::lot_rank, &account), run(m, {}, *this) {
        m.jump(100);
        m.start();
    }

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill& fill) override { trades.push_back(fill); }

    void hold(Side side, Steps units) {
        m.order({"held", "held"}, side, units, {Price::Limit, 100});
        fills(m.jump(100), {{"held", side, units, 100}});
        m.start();
    }
};

// Recorded on TradingView with other numbers: test the resulting position.
void equal_fits(Side side) {
    Desk d({300});
    auto& m = d.m;
    const auto other = opposite(side);
    m.entry({"first", "first"}, side, 1, 2);
    m.entry({"first", "first"}, side, 4, 2); // 400 > 300: zero ends the first order
    CHECK(m.orders().empty());
    m.start();
    m.entry({"full", "full"}, side, 3, 2);
    CHECK(m.orders().at(0).terms.highest == 300 / 3);
    fills(m.jump(100), {{"full", side, 3, 100}});
    m.start();
    m.entry({"more", "more"}, side, 1, 2); // (3 + 1) * 100 > 300
    m.order({"plain", "plain"}, other, 7); // (7 - 3) * 100 > 300
    CHECK(m.orders().empty());
    m.entry({"across", "across"}, other, 4, 2);
    CHECK(std::isinf(*m.orders().at(0).terms.highest));
    fills(m.jump(100), {{"across", other, 3, 100}}); // 7 - 4 closes all three
    CHECK(m.held() == 0);
}

// Recorded on TradingView with other numbers: the reducing order's rate is higher.
void reduction(Side side) {
    const bool buy = side == Side::Buy;
    Desk d({200, 1, buy ? 0.3 : 1, buy ? 1 : 0.3});
    d.hold(side, 4); // 4 * 100 * 0.3 = 120
    const auto cut = d.m.order({"small", "small"}, opposite(side), 1).at(0);
    CHECK(cut.what == Outcome::What::Refused && cut.why == Outcome::Why::Money);
    CHECK(d.m.orders().empty()); // 3 * 100 * 1 > 200
    d.m.order({"half", "half"}, opposite(side), 2);
    CHECK(d.m.orders().at(0).terms.highest > 100); // the price test still uses 0.3
    fills(d.m.jump(100), {{"half", opposite(side), 2, 100}});
    CHECK(d.m.held() == sign(side) * (4 - 2));
}

// Selling one leaves one long at 100. A free sale at a deficit has no ceiling.
void remaining_long() {
    const auto sale = [](double equity, double short_margin, double ceiling) {
        Desk d({100, 1, 0.5, short_margin, Terms::PerOrder, 100 - equity});
        d.hold(Side::Buy, 2);
        CHECK(d.account.equity(100) == equity);
        const auto cut = d.m.order({"sell", "sell"}, Side::Sell, 1).at(0);
        if (!ceiling) {
            CHECK(cut.what == Outcome::What::Refused && cut.why == Outcome::Why::Money);
            CHECK(d.m.orders().empty() && d.m.held() == 2);
            return;
        }
        CHECK(cut.what == Outcome::What::Placed);
        CHECK(d.m.orders().at(0).terms.highest == ceiling);
        fills(d.m.jump(100), {{"sell", Side::Sell, 1, 100}});
        CHECK(d.m.held() == 1);
    };
    sale(-10, 0, std::numeric_limits<double>::infinity());
    sale(100, 1, 200);
    sale(-100, 1, 0);
}

// The rule is recorded on TradingView; the prices here are our own.
void dearer_held_side(Side side) {
    const bool buy = side == Side::Buy;
    Desk d({400, 1, buy ? 1 : 0.5, buy ? 0.5 : 1, Terms::PerOrder, 124});
    d.hold(side, 4);
    CHECK(d.account.equity(100) == 276); // the opening fee has been paid
    // The quote fits under 276 / 3 = 92, but the three left need 300 here.
    const Price quote{buy ? Price::Stop : Price::Limit, 91};
    const auto cut = d.m.order({"cut", "cut"}, opposite(side), 1, quote).at(0);
    CHECK(cut.what == Outcome::What::Refused && cut.why == Outcome::Why::Money);
    CHECK(d.m.orders().empty());
}

// The rule is recorded on TradingView; the prices here are our own.
void cheaper_turn(Side side) {
    const bool buy = side == Side::Buy;
    Desk d({200, 1, buy ? 1 : 0.5, buy ? 0.5 : 1});
    d.hold(side, 2);
    d.m.order({"turn", "turn"}, opposite(side), 6);
    // Four on the new side need 200. The old side's rate would demand 400.
    CHECK(d.m.orders().at(0).terms.highest == 100);
    fills(d.m.jump(100), {{"turn", opposite(side), 6, 100}});
    CHECK(d.m.held() == sign(opposite(side)) * 4);
}

// Equity is 100 - 389.61 = -289.61 and the sell rate is zero.
// A includes the reversal at 200000 + 100000, then B asks for its own 100000.
void zero_cost_second_sell() {
    Desk d({100, 1, 0, 0, Terms::PerOrder, 389.61});
    auto& m = d.m;
    d.hold(Side::Buy, 200000);
    m.entry({"A", "A"}, Side::Sell, 100000, 7);
    const double equity = d.account.equity(100);
    if (m.held() != 200000 || m.projected() != -100000 || equity != 100 - 389.61)
        throw std::runtime_error("second sell NOT COMPARED: held " + std::to_string(m.held())
            + "/200000 book " + std::to_string(m.projected())
            + "/-100000 equity " + std::to_string(equity) + "/-289.61");

    const auto sell = m.entry({"B", "B"}, Side::Sell, 100000, 7).at(0);
    CHECK(sell.what == Outcome::What::Placed);
    const auto& b = m.orders().at(1);
    CHECK(b.terms.key == "B" && b.side == Side::Sell && b.steps == 100000);
    CHECK(b.terms.highest && std::isinf(*b.terms.highest));
    fills(m.jump(100), {{"A", Side::Sell, 200000 + 100000, 100}, {"B", Side::Sell, 100000, 100}});
}

// B leaves held - 1 filled longs despite A turning the book.
// Retest B's ceiling at the open even when the sell rate is zero.
void second_market_entry() {
    const auto turn = [](Terms terms, Steps held, double quote, double open,
                         double ceiling) {
        Desk d(terms, {1, 0.01});
        auto& m = d.m;
        m.jump(quote);
        m.start();
        m.entry({"held", "held"}, Side::Buy, held, 1);
        fills(m.jump(quote), {{"held", Side::Buy, held, quote}});
        m.start();
        CHECK(d.account.equity(quote) == terms.capital);
        m.entry({"A", "A"}, Side::Sell, 1, 2);
        m.entry({"B", "B"}, Side::Sell, 1, 2);
        CHECK(m.held() == held && m.projected() == -2 && m.orders().size() == 2);
        CHECK(m.orders()[1].steps == 1 && m.orders()[1].terms.highest == ceiling);
        const auto sold = m.jump(open);
        const Steps sold_b = open <= ceiling ? 1 : 0;
        fills(sold, {{"A", Side::Sell, held + 1, open}, {"B", Side::Sell, sold_b, open}});
        CHECK(sold[0].opened == 1 && sold[1].opened == sold_b && m.held() == -1 - sold_b);
    };
    // 1022286.14 / 50985 rounds to eight decimal places.
    const double limit = std::round(1022286.14 / (50986 - 1) * 1e8) / 1e8;
    turn({1022286.14, 1, 1, 0.5}, 50986, 2005 * 0.01, 2006 * 0.01, limit);
    turn({1022286.14, 1, 1, 0}, 50986, 2005 * 0.01, 2006 * 0.01, limit);
    // Round funds / rate to ten digits, then divide by 2990.
    const double budget = std::round(786226.68 / 0.999 * 1e4) / 1e4;
    turn({786226.68, 1, 0.999, 1}, 2991, 26282 * 0.01, 26488 * 0.01,
         std::round(budget / (2991 - 1) * 1e7) / 1e7);
    turn({786226.68, 1, 1, 1}, 2, 26282 * 0.01, 26488 * 0.01, 786226.68 / (2 - 1));
}

// Derived, not measured: the slipped price can refuse the entire request.
void slipped_price(Side side, Steps held) {
    Desk d({300}, {1, 1, 1});
    if (held) d.hold(opposite(side), held);
    d.m.entry({"new", "new"}, side, 3, 1);
    if (side == Side::Buy) {
        CHECK(d.m.orders().empty()); // 100 + 1 > 300 / 3
        fills(d.m.jump(100), {});
        CHECK(d.m.held() == -held);
    } else {
        fills(d.m.jump(100), {{"new", side, held + 3, 100 - 1}});
        CHECK(d.m.held() == -3);
    }
}

// Derived, not measured: a passed level quotes the close, a limit has no slip.
void quoted_levels() {
    const auto buy = Side::Buy, sell = Side::Sell;
    Desk d({204}, {1, 1, 2});
    d.m.order({"stop", "stop"}, buy, 2, {Price::Stop, 101}); // 101 + 2 > 204 / 2
    d.m.order({"limit", "limit"}, sell, 2, {Price::Limit, 103}); // 103 > 102
    CHECK(d.m.orders().empty());
    d.m.order({"stop", "stop"}, sell, 2, {Price::Stop, 99});
    fills(d.m.point(99), {{"stop", sell, 2, 99 - 2}});

    Desk passed({200}, {1, 1, 2});
    passed.m.order({"stop", "stop"}, buy, 2, {Price::Stop, 98}); // 100 + 2 > 100
    CHECK(passed.m.orders().empty());
    passed.m.order({"limit", "limit"}, buy, 2, {Price::Limit, 105});
    fills(passed.m.jump(100), {{"limit", buy, 2, 100}});

    Desk down({200}, {1, 1, 2});
    down.m.order({"stop", "stop"}, sell, 2, {Price::Stop, 105});
    fills(down.m.jump(100), {{"stop", sell, 2, 100 - 2}});

    Desk armed({200}, {1, 1, 2});
    armed.m.order({"both", "both"}, buy, 2, {Price::StopLimit, 104, 99});
    fills(armed.m.point(104), {});
    fills(armed.m.point(99), {{"both", buy, 2, 99}});
}

// Recorded on TradingView with other numbers: refusal preserves only like prices.
void older_order(Side side) {
    Desk d({200});
    d.m.order({"keep", "keep"}, side, 1, {Price::Limit, 100});
    d.m.order({"end", "end"}, side, 1, {Price::Stop, 100});
    for (const auto* key : {"keep", "end"})
        d.m.order({key, key}, side, 3, {Price::Limit, 100}); // 300 > 200
    fills(d.m.jump(100), {{"keep", side, 1, 100}});
}

// Only an entry has a cap, and one name holds one order.
void recall_after_limit(Side side) {
    using Broker = pineforge::order_machine::Machine;
    const Market grid{1, 1};
    const Instruction terms{"A", "A"};
    const auto waiting = [&](std::optional<std::size_t> cap) {
        Broker before(grid, order_words::lot_rank);
        before.place(before.quote(terms, side, 1, {Price::Limit}, cap));
        CHECK(before.orders().size() == 1);
        return before.state();
    };
    const auto plain = waiting({});
    const auto entry = waiting(1);

    // After the limit the account allows no steps.
    struct Limit final : Money {
        Allowed asked(const Asked& call) override { return Account({1, 1}, {}).asked(call, 0); }
        Due booked(const Booked&, Steps due) override { return {due}; }
        Due look(double, Steps due) override { return {due}; }
    } limit;
    Broker after(grid, order_words::lot_rank, &limit, [] { return Steps{0}; });
    const auto recall = [&](const State& saved, std::optional<std::size_t> cap) {
        after.restore(saved);
        const auto place = saved.orders.front().place;
        const auto next = after.quote(terms, side, 1, {}, cap, place);
        CHECK(next.order.steps == 0);
        after.amend(place, next);
    };

    // Only a plain order over a plain order leaves it waiting.
    recall(plain, 1);
    CHECK(after.orders().empty());
    recall(entry, {});
    CHECK(after.orders().empty());
    recall(plain, {});
    CHECK(after.orders().size() == 1);
    const auto& kept = after.orders().front();
    CHECK(kept.place == plain.orders.front().place && kept.steps == plain.orders.front().steps);
    CHECK(kept.price.kind == Price::Limit);
}

// Recorded on TradingView with other numbers: a gain in the same round
// cannot pay for a price above the ceiling fixed at the call.
void opening_price(Side side) {
    Desk d({300});
    d.hold(opposite(side), 1);
    d.m.entry({"new", "new"}, side, 3, 1);
    fills(d.m.jump(101), {{"new", side, 0, 101}});
    CHECK(d.m.held() == -sign(side) && d.m.orders().empty());

    Desk gain({300});
    const Steps held = side == Side::Buy ? 2 : 3;
    gain.hold(Side::Buy, held);
    gain.m.close({"close", "close"}, {}, QuantityIntent::all());
    // Buy: (300 - 200) / 1. Sell: 300 / (6 - 3). Both limits wait behind the close.
    const Steps units = side == Side::Buy ? 1 : 6;
    const double limit = side == Side::Buy ? 102 : 100;
    gain.m.order({"later", "later"}, side, units, {Price::Limit, limit});
    CHECK(gain.m.orders().at(1).terms.highest == 100);
    gain.run.open(101);
    fills(gain.trades, {{"close", Side::Sell, held, 101}, {"later", side, 0, 101}});
    CHECK(gain.account.equity(101) == 300 + held * (101 - 100));
    CHECK(gain.m.held() == 0);
}

// Derived, not measured: the price test counts ticks, and a fill trades on one.
void tick_price(Side side) {
    Desk d({200}, {1, 0.01});
    d.m.jump(100.004);
    d.m.entry({"two", "two"}, side, 2, 1);
    fills(d.m.jump(100.004), {{"two", side, 2, 100}});
    CHECK(d.account.state().lots.at(0).price == 100); // 10000 ticks
    CHECK(d.account.equity(100.004) == 200);
    CHECK(d.account.equity(100.006) == 200 + sign(side) * 2 * (10001 * 0.01 - 100));
}

// The first tick above 100 rounds to the ceiling. Eight ticks exceed it.
void rounded_ceiling() {
    constexpr double tick = 0x1p-27;
    Desk quote({100}, {1, tick}), gap({100}, {1, tick});
    quote.m.jump(100 + tick);
    quote.m.start();
    quote.m.order({"at", "at"}, Side::Buy, 1);
    CHECK(quote.m.orders().at(0).terms.highest == 100);
    fills(quote.m.jump(100 + tick), {{"at", Side::Buy, 1, 100 + tick}});

    gap.m.order({"over", "over"}, Side::Buy, 1);
    fills(gap.m.jump(100 + 8 * tick), {{"over", Side::Buy, 0, 100 + 8 * tick}});
}

// The saved ceiling applies at the opening. On the walk the limit
// fills first and the account checks the position at the next halt.
void inside_limit() {
    Desk move({200}), gap({200});
    for (auto* d : {&move, &gap})
        d->m.order({"limit", "limit"}, Side::Buy, 2, {Price::Limit, 102});
    gap.run.open(101); // 101 > 200 / 2
    fills(gap.trades, {{"limit", Side::Buy, 0, 101}});
    CHECK(gap.m.held() == 0);

    move.run.open(104);
    move.run.move(101);
    fills(move.trades, {{"limit", Side::Buy, 2, 102}});
    CHECK(move.m.orders().size() == 1 && move.m.orders()[0].margin && move.m.orders()[0].steps == 1);
    move.run.close(102);
    fills(move.trades, {{"limit", Side::Buy, 2, 102}, {"", Side::Sell, 1, 101}});
    CHECK(move.m.held() == 1);
}

const Order& waiting(const Machine& m) {
    CHECK(m.orders().size() == 1 && m.orders().front().margin);
    return m.orders().front();
}

// Recorded on TradingView with other numbers: form the price before
// applying point value. The two lots need 2400 against equity of 1800.
void margin_call_unit_value() {
    Desk d({1800, 3}, {1, 0.1});
    d.m.order({"first", "first"}, Side::Buy, 4);
    d.m.order({"next", "next"}, Side::Buy, 4);
    d.run.open(100);
    // 600 / ((1000 * 0.1) * 3) gives two steps. Multiplying 0.1 by 3
    // first puts the quotient below two and sells only four of eight.
    d.run.move(101);
    fills(d.trades, {{"first", Side::Buy, 4, 100}, {"next", Side::Buy, 4, 100},
                     {"", Side::Sell, 8, 100}});
    CHECK(d.m.held() == 0);
}

// Derived, not measured: a whole unit is two steps here.
void size_of_call(Side side) {
    for (double fee : {1, 51, 101}) {
        Desk d({300, 1, 1, 1, Terms::PerOrder, fee}, {0.5, 1});
        d.m.order({"full", "full"}, side, 3);
        fills(d.m.jump(100), {{"full", side, 6, 100}});
        CHECK(d.m.orders().empty()); // opening look precedes the fee
        d.m.look(100);
        // Each step costs 50. Below 50 take one unit, then 4 steps, then cap 8 at 6.
        const Steps cut = fee == 1 ? 2 : fee == 51 ? 4 : 6;
        const auto issued = waiting(d.m);
        CHECK(issued.steps == cut);
        if (cut == 6) CHECK(std::isinf(issued.terms.highest.value()));
        else CHECK(issued.terms.highest == (300 - fee) / ((6 - cut) * 0.5));
        d.account.rate(0.5);
        d.m.look(100); // need 150: even 300 - 101 covers it
        const auto& kept = waiting(d.m);
        CHECK(kept.place == issued.place && kept.steps == cut);
        // The issued call keeps its original rate after recovery.
        CHECK(kept.terms.highest == issued.terms.highest);
        fills(d.m.margin_call(100), {{"", opposite(side), cut, 100}});
        CHECK(d.m.held() == sign(side) * (6 - cut));
    }
}

// Recorded on TradingView with other numbers: look between cuts of one fill.
void between_lots(Side side) {
    Desk d({622, 1, 1, 1, Terms::PerOrder, 110});
    d.m.order({"first", "first"}, side, 1);
    d.m.order({"next", "next"}, side, 5);
    fills(d.m.jump(100), {{"first", side, 1, 100}, {"next", side, 5, 100}});
    const double price = 100 + sign(side) * 2;
    d.m.look(price);
    CHECK(d.account.equity(price) == 622 - 2 * 110 + 6 * 2);
    CHECK(waiting(d.m).steps == 4); // need 612 or 588 against 414
    const auto cut = d.m.margin_call(price);
    fills(cut, {{"", opposite(side), 4, price}});
    CHECK(cut[0].taken.size() == 2 && cut[0].taken[0].steps == 1 && cut[0].taken[1].steps == 3);
    // First: five need 510 or 490 against 622 + 10 - 220. That sends one.
    // Posting 2 - 110/4 early would send four. Dropping the old 110 would send none.
    // Next: the first result and its fees count. The second cut still owes its own.
    CHECK(waiting(d.m).steps == 1);
    CHECK(waiting(d.m).terms.highest == (622 + 2 - 110 - 110.0 / 4 + 2 * 2 - 110) / (2 - 1));
    // The call gets its order number at issue.
    CHECK(d.m.held() == sign(side) * (6 - 4));
    CHECK(d.m.projected() == sign(side) * 6); // the new call has no turn yet
    CHECK(d.account.equity(price) == 622 + 6 * 2 - 3 * 110);
    fills(d.m.margin_call(price), {{"", opposite(side), 1, price}});
    // "Under FIFO the book is set to the open lots; under ANY the call is one exit without a price for every lot, like a close_all."
    CHECK(d.m.projected() == sign(side) * (6 - 4)); // reset just before the next cut
    CHECK(d.m.held() == sign(side) * (6 - 4 - 1));
}

// Recorded on TradingView with other numbers: only the cut wakes the stop.
void refused_call(Side side) {
    Desk d({500, 1, 1, 1, Terms::PerOrder, 75});
    d.hold(side, 5);
    const Side other = opposite(side);
    d.m.exit({"stop", "stop"}, {}, QuantityIntent::all(), {{Price::Stop, 107 + sign(side) * 1.0}});
    d.m.look(100);
    CHECK(waiting(d.m).terms.highest == (500 - 75) / 4.0);
    CHECK(d.m.lots().at(0).exits.at(0).asleep);
    d.run.open(107); // 107 > 106.25; the opening look sends another call
    fills(d.trades, {{"", other, 0, 107}});
    CHECK(d.m.held() == sign(side) * 5 && d.m.lots()[0].exits[0].asleep);
    // 535 - (425 +/- 35) = 75 or 145: below one step or one step.
    const Steps cut = side == Side::Buy ? 1 : 4;
    CHECK(waiting(d.m).steps == cut);
    d.run.move(100);
    fills(d.trades, {{"", other, 0, 107}, {"", other, cut, 107},
                     {"stop", other, 5 - cut, 107}});
    CHECK(d.m.held() == 0);
}

// Recorded on TradingView with other numbers: a refused fill does not remake exits.
void entry_before_stop(Side side, bool shortage) {
    const bool buy = side == Side::Buy;
    const auto other = opposite(side);
    Desk d({165, 1, buy ? 0.5 : 0.55, buy ? 0.55 : 0.5});
    d.hold(side, 3); // 3 * 100 / 2 = 150
    d.m.entry({"across", "across"}, other, 3, 1);
    CHECK(d.m.orders().at(0).terms.highest == 100); // r(165 / 0.55) / 3
    d.m.exit({"stop", "stop"}, {"held"}, QuantityIntent::all(),
             {{Price::Stop, 100.0 - sign(side) * 2}});
    d.run.open(101);
    fills(d.trades, {{"across", other, 0, 101}});
    CHECK(d.m.held() == sign(side) * 3 && d.m.lots().at(0).exits.at(0).work.at(0).steps == 0);
    const double extreme = shortage ? (buy ? 89 : 104) : (buy ? 97 : 103);
    d.run.move(extreme);
    d.run.move(100);
    d.run.close(100);
    if (!shortage) {
        fills(d.trades, {{"across", other, 0, 101}});
        CHECK(d.m.held() == sign(side) * 3);
    } else {
        // 133.5 - 132 or 156 - 153: below one step. Both stops are past.
        fills(d.trades, {{"across", other, 0, 101}, {"", other, 1, extreme},
                         {"stop", other, 3 - 1, extreme}});
        CHECK(d.m.held() == 0);
    }
}

// Derived, not measured: the cut carries one quarter of the opening fee.
void fees(Side side, Terms::Fee kind, double fee, double opened, double first, double last) {
    Desk d({1000, 1, 1, 1, kind, fee});
    d.hold(side, 4);
    CHECK(d.account.equity(100) == 1000 - opened);
    const double win = 100 + sign(side) * 16;
    const double lose = 100 - sign(side) * 4;
    d.m.close({"one", "one"}, {}, QuantityIntent::units(1));
    fills(d.m.jump(win), {{"one", opposite(side), 1, win}});
    const double gain = 16 - opened / 4 - first;
    CHECK(d.account.state().gain == gain);
    CHECK(d.account.state().lots.at(0).entry_fee(4) == opened);
    CHECK(d.account.equity(win) == 1000 + 4 * 16 - opened - first);
    d.m.start();
    d.m.close({"rest", "rest"}, {}, QuantityIntent::all());
    fills(d.m.jump(lose), {{"rest", opposite(side), 3, lose}});
    const double loss = 3 * 4 + opened * 3 / 4 + last;
    CHECK(d.account.state().loss == loss && d.account.state().lots.empty());
    CHECK(d.account.equity(100) == 1000 + (gain - loss));
}

void cut_second(Desk& d, Side side) {
    d.hold(side, 4);
    const double entry = 100 + sign(side) * 12;
    d.m.order({"next", "next"}, side, 2);
    fills(d.m.jump(entry), {{"next", side, 2, entry}});
    d.m.start();
    const double stop = 100 + sign(side) * 8;
    d.m.exit({"part", "part"}, {"next"}, QuantityIntent::units(1), {{Price::Stop, stop}});
    const auto cut = d.m.point(stop);
    fills(cut, {{"part", opposite(side), 1, stop}});
    const auto& lots = d.m.lots();
    CHECK(cut[0].taken.size() == 1 && cut[0].taken[0].lot == lots.at(1).number);
    CHECK(lots[0].steps == sign(side) * 4 && lots[1].steps == sign(side));
    CHECK(d.account.equity(stop) == 1000 + 4 * 8 - 2 * 4 - 3 * 4);
}

// Recorded on TradingView with other numbers: book the oldest trade first.
void oldest_trade(Side side) {
    Desk d({1000, 1, 1, 1, Terms::PerOrder, 4});
    cut_second(d, side);
    const auto& book = d.account.state();
    CHECK(book.lots.at(0).steps == sign(side) * 3 && book.lots[0].entry_fee(4) == 4);
    CHECK(book.lots.at(1).steps == sign(side) * 2 && book.lots[1].entry_fee(2) == 4);
    CHECK(book.gain == 8 - 1 - 4 && book.loss == 0);
}

// Recorded on TradingView with other numbers: the first trade changes
// the waiting call, the second changes only its price ceiling.
void call_between_trades(Side side) {
    Desk d({800, 1, 1, 1, Terms::PerOrder, 40});
    auto& m = d.m;
    m.order({"first", "first"}, side, 2);
    m.order({"next", "next"}, side, 8);
    m.exit({"part", "part"}, {"next"}, QuantityIntent::units(4), {{Price::Stop, 100}});
    const auto trades = m.jump(100);
    fills(trades, {{"first", side, 2, 100}, {"next", side, 8, 100},
                   {"part", opposite(side), 4, 100}});
    CHECK(trades[2].taken.size() == 1 && trades[2].taken[0].lot == trades[1].lot);
    // Opening: 1000 - 760 sends eight. After two: 800 - 720 sends one.
    // After four: 600 fits in 700, including the first half of the fee.
    CHECK(waiting(m).steps == 1 && waiting(m).terms.highest == 700 / (6 - 1));
    // The call can take at most the position at issue.
    CHECK(m.held() == sign(side) * 6);
    // Before issue the book still holds both openings. Only the live lots lost four.
    CHECK(m.projected() == sign(side) * 10);
    CHECK(d.account.state().lots.size() == 1 && d.account.state().lots[0].steps == m.held());
    m.look(100);
    CHECK(m.projected() == m.held());
    CHECK(waiting(m).steps == 1 && waiting(m).terms.highest == 680 / (6 - 1));
    fills(m.margin_call(100), {{"", opposite(side), 1, 100}});
}

// Derived, not measured: book the lot the exit actually cut.
void taken_trade(Side side) {
    Terms terms{1000, 1, 1, 1, Terms::PerOrder, 4};
    terms.oldest_first = false;
    Desk d(terms);
    cut_second(d, side);
    const auto& book = d.account.state();
    CHECK(book.lots.at(0).steps == sign(side) * 4 && book.lots[0].entry_fee(4) == 4);
    CHECK(book.lots.at(1).steps == sign(side) && book.lots[1].entry_fee(2) == 4);
    CHECK(book.loss == 4 + 2 + 4 && book.gain == 0);
}

// Recorded on TradingView with other numbers: one fee for a close and an opening.
void shared_fee(Side side) {
    Desk d({600, 1, 1, 1, Terms::PerOrder, 8});
    d.m.order({"one", "one"}, side, 1);
    d.m.order({"two", "two"}, side, 2);
    fills(d.m.jump(100), {{"one", side, 1, 100}, {"two", side, 2, 100}});
    d.m.start();
    const double p = 100 + sign(side) * 8;
    d.m.order({"four", "four"}, opposite(side), 4);
    const auto trades = d.m.jump(p);
    fills(trades, {{"four", opposite(side), 4, p}});
    const auto& fill = trades[0];
    CHECK(fill.taken.size() == 2 && fill.taken[0].steps == 1 && fill.taken[1].steps == 2);
    CHECK(fill.opened == 1 && d.account.state().lots.at(0).number == fill.lot);
    CHECK(d.account.state().loss == 8 + 8 / 4 - 8);
    CHECK(d.account.state().gain == 2 * 8 - 8 - 8 * 2 / 4);
    CHECK(d.account.state().lots.at(0).entry_fee(1) == 8 / 4);
    CHECK(d.account.equity(p) == 600 + 3 * 8 - 3 * 8);
}

void three_ticket_parts() {
    Account account({1, 1}, {100, 1, 0, 0, Terms::PerOrder, 1});
    account.booked({1, 1, 10, true, 1, 1, {}}, 0);
    // One unit closes, two open. Cut those two separately.
    account.booked({1, 1, 10, false, 2, 3, {{1, 1}}}, 0);
    account.booked({2, -2, 10, true, 2, 3, {}}, 0);
    account.booked({2, -1, 10, false, 3, 1, {{2, 1}}}, 0);
    account.booked({2, -1, 10, false, 4, 1, {{2, 1}}}, 0);
    const auto rows = account.closed();
    CHECK(rows.size() == 3);
    CHECK(rows[0].exit_fee == 0.3333333333);
    CHECK(rows[1].entry_fee == 0.3333333333);
    CHECK(rows[2].entry_fee == 0.3333333333);
}

void half_limits(Side side) {
    const auto other = opposite(side);
    const double limit = 100 + sign(side) * 4;
    for (bool before : {false, true}) {
        Desk d({604, 1, 1, 1, Terms::PerOrder, 4});
        auto& m = d.m;
        m.order({"first", "pair"}, side, 4);
        m.order({"next", "pair"}, side, 2);
        const auto opened = m.jump(100);
        fills(opened, {{"first", side, 4, 100}, {"next", side, 2, 100}});
        CHECK(m.orders().empty()); // 604 - 4 covers 600 before the second fee
        if (!before) m.look(100);
        m.start();
        m.exit({"half", "half"}, {"pair"}, QuantityIntent::fraction(1, 2),
               {{Price::Limit, limit}});
        const auto& first = m.lots().at(0).exits.at(0);
        const auto& next = m.lots().at(1).exits.at(0);
        const auto place = first.work.at(0).place;
        const auto later = next.work.at(0).place;
        CHECK(place < later);
        if (before) m.look(100);
        CHECK(waiting(m).steps == 1); // 600 - (604 - 8) = 4
        CHECK(first.asleep == before && next.asleep == before);
        const auto call = m.margin_call(100);
        fills(call, {{"", other, 1, 100}});
        CHECK(call[0].taken.at(0).lot == opened[0].lot && !first.asleep);
        CHECK(first.work[0].steps == 2 && next.work[0].place == later);
        if (before) {
            // Derived, not measured: only the cut lot wakes, at the back.
            CHECK(next.asleep && first.work[0].place > later);
            fills(m.point(limit), {{"half", other, 2, limit}});
        } else {
            // Recorded on TradingView with other numbers: both limits keep their places.
            CHECK(!next.asleep && first.work[0].place == place);
            const auto cuts = m.point(limit);
            fills(cuts, {{"half", other, 2, limit}, {"half", other, 1, limit}});
            CHECK(cuts[0].owner == opened[0].lot && cuts[1].owner == opened[1].lot);
        }
    }
}

// Derived, not measured: the opening fee keeps its original conversion.
void currency(Side side) {
    Desk d({5000, 50, 1, 1, Terms::Percent, 1});
    d.account.rate(0.5);
    d.m.order({"two", "two"}, side, 2);
    CHECK(d.m.orders().at(0).terms.highest == 5000 / (50 * 0.5) / 2);
    fills(d.m.jump(100), {{"two", side, 2, 100}});
    CHECK(d.account.equity(100) == 5000 - 50); // 1% of 2 * 100 * 50 * 0.5
    d.account.rate(0.25);
    const double p = 100 + sign(side) * 4;
    CHECK(d.account.equity(p) == 5000 - 50 + 4 * 2 * 50 * 0.25);
    d.m.start();
    d.m.close({"both", "both"}, {}, QuantityIntent::all());
    fills(d.m.jump(p), {{"both", opposite(side), 2, p}});
    d.account.rate(2);
    CHECK(d.account.equity(100) == 5000 + 100 - 50 - p / 4); // 1% of 2 * p * 50 / 4
}

// Recorded on TradingView (2026-12-15): the level includes open fees, derived numbers
void level_after_ticket() {
    Desk long_book({900, 2, 0.5, 1, Terms::PerOrder, 10});
    long_book.hold(Side::Buy, 5);
    CHECK(long_book.account.liquidation_price() == 22);
    CHECK(long_book.account.equity(22) == 110);

    Account short_book({1, 1}, {900, 10, 1, 0.6, Terms::PerOrder, 10});
    short_book.booked({1, -5, 14, true, 0, 5, {}}, 0);
    CHECK(short_book.liquidation_price() == 19.875);

    // The paid ticket leaves 70. With the difference in rates taken
    // first, the level is one representable price below ten.
    Account boundary({1, 1}, {71, 10, 0.7, 1, Terms::PerOrder, 1});
    boundary.booked({1, 1, 10, true, 1, 1, {}}, 0);
    CHECK(boundary.liquidation_price() == std::nextafter(10.0, 0.0));
}

// Recorded on TradingView (2026-12-15): cut the percent per unit before the total, derived numbers
void percent_per_unit() {
    Account account({1, 1}, {100, 1.2345678946, 1, 1, Terms::Percent, 100});
    account.booked({1, 3, 1, true, 0, 3, {}}, 0);
    // 1.234567895 × 3, not a single cut of 3.7037036838.
    CHECK(account.state().lots.at(0).entry_fee(3) == 3.703703685);
}

// Derived: 30000000 / 40000000 × 1.50000001 = 1.1250000075.
void entry_share_at_decimal_tie() {
    Account account({0.1, 1}, {100, 1, 1, 1, Terms::PerOrder, 1.50000001});
    account.booked({1, 4, 1, true, 1, 4, {}}, 0);
    account.booked({1, 3, 1, false, 2, 3, {{1, 3}}}, 0);
    const auto rows = account.closed();
    CHECK(rows.size() == 1 && rows.front().entry_fee == 1.125000008);
}

// Derived: one unit at 100 with a point worth 2 leaves an intercept of 2.
// The next margin above one adds 2 * 2^-52 per point to the requirement.
void parallel_slopes() {
    Desk full({202, 2, 1});
    full.hold(Side::Buy, 1);
    CHECK(!full.account.liquidation_price());

    Desk above({202, 2, std::nextafter(1.0, 2.0)});
    above.hold(Side::Buy, 1);
    CHECK(!above.account.liquidation_price());
}

void whole_steps_at_fractional_percent() {
    // The shortage of 1.025 covers two steps at .5125 each.
    Account account({1, 1}, {4.1, 1, 0.5125});
    const auto due = account.booked({1, 10, 1, true, 1, 10, {}}, 0);
    CHECK(due.sent && due.steps == 8);
    const pineforge::order_action::MaintenanceTerms terms{0.5125, 4};
    CHECK(terms.requested(10, 1, 1, 1, 4.1, 1) == 8);
}

// Derived, not measured: zero margin has neither a price limit nor a call.
void zero_margin(Side side) {
    Desk d({1, 1, 0, 0});
    d.m.entry({"entry", "entry"}, side, 2, 1);
    d.m.order({"order", "order"}, side, 1);
    CHECK(std::isinf(*d.m.orders().at(0).terms.highest));
    CHECK(std::isinf(*d.m.orders().at(1).terms.highest));
    d.run.open(101);
    d.run.move(101 - sign(side) * 5);
    d.run.close(101 - sign(side) * 6);
    fills(d.trades, {{"entry", side, 2, 101}, {"order", side, 1, 101}});
    CHECK(d.account.equity(101 - sign(side) * 6) == 1 - 3 * 6);
    CHECK(d.m.orders().empty());
}

void zero_cost_at_deficit() {
    Desk buy({-1, 1, 0, 0}), sell({-1, 1, 0, 0});
    CHECK(buy.m.entry({"buy", "buy"}, Side::Buy, 1, 1).at(0).what == Outcome::What::Placed);
    CHECK(sell.m.order({"sell", "sell"}, Side::Sell, 1).at(0).what == Outcome::What::Placed);
    fills(buy.m.jump(100), {{"buy", Side::Buy, 1, 100}});
    fills(sell.m.jump(100), {{"sell", Side::Sell, 1, 100}});
    buy.m.look(51);
    CHECK(buy.account.equity(51) == -50 && buy.m.held() == 1);
    CHECK(buy.m.orders().empty());
}

// Trading at one price with a fee of one per unit each way
// leaves 10000 - 2 * size in the flat account.
double flat_after_fees(Desk& d, Steps size) {
    auto& m = d.m;
    const double setup = 335801 * 0.01, price = 336053 * 0.01;
    m.jump(setup);
    m.start();
    m.entry({"S", "S"}, Side::Buy, size, 1);
    fills(m.jump(setup), {{"S", Side::Buy, size, setup}});
    m.start();
    m.close({"X", "X"}, {}, QuantityIntent::all());
    fills(m.jump(setup), {{"X", Side::Sell, size, setup}});
    m.jump(price);
    m.start();
    const double equity = d.account.equity(price);
    if (m.held() != 0 || equity != 10000 - 2 * size)
        throw std::runtime_error("flat NOT COMPARED: held " + std::to_string(m.held())
            + "/0 equity " + std::to_string(equity) + "/" + std::to_string(10000 - 2 * size));
    return price;
}

// A zero order rate admits the full unit at equity -2000 or 0.
void zero_margin_from_flat() {
    const auto fresh = [](double short_margin, Steps size, Side side, bool entry) {
        Desk d({10000, 1, 0, short_margin, Terms::PerUnit, 1}, {1, 0.01});
        auto& m = d.m;
        const double price = flat_after_fees(d, size);
        if (short_margin && !entry) {
            // One short at 100% costs 3360.53, above -2000.
            const auto sell = m.order({"paid", "paid"}, Side::Sell, 1).at(0);
            CHECK(sell.what == Outcome::What::Refused && sell.why == Outcome::Why::Money);
        }
        const auto placed = entry ? m.entry({"fresh", "fresh"}, side, 1, 1)
                                  : m.order({"fresh", "fresh"}, side, 1);
        CHECK(placed.at(0).what == Outcome::What::Placed);
        fills(m.jump(price), {{"fresh", side, 1, price}});
        CHECK(m.held() == sign(side));
        if (!short_margin && side == Side::Buy && !entry) {
            // The sell rate is also zero, so the sale closes the long.
            m.start();
            m.order({"sale", "sale"}, Side::Sell, 1);
            fills(m.jump(price), {{"sale", Side::Sell, 1, price}});
            CHECK(m.held() == 0);
        }
    };
    for (const auto side : {Side::Buy, Side::Sell}) {
        // Zero cost fits 10000 without an exemption.
        Desk funded({10000, 1, 0, 0});
        funded.m.entry({"one", "one"}, side, 1, 1);
        fills(funded.m.jump(100), {{"one", side, 1, 100}});
        fresh(0, 6000, side, true);
        fresh(0, 6000, side, false);
    }
    fresh(1, 6000, Side::Buy, true);
    fresh(1, 6000, Side::Buy, false);
    fresh(1, 5000, Side::Buy, true);
}

// Rules 17 and 19: 10000 - 2 * 6000 - 2 = -2002 after two more buys.
// A sell at zero margin closes one lot and leaves the other.
void partial_sale_after_fees() {
    Desk d({10000, 1, 0, 0, Terms::PerUnit, 1}, {1, 0.01});
    auto& m = d.m;
    const double price = flat_after_fees(d, 6000);
    m.entry({"fresh", "fresh"}, Side::Buy, 1, 1);
    m.order({"more", "more"}, Side::Buy, 1);
    fills(m.jump(price), {{"fresh", Side::Buy, 1, price}, {"more", Side::Buy, 1, price}});
    m.start();
    const double equity = d.account.equity(price);
    if (m.held() != 2 || equity != 10000 - 2 * 6000 - 2)
        throw std::runtime_error("sale NOT COMPARED: held " + std::to_string(m.held())
            + "/2 equity " + std::to_string(equity) + "/-2002");
    const auto sale = m.order({"sale", "sale"}, Side::Sell, 1).at(0);
    CHECK(sale.what == Outcome::What::Placed);
    fills(m.jump(price), {{"sale", Side::Sell, 1, price}});
    CHECK(m.held() == 1);
}

// With four longs at the opening price, equity is 4000 less the fee.
Outcome sell_from_four(double short_margin, double equity, Steps units) {
    Desk d({4000, 1, 0, short_margin, Terms::PerOrder, 4000 - equity}, {1, 0.01});
    auto& m = d.m;
    const double price = 366922 * 0.01;
    m.jump(price);
    m.start();
    m.entry({"held", "held"}, Side::Buy, 4, 1);
    fills(m.jump(price), {{"held", Side::Buy, 4, price}});
    m.start();
    const double actual = d.account.equity(price);
    if (m.held() != 4 || actual != equity)
        throw std::runtime_error("sale NOT COMPARED: held " + std::to_string(m.held())
            + "/4 equity " + std::to_string(actual) + "/" + std::to_string(equity));
    const auto sale = m.order({"sale", "sale"}, Side::Sell, units).at(0);
    if (sale.what == Outcome::What::Placed)
        fills(m.jump(price), {{"sale", Side::Sell, units, price}});
    return sale;
}

// At -1 equity both partial sales leave a zero cost.
void zero_margin_partial_sales() {
    const auto one = sell_from_four(0, -1, 1);
    const auto three = sell_from_four(0, -1, 3);
    CHECK(one.what == Outcome::What::Placed && three.what == Outcome::What::Placed);
}

// The paid sale is refused at a deficit even when it would close all four.
void paid_sales_below_zero() {
    const auto cut = sell_from_four(0.5, -1, 1);
    CHECK(cut.what == Outcome::What::Refused && cut.why == Outcome::Why::Money);
    const auto all = sell_from_four(0.5, -1, 4);
    CHECK(all.what == Outcome::What::Refused && all.why == Outcome::Why::Money);
}

// 3 * 3669.22 / 2 = 5503.83 > 4000, but 3669.22 / 2 = 1834.61
// fits. The zero long rate imposes no ceiling.
void funded_partial_sales() {
    const auto one = sell_from_four(0.5, 4000, 1);
    CHECK(one.what == Outcome::What::Refused && one.why == Outcome::Why::Money);
    const auto three = sell_from_four(0.5, 4000, 3);
    CHECK(three.what == Outcome::What::Placed);

    // At 3000 the remaining three cost 4500, but one costs only 1500.
    Desk d({4000, 1, 0, 0.5});
    d.m.jump(3000);
    d.m.start();
    d.m.order({"held", "held"}, Side::Buy, 4);
    fills(d.m.jump(3000), {{"held", Side::Buy, 4, 3000}});
    d.m.start();
    CHECK(d.m.held() == 4 && d.account.equity(3000) == 4000);
    const auto small = d.m.order({"one", "one"}, Side::Sell, 1).at(0);
    CHECK(small.what == Outcome::What::Refused && small.why == Outcome::Why::Money);
    CHECK(d.m.orders().empty());
    const auto large = d.m.order({"three", "three"}, Side::Sell, 3).at(0);
    CHECK(large.what == Outcome::What::Placed);
    CHECK(d.m.orders().at(0).terms.highest == std::numeric_limits<double>::infinity());
    fills(d.m.jump(3000), {{"three", Side::Sell, 3, 3000}});
    CHECK(d.m.held() == 1);
}

// 400 - 401 = -1. A named close needs no funds, even
// when a prior margin call sells all four before the close trades.
void close_below_zero(double margin, bool cancel) {
    Desk d({400, 1, margin, margin, Terms::PerOrder, 401});
    auto& m = d.m;
    d.hold(Side::Buy, 4);
    m.look(100);
    m.start();
    const double equity = d.account.equity(100);
    const Steps due = m.orders().size() == 1 && m.orders()[0].margin ? m.orders()[0].steps : 0;
    if (m.held() != 4 || equity != -1 || due != 4)
        throw std::runtime_error("close NOT COMPARED: held " + std::to_string(m.held())
            + "/4 equity " + std::to_string(equity) + "/-1 margin call "
            + std::to_string(due) + "/4");
    if (cancel) {
        // Neither paid sale can take the four longs at a deficit.
        m.cancel_all();
        CHECK(m.orders().empty() && m.projected() == 4);
        const auto sale = m.order({"sale", "sale"}, Side::Sell, 4).at(0);
        CHECK(sale.what == Outcome::What::Refused && sale.why == Outcome::Why::Money);
        const auto turn = m.entry({"turn", "turn"}, Side::Sell, 4, 1).at(0);
        CHECK(turn.what == Outcome::What::Refused && turn.why == Outcome::Why::Money);
    }
    const auto close = m.close({"C", "C"}, {"held"}, QuantityIntent::all()).at(0);
    CHECK(close.what == Outcome::What::Placed);
    const auto sold = m.jump(100);
    if (cancel) {
        fills(sold, {{"C", Side::Sell, 4, 100}});
        CHECK(sold[0].opened == 0 && m.held() == 0);
    } else {
        fills(sold, {{"", Side::Sell, 4, 100}, {"C", Side::Sell, 4, 100}});
        CHECK(sold[1].opened == 4 && m.held() == -4);
    }
}

// The close flattens the book while two longs are still filled.
// At 200 - 201 = -1 the zero-rate entry keeps its one unit.
void zero_margin_after_close() {
    Desk free({200, 1, 0, 0, Terms::PerOrder, 201});
    free.hold(Side::Buy, 2);
    CHECK(free.account.equity(100) == -1);
    free.m.close({"close", "close"}, {}, QuantityIntent::all());
    const auto next = free.m.entry({"next", "next"}, Side::Sell, 1, 1).at(0);
    CHECK(next.what == Outcome::What::Placed);
    fills(free.m.jump(100), {{"close", Side::Sell, 2, 100}, {"next", Side::Sell, 1, 100}});
    CHECK(free.m.held() == -1);
}

// At the opening price equity is 30000 minus the fee.
void hold_six(Desk& d, Side side, double price, double equity) {
    auto& m = d.m;
    m.jump(price);
    m.start();
    m.order({"held", "held"}, side, 6);
    fills(m.jump(price), {{"held", side, 6, price}});
    m.start();
    const double actual = d.account.equity(price);
    if (m.held() != sign(side) * 6 || actual != equity)
        throw std::runtime_error("cut NOT COMPARED: held " + std::to_string(m.held())
            + "/" + std::to_string(sign(side) * 6) + " equity " + std::to_string(actual)
            + "/" + std::to_string(equity));
}

// After cancellation, a free cut at a deficit keeps all five units.
// C gets 6 - 5 = 1 unit if the cut stands, else 6.
void cut_after_cancel(Side side, double long_margin, double short_margin, bool placed) {
    constexpr double price = 2388, capital = 30000, fee = 5234520.58;
    Desk d({capital, 1, long_margin, short_margin, Terms::PerOrder, fee});
    auto& m = d.m;
    const auto held = opposite(side);
    hold_six(d, held, price, capital - fee);
    m.look(price);
    m.start();
    if ((held == Side::Buy ? long_margin : short_margin) != 0) CHECK(waiting(m).steps == 6);
    else CHECK(m.orders().empty());
    m.cancel_all();
    CHECK(m.orders().empty() && m.projected() == sign(held) * 6);
    const char* key = side == Side::Sell ? "O5" : "B5";
    const auto cut = m.order({key, key}, side, 5).at(0);
    if (placed) CHECK(cut.what == Outcome::What::Placed);
    else CHECK(cut.what == Outcome::What::Refused && cut.why == Outcome::Why::Money);
    const auto close = m.close({"C", "C"}, {"held"}, QuantityIntent::all()).at(0);
    CHECK(close.what == Outcome::What::Placed);
    const auto trades = m.jump(price);
    if (placed) fills(trades, {{key, side, 5, price}, {"C", side, 1, price}});
    else fills(trades, {{"C", side, 6, price}});
    CHECK(m.held() == 0);
}

// The free cut keeps both units even when liquidation takes all six first.
void cut_behind_liquidation(Side side, double equity) {
    const bool buy = side == Side::Buy;
    Desk d({30000, 1, buy ? 0 : 0.5, buy ? 0.5 : 0, Terms::PerOrder, 30000 - equity});
    hold_six(d, opposite(side), 2388, equity);
    d.m.look(2388);
    d.m.start();
    CHECK(waiting(d.m).steps == 6);
    const auto cut = d.m.order({"cut", "cut"}, side, 2).at(0);
    CHECK(cut.what == Outcome::What::Placed);
    fills(d.m.jump(2388), {{"", side, 6, 2388}, {"cut", side, 2, 2388}});
    CHECK(d.m.held() == sign(side) * 2);
}

// After cancellation, six against six costs zero, which fits
// zero equity. There are no units left to price.
void exact_cut_at_zero(Side side, double own) {
    const bool buy = side == Side::Buy;
    Desk d({30000, 1, buy ? own : 0.5, buy ? 0.5 : own, Terms::PerOrder, 30000});
    hold_six(d, opposite(side), 2388, 0);
    d.m.look(2388);
    CHECK(waiting(d.m).steps == 6);
    d.m.cancel_all();
    const auto cut = d.m.order({"all", "all"}, side, 6).at(0);
    CHECK(cut.what == Outcome::What::Placed);
    CHECK(std::isinf(d.m.orders().at(0).terms.highest.value()));
    fills(d.m.jump(2388), {{"all", side, 6, 2388}});
    CHECK(d.m.held() == 0);
}

// Price the four shorts left by a buy of two against six.
void partial_cover(double long_margin, double short_margin, double price, double equity,
                   bool placed) {
    Desk d({30000, 1, long_margin, short_margin, Terms::PerOrder, 30000 - equity},
           {1, 0.01});
    hold_six(d, Side::Sell, price, equity);
    const auto buy = d.m.order({"B2", "B2"}, Side::Buy, 2).at(0);
    if (placed) {
        CHECK(buy.what == Outcome::What::Placed);
        fills(d.m.jump(price), {{"B2", Side::Buy, 2, price}});
        CHECK(d.m.held() == -6 + 2);
    } else {
        CHECK(buy.what == Outcome::What::Refused && buy.why == Outcome::Why::Money);
        CHECK(d.m.orders().empty() && d.m.held() == -6);
    }
}

// Three new units cost 3 * 100 / 2 > 0, so clip 9 - 3 to 6.
// Zero remaining costs zero and leaves no units to price.
void clipped_cover_at_zero() {
    Desk d({30000, 1, 0.5, 0.5, Terms::PerOrder, 30000});
    hold_six(d, Side::Sell, 100, 0);
    const auto buy = d.m.entry({"cover", "cover"}, Side::Buy, 3, 1).at(0);
    CHECK(buy.what == Outcome::What::Placed);
    const auto& order = d.m.orders().at(0);
    CHECK(order.steps == 6 && std::isinf(order.terms.highest.value()));
    fills(d.m.jump(100), {{"cover", Side::Buy, 6, 100}});
    CHECK(d.m.held() == 0);
}

// Each request starts with six units and equity of -1.
void across_six(Side side, double long_margin, double short_margin,
                Steps exact, Steps beyond, Steps reversal) {
    const auto request = [&](Steps units, Steps placed) {
        Desk d({30000, 1, long_margin, short_margin, Terms::PerOrder, 30001});
        hold_six(d, opposite(side), 2388, -1);
        d.m.look(2388);
        d.m.start();
        const bool liquidation = (side == Side::Sell ? long_margin : short_margin) != 0;
        if (liquidation) CHECK(waiting(d.m).steps == 6);
        const auto sent = units == 9 ? d.m.entry({"turn", "turn"}, side, 3, 1)
                                     : d.m.order({"turn", "turn"}, side, units);
        if (placed) {
            CHECK(sent.at(0).what == Outcome::What::Placed);
            CHECK(d.m.orders().back().steps == placed);
            const auto trades = d.m.jump(2388);
            if (liquidation) {
                fills(trades, {{"", side, 6, 2388}, {"turn", side, placed, 2388}});
                CHECK(trades[1].opened == placed && d.m.held() == sign(side) * placed);
            } else {
                fills(trades, {{"turn", side, placed, 2388}});
                CHECK(d.m.held() == sign(side) * (placed - 6));
            }
        } else {
            CHECK(sent.at(0).what == Outcome::What::Refused && sent[0].why == Outcome::Why::Money);
            if (liquidation) fills(d.m.jump(2388), {{"", side, 6, 2388}});
            else CHECK(d.m.orders().empty());
        }
    };
    request(6, exact);
    request(8, beyond);
    request(9, reversal);
}

// At 100% and zero funds, clip 8 - 4 = 4. Like the exact
// sale at 50%, this leaves zero cost and no ceiling.
// Both sell four after liquidation.
void paid_sales_at_zero() {
    for (double margin : {0.5, 1.0}) {
        Desk d({400, 1, margin, margin, Terms::PerOrder, 400});
        auto& m = d.m;
        d.hold(Side::Buy, 4);
        m.look(100);
        m.start();
        CHECK(d.account.equity(100) == 0 && m.held() == 4 && waiting(m).steps == 4);
        const auto sent = margin == 0.5 ? m.order({"sell", "sell"}, Side::Sell, 4)
                                        : m.entry({"sell", "sell"}, Side::Sell, 4, 1);
        CHECK(sent.at(0).what == Outcome::What::Placed);
        const auto& sale = m.orders().at(1);
        CHECK(sale.steps == 4 && std::isinf(sale.terms.highest.value()));
        const auto trades = m.jump(100);
        fills(trades, {{"", Side::Sell, 4, 100}, {"sell", Side::Sell, 4, 100}});
        CHECK(trades[1].opened == 4 && m.held() == -4);
    }
}

// At zero funds a free sale fits, but the account rejects
// 3 * 3669.22 / 2 > 0 when the sell rate is 50%.
void partial_sales_at_zero() {
    const auto free = sell_from_four(0, 0, 1);
    CHECK(free.what == Outcome::What::Placed);
    const auto paid = sell_from_four(0.5, 0, 1);
    CHECK(paid.what == Outcome::What::Refused && paid.why == Outcome::Why::Money);
}

// Derived, not measured: restore the two sums and the remaining fee together.
void resume(Side side) {
    const Terms terms{600, 1, 1, 1, Terms::PerUnit, 1};
    Desk live(terms), saved(terms);
    live.hold(side, 3);
    for (double move : {5, -2}) {
        const double p = 100 + sign(side) * move;
        live.m.close({"part", "part"}, {}, QuantityIntent::units(1));
        fills(live.m.jump(p), {{"part", opposite(side), 1, p}});
        live.m.start();
    }
    live.m.close({"last", "last"}, {}, QuantityIntent::all());
    saved.m.restore(live.m.snapshot());
    saved.account.restore(live.account.state());
    for (auto* d : {&live, &saved}) {
        CHECK(d->account.equity(100) == 600 + (5 - 2) - (2 + 2) - 1);
        const double p = 100 + sign(side) * 6;
        fills(d->m.jump(p), {{"last", opposite(side), 1, p}});
        CHECK(d->account.state().gain == (5 - 2) + (6 - 2));
        CHECK(d->account.state().loss == 2 + 2);
        CHECK(d->account.equity(p) == 600 + (7 - 4) && d->m.held() == 0);
    }
}

// Recorded on TradingView with other numbers: start at the stop, not at the open.
void after_entry(Side side) {
    Desk d({1000});
    const auto s = sign(side);
    const double entry = 100 + s * 4;
    d.m.order({"in", "in"}, side, 2, {Price::Stop, entry});
    d.run.open(100);
    d.run.move(100 - s * 6);
    d.run.move(100 + s * 9);
    d.run.close(100 + s * 2);
    fills(d.trades, {{"in", side, 2, entry}});
    d.m.close({"out", "out"}, {}, QuantityIntent::all());
    d.run.open(100 + s * 3);
    const auto trades = d.account.closed();
    CHECK(trades.size() == 1 && trades[0].entry == entry);
    CHECK(trades[0].run_up == 2 * 5 && trades[0].drawdown == -2 * 2);
}

// Recorded on TradingView with other numbers: end at the slipped fill.
void through_exit(Side side) {
    Desk d({1000}, {1, 1, 2});
    const auto s = sign(side);
    d.hold(side, 1);
    d.m.exit({"out", "out"}, {}, QuantityIntent::all(), {{Price::Stop, 100.0 - s * 3}});
    d.run.open(100);
    d.run.move(100 + s * 4);
    d.run.move(100 - s * 9);
    const auto trades = d.account.closed();
    CHECK(trades.size() == 1 && trades[0].exit == 100 - s * 5);
    CHECK(trades[0].run_up == 4 && trades[0].drawdown == -5);
}

// Recorded on TradingView with other numbers: only a look counts the entry again.
void entry_fee(Side side) {
    for (bool at_entry : {false, true}) {
        Desk d({1000, 1, 1, 1, Terms::PerUnit, 2});
        d.hold(side, 1);
        if (at_entry) d.m.look(100);
        d.m.look(100 + sign(side) * 5 + 0.25);
        d.m.close({"out", "out"}, {}, QuantityIntent::all());
        d.m.jump(100 + sign(side) * 4);
        const auto trades = d.account.closed();
        CHECK(trades.size() == 1 && trades[0].run_up == 5 - 2);
        CHECK(trades[0].drawdown == (at_entry ? -2 : 0));
    }
}

// Recorded on TradingView with other numbers: the other lot sees the call's slippage.
void other_fill(Side side) {
    Desk d({202, 1, 1, 1, Terms::PerOrder, 2}, {1, 1, 2});
    d.m.order({"first", "first"}, side, 1, {Price::Limit, 100});
    d.m.order({"next", "next"}, side, 1, {Price::Limit, 100});
    d.run.open(100); // need 200 against 202 - 2 - 2
    d.run.move(100 + sign(side) * 2);
    const double slipped = 100 - sign(side) * 2;
    fills(d.trades, {{"first", side, 1, 100}, {"next", side, 1, 100},
                     {"", opposite(side), 1, slipped}});
    CHECK(d.account.closed().at(0).exit == slipped);
    d.m.start();
    d.m.close({"out", "out"}, {}, QuantityIntent::all());
    d.m.jump(100 + sign(side) * 2);
    const auto trades = d.account.closed();
    CHECK(trades.size() == 1 && trades[0].exit == 100);
    CHECK(trades[0].run_up == 0 && trades[0].drawdown == -2 - 2);
}

// Recorded on TradingView with other numbers: two fills at one price, no look.
void same_price(Side side) {
    Desk d({1000, 1, 1, 1, Terms::PerOrder, 3});
    d.hold(side, 1);
    d.m.close({"out", "out"}, {}, QuantityIntent::all());
    d.m.jump(100);
    const auto trades = d.account.closed();
    CHECK(trades.size() == 1 && trades[0].profit == -3 - 3);
    CHECK(trades[0].run_up == 0 && trades[0].drawdown == 0);
}

// Derived, not measured: split one close across lots with different costs.
void split_close(Side side) {
    Desk d({2000, 4, 1, 1, Terms::PerOrder, 6}, {0.5, 1});
    d.account.rate(0.5); // two steps per unit, two money units per point
    const auto s = sign(side);
    d.m.order({"first", "first"}, side, 1);
    const auto first = d.m.jump(100).at(0).lot;
    d.m.look(100 - s);
    d.m.start();
    const double entry = 100 + s * 8;
    d.m.order({"next", "next"}, side, 4);
    const auto next = d.m.jump(entry).at(0).lot;
    d.m.look(100 + s * 11);
    d.m.start();
    const double exit = 100 + s * 5;
    d.m.close({"part", "part"}, {}, QuantityIntent::units(3));
    const auto& book = d.account.state();
    const double before = book.gain - book.loss;
    d.m.jump(exit);
    const auto trades = d.account.closed();
    CHECK(trades.size() == 2 && d.account.closed().empty());
    const auto& a = trades[0];
    CHECK(a.lot == first && a.steps == s * 2 && a.entry == 100 && a.exit == exit);
    CHECK(a.entry_fee == 6 && a.exit_fee == 2 && a.profit == 10 - 6 - 2);
    CHECK(a.run_up == 22 - 6 && a.drawdown == -2 - 6);
    const auto& b = trades[1];
    CHECK(b.lot == next && b.steps == s * 4 && b.entry == entry && b.exit == exit);
    CHECK(b.entry_fee == 3 && b.exit_fee == 4 && b.profit == -12 - 3 - 4);
    CHECK(b.run_up == 12 - 3 && b.drawdown == -12 - 3);
    CHECK(a.profit + b.profit == book.gain - book.loss - before);

    d.m.start();
    d.m.close({"rest", "rest"}, {}, QuantityIntent::all());
    d.m.jump(entry);
    const auto rest = d.account.closed();
    CHECK(rest.size() == 1 && rest[0].lot == next && rest[0].steps == s * 4);
    CHECK(rest[0].entry_fee == 3 && rest[0].exit_fee == 6 && rest[0].profit == -3 - 6);
    CHECK(rest[0].run_up == b.run_up && rest[0].drawdown == b.drawdown);
}

// Derived, not measured: restore both extremes and the last fill price.
void resume_prices(Side side) {
    const Terms terms{1000, 1, 1, 1, Terms::PerUnit, 2};
    Desk live(terms), saved(terms);
    live.hold(side, 1);
    live.m.look(100 + sign(side) * 7);
    live.m.look(100 - sign(side) * 3);
    const double entry = 100 + sign(side) * 3;
    live.m.order({"next", "next"}, side, 1);
    live.m.jump(entry);
    live.m.start();
    live.m.close({"out", "out"}, {}, QuantityIntent::all());
    saved.m.restore(live.m.snapshot());
    saved.account.restore(live.account.state());
    for (auto* d : {&live, &saved}) {
        d->m.jump(entry);
        const auto trades = d->account.closed();
        CHECK(trades.size() == 2);
        CHECK(trades[0].run_up == 7 - 2 && trades[0].drawdown == -3 - 2);
        CHECK(trades[1].run_up == 0 && trades[1].drawdown == 0);
    }
}

// Each call sees a flat position. The two entries cost 450 and 300 against 600.
void entries_called_together_from_flat() {
    Desk d({600, 3, 0.5, 0.5});
    d.m.entry({"A", "A"}, Side::Buy, 3, 2);
    d.m.entry({"B", "B"}, Side::Buy, 2, 2);
    fills(d.m.jump(100), {{"A", Side::Buy, 3, 100}, {"B", Side::Buy, 2, 100}});
}

// After A fills, the remaining 150 would cover just one of B's two units.
void entry_after_fill_is_dropped_whole() {
    Desk d({600, 3, 0.5, 0.5});
    d.m.entry({"A", "A"}, Side::Buy, 3, 2);
    fills(d.m.jump(100), {{"A", Side::Buy, 3, 100}});
    d.m.start();
    const auto b = d.m.entry({"B", "B"}, Side::Buy, 2, 2).at(0);
    CHECK(b.what == Outcome::What::Refused && b.why == Outcome::Why::NoUnits);
    CHECK(d.m.orders().empty());
    fills(d.m.jump(100), {});
    CHECK(d.m.held() == 3);
}

} // namespace

int main() {
    try {
        entries_called_together_from_flat();
        entry_after_fill_is_dropped_whole();
        quoted_levels();
        rounded_ceiling();
        inside_limit();
        margin_call_unit_value();
        level_after_ticket();
        three_ticket_parts();
        percent_per_unit();
        entry_share_at_decimal_tie();
        parallel_slopes();
        whole_steps_at_fractional_percent();
        second_market_entry();
        remaining_long();
        zero_cost_at_deficit();
        zero_margin_from_flat();
        paid_sales_below_zero();
        funded_partial_sales();
        paid_sales_at_zero();
        partial_sales_at_zero();
        for (double margin : {0.5, 1.0}) {
            close_below_zero(margin, false);
            close_below_zero(margin, true);
        }
        bool failed = false;
        const auto check = [&](int row, auto test, auto... args) {
            try {
                test(args...);
            } catch (const std::exception& error) {
                std::cerr << "row " << row << ": " << error.what() << '\n';
                failed = true;
            }
        };
        check(__LINE__, zero_margin_partial_sales);
        check(__LINE__, zero_cost_second_sell);
        check(__LINE__, partial_sale_after_fees);
        check(__LINE__, zero_margin_after_close);
        // A sell uses the short rate (second margin).
        check(__LINE__, cut_behind_liquidation, Side::Sell, 0.0);
        check(__LINE__, cut_after_cancel, Side::Sell, 0.0, 0.0, true);
        check(__LINE__, cut_after_cancel, Side::Sell, 0.5, 0.0, true);
        check(__LINE__, cut_after_cancel, Side::Sell, 0.0, 0.5, false);
        check(__LINE__, cut_after_cancel, Side::Sell, 0.5, 0.5, false);
        // A cover uses the long rate (first margin).
        // At zero equity the free buy is admitted and the paid buy is refused.
        check(__LINE__, partial_cover, 0.0, 0.5, 100.0, 0.0, true);
        check(__LINE__, partial_cover, 0.5, 0.5, 100.0, 0.0, false);
        check(__LINE__, clipped_cover_at_zero);
        // 4 * 3396.92 / 2 = 6793.84 fits 29000, whereas
        // 4 * 3393.59 / 2 = 6787.18 exceeds 5000, with either rate pair.
        check(__LINE__, partial_cover, 0.0, 0.5, 339692 * 0.01, 29000.0, true);
        check(__LINE__, partial_cover, 0.0, 0.5, 339359 * 0.01, 5000.0, false);
        check(__LINE__, partial_cover, 0.5, 0.0, 339692 * 0.01, 29000.0, true);
        check(__LINE__, partial_cover, 0.5, 0.0, 339359 * 0.01, 5000.0, false);
        check(__LINE__, cut_behind_liquidation, Side::Buy, -1.0);
        check(__LINE__, cut_after_cancel, Side::Buy, 0.0, 0.0, true);
        check(__LINE__, cut_after_cancel, Side::Buy, 0.0, 0.5, true);
        check(__LINE__, cut_after_cancel, Side::Buy, 0.5, 0.0, false);
        check(__LINE__, cut_after_cancel, Side::Buy, 0.5, 0.5, false);
        // Expected steps for the exact cut, the larger order and the entry.
        across_six(Side::Buy, 0, 0, 6, 8, 9);
        across_six(Side::Sell, 0, 0, 6, 8, 9);
        across_six(Side::Buy, 0, 0.5, 6, 8, 9);
        across_six(Side::Sell, 0, 0.5, 0, 0, 0);
        across_six(Side::Buy, 0.5, 0, 0, 0, 0);
        across_six(Side::Sell, 0.5, 0, 6, 8, 9);
        across_six(Side::Buy, 0.5, 0.5, 0, 0, 0);
        across_six(Side::Sell, 0.5, 0.5, 0, 0, 0);
        for (const auto side : {Side::Buy, Side::Sell}) {
            check(__LINE__, exact_cut_at_zero, side, 0.0);
            check(__LINE__, exact_cut_at_zero, side, 0.5);
            equal_fits(side);
            reduction(side);
            dearer_held_side(side);
            cheaper_turn(side);
            slipped_price(side, 0);
            slipped_price(side, 1);
            older_order(side);
            recall_after_limit(side);
            opening_price(side);
            tick_price(side);
            size_of_call(side);
            between_lots(side);
            refused_call(side);
            entry_before_stop(side, false);
            entry_before_stop(side, true);
            // 6.25% = 1/16 of the value, 4 at 100, 1 at a gain of 16, 3 at a loss of 4.
            fees(side, Terms::Percent, 6.25, 400.0 / 16, (100 + sign(side) * 16) / 16.0,
                 3 * (100 - sign(side) * 4) / 16.0);
            fees(side, Terms::PerUnit, 2, 4 * 2, 2, 3 * 2);
            fees(side, Terms::PerOrder, 8, 8, 8, 8);
            oldest_trade(side);
            call_between_trades(side);
            taken_trade(side);
            shared_fee(side);
            half_limits(side);
            currency(side);
            zero_margin(side);
            resume(side);
            after_entry(side);
            through_exit(side);
            entry_fee(side);
            other_fill(side);
            same_price(side);
            split_close(side);
            resume_prices(side);
        }
        if (failed) return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
