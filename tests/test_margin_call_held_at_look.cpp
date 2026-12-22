// docs/order-machine.md, "The margin call": four times the missing steps or one whole unit, "either
// at most as what is held at that look". The prices, the sizes and the money here are our own.
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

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
    pine::orders::Desk machine{market, order_words::lot_rank, &account};
    Run run{machine, {}, *this};
    std::vector<Fill> fills;

    explicit Desk(const Terms& terms) : account(market, terms) {}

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
    }
    return good ? 0 : 1;
}
