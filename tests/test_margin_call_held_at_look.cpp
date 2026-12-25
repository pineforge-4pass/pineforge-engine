// docs/order-machine.md, "The margin call": four times the missing steps or one whole unit, "either
// at most as what is held at that look". The prices, the sizes and the money here are our own.
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

struct Desk final : Host {
    Market market{1, 1};
    Account account;
    pine::orders::Desk machine{market, &account};
    Run run{machine, {}, *this};
    std::vector<Fill> fills;

    explicit Desk(const Terms& terms, double step = 1) : market{step, 1}, account(market, terms) {}

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill& fill) override { fills.push_back(fill); }

    // The units of the margin calls that traded at this price, one entry for each fill.
    std::vector<Steps> called(double price) const {
        std::vector<Steps> units;
        for (const auto& fill : fills)
            if (fill.margin && !fill.refused && fill.price == price) units.push_back(fill.steps);
        return units;
    }
};

// Three lots of 2, 50 and 48 open at 100 on 6000, at half margin. At the extreme, 2000 stand
// against 3000 for the long and 4000 against 6000 for the short. A call takes all hundred units,
// the lot of 2 first. The look behind it does not count its loss yet:
//   long at 60:   6000 - 98 * 40 = 2080 against 98 * 30 = 2940. The 860 missing are the margin of
//                 1720 / 60 units. That is 28 whole steps, and four times that is 112.
//   short at 120: 6000 - 98 * 20 = 4040 against 98 * 60 = 5880. The 1840 missing are the margin of
//                 3680 / 120 units. That is 30 whole steps, and four times that is 120.
// Only 98 units are held there, so the new call counts 98. Behind the lot of 50 nothing is
// missing, 4000 against 1440 and 5000 against 2880. Behind the last lot nothing is held.
struct Shape {
    const char* name;
    Side side;
    double extreme, stop, limit; // the resting order arms at the stop and trades at the limit
};

const Shape shapes[] = {
    {"long", Side::Buy, 60, 61, 65},
    {"short", Side::Sell, 120, 119, 115},
};

// The resting order opens 110 the other way at a quarter margin, and nothing is missing at the
// close: 2000 against 1787.5 after the long, 4000 against 3162.5 after the short. The call then
// trades 98 of the 110. Without the resting order nothing is held at the close, and the call goes.
void after_the_last_lot(const Shape& shape, bool fifo, bool turned) {
    const bool buys = shape.side == Side::Buy;
    const auto other = buys ? Side::Sell : Side::Buy;
    Desk d({6000, 1, buys ? 0.5 : 0.25, buys ? 0.25 : 0.5, Terms::Percent, 0, fifo});
    d.machine.jump(100);
    d.machine.start();
    d.machine.order({"A", "A"}, shape.side, 2);
    d.machine.order({"B", "B"}, shape.side, 50);
    d.machine.order({"C", "C"}, shape.side, 48);
    if (turned) d.machine.order({"R", "R"}, other, 110, {Price::StopLimit, shape.stop, shape.limit});
    d.run.open(100);
    CHECK(d.fills.size() == 3 && d.machine.held() == (buys ? 100 : -100));
    d.run.move(shape.extreme);
    d.run.close(shape.limit);
    CHECK(d.called(shape.extreme) == (fifo ? std::vector<Steps>{100} : std::vector<Steps>{2, 50, 48}));

    const auto last = d.called(shape.limit);
    if (!turned) {
        CHECK(last.empty() && !d.machine.held() && d.machine.orders().empty());
        return;
    }
    const auto& call = d.fills.back();
    CHECK(last == std::vector<Steps>{98} && call.margin && call.side == shape.side);
    CHECK(d.machine.held() == (buys ? -12 : 12)); // 110 - 98
}

// A hundred units from 10 have gained 9000 at 100. There 61 more open, and the first lot is sold.
// The look behind it does not count its gain yet: 2250 against 61 * 50 = 3050. The 800 missing are
// the margin of 1600 / 100 units, or 16 whole steps, and four times that is 64. Only 61 units are
// held there. At 101 another 70 open, 11311 against 6615.5, before the look at 105 makes the order.
//   Oldest lots first: the call sells 61 of the 131.
//   From every lot:    it sells 61 of each, so 9 of the 70 stay.
void before_the_position_grows(bool fifo) {
    Desk d({2250, 1, 0.5, 0.5, Terms::Percent, 0, fifo});
    d.machine.jump(10);
    d.machine.start();
    d.machine.order({"A", "A"}, Side::Buy, 100);
    d.run.open(10);
    d.run.close(99);
    d.machine.start();
    d.machine.order({"B", "B"}, Side::Buy, 61, {Price::Stop, 100});
    d.machine.order({"C", "C"}, Side::Buy, 70, {Price::Stop, 101});
    d.machine.exit({"X", "X"}, {"A"}, QuantityIntent::all(), {{Price::Limit, 100}});
    d.run.open(99);
    d.run.move(105);
    CHECK(d.fills.size() == 4 && d.fills[2].taken.size() == 1 && d.machine.held() == 131);
    d.run.close(105);
    CHECK(d.called(105) == (fifo ? std::vector<Steps>{61} : std::vector<Steps>{61, 61}));
    CHECK(d.machine.held() == (fifo ? 70 : 9));
}

