#include <orders/exits.hpp>
#include <pineforge/order_run.hpp>

#include <cmath>
#include <cstddef>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pineforge::QuantityIntent;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template<class Broker>
struct WalkOn : Host, Money {
    Broker machine;
    Run run;
    std::function<void()> script;
    std::vector<Fill> fills;
    std::vector<double> looks;
    std::vector<Steps> balances;
    std::size_t send_at = 0;

    explicit WalkOn(When when = {}, Market market = {1, 1})
        : machine(market, this),
          run(machine, when, *this) {}

    Due booked(const Booked&, Steps waiting) override {
        return {waiting, std::numeric_limits<double>::infinity()};
    }
    Due look(double price, Steps waiting) override {
        looks.push_back(price);
        balances.push_back(machine.held());
        const bool send = looks.size() == send_at;
        return {send ? 1 : waiting, std::numeric_limits<double>::infinity(), send};
    }
    bool passed(double) override { return false; }
    void calculate(double, bool) override { if (script) script(); }
    void filled(const Fill& fill) override { fills.push_back(fill); }

    void hold(double price, double units = 1) {
        machine.start();
        machine.order({"lot", "lot"}, Side::Buy, units);
        const auto opened = machine.jump(price);
        require(opened.size() == 1 && opened.front().opened == units, "initial holding");
        machine.start();
    }
    void trail(double start, double offset) {
        machine.exit({"trail", "trail"}, {}, QuantityIntent::all(),
                     {{Price::Trail, start, false, offset}});
    }
    const Exit& exit() const { return machine.lots().at(0).exits.at(0); }
};
using Walk = WalkOn<Machine>;

// Point 3. A jump starts the trail but leaves a stop on the return path.
void return_to_start() {
    Walk w;
    w.hold(10);
    w.trail(12, 5);
    w.run.open(14);
    require(w.exit().trail.best == 14 && w.machine.next(14, 11) == 12, "skipped start lost");
    w.run.move(11);
    w.run.move(13);
    require(w.looks == std::vector<double>{14, 12, 11, 13}, "expected one stop at the start");
    require(w.fills.empty() && w.exit().work.at(0).level == 9, "return moved the stop");
}

// Point 3. Only starts left after the orders give the account an extra look.
void surviving_start() {
    Walk w({false, true});
    w.hold(10, 2);
    w.machine.exit({"first", "first"}, {}, QuantityIntent::units(1),
                   {{Price::Limit, 11}, {Price::Trail, 11, false, 1}});
    w.trail(12, 2);
    std::vector<std::size_t> at;
    w.script = [&] { at.push_back(w.looks.size()); };
    w.run.open(10);
    w.run.move(13);
    require(w.fills.size() == 1 && w.fills.front().price == 11, "limit did not trade first");
    require(w.looks == std::vector<double>{10, 12, 13}
            && at == std::vector<std::size_t>{1, 3}, "wrong stops before calculation");
}

// Point 3. An opening at the start stops before its calculation.
void opening_start() {
    Walk w({false, true});
    w.hold(10);
    w.trail(12, 1);
    w.script = [&] { require(w.looks.size() == 2, "calculation preceded the opening stop"); };
    w.run.open(12);
    require(w.looks == std::vector<double>{12, 12}, "missing opening stop");
}

// Derived from the rule; the old value had no TradingView reading.
// Rules 2b, 3b-c and 21a. The closing call spends the
// start's halt. Only the two closing looks follow the look on arrival.
void closing_start() {
    Walk w({false, false, true});
    w.hold(10);
    w.script = [&] { w.trail(12, 3); };
    w.run.open(11);
    w.run.close(12);
    require(w.looks == std::vector<double>{11, 12, 12, 12}, "wrong account looks at the close");
    require(!w.machine.next(13, 11), "closing start stopped twice");
}

// derived from rule 12b: 0.125 of a tick gives zero offset. The new
// trail starts at the booked tick (12c), so its stop joins the same
// closing round (16), before the final look (3a).
void stop_reached_before_last_look() {
    Walk w({false, false, true});
    w.script = [&] {
        w.machine.order({"lot", "lot"}, Side::Buy, 1);
        w.trail(9, pine::orders::trail_offset_ticks(0.125));
    };
    w.run.open(10);
    w.run.close(10.25);
    // expectation corrected: 1 -> 2, because the stop is reached at birth.
    require(w.fills.size() == 2 && w.fills.front().price == 10
            && w.fills.back().terms.key == "trail" && w.fills.back().price == 10
            && w.balances.back() == 0, "the closing round missed the zero-offset stop");
    w.run.open(8);
    require(w.fills.size() == 2, "the next opening traded the spent stop");
}

