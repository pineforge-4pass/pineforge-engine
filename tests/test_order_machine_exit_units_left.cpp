// "A look leaves an exit with a price as its group has lowered it when the units it
// was last made with are what it claims now, or what it would get now, and none of
// its orders stands beside the old record. Otherwise the exit is made anew with all
// its units." This sentence of docs/order-machine.md explains the programs recorded
// on TradingView. The rows are derived from it, with prices and sizes of our own.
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
    Account account;
    pine::orders::Desk m;

    Position(int d, bool fifo)
        : d(d), account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo}),
          m({1, 1}, order_words::lot_rank, &account) {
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

// At the look B would get its four again.
void nothing_changed(Position& p) {
    lower_b(p, 2);
    CHECK(p.m.point(p.at(3)).empty());
    expect(p, "B", 4 - 2, 10 - 2 - 2);
}

// The same after a sale of four, which leaves B nothing: 4 - 4.
void nothing_changed_at_zero(Position& p) {
    lower_b(p, 4);
    CHECK(p.m.point(p.at(3)).empty() && p.m.point(p.at(8)).empty());
    CHECK(p.m.held() == p.d * (10 - 4));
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

// J leaves only four at first. B was made with the four that it asks for now.
void share_that_got_less(Position& p) {
    p.take(6, 4, 2);
    share_of_a_smaller_lot(p);
    expect(p, "B", 4 - 2, 4 - 2);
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

// X asks for five and gets four. A's sale leaves both its orders nothing. X's trail
// sees a better price and its stop comes back, beside the old record. At the same
// pause C's look compares each order with its record. The limit is what X would get
// now, so it stays empty.
void only_the_stop_comes_back(Position& p) {
    p.take(6, 1, 50);
    p.exit("A", QuantityIntent::units(4), {{Price::Limit, p.at(1)}});
    p.exit("X", QuantityIntent::units(5),
           {{Price::Limit, p.at(8)}, {Price::Trail, p.at(0), false, 10}});
    p.exit("C", QuantityIntent::all(), {{Price::Trail, p.at(1), false, 20}}, {});
    CHECK(p.m.point(p.at(1)).size() == 1);
    CHECK(p.m.point(p.at(8)).empty() && p.m.held() == p.d * (10 - 4));
}

// The script calculates a quarter of a point past the tick. X asks for five, gets four,
// and its trail starts from the tick. X would get its four again, so C's call leaves
// it alone, and its trail does not look at the quarter.
void trail_is_left_alone(Position& p) {
    CHECK(p.m.point(p.at(0.25)).empty());
    p.m.start();
    p.take(6, 1, 50);
    p.exit("X", QuantityIntent::units(5), {{Price::Trail, p.at(0), false, 10}}, {});
    p.exit("C", QuantityIntent::units(1), {{Price::Stop, p.at(-30)}}, {});
    const auto& x = p.m.lots().front().exits.front();
    CHECK(x.terms.key == "X" && x.made == 4 && x.trail.best == p.at(0));
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(Position&); } rows[] = {
        {"nothing changed", nothing_changed},
        {"nothing changed, nothing left", nothing_changed_at_zero},
        {"more units left", more_units_left},
        {"same call, nothing left", same_call_at_zero},
        {"share of a smaller lot, got all", share_that_got_all},
        {"share of a smaller lot, got less", share_that_got_less},
        {"beside the old record", beside_the_old_record},
        {"only the stop comes back", only_the_stop_comes_back},
        {"trail is left alone", trail_is_left_alone},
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
