// When does an exit that has lost units get them back? The rules stand in
// docs/order-machine.md, "Units of an exit, and the look at a lot's exits". The first
// row, "beside the old record" and the last three have the shape of programs recorded on
// TradingView, with prices and sizes of our own.
#include <pineforge/order_money.hpp>

#include "order_words.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

const Group pair{Group::Reduce, "pair"};

// Ten units opened at 100, long or short. Points count toward the profit: at(8)
// is 108 for the long and 92 for the short.
struct Position {
    const int d;
    const bool fifo;
    Account account;
    pine::orders::Desk m;

    Position(int d, bool fifo)
        : d(d), fifo(fifo), account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo}),
          m({1, 1}, &account) {
        m.jump(100);
        m.start();
        m.order({"L", "L"}, with(), 10);
        CHECK(m.jump(100).size() == 1 && m.held() == d * 10);
        m.start();
    }

    double at(double points) const { return 100 + d * points; }
    Side with() const { return d > 0 ? Side::Buy : Side::Sell; }
    Side against() const { return d > 0 ? Side::Sell : Side::Buy; }

    void exit(const char* id, QuantityIntent units, std::vector<Leg> legs, Group group = pair) {
        m.exit({id, id, 0, 0, From::NextPoint, std::move(group)}, {"L"}, units, std::move(legs));
    }

    // J is an order of the script that takes units out of the lot. Sent again
    // with a price it waits for that price, but what it took at first stays
    // taken until the next calculation.
    void take(double units, double later, double points) {
        m.order({"J", "J"}, against(), units);
        m.order({"J", "J"}, against(), later, {Price::Limit, at(points)});
    }
};

// The price goes to eight points. Only this exit trades there.
void expect(Position& p, const char* id, Steps units, Steps left) {
    const auto fills = p.m.point(p.at(8));
    CHECK(fills.size() == 1 && fills[0].terms.key == id && fills[0].steps == units);
    CHECK(p.m.held() == p.d * left);
}

// X asks for the whole lot and gets what the script's own orders leave it. The next
// price fills J, the stop S and X, in this order. S lowers X by its two units, but both
// sales have changed what X asks for, so X gets again all that is left to it.
void a_smaller_claim(Position& p) {
    const struct { double first, later; const char* stop; bool grouped; Steps from_long, from_short; } rows[] = {
        // Called again with three, J plays the difference into the book, and 3 - 5 = -2 is
        // a sale for either side. The long is left 10 - 5 - 2 = 3, the short 10 - 5 + 2 = 7.
        // X was made with seven there and asks for the last five.
        {5, 3, "S", true, 3, 5},
        {5, 3, "S", false, 3, 5},
        // The stop takes J's id. What J played at first stays taken: 10 - 7 = 3.
        {7, 0, "J", true, 3, 3},
        // Only J's three are taken, so X was made with seven.
        {0, 3, "S", true, 5, 5},
    };
    for (const auto& row : rows) {
        Position q(p.d, p.fifo);
        if (row.first) q.m.order({"J", "J"}, q.against(), row.first);
        if (row.later) q.m.order({"J", "J"}, q.against(), row.later);
        q.m.order({row.stop, row.stop, 0, 0, From::NextPoint, row.grouped ? pair : Group{}},
                  q.against(), 2, {Price::Stop, q.at(8)});
        q.exit("X", QuantityIntent::all(), {{Price::Limit, q.at(-8)}});
        const auto fills = q.m.jump(q.at(1));
        CHECK(fills.size() == (row.later ? 3 : 2) && fills[fills.size() - 2].steps == 2);
        const Steps sold = q.d > 0 ? row.from_long : row.from_short;
        CHECK(fills.back().terms.key == "X" && fills.back().steps == sold);
        CHECK(q.m.held() == q.d * (10 - row.later - 2 - sold));
    }
}

// J leaves four of the ten units. B asks for five and gets four. Then A sells at
// its stop and lowers B by as much. C's trail starts at three points, and its
// first price brings a look at the lot.
void lower_b(Position& p, Steps units) {
    p.take(6, 1, 50);
    p.exit("A", QuantityIntent::units(units), {{Price::Stop, p.at(-4)}});
    p.exit("B", QuantityIntent::units(5), {{Price::Limit, p.at(8)}});
    p.exit("C", QuantityIntent::all(), {{Price::Trail, p.at(3), false, 20}}, {});
    const auto fills = p.m.point(p.at(-4));
    CHECK(fills.size() == 1 && fills[0].terms.key == "A" && fills[0].steps == units);
}