// Point 5. With its stop spent, the new lot needs the actual print.
void later_print() {
    Walk w({}, {1, 0.01});
    w.hold(12);
    w.trail(12.28, 0.02);
    w.run.open(12);
    w.run.move(12.35);
    w.machine.order({"add", "add"}, Side::Buy, 1);
    w.run.open(12.20);
    w.run.move(12.28);
    // expectation corrected: best 1228 * 0.01 -> none, because away from a start's halt the
    // chart's own price has to reach the start, which is one bit above this print.
    // docs/order-machine.md: "At ordinary prints use the raw chart price. Compare it with the
    // start tick times the tick size, including the last bit."
    require(w.exit().trail.start == 1228 * 0.01 && !w.exit().trail.best,
            "a print one bit short of the start started the trail");
    w.run.close(12.281);
    require(w.exit().trail.best == 12.281 && w.exit().work.at(0).level == 1226 * 0.01,
            "the better print did not improve the trail");
}

// Point 6. The older lot's fill spends only a matching start from this round.
void shared_call() {
    for (double opening : {10.0, 11.0}) {
        Walk w;
        w.hold(10);
        w.machine.exit({"trail", "trail"}, {}, QuantityIntent::all(),
                       {{Price::Trail, 1, true, 1}});
        w.run.open(10);
        w.run.move(15);
        w.machine.order({"add", "add"}, Side::Buy, 1);
        w.run.open(opening);
        require(w.fills.size() == 2 && w.fills[0].opened == 1
                && w.fills[1].owner && w.fills[1].price == opening, "wrong opening fills");
        const auto next = w.machine.next(opening, 13);
        require(opening == 10 ? !next : next == 12, "wrong start spent on the new lot");
    }
}

// Derived from the rule; the old value had no TradingView reading.
// Rule 2b. When the first trail fills, the second takes its
// place, where the halt at 12 has already been spent.
void closing_claim() {
    Walk w({false, false, true});
    w.hold(10);
    w.trail(12, 5);
    w.run.open(10);
    w.run.move(15);
    w.machine.order({"add", "add"}, Side::Buy, 1);
    w.run.open(11);
    w.script = [&] { w.trail(12, 3); };
    w.run.close(11);
    require(w.fills.size() == 2 && w.fills[1].owner && w.fills[1].price == 11,
            "older stop did not trade on close");
    require(!w.machine.next(11, 13), "second trail repeated the first place's halt");
}

// Point 6. Releasing a claim during the closing calculation makes
// a trail on an existing lot. The first lot's fill spends its halt.
void calculated_start() {
    Walk w({false, false, true});
    w.hold(10);
    w.trail(12, 5);
    w.run.open(10);
    w.run.move(15);
    w.machine.order({"add", "add"}, Side::Buy, 1);
    w.machine.exit({"hold", "hold"}, {"add"}, QuantityIntent::all(), {{Price::Limit, 30}});
    w.run.open(11);
    w.script = [&] {
        w.machine.cancel("hold");
        w.trail(12, 3);
    };
    w.run.close(11);
    require(w.fills.size() == 2 && w.fills[1].owner && w.fills[1].price == 11,
            "older stop did not trade on close");
    require(!w.machine.next(11, 13), "closing calculation kept the shared start");
}

// Point 6. The second round follows a calculation at an open, even
// across a save. A new claim belongs to that round, not the next price.
void opening_claim() {
    Walk w({true});
    w.hold(10);
    w.trail(12, 5);
    w.run.open(10);
    w.run.move(15);
    w.machine.order({"add", "add"}, Side::Buy, 1);
    w.machine.exit({"hold", "hold"}, {"add"}, QuantityIntent::all(), {{Price::Limit, 30}});
    w.script = [&] {
        w.machine.cancel("hold");
        w.trail(12, 3);
    };
    w.run.open(11);
    WalkOn<pineforge::order_machine::Machine> resumed({true});
    resumed.machine.restore(w.machine.state());
    resumed.run.restore(w.run.kept());
    resumed.run.move(13);
    require(resumed.fills.size() == 1 && resumed.fills[0].owner && resumed.fills[0].price == 11,
            "older stop missed the opening reply");
    require(resumed.looks == std::vector<double>{13} && resumed.exit().trail.best == 13,
            "start survived the opening reply");
}

