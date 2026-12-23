// SPDX-License-Identifier: Apache-2.0
// "book() trades the same for a receiver that needs no more than what has moved."
// (Machine::Take, include/pineforge/order_machine.hpp)
//
// One book is played twice. The first receiver takes each turn whole, the second has
// what has moved written into a Deal of its own. Both see the same trades in the same
// order and leave the same lots, orders and postings behind. Only the first keeps rows.
#include "native_current_fixture.hpp"

#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>

#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace r4_test;
namespace om = pineforge::order_machine;

template<class Cuts>
void write_cuts(std::ostream& out, const Cuts& cuts) {
    for (const auto& cut : cuts)
        out << " [" << cut.lot << ' ' << cut.steps << ' ' << cut.index << ' ' << cut.remaining << ' '
            << cut.opened_at << ' ' << cut.opening << ']';
}

// A Fill and a Deal have these in common. The words of the order stand in a Fill alone.
template<class Trade>
std::string words(const om::Name& key, std::optional<double> highest, const Trade& trade) {
    std::ostringstream out;
    out << key.text() << (trade.side == om::Side::Buy ? " buys " : " sells ") << trade.steps
        << (trade.refused ? ", refused, at " : " at ") << trade.price << " from " << trade.raw_price
        << " order " << trade.price_order.kind << ' ' << trade.price_order.level
        << " highest " << highest.value_or(-1) << " opens " << trade.opened
        << " leaves " << trade.left << " place " << trade.place;
    write_cuts(out, trade.taken);
    return out.str();
}

// Counts the trades that it tells of.
struct Book final : om::Machine {
    using om::Machine::Machine;
    std::size_t told = 0;
    void executed(const om::Fill& fill) override { told += !fill.refused; }
};

// Writes down what it is told.
struct Purse final : om::Money {
    std::vector<std::string> postings;
    const om::Cuts* cuts = nullptr; // where those of the last close lie

    om::Due booked(const om::Booked& lot, om::Steps waiting) override {
        std::ostringstream out;
        out << (lot.opened ? "opens " : "closes ") << lot.lot << ' ' << lot.steps << " at " << lot.price
            << " place " << lot.place << " of " << lot.whole << " rest " << lot.rest;
        write_cuts(out, lot.taken);
        postings.push_back(out.str());
        if (!lot.opened) cuts = &lot.taken;
        return {waiting};
    }
    om::Due look(double, om::Steps waiting) override { return {waiting}; }
};

struct Played {
    std::vector<std::string> trades, postings, left;
    std::size_t rows = 0, told = 0;
};