// The next calculation starts from the eight units that are held. B can have all
// its five now, no longer only four.
void more_units_left(Position& p) {
    lower_b(p, 2);
    p.m.start();
    p.exit("C", QuantityIntent::all(), {{Price::Trail, p.at(3), false, 20}}, {});
    expect(p, "B", 5, 10 - 2 - 5);
}

// A sells five and leaves B nothing. The same call for B leaves it so.
void same_call_at_zero(Position& p) {
    const auto call = [&] { p.exit("B", QuantityIntent::units(5), {{Price::Limit, p.at(8)}}); };
    p.exit("A", QuantityIntent::units(5), {{Price::Stop, p.at(-4)}});
    call();
    CHECK(p.m.point(p.at(-4)).size() == 1);
    p.m.start();
    call();
    CHECK(p.m.point(p.at(8)).empty() && p.m.held() == p.d * (10 - 5));
}

// B asks for half of ten. A sells two and lowers it, then J sells four. The lot
// has four units left, so B asks for four now and no longer for five.
void share_of_a_smaller_lot(Position& p) {
    p.exit("A", QuantityIntent::units(2), {{Price::Stop, p.at(-4)}});
    p.exit("B", QuantityIntent::fraction(1, 2), {{Price::Limit, p.at(8)}});
    CHECK(p.m.point(p.at(-4)).size() == 1);
    CHECK(p.m.point(p.at(2)).size() == 1 && p.m.held() == p.d * (10 - 2 - 4));
}

// B was made with five. Four is another number, so it gets all four.
void share_that_got_all(Position& p) {
    p.m.order({"J", "J"}, p.against(), 4, {Price::Limit, p.at(2)});
    share_of_a_smaller_lot(p);
    expect(p, "B", 4, 0);
}

// X is made with four, and B's purchase in the group leaves it nothing. Called for
// seven, its order stands beside the record of four. S then sells two units of the
// same lot and lowers X. The look after that sale gives X all its seven again.
void beside_the_old_record(Position& p) {
    const auto call = [&](double units) {
        p.exit("X", QuantityIntent::units(units), {{Price::Limit, p.at(8)}});
    };
    call(4);
    p.m.order({"B", "B", 0, 0, From::NextPoint, pair}, p.with(), 3, {Price::Stop, p.at(1)});
    CHECK(p.m.point(p.at(1)).size() == 1 && p.m.held() == p.d * (10 + 3));
    p.m.start();
    call(7);
    p.m.order({"S", "S", 0, 0, From::NextPoint, pair}, p.against(), 2, {Price::Limit, p.at(2)});
    CHECK(p.m.point(p.at(2)).size() == 1);
    expect(p, "X", 7, 10 + 3 - 2 - 7);
}

// J takes the ten units of L. X gets the five that are left then, those of M, and J takes
// them, too. S sells five and leaves X nothing. A better price of X's trail finds no unit left
// and moves no order, so it changes nothing, also where it comes before S and X still has its
// five. They stay on record: with ten units held the same call leaves X at nothing.
void nothing_left_for_a_better_price(Position& p) {
    for (const bool before : {false, true}) {
        Position q(p.d, p.fifo);
        const auto call = [&] {
            q.exit("X", QuantityIntent::units(5),
                   {{Price::Stop, q.at(-4)}, {Price::Trail, q.at(-9), false, 20}});
        };
        q.m.order({"M", "M"}, q.with(), 5);
        CHECK(q.m.jump(100).size() == 1 && q.m.held() == q.d * (10 + 5));
        q.m.start();
        q.take(10, 1, 50);
        call();
        q.take(5, 1, 50);
        q.m.order({"S", "S", 0, 0, From::NextPoint, pair}, q.against(), 5, {Price::Limit, q.at(4)});
        if (before) CHECK(q.m.point(q.at(3)).empty() && q.m.lots().at(0).exits.at(0).work.at(0).steps == 5);
        CHECK(q.m.point(q.at(4)).size() == 1 && q.m.held() == q.d * (10 + 5 - 5));
        q.m.start();
        call();
        // expectation corrected: five units -> none, because a better price without a grant leaves
        // the five on record.
        CHECK(q.m.point(q.at(-4)).empty());
    }
}