// Point 6. Slippage alone can start a trail but cannot spend another
// lot's halt. The market reached only 10 when the first lot booked 12.
void slipped_start() {
    Walk w({}, {1, 1, 2});
    w.machine.start();
    w.machine.order({"first", "first"}, Side::Buy, 1);
    w.trail(11, 3);
    w.run.open(10);
    w.machine.order({"add", "add"}, Side::Buy, 1);
    w.run.open(9);
    require(w.fills.size() == 3 && w.fills[0].price == 12 && w.fills[1].price == 11
            && w.fills[2].owner && w.fills[2].price == 7, "wrong slipped fills");
    require(w.machine.next(9, 12) == 11, "booking alone spent the start");
}

// Point 7. Equal raw prices give one print but two account looks and calculations.
void repeated_extreme() {
    Walk w({false, true});
    w.hold(10);
    int calls = 0;
    w.script = [&] { if (++calls == 1) w.trail(11, 2); };
    w.run.open(12.25);
    w.run.move(12.25);
    // The rule is recorded on TradingView: an extreme is a price for the
    // trails also when the bar opened at that very price.
    require(calls == 2 && w.looks.size() == 2 && w.exit().trail.best == 12.25,
            "the extreme at the opening price was no print");
    w.run.move(12.375);
    require(w.exit().trail.best == 12.375, "a different print on the same tick was lost");
}

// Point 8. The first call starts at the tick. The print comes with the look
// after the calculation.
void called_past_start() {
    Walk w;
    w.hold(10);
    w.script = [&] {
        w.trail(11, 2);
        require(w.exit().trail.best == 12, "looked twice inside the first call");
        w.trail(11, 2);
        // expectation corrected: 12.25 -> 12, because a trail that this calculation has
        // started sees no other price before it ends. Recorded on TradingView.
        require(w.exit().trail.best == 12, "the repeated call saw the print");
    };
    w.run.open(12);
    w.run.close(12.25);
    require(w.exit().trail.best == 12.25, "no look after the calculation");
    w.script = [&] {
        w.trail(10, 2);
        require(w.exit().trail.best == 12, "new start kept the previous best");
    };
    w.run.close(12);
}

// An entry the other way takes the units of an exit. Behind its cancel they come back only
// with the next look at a better price. So the look after the calculation has to find the
// print better than the tick at which this calculation has started the trail. Recorded on
// TradingView for a short lot; the prices here are our own.
void entry_taken_back(Side side, bool called_before) {
    Walk w;
    const double direction = side == Side::Buy ? 1 : -1;
    w.machine.start();
    w.machine.order({"lot", "lot"}, side, 10);
    w.run.open(40);
    w.script = [&] {
        if (called_before) w.trail(40 - direction * 5, 3);
        w.machine.entry({"turn", "turn"}, side == Side::Buy ? Side::Sell : Side::Buy, 10, 1);
        w.trail(40 - direction * 5, 3);
        w.machine.cancel("turn");
    };
    w.run.close(40 + direction * 7.25);
    w.script = {};
    // The stop stands 3 behind the print, at 4.25, which counts to 4.
    w.run.open(40 + direction * 7);
    w.run.move(40 + direction * 4);
    require(w.fills.size() == 2 && w.fills[1].terms.key == "trail" && w.fills[1].steps == 10
            && w.fills[1].price == 40 + direction * 4,
            "the exit did not get its units back after the calculation");
}