Played play(bool whole) {
    Played played;
    Purse purse;
    om::Limits::Terms terms;
    terms.units = 10;
    const om::Limits limits(terms);
    // Two of slippage: a trade has two prices.
    Book book({1, 1, 2}, &purse, &limits);
    const auto receive = [&](const om::Order& order, double, double price, const om::Machine::Preferred& first,
                             const om::Machine::Take& take, std::size_t) {
        // One order gets a limit on its price only at its turn.
        const auto highest = order.terms.key == "dear" ? std::optional<double>(50) : order.terms.highest;
        if (whole) {
            const auto fill = take(order.steps, price, first, highest, {});
            played.trades.push_back(words(fill.terms.key, fill.terms.highest, fill));
            return;
        }
        const auto key = order.terms.key;
        om::Deal deal;
        take.book(deal, order.steps, price, first, highest, {});
        played.trades.push_back(words(key, highest, deal));
    };
    const auto note = [&] {
        std::ostringstream out;
        for (const auto& lot : book.lots())
            out << "lot " << lot.number << ' ' << lot.steps << " at " << lot.opened_at << "; ";
        for (const auto& order : book.orders())
            out << "order " << order.place << ' ' << order.steps << "; ";
        out << "tail " << book.state().tail;
        played.left.push_back(out.str());
    };
    const auto send = [&](om::Instruction terms, om::Side side, om::Steps units, om::Price price = {}) {
        book.place(book.quote(std::move(terms), side, units, price));
    };
    book.start_calculation(100);

    // Five lots, named by a text or by a number.
    for (const auto& id : {om::Name("a"), om::Name(12), om::Name("b"), om::Name(7), om::Name("a")})
        send({id, id}, om::Side::Buy, 2);
    played.rows += book.jump(100, receive).size();
    note();

    // Seven of these ten units: three lots whole and a part of the fourth. The
    // limit of the run refuses one order beside it, the limit on its price another.
    send({"cut", "cut"}, om::Side::Sell, 7);
    send({"much", "much"}, om::Side::Buy, 8);
    send({"dear", "dear"}, om::Side::Buy, 3);
    played.rows += book.jump(101, receive).size();
    note();

    // An exit takes the two lots that are left, each at its own turn.
    book.protect({{"exit", "exit"}, {}, QuantityIntent::all(), {{om::Price::Limit, 110}}});
    played.rows += book.point(110, false, receive).size();
    note();

    // Of a pair the one that trades ends the other.
    const om::Group pair{om::Group::Cancel, "pair"};
    send({"up", "up", om::From::NextPoint, pair}, om::Side::Buy, 3, {om::Price::Stop, 120});
    send({"down", "down", om::From::NextPoint, pair}, om::Side::Sell, 3, {om::Price::Stop, 90});
    played.rows += book.point(120, false, receive).size();
    note();

    // A sale closes these three units and opens two on the other side.
    send({"turn", "turn"}, om::Side::Sell, 5);
    played.rows += book.jump(119, receive).size();
    note();

    played.postings = std::move(purse.postings);
    played.told = book.told;
    return played;
}

void same_trades() {
    const auto taken = play(true), booked = play(false);
    // Five openings; the cut and two refusals; two exits; one of the pair; the turn.
    REQUIRE(taken.trades.size() == 12);
    CHECK(booked.trades == taken.trades);
    CHECK(booked.postings == taken.postings);
    CHECK(booked.left == taken.left);
    CHECK(taken.rows == 12 && taken.told == 10);
    CHECK(booked.rows == 0 && booked.told == 0);
}

// The account reads the cuts where the fill has them. A booking carries no copy.
void cuts_are_lent() {
    Purse purse;
    om::Machine book({1, 1}, &purse);
    om::Deal deal;
    const auto receive = [&](const om::Order& order, double, double price, const om::Machine::Preferred& first,
                             const om::Machine::Take& take, std::size_t) {
        take.book(deal, order.steps, price, first, {}, {});
    };
    book.start_calculation(100);
    for (const auto side : {om::Side::Buy, om::Side::Sell}) {
        book.place(book.quote({"order", "order"}, side, 2, {}));
        book.jump(100, receive);
    }
    REQUIRE(deal.taken.size() == 1);
    CHECK(purse.cuts == &deal.taken);
}

// One of a pair comes to its turn, a stop to buy.
struct Turn {
    const char* name;
    om::Steps held, steps;
    double at;                           // the price
    om::Funding::Size size;              // how its units were given
    std::optional<double> highest, most; // for its price, and for the units of the run
    om::Deal::Refusal refused;
    bool other;                          // the other of the pair waits on
};

using Size = om::Funding::Size;
constexpr om::Steps half = 5'000'000'000'000'000'000; // twice that is past 2^63 - 1