// What is held at a look counts by the units that the money takes, "cut to whole steps by their
// decimal digits. In a very large position the last step can stay behind" (docs/order-machine.md,
// "The margin call"). That rule was recorded on TradingView, the positions here are made up.
//   4150000000.0018 units: 41,500,000,000,018 steps of 0.0001 come to 4150000000.0017996. One stays.
//   4150000000.0017 units: one step fewer comes to 4150000000.0017004, and none stays.
//   210000000008 units:    steps of one unit come to 210000000007.99997. One stays.
struct Large {
    const char* name;
    double step, units;
    Steps held, left;
};

const Large large[] = {
    {"steps of 0.0001", 0.0001, 4'150'000'000.0018, 41'500'000'000'018, 1},
    {"one step fewer", 0.0001, 4'150'000'000.0017, 41'500'000'000'017, 0},
    {"steps of one unit", 1, 210'000'000'008, 210'000'000'008, 1},
};

// 60 a unit carry the opening at 100 on half margin. At the extreme 70 a unit are lost, and the
// call takes all that it may. Back at 100 the money of what is left is missing too, and it goes.
void everything_held(const Large& row, Side side, bool fifo) {
    const double extreme = side == Side::Buy ? 30 : 170;
    Desk d({60 * row.units, 1, 0.5, 0.5, Terms::Percent, 0, fifo}, row.step);
    d.machine.jump(100);
    d.machine.start();
    d.machine.order({"A", "A"}, side, row.units);
    d.run.open(100);
    CHECK(std::abs(d.machine.held()) == row.held);
    d.run.move(extreme);
    d.run.move(100);
    CHECK(d.called(extreme) == std::vector<Steps>{row.held - row.left});
    d.run.close(100);
    CHECK(d.called(100) == std::vector<Steps>(row.left, 1));
    CHECK(!d.machine.held());
}

// Once the call is made it is limited "once more, to what is held by now" (the same section), and
// that is all of it. 120 a unit of A carry A from 10, or 200 for a short, and three times as many
// units of B at 100. There C ends A and two thirds of B. The look behind A does not count its gain
// yet: 120 against 150 for B. The 30 missing are the margin of 0.6 units for each of A's, and four
// times that is 2.4. Behind C only as many units as A had are held, and nothing is missing. The
// call takes them all, with the last step.
void fewer_than_at_the_look(Side side, bool fifo) {
    constexpr double units = 4'150'000'000.0018, three_times = 12'450'000'000.0054;
    constexpr Steps steps = 41'500'000'000'018;
    const double start = side == Side::Buy ? 10 : 200;
    Desk d({120 * units, 1, 0.5, 0.5, Terms::Percent, 0, fifo}, 0.0001);
    d.machine.jump(start);
    d.machine.start();
    d.machine.order({"A", "A"}, side, units);
    d.run.open(start);
    d.run.close(100);
    d.machine.start();
    d.machine.order({"B", "B"}, side, three_times);
    d.run.open(100);
    CHECK(std::abs(d.machine.held()) == 4 * steps && d.called(100).empty());
    d.run.close(100);
    d.machine.start();
    d.machine.order({"C", "C"}, other_side(side), three_times);
    d.run.open(100);
    CHECK(std::abs(d.machine.held()) == steps);
    d.run.close(100);
    CHECK(d.called(100) == std::vector<Steps>{steps} && !d.machine.held());
}
} // namespace

int main() {
    bool good = true;
    const auto check = [&](const std::string& name, const auto& test) {
        try {
            test();
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
            good = false;
        }
    };
    for (const bool fifo : {true, false}) {
        const std::string rule = fifo ? ", oldest lots first" : ", from every lot";
        for (const auto& shape : shapes) {
            check(shape.name + rule + ", turned", [&] { after_the_last_lot(shape, fifo, true); });
            check(shape.name + rule + ", not turned", [&] { after_the_last_lot(shape, fifo, false); });
        }
        check("position grows" + rule, [&] { before_the_position_grows(fifo); });
        for (const auto side : {Side::Buy, Side::Sell}) {
            const std::string where = (side == Side::Buy ? ", long" : ", short") + rule;
            for (const auto& row : large)
                check(row.name + where, [&] { everything_held(row, side, fifo); });
            check("fewer than at the look" + where, [&] { fewer_than_at_the_look(side, fifo); });
        }
    }
    return good ? 0 : 1;
}