// X asks for five and gets the four that are left, those of M. J takes these, too, and S
// sells four and leaves X nothing. The look behind S's own fill finds nothing left, and that
// ends the memory of the last call. So X called for four gets them, with or without the look
// that K's sale brings.
void nothing_left_behind_a_sale(Position& p) {
    for (const bool other : {false, true}) {
        Position q(p.d, p.fifo);
        const auto call = [&](double units) {
            q.exit("X", QuantityIntent::units(units), {{Price::Stop, q.at(-4)}});
        };
        q.m.order({"M", "M"}, q.with(), 4);
        CHECK(q.m.jump(100).size() == 1 && q.m.held() == q.d * (10 + 4));
        q.m.start();
        q.take(10, 1, 50);
        call(5);
        q.take(4, 1, 50);
        q.m.order({"S", "S", 0, 0, From::NextPoint, pair}, q.against(), 4, {Price::Limit, q.at(2)});
        if (other) q.m.order({"K", "K"}, q.against(), 1, {Price::Limit, q.at(3)});
        CHECK(q.m.point(q.at(2)).size() == 1);
        CHECK(q.m.point(q.at(3)).size() == std::size_t(other));
        CHECK(q.m.held() == q.d * (10 + 4 - 4 - other));
        q.m.start();
        call(4);
        // expectation corrected without K: none -> four units, because the look behind the fill that
        // has emptied X counts like any other.
        const auto fills = q.m.point(q.at(-4));
        CHECK(fills.size() == 1 && fills[0].terms.key == "X" && fills[0].steps == 4);
    }
}

// T would turn the position. The account refuses it at the open, but what T took out of
// the book stays taken until the next calculation. J sells three of the ten units, at the
// same open or later in the bar. The look after that sale gives X nothing. Behind the
// next calculation the look after K's sale gives X all that is left.
void after_a_refused_turn(Position& p) {
    for (const bool turn : {true, false})
        for (const bool later : {false, true}) {
            Position q(p.d, p.fifo);
            q.exit("X", QuantityIntent::all(), {{Price::Stop, q.at(-10)}}, {});
            // A hundred new units take all the money at 100, and at 101 it's too little.
            if (turn) q.m.order({"T", "T"}, q.against(), 10 + 100);
            q.m.order({"J", "J"}, q.against(), 3, later ? Price{Price::Limit, q.at(2)} : Price{});
            const auto open = q.m.jump(101);
            CHECK(open.size() == std::size_t(turn) + !later);
            CHECK(!turn || (open[0].terms.key == "T" && open[0].refused));
            CHECK(!later || q.m.point(q.at(2)).size() == 1);
            CHECK(q.m.held() == q.d * (10 - 3));

            Steps left = 10 - 3;
            if (turn) {
                CHECK(q.m.point(q.at(-10)).empty());
                q.m.start();
                q.m.order({"K", "K"}, q.against(), 2, {Price::Limit, q.at(4)});
                CHECK(q.m.point(q.at(4)).size() == 1);
                left -= 2;
            }
            const auto stop = q.m.point(q.at(-10));
            CHECK(stop.size() == 1 && stop[0].terms.key == "X" && stop[0].steps == left);
            CHECK(q.m.held() == 0);
        }
}

} // namespace

int main() {
    const struct { const char* name; void (*run)(Position&); } rows[] = {
        {"a smaller claim", a_smaller_claim},
        {"more units left", more_units_left},
        {"same call, nothing left", same_call_at_zero},
        {"share of a smaller lot, got all", share_that_got_all},
        {"beside the old record", beside_the_old_record},
        {"nothing left for a better price", nothing_left_for_a_better_price},
        {"nothing left behind a sale", nothing_left_behind_a_sale},
        {"after a refused turn", after_a_refused_turn},
    };
    bool good = true;
    for (const auto& row : rows)
        for (const int d : {1, -1})
            for (const bool fifo : {true, false}) {
                try {
                    Position p(d, fifo);
                    row.run(p);
                } catch (const std::exception& error) {
                    std::cerr << "FAIL " << row.name << (d > 0 ? ", long" : ", short")
                              << (fifo ? ", FIFO: " : ", ANY: ") << error.what() << '\n';
                    good = false;
                }
            }
    return good ? 0 : 1;
}