const Turn turns[] = {
    {"nothing is in the way", 1, 3, 120, Size::Turn, 121, 4, om::Deal::None, false},
    {"the count of the position", half, half, 120, Size::Turn, 121, {}, om::Deal::Count, true},
    {"a price of zero", 1, 3, 0, Size::Turn, 121, 4, om::Deal::NoPrice, true},
    {"a price of zero for units that money has bought", 1, 3, 0, Size::Money, 121, 4, om::Deal::NoPrice, true},
    {"a price of zero for units that the call has named", 1, 3, 0, Size::Units, 121, 4, om::Deal::None, false},
    {"a price of zero for more than what is held", -2, 3, 0, Size::Turn, 121, 4, om::Deal::NoPrice, true},
    {"a price of zero for all that is held", -3, 3, 0, Size::Turn, 121, 4, om::Deal::None, false},
    {"a limit of the run", 1, 3, 120, Size::Turn, 121, 3, om::Deal::Units, true},
    {"the highest price", 1, 3, 120, Size::Turn, 119, 4, om::Deal::TooHigh, false},
    {"the count before the price of zero", half, half, 0, Size::Turn, 121, {}, om::Deal::Count, true},
    {"the price of zero before the limit", 1, 3, 0, Size::Turn, 121, 3, om::Deal::NoPrice, true},
    {"the limit before the highest price", 1, 3, 120, Size::Turn, 119, 3, om::Deal::Units, true},
};

// "What was in the way, the first in this order", and "Only a price above terms.highest
// ends a script's cancel group" (Deal::refused), and "One that opens needs it above zero,
// unless its call has named the units" (Funding::takes), all in
// include/pineforge/order_machine.hpp.
//
// Red before: a deal said only that it was refused, and whoever owned the machine had to
// say which prices an order takes.
void refusal_says_why(const Turn& turn) {
    om::Limits::Terms terms;
    terms.units = turn.most;
    const om::Limits limits(terms);
    om::Machine book({1, 1}, nullptr, &limits);
    const auto send = [&](om::Instruction order, om::Side side, om::Steps units, om::Price price = {}) {
        book.place(book.quote(std::move(order), side, units, price));
    };
    const double start = turn.at - 20;
    book.start_calculation(start);
    send({"held", "held"}, turn.held < 0 ? om::Side::Sell : om::Side::Buy, std::abs(turn.held));
    book.jump(start);
    REQUIRE(book.held() == turn.held);

    const om::Group pair{om::Group::Cancel, "pair"};
    om::Instruction one{"one", "one", om::From::NextPoint, pair};
    one.funding = {om::Funding::At::Fill, turn.size};
    send(one, om::Side::Buy, turn.steps, {om::Price::Stop, turn.at});
    send({"other", "other", om::From::NextPoint, pair}, om::Side::Sell, 1, {om::Price::Stop, start - 10});
    REQUIRE(book.orders().size() == 2);
    om::Deal deal;
    book.point(turn.at, false, [&](const om::Order& order, double, double price,
                                   const om::Machine::Preferred& first, const om::Machine::Take& take,
                                   std::size_t) {
        take.book(deal, order.steps, price, first, turn.highest, {});
    });
    CHECK(deal.price == turn.at && deal.refused == turn.refused);
    CHECK(book.held() == (turn.refused ? turn.held : turn.held + turn.steps));
    CHECK(book.orders().size() == (turn.other ? 1u : 0u));
}

// The list keeps two cuts itself and the others elsewhere. No reader can tell.
void many_cuts() {
    om::Cuts cuts;
    const auto pool = om::storage::make_pool();
    for (int i = 1; i <= 5; ++i)
        cuts.push_back({om::Ticket(i), 10 * i, std::size_t(i), i, .5 * i, om::Ticket(7 * i)}, pool);
    const om::Cuts copy = cuts;
    cuts.clear();
    CHECK(cuts.empty() && cuts.begin() == cuts.end());
    REQUIRE(copy.size() == 5 && copy.front().lot == 1);
    int i = 0;
    for (const auto& cut : copy) {
        ++i;
        CHECK(cut.lot == om::Ticket(i) && cut.steps == 10 * i && cut.index == std::size_t(i)
              && cut.remaining == i && cut.opened_at == .5 * i && cut.opening == om::Ticket(7 * i));
    }
    CHECK(i == 5);
}
} // namespace

int main() {
    test("both ways to take a turn", same_trades);
    test("a booking lends the cuts", cuts_are_lent);
    test("more cuts than stay in place", many_cuts);
    for (const auto& turn : turns) test(turn.name, [&] { refusal_says_why(turn); });
    std::printf("test_order_machine_deal: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