// A trail that ran before the calculation sees the print at a call, also where the tick
// would be the better price. Recorded on TradingView; the prices here are our own. That
// another offset leaves its best price alone is derived.
void called_while_running(Side side) {
    Walk w;
    const double direction = side == Side::Buy ? 1 : -1;
    const double print = 40 + direction * 7.75;
    w.machine.start();
    w.machine.order({"lot", "lot"}, side, 1);
    w.run.open(40);
    w.script = [&] { w.trail(40 + direction * 2, 3); };
    w.run.close(40 + direction * 5);
    w.script = [&] {
        // 7.75 less 3 counts to 4, and less 2 to 5. From the tick, 8, they would be 5 and 6.
        for (const double offset : {3, 2}) {
            w.trail(40 + direction * 2, offset);
            require(w.exit().trail.best == print
                    && w.exit().work.at(0).level == 40 + direction * (7 - offset),
                    "a running trail did not keep the print");
        }
    };
    w.run.close(print);
}

// Derived from the rule; the old value had no TradingView reading.
// Rules 2a-c and 12b-c. No start halted the move at
// the low, so the new trail sees the low after its booking.
void booked_first() {
    Walk w;
    w.machine.start();
    w.machine.order({"lot", "lot"}, Side::Buy, 1, {Price::Limit, 10});
    w.trail(9, 2);
    w.run.open(11);
    w.run.move(10.25);
    require(w.fills.size() == 1 && w.fills[0].price == 10 && w.exit().trail.best == 10.25,
            "expected a fill at 10 and a trail best at the low");
    w.run.move(11.375);
    require(w.exit().trail.best == 11.375, "the next print missed the new lot");
}

// Derived from the rule; the old value had no TradingView reading.
// Rules 2c, 3b-c and 12b-c. The new trail sees the
// close before the calculation. The later looks see the same price.
void closing_booking() {
    Walk w({false, false, true});
    w.machine.start();
    w.machine.order({"lot", "lot"}, Side::Buy, 1, {Price::Stop, 10});
    w.trail(9, 2);
    w.run.open(8);
    w.run.close(10.25);
    require(w.fills.size() == 1 && w.fills[0].price == 10 && w.exit().trail.best == 10.25,
            "expected a fill at 10 and a trail best at the close");
    w.run.open(10.25);
    require(w.exit().trail.best == 10.25, "the equal opening changed the closing best");
}

// Rule 12d. The last bit improves the booking without moving the stop.
void equal_booking() {
    Walk w({}, {1, 0.1, 0.1});
    w.machine.start();
    w.machine.order({"lot", "lot"}, Side::Sell, 1);
    w.trail(0.4, 0.3);
    w.run.open(0.4);
    const auto place = w.exit().work.at(0).place;
    w.run.move(0.3);
    // derived from the declared-tick rule: the chart low improves the best by one bit.
    require(w.exit().trail.best == 0.3 && w.exit().work.at(0).level == 6 * 0.1,
            "the chart low did not improve the best");
    require(w.exit().work.at(0).place == place, "the last bit moved the stop in the queue");
}

// Rule 12d. The first trail starts at its call, the next two at their fills.
void born_trail_last_bit(Side side) {
    // The rule is recorded on TradingView; the prices here are our own.
    const bool buy = side == Side::Buy;
    const int direction = buy ? 1 : -1;
    const double tick = buy ? 0.6 : 0.2;
    const double best = 24 * tick;
    const double extreme = std::nextafter(best, best + direction);
    const double stop = (24 - direction * 3) * tick;
    require(extreme == (buy ? 14.4 : 4.8), "expected the chart one bit beyond the tick");

    Walk w({true}, {1, tick});
    w.machine.start();
    w.machine.order({"first", "first"}, side, 1);
    const auto first = w.machine.jump(best).at(0).lot;
    w.machine.start();
    w.trail((24 - direction * 6) * tick, 3 * tick);
    w.machine.order({"second", "second"}, side, 1);
    w.machine.order({"third", "third"}, side, 1);
    // Rule 7. A close for no units puts the exits to sleep. Only a
    // better price can wake them on the way to the extreme.
    w.script = [&] { w.machine.close({"cut", "cut"}, {}, QuantityIntent::units(0)); };
    w.run.open(best);
    w.script = {};
    require(w.fills.size() == 2 && w.machine.lots().size() == 3, "expected two new lots");
    for (const auto& lot : w.machine.lots()) {
        const auto& exit = lot.exits.at(0);
        require(exit.asleep && exit.trail.best == best && exit.work.at(0).level == stop,
                "expected each trail to start at the tick and then sleep");
    }

    w.run.move(extreme);
    w.run.move((24 - direction * 4) * tick);
    require(w.fills.size() == 5 && w.machine.lots().empty(),
            "the last bit did not wake all three stops on the return");
    require(w.fills[2].owner == first && w.fills[3].owner == w.fills[0].lot
            && w.fills[4].owner == w.fills[1].lot, "stops traded out of order");
    for (std::size_t i = 2; i < w.fills.size(); ++i)
        require(w.fills[i].price == stop && w.fills[i].steps == 1, "wrong return fill");
}

