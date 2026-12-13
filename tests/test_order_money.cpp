#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <cmath>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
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
        CHECK(it->call.key == want.key && it->margin == want.key.empty());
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
    CHECK(m.orders().at(0).call.highest == 300 / 3);
    fills(m.jump(100), {{"full", side, 3, 100}});
    m.start();
    m.entry({"more", "more"}, side, 1, 2); // (3 + 1) * 100 > 300
    m.order({"plain", "plain"}, other, 7); // (7 - 3) * 100 > 300
    CHECK(m.orders().empty());
    m.entry({"across", "across"}, other, 4, 2);
    CHECK(std::isinf(*m.orders().at(0).call.highest));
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
    CHECK(d.m.orders().at(0).call.highest > 100); // the price test still uses 0.3
    fills(d.m.jump(100), {{"half", opposite(side), 2, 100}});
    CHECK(d.m.held() == sign(side) * (4 - 2));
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
    CHECK(d.m.orders().at(0).call.highest == 100);
    fills(d.m.jump(100), {{"turn", opposite(side), 6, 100}});
    CHECK(d.m.held() == sign(opposite(side)) * 4);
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
    CHECK(gain.m.orders().at(1).call.highest == 100);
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

// Derived, not measured: a limit reached on a stretch skips the second test.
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
    CHECK(move.m.orders().at(0).margin && move.m.orders()[0].steps == 1);
    move.run.close(102); // at 101: 202 - (200 - 2) = 4, below one step
    fills(move.trades, {{"limit", Side::Buy, 2, 102}, {"", Side::Sell, 1, 101}});
    CHECK(move.m.held() == 2 - 1);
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
        if (cut == 6) CHECK(std::isinf(issued.call.highest.value()));
        else CHECK(issued.call.highest == (300 - fee) / ((6 - cut) * 0.5));
        d.account.rate(0.5);
        d.m.look(100); // need 150: even 300 - 101 covers it
        const auto& kept = waiting(d.m);
        CHECK(kept.place == issued.place && kept.steps == cut);
        // Under rule 21e, expectation corrected: 299 -> 149.5 and 498 -> 249,
        // because the issued call keeps its original rate after recovery.
        CHECK(kept.call.highest == issued.call.highest);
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
    CHECK(waiting(d.m).call.highest == (622 + 2 - 110 - 110.0 / 4 + 2 * 2 - 110) / (2 - 1));
    CHECK(d.m.projected() == sign(side) * (6 - 4)); // the reset sees both cuts
    CHECK(d.account.equity(price) == 622 + 6 * 2 - 3 * 110);
    fills(d.m.margin_call(price), {{"", opposite(side), 1, price}});
    CHECK(d.m.held() == sign(side) * (6 - 4 - 1));
}

// Recorded on TradingView with other numbers: only the cut wakes the stop.
void refused_call(Side side) {
    Desk d({500, 1, 1, 1, Terms::PerOrder, 75});
    d.hold(side, 5);
    const Side other = opposite(side);
    d.m.exit({"stop", "stop"}, {}, QuantityIntent::all(), {{Price::Stop, 107 + sign(side) * 1.0}});
    d.m.look(100);
    CHECK(waiting(d.m).call.highest == (500 - 75) / 4.0);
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
    CHECK(d.m.orders().at(0).call.highest == 100); // r(165 / 0.55) / 3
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
    CHECK(d.account.state().lots.at(0).fee == opened * 3 / 4);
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
    CHECK(book.lots.at(0).steps == sign(side) * 3 && book.lots[0].fee == 3);
    CHECK(book.lots.at(1).steps == sign(side) * 2 && book.lots[1].fee == 4);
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
    CHECK(waiting(m).steps == 1 && waiting(m).call.highest == 700 / (6 - 1));
    CHECK(m.projected() == m.held() && m.held() == sign(side) * 6);
    CHECK(d.account.state().lots.size() == 1 && d.account.state().lots[0].steps == m.held());
    m.look(100);
    CHECK(waiting(m).steps == 1 && waiting(m).call.highest == 680 / (6 - 1));
    fills(m.margin_call(100), {{"", opposite(side), 1, 100}});
}

// Derived, not measured: book the lot the exit actually cut.
void taken_trade(Side side) {
    Terms terms{1000, 1, 1, 1, Terms::PerOrder, 4};
    terms.oldest_first = false;
    Desk d(terms);
    cut_second(d, side);
    const auto& book = d.account.state();
    CHECK(book.lots.at(0).steps == sign(side) * 4 && book.lots[0].fee == 4);
    CHECK(book.lots.at(1).steps == sign(side) && book.lots[1].fee == 2);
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
    CHECK(d.account.state().lots.at(0).fee == 8 / 4);
    CHECK(d.account.equity(p) == 600 + 3 * 8 - 3 * 8);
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
    CHECK(d.m.orders().at(0).call.highest == 5000 / (50 * 0.5) / 2);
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

// Derived, not measured: zero margin has neither a price limit nor a call.
void zero_margin(Side side) {
    Desk d({1, 1, 0, 0});
    d.m.entry({"entry", "entry"}, side, 2, 1);
    d.m.order({"order", "order"}, side, 1);
    CHECK(std::isinf(*d.m.orders().at(0).call.highest));
    CHECK(std::isinf(*d.m.orders().at(1).call.highest));
    d.run.open(101);
    d.run.move(101 - sign(side) * 5);
    d.run.close(101 - sign(side) * 6);
    fills(d.trades, {{"entry", side, 2, 101}, {"order", side, 1, 101}});
    CHECK(d.account.equity(101 - sign(side) * 6) == 1 - 3 * 6);
    CHECK(d.m.orders().empty());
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
    saved.m.restore(live.m.state());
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
    saved.m.restore(live.m.state());
    saved.account.restore(live.account.state());
    for (auto* d : {&live, &saved}) {
        d->m.jump(entry);
        const auto trades = d->account.closed();
        CHECK(trades.size() == 2);
        CHECK(trades[0].run_up == 7 - 2 && trades[0].drawdown == -3 - 2);
        CHECK(trades[1].run_up == 0 && trades[1].drawdown == 0);
    }
}

} // namespace

int main() {
    try {
        quoted_levels();
        inside_limit();
        margin_call_unit_value();
        for (const auto side : {Side::Buy, Side::Sell}) {
            equal_fits(side);
            reduction(side);
            dearer_held_side(side);
            cheaper_turn(side);
            slipped_price(side, 0);
            slipped_price(side, 1);
            older_order(side);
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
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