// Rule 12d. Repeating a best that includes part of a tick cannot wake an exit.
void equal_chart_best() {
    // The rule is recorded on TradingView; the prices here are our own.
    Walk w;
    w.hold(36);
    w.trail(31, 3);
    w.run.open(36.25);
    w.run.close(36);
    w.machine.close({"cut", "cut"}, {}, QuantityIntent::units(0));
    require(w.exit().asleep && w.exit().trail.best == 36.25, "lost the fractional best");
    w.run.open(36);
    w.run.move(36.25);
    w.run.move(32);
    require(w.fills.empty() && w.exit().asleep, "the same chart price woke the stop");
}

// "Trails still look while asleep or without units" (docs/order-machine.md). So one that has not
// begun starts while its exit sleeps.
void start_asleep(Side side) {
    Walk w;
    const double direction = side == Side::Buy ? 1 : -1;
    w.machine.start();
    w.machine.order({"lot", "lot"}, side, 1);
    w.run.open(40);
    w.machine.start();
    w.trail(40 + direction * 5, 3);
    w.machine.close({"cut", "cut"}, {}, QuantityIntent::units(0));
    require(w.exit().asleep && !w.exit().trail.best, "NOT COMPARED: expected a sleeping exit");
    w.run.move(40 + direction * 5);
    require(w.exit().trail.best == 40 + direction * 5, "the sleeping trail missed its start");
    w.run.move(40 + direction * 2);
    require(w.fills.size() == 2 && w.fills[1].price == 40 + direction * 2 && w.machine.lots().empty(),
            "the woken stop did not trade three points behind");
}

// Rule 12c. Releasing a reservation during the calculation starts the
// trail before the caller can issue another order.
void calculation_remake(Side side) {
    Walk w;
    const double direction = side == Side::Buy ? 1 : -1;
    w.machine.start();
    w.machine.order({"lot", "lot"}, side, 3);
    w.run.open(40);
    w.machine.start();
    w.machine.exit({"reserve", "reserve"}, {}, QuantityIntent::all(),
                   {{Price::Limit, 40 + direction * 20}});
    w.trail(40 + direction * 2, 3);
    w.script = [&] {
        w.machine.cancel("reserve");
        const auto& exit = w.exit();
        require(exit.work.at(0).level == 40 + direction * 4,
                "cancel did not price the stop inside the calculation");
        require(exit.trail.best == 40 + direction * 7 && exit.work.at(0).steps == 3,
                "released trail missed its price or units");
    };
    w.run.close(40 + direction * 7);
}

// Rule 12c. Changing another exit's share remakes a trail that the same
// calculation has started. It keeps the tick of its own call.
void continuing_remake(Side side) {
    Walk w;
    const double direction = side == Side::Buy ? 1 : -1;
    const double print = 40 + direction * 7.375;
    w.machine.start();
    w.machine.order({"lot", "lot"}, side, 4);
    w.run.open(40);
    w.script = [&] {
        const auto reserve = [&](double units) {
            w.machine.exit({"reserve", "reserve"}, {}, QuantityIntent::units(units),
                           {{Price::Limit, 40 + direction * 20}});
        };
        reserve(2);
        w.trail(40 + direction * 2, pine::orders::trail_offset_ticks(2.25));
        const auto& exit = w.machine.lots().at(0).exits.at(1);
        // The offset drops its quarter tick before the call reaches the machine.
        require(exit.work.at(0).level == 40 + direction * 5, "first call missed the tick");
        reserve(1);
        // expectation corrected: the print -> the tick, because a trail that this calculation has
        // started sees no other price before it ends. Recorded on TradingView for its exit called
        // again and for a cancel; derived for the call of another exit.
        require(exit.work.at(0).level == 40 + direction * 5 && exit.work.at(0).steps == 3
                && exit.trail.best == 40 + direction * 7, "other call showed the print");
    };
    w.run.close(print);
}

// Rule 12c. A partial fill remakes the exit at its old stop. Only
// the following joint look can improve its best and move that stop.
void fill_remake(Side side) {
    Walk w;
    const double direction = side == Side::Buy ? 1 : -1;
    const double price = 40 + direction * 7;
    w.machine.start();
    w.machine.order({"lot", "lot"}, side, 3);
    w.run.open(40);
    w.machine.start();
    w.trail(40 + direction * 2, 3);
    w.run.move(40 + direction * 4);
    w.send_at = w.looks.size() + 1;
    w.machine.look(price);
    const auto cut = w.machine.margin_call(price);
    require(cut.size() == 1 && cut[0].margin && cut[0].steps == 1, "expected a partial fill");
    const auto& exit = w.exit();
    require(exit.work.at(0).steps == 2 && exit.work.at(0).level == 40 + direction
            && exit.trail.best == 40 + direction * 4, "fill moved the stop before the joint look");
    require(w.machine.point(price).empty(), "the improved stop traded too early");
    require(exit.trail.best == price && exit.work.at(0).level == 40 + direction * 4,
            "joint look missed the remade exit");
}

// Rules 7, 12b-d and 13, derived from the rule: a remade trail gains its last bit after the calls.
void remade_last_bit() {
    const double tick = 0.01;
    const double best = 1004 * tick;
    const double print = 10.04;
    const double stop = 1009 * tick;
    require(best != print, "expected the chart apart from the tick");
    require(std::nextafter(best, print) == print, "expected the chart next to the tick");

    Walk w({}, {1, tick});
    w.machine.start();
    w.machine.order({"lot", "lot"}, Side::Sell, 1);
    w.run.open(12);
    w.script = [&] {
        w.trail(10.5, 5 * tick);
        require(w.exit().trail.best == best && w.exit().work.at(0).level == stop,
                "the call did not start from the tick");
        w.trail(10.5, 5 * tick);
        require(w.exit().trail.best == best, "the remade trail took the last bit during the calls");
        w.machine.close({"cut", "cut"}, {}, QuantityIntent::units(0));
        require(w.exit().asleep, "the close did not put the exit to sleep");
    };
    w.run.close(print);
    require(w.exit().trail.best == print && w.exit().work.at(0).level == stop
            && !w.exit().asleep, "the look after the calls did not take the last bit");
    w.run.open(11);
    require(w.fills.size() == 2 && w.fills[1].price == 11 && w.machine.lots().empty(),
            "the woken stop did not trade at the next open");
}

// Point 8. A fill remakes a sleeping exit without moving its trail.
void remade_exit() {
    Walk w;
    w.hold(10, 3);
    w.machine.exit({"pair", "pair"}, {}, QuantityIntent::all(),
                   {{Price::Limit, 11}, {Price::Trail, 11, false, 0}});
    w.machine.order({"cut", "cut"}, Side::Sell, 1);
    w.run.open(12);
    require(w.fills.size() == 2 && w.fills[1].leg == 0 && w.fills[1].steps == 2
            && w.fills[1].price == 12, "the remade trail traded ahead of the limit");
}

// Point 10. The account sees the balance left by an immediate close.
void immediate_close() {
    Walk w;
    w.hold(10, 2);
    w.script = [&] {
        w.machine.close({"cut", "cut", 0, 0, From::ThisPoint}, {}, QuantityIntent::units(1));
    };
    w.run.open(10);
    w.run.close(11);
    require(w.balances == std::vector<Steps>{2, 2, 1} && w.fills.size() == 1
            && w.fills[0].price == 11, "the account looked before the close");
}

// Point 10. A margin fill at the close leaves the remade limit for the open.
void margin_alone() {
    Walk w;
    w.hold(10, 3);
    w.send_at = 2;
    w.script = [&] {
        w.machine.exit({"take", "take"}, {}, QuantityIntent::all(), {{Price::Limit, 11}});
        w.machine.order({"buy", "buy"}, Side::Buy, 1, {Price::StopLimit, 11, 9});
    };
    w.run.open(10);
    w.run.close(11);
    require(w.fills.size() == 1 && w.fills[0].margin && !w.machine.orders().at(0).armed,
            "another order joined the margin call");
    w.run.open(12);
    require(w.fills.size() == 2 && w.fills[1].steps == 2 && w.fills[1].price == 12,
            "the remade limit missed the next open");
}

// Point 10. A margin order takes its number even if it never trades.
void margin_numbers() {
    Walk w;
    w.hold(10, 3);
    w.send_at = 1;
    w.machine.look(10);
    // The rule is recorded on TradingView: numbers start at 0, no padding.
    require(w.machine.orders().at(0).terms.lot_id == "Margin call 0", "first margin id");
    w.machine.cancel_all();
    w.send_at = 2;
    w.machine.look(10);
    const auto fills = w.machine.margin_call(10);
    require(fills.size() == 1 && fills[0].margin && fills[0].terms.lot_id == "Margin call 1",
            "cancelled order did not take its number");
}

// Derived from the page. The older trail stops the descent at its start, 12, and the bid fills
// there. The low, 12.25, is a better price for the new lot, but it goes no farther than that start
// "measured the way the price moves" (docs/order-machine.md, "Trails"). So no trail looks at it.
// expectation corrected: 12.25 -> 12, because farther counts along the way, not by the lot's side.
void extreme_after_start() {
    Walk w;
    w.hold(14);
    w.trail(12, 5);
    w.machine.order({"add", "add"}, Side::Buy, 1, {Price::Limit, 12});
    w.run.open(14);
    w.run.move(12.25);
    const auto& lots = w.machine.lots();
    if (lots.size() != 2)
        throw std::runtime_error("NOT COMPARED: expected 2 lots, got " + std::to_string(lots.size()));
    if (lots[1].opened_at != 12)
        throw std::runtime_error("NOT COMPARED: expected a fill at 12, got "
                                 + std::to_string(lots[1].opened_at));
    require(lots[0].exits.at(0).trail.best == 14 && lots[1].exits.at(0).trail.best == 12,
            "a trail looked at a low that goes no farther than the start");
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(); } rows[] = {
        {"return to start", return_to_start}, {"surviving start", surviving_start},
        {"opening start", opening_start}, {"closing start", closing_start},
        {"stop reached before last look", stop_reached_before_last_look},
        {"later print", later_print}, {"shared call", shared_call},
        {"closing claim", closing_claim}, {"calculated start", calculated_start},
        {"opening claim", opening_claim},
        {"slipped start", slipped_start},
        {"repeated extreme", repeated_extreme}, {"called past start", called_past_start},
        {"exit, entry, exit, cancel, long", [] { entry_taken_back(Side::Buy, true); }},
        {"exit, entry, exit, cancel, short", [] { entry_taken_back(Side::Sell, true); }},
        {"entry, exit, cancel, long", [] { entry_taken_back(Side::Buy, false); }},
        {"entry, exit, cancel, short", [] { entry_taken_back(Side::Sell, false); }},
        {"called while running long", [] { called_while_running(Side::Buy); }},
        {"called while running short", [] { called_while_running(Side::Sell); }},
        {"booked first", booked_first}, {"closing booking", closing_booking},
        {"equal booking", equal_booking},
        {"born trail last bit long", [] { born_trail_last_bit(Side::Buy); }},
        {"born trail last bit short", [] { born_trail_last_bit(Side::Sell); }},
        {"equal chart best", equal_chart_best},
        {"start asleep long", [] { start_asleep(Side::Buy); }},
        {"start asleep short", [] { start_asleep(Side::Sell); }},
        {"remade exit", remade_exit},
        {"calculation remake long", [] { calculation_remake(Side::Buy); }},
        {"calculation remake short", [] { calculation_remake(Side::Sell); }},
        {"continuing remake long", [] { continuing_remake(Side::Buy); }},
        {"continuing remake short", [] { continuing_remake(Side::Sell); }},
        {"fill remake long", [] { fill_remake(Side::Buy); }},
        {"fill remake short", [] { fill_remake(Side::Sell); }},
        {"remade last bit", remade_last_bit},
        {"immediate close", immediate_close}, {"margin alone", margin_alone},
        {"margin numbers", margin_numbers},
        {"extreme after start", extreme_after_start},
    };
    int status = 0;
    for (const auto& row : rows) {
        try {
            row.run();
        } catch (const std::exception& e) {
            std::cerr << row.name << ": " << e.what() << '\n';
            status = 1;
        }
    }
    return status;
}
