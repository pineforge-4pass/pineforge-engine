#include <orders/call.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include <cstddef>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pine::orders::Call;
using pine::orders::Leg;
using pineforge::QuantityIntent;

// Derived, not measured: synthetic prices and amounts. The recorded
// readings below give the order of events and the shares that trade.
// Positive offsets mean a gain on either side of the synthetic path.
struct Event {
    std::string what;
    double price;
    Steps units;
    std::size_t lots = 0;

    bool operator==(const Event& other) const {
        return what == other.what && price == other.price && units == other.units
            && lots == other.lots;
    }
};

std::ostream& operator<<(std::ostream& out, const Event& event) {
    return out << event.what << " at " << event.price << " units " << event.units
               << " lots " << event.lots;
}

Event calc(double price, Steps units, std::size_t lots) {
    return {"calculate", price, units, lots};
}

Event closing(double price, Steps units, std::size_t lots) {
    return {"closing", price, units, lots};
}

Call call(const std::string& name, From from = From::NextPoint) {
    Call request;
    request.key = request.lot_id = name;
    request.from = from;
    return request;
}

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Bar : Host {
    Side side;
    Side opposite;
    int direction;
    Machine machine;
    Run run;
    std::vector<std::function<void()>> script;
    std::function<bool(double)> at_point;
    std::vector<Event> events;
    std::vector<double> passes;
    std::size_t calculations = 0;
    std::size_t trades = 0;
    std::size_t closed = 0;

    Bar(Side initial, When when, Money* money = nullptr, double through = 0,
        double slippage = 0)
        : Bar(initial, when, Market{1, 1, slippage, through}, money) {}

    Bar(Side initial, When when, const Market& market, Money* money = nullptr)
        : side(initial), opposite(initial == Side::Buy ? Side::Sell : Side::Buy),
          direction(initial == Side::Buy ? 1 : -1),
          machine(market, money),
          run(machine, when, *this) {}

    double price(double p) const { return 100 + direction * p; }
    double offset(double p) const { return direction * (p - 100); }
    void open(double p) { run.open(price(p)); }
    void move(double p) { run.move(price(p)); }
    void close(double p) { run.close(price(p)); }

    // Set up a lot from before the part of the path under test.
    void hold(const std::string& id, double units, double at = 0) {
        machine.start();
        machine.order(call(id), side, units);
        const auto fills = machine.jump(price(at));
        require(fills.size() == 1 && fills.front().opened == units, "initial lot");
        machine.start();
    }

    void cover(const std::string& id, Leg leg) {
        machine.exit(call("exit"), {id}, QuantityIntent::all(), {leg});
    }

    bool passed(double p) override {
        passes.push_back(offset(p));
        return at_point && at_point(offset(p));
    }

    void calculate(double p, bool end) override {
        events.push_back({end ? "closing" : "calculate", offset(p),
                          direction * machine.held(), machine.lots().size()});
        const auto index = calculations++;
        if (index < script.size() && script[index]) script[index]();
    }

    void filled(const Fill& fill) override {
        events.push_back({fill.refused ? "refused" : fill.margin ? "margin" : fill.terms.key,
                          offset(fill.price), fill.side == side ? fill.steps : -fill.steps});
        if (!fill.refused) ++trades;
        closed += fill.taken.size();
    }

    void expect(int line, const std::vector<Event>& expected) const {
        if (events == expected) return;
        std::cerr << "line " << line << (side == Side::Buy ? " buy" : " sell") << '\n';
        for (const auto& event : expected) std::cerr << "expected " << event << '\n';
        for (const auto& event : events) std::cerr << "observed " << event << '\n';
        throw std::runtime_error("unexpected sequence");
    }
};

// Recorded on TradingView. One or two stop-limits arm on the way up
// and trade on the way back, the last exactly at the closing print.
void last_stretch(Side side, bool on_close, int count) {
    Bar b(side, {true, false, on_close});
    b.machine.start();
    if (count == 2)
        b.machine.order(call("near"), side, 1, {Price::StopLimit, b.price(6), b.price(4)});
    b.machine.order(call("far"), side, 1, {Price::StopLimit, b.price(7), b.price(2)});
    b.script = {[&] {
        b.machine.close(call("now", From::ThisPoint), {}, QuantityIntent::all());
        b.machine.entry(call("new"), side, 1, 4);
    }};
    b.open(0);
    b.move(-3);
    b.move(9);
    b.close(2);
    std::vector<Event> expected;
    if (count == 2) expected.push_back({"near", 4, 1});
    expected.push_back({"far", 2, 1});
    expected.push_back(closing(2, count, count));
    expected.push_back({"now", 2, -count});
    if (on_close) expected.push_back({"new", 2, 1});
    b.expect(__LINE__, expected);
    b.open(5);
    if (!on_close) {
        expected.push_back({"new", 5, 1});
        expected.push_back(calc(5, 1, 1));
    }
    b.expect(__LINE__, expected);
}

// Recorded on TradingView. The exit sent at every calculation on
// this bar bears the number of the only one, the closing calculation.
void numbered_exit(Side side, bool on_close) {
    Bar b(side, {true, false, on_close});
    b.machine.start();
    b.machine.entry(call("lot"), side, 1, 1, {Price::StopLimit, b.price(5), b.price(3)});
    b.script = {[&] {
        b.machine.exit(call(std::to_string(b.calculations)), {"lot"}, QuantityIntent::all(),
                       {{Price::Stop, b.price(-1)}});
    }};
    b.open(0);
    b.move(-4);
    b.move(7);
    b.close(1);
    b.open(-2);
    b.expect(__LINE__, {{"lot", 3, 1}, closing(1, 1, 1), {"1", -2, -1}, calc(-2, 0, 0)});
}

// Recorded on TradingView with other numbers. Drop the only stop,
// then drop just the limit of a bracket. A later stop at the same
// price still comes after the stop that stayed.
void omit_exit_prices(Side side, bool other_stop) {
    Bar b(side, {});
    b.hold("lot", 6);
    const Leg stop{Price::Stop, b.price(-4)};
    const Leg limit{Price::Limit, b.price(5)};
    const auto half = QuantityIntent::units(3);
    const auto wait_two_bars = [&] {
        for (int i = 0; i < 2; ++i) {
            b.open(0);
            b.close(0);
        }
    };
    b.cover("lot", stop);
    wait_two_bars();
    b.machine.exit(call("exit"), {"lot"}, QuantityIntent::all(), {});
    b.open(0);
    b.move(-6);
    b.close(0);
    b.expect(__LINE__, {closing(0, 6, 1), closing(0, 6, 1), closing(0, 6, 1)});
    // The rule is recorded: a call without a price keeps its claim and place and has no orders.
    require(b.machine.cover().size() == 1 && b.machine.lots().at(0).exits.size() == 1
            && b.machine.lots().at(0).exits.front().made == 6
            && b.machine.lots().at(0).exits.front().work.empty(),
            "the exit should keep all six units without a stop");

    b.events.clear();
    b.machine.exit(call("exit"), {"lot"}, half, {limit, stop});
    const auto place = b.machine.lots().at(0).exits.at(0).work.at(1).place;
    if (other_stop) b.machine.order(call("other"), b.opposite, 3, {Price::Stop, stop.level});
    wait_two_bars();
    b.machine.exit(call("exit"), {"lot"}, half, {stop});
    const auto& kept = b.machine.lots().at(0).exits.at(0).work;
    require(kept.size() == 1 && kept.front().place == place && kept.front().steps == 3,
            "dropping the limit disturbed the stop");
    b.open(0);
    b.move(7);
    b.move(-6);
    std::vector<Event> expected{closing(0, 6, 1), closing(0, 6, 1), {"exit", -4, -3}};
    if (other_stop) expected.push_back({"other", -4, -3});
    b.expect(__LINE__, expected);
}

// Prices made up; the rule is recorded. Both halves are based on the
// original size. Called without a price, the first half keeps its claim
// and place, so the second works only the units it leaves.
void release_half(Side side) {
    Bar b(side, {});
    b.hold("lot", 12);
    const auto half = QuantityIntent::fraction(1, 2);
    const Leg limit{Price::Limit, b.price(4)};
    b.machine.exit(call("first"), {"lot"}, half, {limit});
    b.machine.exit(call("second"), {"lot"}, half, {limit});
    b.machine.order(call("cut"), b.opposite, 4);
    b.open(0);
    const auto& exits = b.machine.lots().at(0).exits;
    require(exits.at(1).work.at(0).steps == 2, "the second half did not shrink");
    b.machine.exit(call("first"), {"lot"}, half, {});
    // The rule is recorded: a call without a price keeps its claim and place and has no orders.
    require(exits.size() == 2 && exits[0].made == 6 && exits[0].work.empty()
            && exits[1].made == 2 && exits[1].work.at(0).steps == 2,
            "the first half should leave two units for the second limit");
    b.machine.exit(call("first"), {"lot"}, half, {limit});
    b.move(6);
    // The rule is recorded: a call without a price keeps its claim and place and has no orders.
    b.expect(__LINE__, {{"cut", 0, -4}, {"second", 4, -2}, {"first", 4, -6}});
}

// Prices made up; the rule is recorded. A named call without a price
// claims the whole lot at its opening, ahead of the general limit.
void end_waiting_exit(Side side) {
    Bar b(side, {});
    b.machine.start();
    b.machine.entry(call("lot"), side, 7, 1, {Price::Stop, b.price(2)});
    b.cover("lot", {Price::Stop, b.price(-3)});
    b.cover("", {Price::Limit, b.price(5)});
    b.machine.exit(call("exit"), {"lot"}, QuantityIntent::all(), {});
    b.open(0);
    b.move(7);
    // The rule is recorded: a call without a price keeps its claim and place and has no orders.
    b.expect(__LINE__, {{"lot", 2, 7}});
}

// Prices made up; the rule is recorded. A waiting call can outlive the
// order that let it wait; a call without a price cannot end it then.
void end_after_withdrawal(Side side) {
    Bar b(side, {});
    b.machine.start();
    b.machine.entry(call("lot"), side, 5, 1, {Price::Stop, b.price(3)});
    b.cover("lot", {Price::Limit, b.price(6)});
    b.machine.cancel("lot");
    b.machine.exit(call("exit"), {"lot"}, QuantityIntent::all(), {});
    b.machine.entry(call("lot"), side, 5, 1);
    b.open(0);
    b.move(8);
    // The rule is recorded: a call without a price keeps its claim and place and has no orders.
    b.expect(__LINE__, {{"lot", 0, 5}, {"exit", 6, -5}});
}

// Prices made up; the rule is recorded. Where two calls gave a lot the
// same key, only the first exit is renewed. Called without a price, it
// keeps its claim and leaves the other lots and its group alone.
void end_one_claim(Side side) {
    Bar b(side, {});
    b.machine.start();
    b.machine.order(call("lot"), side, 8);
    b.machine.order(call("next"), side, 4);
    auto named = call("exit");
    auto other = call("other");
    named.group = other.group = {Group::Reduce, "pair"};
    b.machine.exit(named, {"lot"}, QuantityIntent::all(), {{Price::Stop, b.price(-4)}});
    b.cover("", {Price::Limit, b.price(5)});
    b.machine.order(other, b.opposite, 2, {Price::Limit, b.price(3)});
    b.open(0);
    b.machine.exit(named, {"lot"}, QuantityIntent::all(), {});
    b.move(7);
    // The rule is recorded: a call without a price keeps its claim and place and has no orders.
    b.expect(__LINE__, {{"lot", 0, 8}, {"next", 0, 4}, {"other", 3, -2}, {"exit", 5, -4}});
}

// Prices made up; the rule is recorded. A first call without a price
// claims the lot ahead of the later priced call.
void no_older_exit(Side side) {
    Bar b(side, {});
    b.hold("lot", 5);
    b.machine.exit(call("exit"), {"lot"}, QuantityIntent::all(), {});
    // The rule is recorded: a call without a price keeps its claim and place and has no orders.
    require(b.machine.cover().size() == 1 && b.machine.lots().at(0).exits.size() == 1
            && b.machine.lots().at(0).exits.front().made == 5
            && b.machine.lots().at(0).exits.front().work.empty(),
            "the first exit should claim all five units without an order");
    b.machine.exit(call("take"), {"lot"}, QuantityIntent::all(), {{Price::Limit, b.price(3)}});
    b.move(5);
    // The rule is recorded: a call without a price keeps its claim and place and has no orders.
    b.expect(__LINE__, {});
}

// Prices made up; the rule is recorded. A sleeping exit called without
// a price neither undoes the pending cut nor withdraws another order
// in its group.
void end_sleeping_exit(Side side) {
    Bar b(side, {});
    b.hold("lot", 9);
    auto stop = call("stop");
    auto other = call("other");
    stop.group = other.group = {Group::Reduce, "pair"};
    b.machine.exit(stop, {"lot"}, QuantityIntent::all(), {{Price::Stop, b.price(-3)}});
    b.machine.order(other, b.opposite, 2, {Price::Limit, b.price(4)});
    b.machine.order(call("cut"), b.opposite, 3);
    require(b.machine.lots().at(0).exits.at(0).asleep, "cut did not put the stop to sleep");
    b.machine.exit(stop, {"lot"}, QuantityIntent::all(), {});
    // The rule is recorded: a call without a price keeps its claim and place and has no orders.
    require(b.direction * b.machine.projected() == 6 && b.machine.lots().at(0).exits.size() == 1
            && b.machine.lots().at(0).exits.front().plan == 9
            && b.machine.lots().at(0).exits.front().made == 6
            && b.machine.lots().at(0).exits.front().work.empty(),
            "the pending cut should leave six of the nine planned units and no stop");
    b.cover("lot", {Price::Stop, b.price(-5)});
    b.open(0);
    b.move(6);
    b.move(-7);
    // The rule is recorded: a call without a price keeps its claim and place and has no orders.
    b.expect(__LINE__, {{"cut", 0, -3}, {"other", 4, -2}});
}

// Recorded on TradingView in December 2026 with other numbers:
// from +2 the price at +8 and the distance of 4 give one limit at +6.
void paired_limits(Side side, bool move_first) {
    Bar b(side, {});
    b.hold("lot", 8, 2);
    const auto send = [&](double level, double distance) {
        b.machine.exit(call("exit"), {"lot"}, QuantityIntent::all(),
                       {{Price::Limit, b.price(level)}, {Price::Limit, distance, true}});
    };
    send(8, 4);
    const auto& work = b.machine.lots().at(0).exits.at(0).work;
    const auto place = work.at(0).place;
    send(8, 4);
    require(work.size() == 1 && work.at(0).place == place && work[0].steps == 8
            && work[0].level == b.price(6), "repeating the limit changed its place or units");
    if (move_first) send(4, 4);
    else send(8, 1);
    require(work.size() == 1 && work.at(0).place > place && work[0].leg == (move_first ? 0u : 1u),
            "moving the nearer limit lost its leg or kept its place");
    b.open(2);
    b.move(10);
    b.expect(__LINE__, {{"exit", move_first ? 4.0 : 3.0, -8}});
}

// The group takes three units from the nearer limit. Repeating
// the call leaves the reduction in force.
void reduced_limits(Side side) {
    Bar b(side, {});
    b.hold("lot", 11);
    auto pair = call("pair");
    auto cut = call("cut");
    pair.group = cut.group = {Group::Reduce, "share"};
    const auto send = [&] {
        b.machine.exit(pair, {"lot"}, QuantityIntent::units(7),
                       {{Price::Limit, b.price(9)}, {Price::Limit, 4, true}});
    };
    send();
    b.machine.order(cut, b.opposite, 3, {Price::Limit, b.price(2)});
    b.open(0);
    b.move(3);
    const auto& work = b.machine.lots().at(0).exits.at(0).work;
    require(work.size() == 1 && work.at(0).steps == 4, "group missed the limit");
    b.machine.start();
    send();
    require(work.size() == 1 && work.at(0).steps == 4, "limit lost its reduction");
    b.move(10);
    b.close(1);
    b.expect(__LINE__, {{"cut", 2, -3}, {"pair", 4, -4}, closing(1, 4, 1)});
}

// Recorded on TradingView in December 2026 with other numbers:
// a distance giving the same stop leaves the two places alone.
void add_second_stop(Side side) {
    Bar b(side, {});
    b.hold("lot", 5, 2);
    const Leg stop{Price::Stop, b.price(-3)};
    const Leg limit{Price::Limit, b.price(7)};
    b.machine.exit(call("exit"), {"lot"}, QuantityIntent::all(), {stop, limit});
    const auto& work = b.machine.lots().at(0).exits.at(0).work;
    const auto limit_place = work.at(0).place;
    const auto stop_place = work.at(1).place;
    b.machine.exit(call("exit"), {"lot"}, QuantityIntent::all(),
                   {stop, limit, {Price::Stop, 5, true}});
    require(work.size() == 2 && work.at(0).place == limit_place && work.at(1).place == stop_place
            && work[1].leg == 0, "the same stop gained another place");
    b.open(2);
    b.move(-5);
    b.expect(__LINE__, {{"exit", -3, -5}});
}

// Recorded on TradingView. The quiet second extreme sets the best
// price for the trail. Its fill has only the closing calculation.
void trailing_exit(Side side, bool on_close) {
    Bar b(side, {true, false, on_close});
    b.hold("lot", 1);
    b.cover("lot", {Price::Trail, b.price(3), false, 4});
    b.script = {[&] { b.machine.entry(call("new"), side, 1, 1); }};
    b.open(0);
    b.move(-2);
    b.move(9);
    b.close(1);
    std::vector<Event> expected{{"exit", 5, -1}, closing(1, 0, 0)};
    if (on_close) expected.push_back({"new", 1, 1});
    b.expect(__LINE__, expected);
    b.open(3);
    if (!on_close) {
        expected.push_back({"new", 3, 1});
        expected.push_back(calc(3, 1, 1));
    }
    b.expect(__LINE__, expected);
}

// Recorded on TradingView with other numbers: the trail sees its
// start and the turn, but not the other exit's price between them.
void trail_past_limit(Side side) {
    struct Path : Bar {
        using Bar::Bar;
        void filled(const Fill& fill) override {
            Bar::filled(fill);
            if (fill.terms.key == "limit")
                require(machine.lots().at(0).exits.at(0).trail.best == price(5),
                        "the limit moved the trail");
        }
    };
    Path b(side, {});
    b.hold("lot", 3);
    b.machine.exit(call("trail"), {"lot"}, QuantityIntent::units(2),
                   {{Price::Trail, 5, true, 1}});
    b.machine.exit(call("limit"), {"lot"}, QuantityIntent::units(1),
                   {{Price::Limit, b.price(7)}});
    b.open(0);
    b.move(-2);
    b.move(9);
    b.close(3);
    b.expect(__LINE__, {{"limit", 7, -1}, {"trail", 8, -2}, closing(3, 0, 0)});
}

// A trail with its start at 3 is sent at a close of 4. "At its call a trail starts if the price here
// is at its start or beyond, and the tick here is its first best price": 4, so its stop is at 2. In a
// run where that price doesn't count, the next one starts it: 3, so its stop is at 1.
void trail_at_its_call(Side side, bool counts) {
    Market market{1, 1};
    market.trail_counts_call = counts;
    Bar b(side, {}, market);
    b.hold("lot", 1);
    b.script = {[&] { b.cover("lot", {Price::Trail, b.price(3), false, 2}); }};
    b.open(0);
    b.close(4);
    b.open(3);
    b.move(2);
    b.close(2);
    if (counts) {
        b.expect(__LINE__, {closing(4, 1, 1), {"exit", 2, -1}, closing(2, 0, 0)});
    } else {
        b.expect(__LINE__, {closing(4, 1, 1), closing(2, 1, 1)});
        require(b.machine.lots().at(0).exits.at(0).trail.best == b.price(3),
                "the trail counted the price of its call");
    }

    // Sent where the way turns it sees 4 in both runs, because the way goes on from there.
    Bar turn(side, {false, true}, market);
    turn.hold("lot", 1);
    turn.script = {{}, [&] { turn.cover("lot", {Price::Trail, turn.price(3), false, 2}); }};
    turn.open(0);
    turn.move(4);
    turn.close(0);
    turn.expect(__LINE__, {calc(0, 1, 1), calc(4, 1, 1), {"exit", 2, -1}, closing(0, 0, 0)});
}

// Recorded on TradingView. The entry brings a calculation at the
// second extreme. Its own stop or limit trades on the last stretch.
void covered_entry(Side side, bool on_close, bool stop) {
    Bar b(side, {true, false, on_close});
    const int d = stop ? 1 : -1;
    b.machine.start();
    b.machine.entry(call("lot"), side, 1, 1,
                    {stop ? Price::Stop : Price::Limit, b.price(6 * d)});
    b.cover("lot", {stop ? Price::Stop : Price::Limit, b.price(3 * d)});
    b.script = {{}, [&] { b.machine.entry(call("new"), side, 1, 1); }};
    b.open(0);
    b.move(-2 * d);
    b.move(8 * d);
    b.close(d);
    b.open(2 * d);
    std::vector<Event> expected{{"lot", 6.0 * d, 1}, calc(8 * d, 1, 1),
                                {"exit", 3.0 * d, -1}, closing(d, 0, 0),
                                {"new", on_close ? 1.0 * d : 2.0 * d, 1}};
    if (!on_close) expected.push_back(calc(2 * d, 1, 1));
    b.expect(__LINE__, expected);
}

// Recorded on TradingView. A market order, a stop, and one or two
// stop-limits. The last fills never add a fourth calculation.
void staggered_orders(Side side, bool on_close, bool pair) {
    Bar b(side, {true, false, on_close});
    b.machine.start();
    b.machine.order(call("market"), side, 1);
    b.machine.order(call("stop"), side, 1, {Price::Stop, b.price(2)});
    b.machine.order(call("first"), side, 1, {Price::StopLimit, b.price(4), b.price(3)});
    if (pair)
        b.machine.order(call("second"), side, 1, {Price::StopLimit, b.price(6), b.price(2)});
    b.open(0);
    b.move(-3);
    b.move(8);
    b.close(1);
    std::vector<Event> expected{{"market", 0, 1}, calc(0, 1, 1),
                                {"stop", 2, 1}, calc(8, 2, 2), {"first", 3, 1}};
    if (pair) expected.push_back({"second", 2, 1});
    expected.push_back(closing(1, pair ? 4 : 3, pair ? 4 : 3));
    b.expect(__LINE__, expected);
}

// Recorded on TradingView. A fill on each stretch, including the
// opening, makes four calculations. Two orders share the first level.
void each_stretch(Side side, bool on_close) {
    Bar b(side, {true, false, on_close});
    b.machine.start();
    b.machine.order(call("market"), side, 1);
    b.machine.order(call("one"), side, 1, {Price::Limit, b.price(-2)});
    b.machine.order(call("two"), side, 1, {Price::Limit, b.price(-2)});
    b.machine.order(call("stop"), side, 1, {Price::Stop, b.price(4)});
    b.machine.order(call("last"), side, 1, {Price::StopLimit, b.price(5), b.price(3)});
    b.open(0);
    b.move(-4);
    b.move(7);
    b.close(1);
    b.expect(__LINE__, {{"market", 0, 1}, calc(0, 1, 1), {"one", -2, 1}, {"two", -2, 1},
                        calc(-4, 3, 3), {"stop", 4, 1}, calc(7, 4, 4), {"last", 3, 1},
                        closing(1, 5, 5)});
}

// Recorded on TradingView. A resting stop fills at the opening or
// before either extreme. The next market order uses that stretch's end.
struct StopPath {
    double opening, first, second, fill, end, following;
    bool following_is_close;
};

constexpr StopPath paths[] = {
    {5, 8, -4, 5, 5, 8, false},
    {0, 8, -4, 3, 8, -4, false},
    {0, -4, 8, 3, 8, 1, true},
};

void after_stop(Side side, bool on_close, StopPath path, From from, bool all) {
    Bar b(side, {true, false, on_close});
    b.machine.start();
    b.machine.entry(call("lot"), side, 1, 1, {Price::Stop, b.price(3)});
    b.script = {[&] {
        b.machine.close(call("close", from), {all ? "" : "lot"}, QuantityIntent::all());
    }};
    b.open(path.opening);
    b.move(path.first);
    b.move(path.second);
    b.close(1);
    std::vector<Event> expected{{"lot", path.fill, 1}, calc(path.end, 1, 1),
                                {"close", path.end, -1}};
    if (!path.following_is_close) expected.push_back(calc(path.following, 0, 0));
    expected.push_back(closing(1, 0, 0));
    b.expect(__LINE__, expected);
}

// Recorded on TradingView. Add at the first calculation, then close
// both lots at the next. A plain close at the print can wait overnight.
void add_then_close(Side side, bool on_close, StopPath path, From from) {
    Bar b(side, {true, false, on_close});
    b.machine.start();
    b.machine.entry(call("lot"), side, 1, 2, {Price::Stop, b.price(3)});
    b.script = {
        [&] { b.machine.entry(call("add"), side, 1, 2); },
        [&] { b.machine.close(call("both", from), {}, QuantityIntent::all()); }
    };
    b.open(path.opening);
    b.move(path.first);
    b.move(path.second);
    b.close(1);
    b.open(6);
    std::vector<Event> expected{{"lot", path.fill, 1}, calc(path.end, 1, 1),
                                {"add", path.end, 1}};
    if (path.following_is_close) {
        expected.push_back(closing(1, 2, 2));
        if (on_close || from == From::ThisPoint) {
            expected.push_back({"both", 1, -2});
        } else {
            expected.push_back({"both", 6, -2});
            expected.push_back(calc(6, 0, 0));
        }
    } else {
        expected.push_back(calc(path.following, 2, 2));
        expected.push_back({"both", path.following, -2});
        if (path.end == path.opening) expected.push_back(calc(path.second, 0, 0));
        expected.push_back(closing(1, 0, 0));
    }
    b.expect(__LINE__, expected);
}

// Recorded on TradingView. An exit at the first extreme's approach
// leads to a new limit. At the second extreme its lot can be spent.
void second_extreme(Side side) {
    struct Example {
        int size;
        bool partial;
        From from;
        std::optional<Leg> exit;
        std::vector<Event> after;
    };
    const Leg ahead{Price::Limit, -2};
    const Leg passed_limit{Price::Limit, -9};
    const Leg passed_stop{Price::Stop, -5};
    const Example examples[] = {
        {1, false, From::NextPoint, ahead, {{"exit", -2, -1}, closing(1, 0, 0)}},
        {1, false, From::NextPoint, passed_limit, {{"exit", -7, -1}, closing(1, 0, 0)}},
        {1, false, From::NextPoint, passed_stop, {{"exit", -7, -1}, closing(1, 0, 0)}},
        {3, true, From::ThisPoint, ahead,
         {{"part", -7, -1}, {"exit", -2, -2}, closing(1, 0, 0)}},
        {3, true, From::NextPoint, ahead,
         {{"part", -7, -1}, {"exit", -2, -2}, closing(1, 0, 0)}},
        {3, true, From::ThisPoint, {}, {{"part", -7, -1}, closing(1, 2, 1)}},
    };
    for (const auto& e : examples) {
        Bar b(side, {true});
        b.hold("old", 1);
        b.cover("old", {Price::Limit, b.price(3)});
        b.script = {
            [&] { b.machine.entry(call("new"), side, e.size, 1, {Price::Limit, b.price(-4)}); },
            [&] {
                if (e.partial)
                    b.machine.close(call("part", e.from), {"new"}, QuantityIntent::units(1));
                if (e.exit) b.cover("new", {e.exit->kind, b.price(e.exit->level)});
            }
        };
        b.open(0);
        b.move(5);
        b.move(-7);
        b.close(1);
        std::vector<Event> expected{{"exit", 3, -1}, calc(5, 0, 0),
                                    {"new", -4, e.size}, calc(-7, e.size, 1)};
        expected.insert(expected.end(), e.after.begin(), e.after.end());
        b.expect(__LINE__, expected);
    }
}

// Recorded on TradingView. Lots of one name have different targets.
// With no gap the first calculation sees every exit; with a gap it
// sees just the exits the opening took, then the rest at the extreme.
void several_targets(Side side, bool on_close) {
    for (bool gap : {false, true}) {
        Bar b(side, {true, false, on_close});
        b.hold("lot", 1, -6);
        b.hold("lot", 1, -4);
        b.hold("lot", 1, -1);
        b.cover("lot", {Price::Limit, 8, true});
        b.open(gap ? 5 : 0);
        b.move(9);
        b.move(-2);
        b.close(1);
        if (gap) {
            b.expect(__LINE__, {{"exit", 5, -1}, {"exit", 5, -1}, calc(5, 1, 1),
                                {"exit", 7, -1}, calc(9, 0, 0), closing(1, 0, 0)});
        } else {
            b.expect(__LINE__, {{"exit", 2, -1}, {"exit", 4, -1}, {"exit", 7, -1},
                                calc(9, 0, 0), closing(1, 0, 0)});
        }
    }
}

// Recorded on TradingView. The older lot's target can be behind
// the price by the time the second lot gets its exit. Both fills
// still belong to the stretch that starts at the first extreme.
void newly_covered(Side side, bool on_close, bool passed) {
    Bar b(side, {true, false, on_close});
    b.hold("lot", 1, passed ? -13 : -9);
    b.machine.entry(call("lot"), side, 1, 2, {Price::Limit, b.price(-2)});
    b.script = {[&] { b.cover("lot", {Price::Limit, 8, true}); }};
    b.open(0);
    b.move(-4);
    b.move(9);
    b.close(1);
    b.expect(__LINE__, {{"lot", -2, 1}, calc(-4, 2, 2),
                        {"exit", passed ? -4.0 : -1.0, -1}, {"exit", 6, -1},
                        calc(9, 0, 0), closing(1, 0, 0)});
}

// Recorded on TradingView. At the print an immediate close goes
// first in either call order. Inside the bar the buys go first.
void close_and_add(Side side, bool on_close, bool inside, From from, bool add_first) {
    Bar b(side, {inside, false, on_close});
    b.machine.start();
    b.machine.entry(call("held"), side, 5, 2);
    const auto add = [&] { b.machine.entry(call("add"), side, 3, 2); };
    const auto cut = [&] {
        b.machine.close(call("cut", from), {"held"}, QuantityIntent::units(2));
    };
    b.script = {[&] {
        if (add_first) add();
        cut();
        if (!add_first) add();
    }};
    b.open(0);
    b.move(4);
    b.close(1);
    b.open(3);
    std::vector<Event> expected{{"held", 0, 5}, inside ? calc(0, 5, 1) : closing(1, 5, 1)};
    const bool early = !inside && from == From::ThisPoint;
    const double at = inside ? 0 : on_close ? 1 : 3;
    const Event reduce{"cut", early ? 1 : at, -2};
    const Event increase{"add", at, 3};
    if (early || side == Side::Sell) {
        expected.push_back(reduce);
        expected.push_back(increase);
    } else {
        expected.push_back(increase);
        expected.push_back(reduce);
    }
    if (inside) {
        expected.push_back(calc(4, 6, 2));
        expected.push_back(closing(1, 6, 2));
    }
    b.expect(__LINE__, expected);
    require(b.direction * b.machine.held() == 6, "balance after close and add");
}

// Recorded on TradingView. Neither call changes the units, the lots
// or the count of closed trades visible during the calculation.
void two_closes(Side side, From from, bool after_fills, bool inside) {
    Bar b(side, {after_fills, inside && !after_fills, true});
    b.hold("first", 2);
    if (inside) {
        b.machine.order(call("second"), side, 3);
    } else {
        b.hold("second", 3);
    }
    const auto still_open = [&] {
        require(b.direction * b.machine.held() == 5 && b.machine.lots().size() == 2
                && b.closed == 0, "a close traded inside calculate");
    };
    b.script = {
        [&] {
            still_open();
            b.machine.close(call("one", from), {"first"}, QuantityIntent::all());
            still_open();
            b.machine.close(call("two", from), {"second"}, QuantityIntent::all());
            still_open();
        },
        [&] { require(b.closed == 2, "next calculation did not see both closes"); }
    };
    b.open(0);
    if (inside) {
        b.move(4);
        b.close(1);
        b.expect(__LINE__, {{"second", 0, 3}, calc(0, 5, 2), {"one", 0, -2},
                            {"two", 0, -3}, calc(4, 0, 0), closing(1, 0, 0)});
    } else {
        b.close(1);
        b.open(3);
        b.close(2);
        b.expect(__LINE__, {closing(1, 5, 2), {"one", 1, -2}, {"two", 1, -3},
                            closing(2, 0, 0)});
    }
}

// Derived, not measured. The lists give the size to send at each
// point or trade. A zero leaves any waiting call alone.
struct Funds : Money {
    std::vector<Steps> at_points, at_bookings;
    std::vector<double> looks;
    std::size_t bookings = 0;

    explicit Funds(std::vector<Steps> points, std::vector<Steps> lots = {})
        : at_points(std::move(points)), at_bookings(std::move(lots)) {}

    static Due answer(const std::vector<Steps>& sizes, std::size_t index, Steps waiting) {
        const Steps size = index < sizes.size() ? sizes[index] : 0;
        return {size ? size : waiting, std::numeric_limits<double>::infinity(), size != 0};
    }

    Due booked(const Booked& lot, Steps waiting) override {
        Due due{waiting};
        const auto count = lot.opened ? 1 : lot.taken.size();
        for (std::size_t i = 0; i < count; ++i) {
            auto next = answer(at_bookings, bookings++, due.steps);
            next.sent |= due.sent;
            due = next;
        }
        return due;
    }

    Due look(double price, Steps waiting) override {
        looks.push_back(price);
        return answer(at_points, looks.size() - 1, waiting);
    }
};

// Derived, not measured. The margin fill slips past the stop, but
// the price reaches the stop only on the way to the second extreme.
void slipped_margin_call(Side side) {
    Funds funds({3});
    Bar b(side, {}, &funds, 0, 4);
    b.hold("lot", 10);
    b.cover("lot", {Price::Stop, b.price(-5)});
    b.open(-3);
    b.move(1);
    b.expect(__LINE__, {{"margin", -7, -3}});
    b.move(-10);
    b.close(-2);
    b.expect(__LINE__, {{"margin", -7, -3}, {"exit", -9, -7}, closing(-2, 0, 0)});
}

// Derived, not measured. The first extreme costs four units. The
// renewed limit takes the rest on the way to the second extreme.
void limit_after_margin_call(Side side) {
    Funds funds({0, 4});
    Bar b(side, {}, &funds);
    b.hold("lot", 13);
    b.cover("lot", {Price::Limit, b.price(5)});
    b.open(0);
    b.move(-4);
    require(b.machine.lots().at(0).exits.at(0).asleep, "margin left the limit awake");
    b.move(7);
    b.expect(__LINE__, {{"margin", -4, -4}, {"exit", 5, -9}});
    b.close(1);
    b.expect(__LINE__, {{"margin", -4, -4}, {"exit", 5, -9}, closing(1, 0, 0)});
}

// Recorded on TradingView. Entry, calculation, margin call, orders,
// next calculation. A close keeps the size it was given; an exit
// takes only the units the margin call left on its lot.
void short_at_open(Side side) {
    struct Example {
        std::function<void(Bar&)> send;
        std::vector<Event> after;
        std::size_t closed;
    };
    const std::vector<Event> full{{"take", 1, -10}, calc(5, -2, 1)};
    const Example examples[] = {
        {[](Bar& b) { b.machine.close(call("take"), {}, QuantityIntent::all()); }, full, 2},
        {[](Bar& b) {
             b.machine.close(call("take", From::ThisPoint), {}, QuantityIntent::all());
         }, full, 2},
        {[](Bar& b) { b.machine.close(call("take"), {"lot"}, QuantityIntent::all()); }, full, 2},
        {[](Bar& b) {
             b.machine.order(call("take"), b.opposite, b.direction * b.machine.held());
         }, full, 2},
        {[](Bar& b) { b.cover("lot", {Price::Limit, b.price(0)}); },
         {{"exit", 1, -8}, calc(5, 0, 0)}, 2},
        {[](Bar&) {}, {calc(5, 8, 1)}, 1},
    };
    for (const auto& e : examples) {
        Funds funds({}, {2});
        Bar b(side, {true}, &funds);
        b.script = {
            [&] { b.machine.entry(call("lot"), side, 10, 1); },
            [&] {
                require(b.closed == 0, "margin traded before the calculation");
                e.send(b);
            },
            [&] { require(b.closed == e.closed, "closed trades at first extreme"); }
        };
        b.open(0);
        b.close(0);
        b.open(1);
        b.expect(__LINE__, {closing(0, 0, 0), {"lot", 1, 10}, calc(1, 10, 1)});
        b.move(5);
        std::vector<Event> expected{closing(0, 0, 0), {"lot", 1, 10},
                                    calc(1, 10, 1), {"margin", 1, -2}};
        expected.insert(expected.end(), e.after.begin(), e.after.end());
        b.expect(__LINE__, expected);
    }
}

// Exercise the closing round on either side.
// With a shortfall at the print, the close displaces the waiting call
// before the calculation can cancel it.
void account_close_after_cancel(Side side, Steps shortfall) {
    Funds funds({0, shortfall});
    Bar b(side, {}, &funds);
    b.hold("lot", 3);
    b.open(0);
    b.at_point = [&](double) {
        if (b.calculations) return false; // final visit to the print
        const auto& orders = b.machine.orders();
        if (shortfall)
            require(orders.size() == 1 && orders.front().margin && !orders.front().close
                    && orders.front().steps == shortfall, "expected a waiting margin call");
        b.machine.start();
        b.machine.withdraw_call(); // as a look does before its close
        b.machine.account_close(*b.machine.balance_close(call("forced")));
        return true;
    };
    b.script = {[&] {
        const auto& orders = b.machine.orders();
        require(orders.size() == 1 && orders.front().margin && orders.front().close,
                "account close did not take the margin slot");
        require(b.machine.cancel_all().empty(), "account close reported as withdrawn");
    }};
    b.close(-2);
    b.expect(__LINE__, {closing(-2, 3, 1), {"forced", -2, -3}});
    require(b.machine.orders().empty(), "order left after the forced close");
    require(b.machine.held() == 0, "forced close left a position");
}

// Recorded on TradingView. A waiting call and the order sent at its
// point trade in one round: buys first, then the older order of a side.
void reply_beside_call(Side side) {
    for (bool adds : {true, false}) {
        Funds funds({}, {2});
        Bar b(side, {true}, &funds);
        b.script = {
            [&] { b.machine.entry(call("lot"), side, 10, 1); },
            [&] { b.machine.order(call("reply"), adds ? side : b.opposite, 1); }
        };
        b.open(0);
        b.close(0);
        b.open(1);
        b.move(5);
        const Event margin{"margin", 1, -2};
        const Event reply{"reply", 1, adds ? 1 : -1};
        const bool first = adds && side == Side::Buy;
        b.expect(__LINE__, {closing(0, 0, 0), {"lot", 1, 10}, calc(1, 10, 1),
                            first ? reply : margin, first ? margin : reply,
                            adds ? calc(5, 9, 2) : calc(5, 7, 1)});
    }
}

// Recorded on TradingView. The closing calculation sees the whole
// position. Only cancelling everything removes the waiting call;
// the second look then puts it behind the orders just sent.
void short_at_close(Side side) {
    const auto all = [](Bar& b) {
        b.machine.close(call("take"), {}, QuantityIntent::all());
    };
    const auto named = [](Bar& b) {
        b.machine.close(call("take"), {"lot"}, QuantityIntent::all());
    };
    const auto reverse = [](Bar& b) { b.machine.entry(call("other"), b.opposite, 3, 1); };
    const auto cancel = [](Bar& b) { b.machine.cancel_all(); };
    const auto cancel_take = [&](Bar& b) { cancel(b); all(b); };
    struct Example {
        bool on_close;
        std::function<void(Bar&)> send;
        bool cancelled;
        std::vector<Event> at_close, at_open;
        Steps left;
    };
    const Event margin{"margin", 1, -2};
    const Event later{"margin", -3, -2};
    const Event take{"take", 1, -10};
    const Event next{"take", -3, -10};
    const Example examples[] = {
        {false, [](Bar&) {}, false, {margin}, {}, 8},
        {false, all, false, {margin}, {next}, -2},
        {false, named, false, {margin}, {next}, -2},
        {false, [](Bar& b) {
             b.machine.exit(call("bracket"), {"lot"}, QuantityIntent::all(),
                            {{Price::Stop, b.price(-9)}, {Price::Limit, b.price(9)}});
         }, false, {margin}, {}, 8},
        {false, [](Bar& b) { b.machine.order(call("reduce"), b.opposite, 1); },
         false, {margin}, {{"reduce", -3, -1}}, 7},
        {false, [](Bar& b) { b.machine.order(call("add"), b.side, 1); },
         false, {margin}, {{"add", -3, 1}}, 9},
        {false, [](Bar& b) {
             b.machine.order(call("stop"), b.side, 1, {Price::Stop, b.price(9)});
         }, false, {margin}, {}, 8},
        {false, reverse, false, {margin}, {{"other", -3, -13}}, -5},
        {false, [](Bar& b) {
             b.machine.order(call("limit"), b.side, 1, {Price::Limit, b.price(-1)});
         }, false, {margin}, {{"limit", -3, 1}}, 9},
        {false, cancel, true, {}, {later}, 8},
        {false, cancel_take, true, {}, {next, later}, -2},
        {true, all, false, {margin, take}, {}, -2},
        {true, named, false, {margin, take}, {}, -2},
        {true, reverse, false, {margin, {"other", 1, -13}}, {}, -5},
        // expectation corrected: next open -> this close, because the
        // second look sends the call behind the sale before the closing round.
        {true, cancel_take, true, {take, margin}, {}, -2},
        {false, [](Bar& b) {
             b.machine.close(call("take", From::ThisPoint), {}, QuantityIntent::all());
         }, false, {margin, take}, {}, -2},
        {false, [](Bar& b) {
             b.machine.close(call("take", From::ThisPoint), {"lot"}, QuantityIntent::all());
         }, false, {margin, take}, {}, -2},
    };
    for (const auto& e : examples) {
        Funds funds({0, 0, 2, e.cancelled ? 2 : 0});
        Bar b(side, {false, false, e.on_close}, &funds);
        b.machine.start();
        b.machine.entry(call("lot"), side, 10, 1, {Price::Stop, b.price(2)});
        b.script = {[&] { e.send(b); }};
        b.open(0);
        b.move(5);
        b.close(1);
        std::vector<Event> expected{{"lot", 2, 10}, closing(1, 10, 1)};
        expected.insert(expected.end(), e.at_close.begin(), e.at_close.end());
        b.expect(__LINE__, expected);
        std::vector<double> looks{b.price(0), b.price(5), b.price(1), b.price(1)};
        if (e.on_close) looks.push_back(b.price(1));
        require(funds.looks == looks, "order of looks at the closing print");
        b.open(-3);
        expected.insert(expected.end(), e.at_open.begin(), e.at_open.end());
        b.expect(__LINE__, expected);
        require(b.direction * b.machine.held() == e.left, "balance after margin call");
    }
}

// Recorded on TradingView. With a smaller opening the price changes
// but the size comes from the first look. At an extreme both the
// price and the size come from the path the caller actually supplied.
void smaller_bars(Side side, bool smaller) {
    {
        Funds funds({4});
        Bar b(side, {true}, &funds);
        b.hold("lot", 12);
        b.open(0);
        b.expect(__LINE__, {});
        if (smaller) {
            b.open(-2);
            b.expect(__LINE__, {{"margin", -2, -4}, calc(-2, 8, 1)});
        } else {
            b.move(5);
            b.expect(__LINE__, {{"margin", 0, -4}, calc(5, 8, 1)});
        }
    }
    {
        Funds funds(smaller ? std::vector<Steps>{0, 0, 3} : std::vector<Steps>{0, 5});
        Bar b(side, {true}, &funds);
        b.hold("lot", 12);
        b.open(0);
        if (smaller) b.open(-2);
        b.move(smaller ? 6 : 8);
        b.expect(__LINE__, {});
        b.move(-4);
        if (smaller) {
            b.expect(__LINE__, {{"margin", 6, -3}, calc(-4, 9, 1)});
        } else {
            b.expect(__LINE__, {{"margin", 8, -5}, calc(-4, 7, 1)});
        }
    }
}

// "At every other price on the way there's only a round of fills."
void smaller_close(Side side) {
    for (bool more : {true, false}) {
        Funds funds({});
        Bar b(side, {true}, &funds);
        b.machine.start();
        b.machine.order(call("lot"), side, 1, {Price::StopLimit, b.price(6), b.price(4)});
        b.open(0);
        b.move(-2);
        b.move(7);
        // "At a distinct last smaller close, fill reached orders and let the trails and
        // account look." (docs/order-machine.md) Only the chart's close calculates then.
        if (more) b.move(3);
        else b.run.pause_before_jump(b.price(3));
        require(b.passes == std::vector<double>{0, -2, 7, 3}, "pass at the smaller close");
        require(funds.looks == std::vector<double>{b.price(0), b.price(-2), b.price(7), b.price(3)},
                "look at the smaller close");
        if (more) {
            b.open(5);
            b.expect(__LINE__, {{"lot", 4, 1}, calc(3, 1, 1)});
        } else {
            b.expect(__LINE__, {{"lot", 4, 1}});
            b.run.jump_to_close(b.price(5));
            b.expect(__LINE__, {{"lot", 4, 1}, closing(5, 1, 1)});
            require(funds.looks == std::vector<double>{b.price(0), b.price(-2), b.price(7),
                                                       b.price(3), b.price(5), b.price(5)},
                    "the chart price supplies both closing looks");
        }
    }

    // Recorded on TradingView (2026-12-15): a jump to the chart close pays the close even at exact depth.
    Bar jump(side, {}, nullptr, 2);
    jump.machine.start();
    jump.machine.order(call("limit"), side, 1, {Price::Limit, jump.price(0)});
    jump.open(5);
    jump.move(1);
    jump.move(6);
    jump.run.pause_before_jump(jump.price(2));
    jump.run.jump_to_close(jump.price(-2));
    jump.expect(__LINE__, {{"limit", -2, 1}, closing(-2, 1, 1)});

    Bar ticks(side, {true, true});
    ticks.open(0);
    ticks.move(3);
    ticks.expect(__LINE__, {calc(0, 0, 0), calc(3, 0, 0)});
}

// Derived, not measured. The look sent its call before the script
// could answer, so the call is the older one in the round they share.
void one_round(Side side) {
    Funds funds({4});
    Bar b(side, {false, true}, &funds);
    b.hold("lot", 12);
    b.at_point = [&](double) {
        require(funds.looks.size() == b.passes.size(), "passed came before the look");
        return false;
    };
    b.script = {[&] {
        require(b.passes.size() == 1, "calculation came before passed");
        b.machine.close(call("take"), {}, QuantityIntent::all());
    }};
    b.open(0);
    b.open(-2);
    b.expect(__LINE__, {calc(0, 12, 1), {"margin", -2, -4}, {"take", -2, -12},
                        calc(-2, -4, 1)});
}

// The buy at the first smaller open precedes the waiting sale.
// After the closing calculation only the sale trades here.
void margin_sale_at_open_and_close() {
    Funds funds({4, 0, 4});
    Bar b(Side::Buy, {false, true}, &funds);
    b.hold("lot", 12);
    const auto buy = [&] { b.machine.order(call("add"), Side::Buy, 2); };
    b.script = {buy, {}, buy};

    b.open(0);
    b.open(-2);
    b.expect(__LINE__, {calc(0, 12, 1), {"add", -2, 2}, {"margin", -2, -4},
                        calc(-2, 10, 2)});

    b.events.clear();
    b.close(1);
    b.expect(__LINE__, {closing(1, 10, 2), {"margin", 1, -4}});
}

// Derived, not measured. Save after the opening with a trade still
// to account for, or after its calculation with orders still to trade.
void resume(Side side, bool calculate) {
    const When when{calculate};
    Bar first(side, when), second(side, when);
    first.machine.start();
    first.machine.order(call("lot"), side, 2);
    first.script = {[&] { first.machine.order(call("add"), side, 1); }};
    first.open(3);
    const auto kept = first.run.kept();
    require(kept.traded == !calculate && kept.called == calculate, "opening state");
    second.machine.restore(first.machine.state());
    second.run.restore(kept);
    const auto saved = second.run.kept();
    require(saved.traded == kept.traded && saved.called == kept.called, "restored state");
    first.events.clear();
    first.move(7);
    second.move(7);
    second.expect(__LINE__, first.events);
    require(first.run.kept().traded == second.run.kept().traded &&
            first.run.kept().called == second.run.kept().called, "state after move");
    first.close(1);
    second.close(1);
    second.expect(__LINE__, first.events);
    if (calculate) {
        second.expect(__LINE__, {{"add", 3, 1}, calc(7, 3, 2), closing(1, 3, 2)});
    } else {
        second.expect(__LINE__, {closing(1, 2, 1)});
    }
    require(!second.run.kept().traded && !second.run.kept().called, "state after close");
}

// derived from rule 13: the modeled move from 100 to 90 ends successive
// legs at 99, 97 and 95, so offsets -1, -3 and -5 each get their own round.
void modeled_limits() {
    Bar b(Side::Buy, {});
    b.machine.start();
    b.machine.order(call("middle"), b.side, 1, {Price::Limit, 97});
    b.machine.order(call("far"), b.side, 1, {Price::Limit, 95});
    b.machine.order(call("near"), b.side, 1, {Price::Limit, 99});
    b.open(0);
    b.move(-10);
    b.expect(__LINE__, {{"near", -1, 1}, {"middle", -3, 1}, {"far", -5, 1}});
}

// Derived, not measured. Touching a limit is not enough on a move.
// There is no jump as the price leaves this quiet point.
void only_touched(Side side) {
    Bar b(side, {true}, nullptr, 2);
    b.machine.start();
    b.machine.order(call("resting"), side, 1, {Price::Limit, b.price(-3)});
    b.open(0);
    b.move(-3);
    b.move(4);
    b.close(1);
    b.expect(__LINE__, {closing(1, 0, 0)});
    b.open(-3);
    // Derived from the recorded rule (open at the limit needs the required distance), not measured.
    b.expect(__LINE__, {closing(1, 0, 0)});
}

// "A touch that isn't enough leaves no trace."
// "at its own price, if the price stands exactly n ticks beyond it;"
void limit_depth(Side side) {
    // The way goes on from that very price. The run says whether the limit pays its own there.
    for (const bool own : {true, false}) {
        Market market{1, 1, 0, 2};
        market.limit_level_at_start = own;
        Bar reply(side, {false, true}, market);
        reply.script = {{}, [&] {
            reply.machine.order(call("reply"), side, 1, {Price::Limit, reply.price(0)});
        }};
        reply.open(1);
        reply.move(-2);
        reply.close(1);
        reply.expect(__LINE__, {calc(1, 0, 0), calc(-2, 0, 0), {"reply", own ? 0.0 : -2.0, 1},
                                closing(1, 1, 1)});
    }

    Bar gap(side, {}, nullptr, 2);
    gap.machine.start();
    gap.machine.order(call("gap"), side, 1, {Price::Limit, gap.price(0)});
    gap.open(1);
    gap.run.jump_to_close(gap.price(-2));
    // The chart close takes the jump as it stands, even at exact depth.
    gap.expect(__LINE__, {{"gap", -2, 1}, closing(-2, 1, 1)});

    Bar direct(side, {}, nullptr, 2);
    direct.open(-1);
    direct.machine.start();
    direct.machine.order(call("direct", From::ThisPoint), side, 1, {Price::Limit, direct.price(0)});
    require(direct.machine.reply().empty(), "a shallow direct touch filled");
    const auto fills = direct.machine.point(direct.price(-2));
    require(fills.size() == 1 && fills.front().price == direct.price(0), "lost the direct limit");
}

// Derived, not measured. The last extreme and the closing print are
// two points even when the price does not change between them.
void same_price(Side side) {
    Bar b(side, {true, true});
    b.script = {{}, {}, [&] { b.machine.order(call("lot"), side, 1); }};
    b.open(0);
    b.move(4);
    b.move(-5);
    b.close(-5);
    b.expect(__LINE__, {calc(0, 0, 0), calc(4, 0, 0), calc(-5, 0, 0),
                        {"lot", -5, 1}, closing(-5, 1, 1)});
    require(b.passes == std::vector<double>{0, 4, -5, -5, -5}, "two points at one price");
}

// Derived, not measured. The host can send an order on its own.
void passed_alone(Side side) {
    Bar b(side, {true});
    b.at_point = [&](double p) {
        if (p != 4) return false;
        b.machine.start();
        b.machine.order(call("host"), side, 2);
        return true;
    };
    b.open(0);
    b.move(4);
    b.expect(__LINE__, {});
    require(b.run.kept().called, "host order waiting");
    b.run.reply();
    // The account looks again before the next round.
    b.expect(__LINE__, {{"host", 4, 2}});
    b.run.move_after_reply(b.price(-3));
    b.close(1);
    b.expect(__LINE__, {{"host", 4, 2}, calc(-3, 2, 1), closing(1, 2, 1)});
}

// A jump visits only the landing price. Its reply precedes departure.
void jump_reply(Side side) {
    struct Path : Bar {
        using Bar::Bar;
        void leaving(pineforge::NativePathPhase) override {
            events.push_back({"leave", offset(machine.state().here), 0});
        }
    };
    Path b(side, {true});
    b.run.jump(b.price(0));
    b.machine.start();
    b.machine.order(call("stop"), side, 1, {Price::Stop, b.price(2)});
    b.script = {[&] { b.machine.order(call("reply"), side, 2); }};
    b.run.jump(b.price(4));
    // The next opening supplies the next round.
    b.expect(__LINE__, {{"leave", 0, 0}, {"stop", 4, 1}, calc(4, 1, 1),
                        {"reply", 4, 2}, {"leave", 4, 0}});
    require(b.passes == std::vector<double>{0, 4}, "one point per jump");
    require(b.run.kept().traded && !b.run.kept().called, "jump reply still pending");
}

// Derived, not measured. A refusal is delivered in place. Alone
// it earns no calculation; behind a fill it cannot undo that fill.
void refusals(Side side) {
    Bar b(side, {true});
    b.machine.start();
    auto first = call("first");
    first.highest = 1;
    b.machine.order(first, side, 1);
    b.machine.order(call("lot"), side, 1, {Price::Stop, b.price(2)});
    auto last = call("last");
    last.highest = 1;
    b.machine.order(last, side, 1, {Price::Stop, b.price(3)});
    b.open(0);
    b.move(5);
    b.close(1);
    b.expect(__LINE__, {{"refused", 0, 0}, {"lot", 2, 1}, {"refused", 3, 0},
                        calc(5, 1, 1), closing(1, 1, 1)});
}

// derived from the funds test of a stop: the booked price may not pass the highest price the funds allow at the call.
void sell_stop_on_return() {
    // Rule 19: at 100 both sizes fit. At full margin the ceilings are
    // 1100 / 11 = 100 and 1100 / 10 = 110. Rule 20 permits the tie at 110.
    for (Steps units : {11, 10}) {
        Account account({1, 1}, {1100, 1, 1, 1});
        Bar b(Side::Sell, {}, &account);
        b.script = {[&] { b.machine.order(call("stop"), b.side, units, {Price::Stop, 110}); }};
        b.open(0);
        b.close(0);
        const auto& orders = b.machine.orders();
        require(orders.size() == 1 && orders.front().steps == units
                    && orders.front().terms.highest == (units == 11 ? 100 : 110),
                "sell stop missing its call-time ceiling");

        // Sell offsets: open at 112, cross 110 on the way to 99, close at 100.
        b.open(-12);
        b.move(1);
        b.close(0);
        if (units == 11) {
            b.expect(__LINE__, {closing(0, 0, 0), {"refused", -10, 0}, closing(0, 0, 0)});
            require(b.trades == 0 && b.machine.held() == 0, "unfunded stop traded");
        } else {
            b.expect(__LINE__, {closing(0, 0, 0), {"stop", -10, 10}, closing(0, 10, 1)});
            require(b.trades == 1 && b.machine.held() == -10, "funded stop did not open ten short");
        }
        require(b.machine.orders().empty(), "sell stop still working after the crossing");
    }
}

// One day per path. Lots carried in start at offset zero. The cost of
// the fills less the value still held is the booked and open loss.
struct Day : Bar {
    using Bar::Bar;
    std::size_t order_limit = std::numeric_limits<std::size_t>::max();
    double loss_limit = std::numeric_limits<double>::infinity();
    double cost = 0;
    bool stopped = false;

    void filled(const Fill& fill) override {
        Bar::filled(fill);
        const auto& trade = events.back();
        cost += trade.price * trade.units;
    }

    bool passed(double p) override {
        Bar::passed(p);
        const double loss = cost - offset(p) * direction * machine.held();
        if (stopped || (trades < order_limit && loss < loss_limit)) return false;
        stopped = true;
        if (machine.lots().empty()) return false;
        machine.start();
        machine.close(call("day"), {}, QuantityIntent::all());
        return true;
    }

    void submit(const std::function<void()>& request) {
        if (!stopped) request();
    }
};

// Recorded on TradingView with other numbers. The close leaves the
// waiting limit alone. Derived, not measured: 8 booked plus 24 open.
void waiting_after_loss(Side side) {
    Day b(side, {});
    b.loss_limit = 28;
    b.hold("A", 5);
    b.machine.exit(call("stop"), {"A"}, QuantityIntent::units(2),
                   {{Price::Stop, b.price(-4)}});
    b.machine.order(call("B"), side, 4, {Price::Limit, b.price(-12)});
    b.open(0);
    b.move(2);
    b.move(-8);
    b.close(-1);
    b.open(-2);
    b.move(-14);
    b.close(-7);
    b.open(-6);
    b.close(-5);
    b.expect(__LINE__, {{"stop", -4, -2}, {"day", -8, -3}, closing(-1, 0, 0),
                        {"B", -12, 4}, closing(-7, 4, 1), closing(-5, 4, 1)});
}

// Recorded on TradingView with other numbers. The loss follows the
// caller through flat. Derived, not measured: 20 booked and 6 on B.
void flat_during_loss(Side side) {
    Day b(side, {});
    b.loss_limit = 17;
    b.hold("A", 4);
    b.cover("A", {Price::Stop, b.price(-5)});
    b.machine.order(call("B"), side, 3, {Price::Limit, b.price(-9)});
    b.open(0);
    b.move(-11);
    b.move(3);
    b.close(-2);
    b.expect(__LINE__, {{"exit", -5, -4}, {"B", -9, 3}, {"day", -11, -3},
                        closing(-2, 0, 0)});
}

// Recorded on TradingView with other numbers. The second fill reaches
// the limit. The third still adds to the position or cuts the first lot.
void farther_on_stretch(Side side, bool cut) {
    Day b(side, {});
    b.order_limit = 2;
    b.machine.start();
    b.machine.order(call("A"), side, 7);
    b.machine.order(call("near"), side, 2, {Price::Limit, b.price(-3)});
    if (cut)
        b.machine.exit(call("exit"), {"A"}, QuantityIntent::units(2),
                       {{Price::Stop, b.price(-7)}});
    else
        b.machine.order(call("far"), side, 4, {Price::Limit, b.price(-7)});
    b.open(0);
    b.move(-10);
    b.move(4);
    b.close(1);
    b.expect(__LINE__, {{"A", 0, 7}, {"near", -3, 2},
                        cut ? Event{"exit", -7, -2} : Event{"far", -7, 4},
                        {"day", -10, cut ? -7 : -13}, closing(1, 0, 0)});
}

// Recorded on TradingView with other numbers. A market fill at the
// open leaves the caller's close at the start of the first stretch.
void count_at_open(Side side) {
    Day b(side, {});
    b.order_limit = 1;
    b.machine.start();
    b.machine.order(call("A"), side, 4);
    b.open(2);
    b.move(-1);
    b.close(1);
    b.expect(__LINE__, {{"A", 2, 4}, {"day", 2, -4}, closing(1, 0, 0)});
}

// Recorded on TradingView with other numbers. A stop inside the bar
// leaves the caller's close at the next extreme.
void count_inside_bar(Side side) {
    Day b(side, {});
    b.order_limit = 1;
    b.machine.start();
    b.machine.order(call("A"), side, 4, {Price::Stop, b.price(5)});
    b.open(2);
    b.move(8);
    b.close(1);
    b.expect(__LINE__, {{"A", 5, 4}, {"day", 8, -4}, closing(1, 0, 0)});
}

// Recorded on TradingView with other numbers. The print fills the
// order from the calculation, but the day's close waits for the open.
void count_at_print(Side side) {
    Day b(side, {false, false, true});
    b.order_limit = 1;
    b.script = {[&] { b.submit([&] { b.machine.order(call("A"), side, 4); }); }};
    b.open(2);
    b.close(3);
    b.open(-4);
    b.close(1);
    b.expect(__LINE__, {closing(3, 0, 0), {"A", 3, 4}, {"day", -4, -4},
                        closing(1, 0, 0)});
}

// Recorded on TradingView with other numbers. A waiting order can open
// again in this bar or hours later. A new call cannot. Derived, not
// measured: each bar here stands for one hour.
void waiting_after_count(Side side, bool later) {
    Day b(side, {});
    b.order_limit = 1;
    b.machine.start();
    b.machine.order(call("A"), side, 4);
    b.machine.order(call("B"), side, 2, {Price::Limit, b.price(later ? -11 : -4)});
    b.script = {[&] { b.submit([&] { b.machine.order(call("new"), side, 1); }); }};
    b.open(1);
    b.move(3);
    b.move(-7);
    b.close(-2);
    b.open(-3);
    b.close(-5);
    b.open(-6);
    b.move(-13);
    b.close(-8);
    b.open(-9);
    b.close(-3);
    b.open(-2);
    b.close(0);
    std::vector<Event> expected{{"A", 1, 4}, {"day", 1, -4}};
    if (!later) expected.push_back({"B", -4, 2});
    expected.push_back(closing(-2, later ? 0 : 2, later ? 0 : 1));
    expected.push_back(closing(-5, later ? 0 : 2, later ? 0 : 1));
    if (later) expected.push_back({"B", -11, 2});
    expected.push_back(closing(-8, 2, 1));
    expected.push_back(closing(-3, 2, 1));
    expected.push_back(closing(0, 2, 1));
    b.expect(__LINE__, expected);
}

// Recorded on TradingView with other numbers. The calculation still
// sees both lots, but its close cannot join the caller's close.
void close_after_count(Side side) {
    Day b(side, {true});
    b.order_limit = 1;
    b.hold("A", 4);
    b.machine.order(call("B"), side, 3, {Price::Stop, b.price(5)});
    b.script = {[&] {
        b.submit([&] { b.machine.close(call("script"), {}, QuantityIntent::all()); });
    }};
    b.open(1);
    b.move(8);
    b.move(-3);
    b.close(2);
    b.expect(__LINE__, {{"B", 5, 3}, calc(8, 7, 2), {"day", 8, -7},
                        calc(-3, 0, 0), closing(2, 0, 0)});
}

// Derived, not measured. One close over two lots gives the caller
// one filled order and two closed lots.
void count_one_close(Side side) {
    Day b(side, {});
    b.order_limit = 2;
    b.hold("A", 4);
    b.hold("B", 3);
    b.machine.close(call("both"), {}, QuantityIntent::all());
    b.open(3);
    b.close(-2);
    b.expect(__LINE__, {{"both", 3, -7}, closing(-2, 0, 0)});
    require(b.trades == 1 && b.closed == 2 && !b.stopped,
            "one close over two lots counted as two orders");
}

// The host acts only after the whole round. Its close waits even
// when other orders have just traded at the closing print.
void stop_after_two(Bar& b) {
    b.at_point = [&](double) {
        if (b.trades < 2 || b.machine.lots().empty()) return false;
        b.machine.start();
        b.machine.cancel_all();
        b.machine.close(call("finish"), {}, QuantityIntent::all());
        return true;
    };
}

// Recorded on TradingView. The second fill may be the first of two
// at this print. The host acts after both. With or without a separate
// close, the new unit trades away at the next opening.
void stop_at_print(Side side, bool close_first, bool close_last, bool waiting_stop) {
    Bar b(side, {false, false, true});
    stop_after_two(b);
    const auto take = [&] { b.machine.close(call("take"), {"first"}, QuantityIntent::all()); };
    b.script = {
        [&] { b.machine.entry(call("first"), side, 1, 1); },
        [&] {
            if (close_first) take();
            b.machine.entry(call("other"), b.opposite, 1, 1);
            if (close_last) take();
            // Derived, not measured. The last passed also cancels a
            // waiting stop that the next opening would have reached.
            if (waiting_stop)
                b.machine.order(call("stop"), side, 1, {Price::Stop, b.price(4)});
        }
    };
    b.open(-1);
    b.close(0);
    b.open(2);
    b.close(1);
    std::vector<Event> expected{closing(0, 0, 0), {"first", 0, 1}, closing(1, 1, 1)};
    if (close_first) expected.push_back({"take", 1, -1});
    expected.push_back({"other", 1, close_first ? -1 : -2});
    b.expect(__LINE__, expected);
    require(b.passes == std::vector<double>{-1, 0, 0, 2, 1, 1}, "last passed at print");
    require(!b.run.kept().traded && !b.run.kept().called, "print carried state");
    b.open(6);
    expected.push_back({"finish", 6, 1});
    b.expect(__LINE__, expected);
    require(b.machine.lots().empty(), "host close left a lot");
}

// Derived, not measured. Without orders on close the immediate
// partial close is the second fill. The final passed still runs.
void stop_after_immediate(Side side) {
    Bar b(side, {true});
    stop_after_two(b);
    b.machine.start();
    b.machine.order(call("first"), side, 3);
    b.script = {{}, [&] {
        b.machine.order(call("stop"), side, 1, {Price::Stop, b.price(4)});
        b.machine.close(call("part", From::ThisPoint), {}, QuantityIntent::units(1));
    }};
    b.open(0);
    b.close(1);
    b.expect(__LINE__, {{"first", 0, 3}, calc(0, 3, 1), closing(1, 3, 1), {"part", 1, -1}});
    b.open(6);
    b.expect(__LINE__, {{"first", 0, 3}, calc(0, 3, 1), closing(1, 3, 1),
                        {"part", 1, -1}, {"finish", 6, -2}, calc(6, 0, 0)});
}

// Derived, not measured. No calculation is due inside either bar,
// even when the opening and an intervening price each bring a fill.
void closing_only(Side side) {
    Bar b(side, {});
    b.script = {[&] {
        b.machine.order(call("first"), side, 1);
        b.machine.order(call("second"), side, 2, {Price::Stop, b.price(3)});
    }};
    b.open(-2);
    b.close(0);
    b.open(1);
    b.move(5);
    b.move(-4);
    b.close(2);
    b.expect(__LINE__, {closing(0, 0, 0), {"first", 1, 1}, {"second", 3, 2},
                        closing(2, 3, 2)});
}

} // namespace

int main() {
    try {
        account_close_after_cancel(Side::Buy, 0);
        account_close_after_cancel(Side::Sell, 0);
        account_close_after_cancel(Side::Buy, 1);
        margin_sale_at_open_and_close();
        sell_stop_on_return();
        modeled_limits();
        for (auto side : {Side::Buy, Side::Sell}) {
            closing_only(side);
            for (bool other : {false, true}) omit_exit_prices(side, other);
            release_half(side);
            end_waiting_exit(side);
            end_after_withdrawal(side);
            end_one_claim(side);
            no_older_exit(side);
            end_sleeping_exit(side);
            for (bool first : {false, true}) paired_limits(side, first);
            reduced_limits(side);
            add_second_stop(side);
            trail_past_limit(side);
            for (bool counts : {false, true}) trail_at_its_call(side, counts);
            second_extreme(side);
            slipped_margin_call(side);
            limit_after_margin_call(side);
            short_at_open(side);
            reply_beside_call(side);
            short_at_close(side);
            only_touched(side);
            limit_depth(side);
            same_price(side);
            passed_alone(side);
            jump_reply(side);
            refusals(side);
            waiting_after_loss(side);
            flat_during_loss(side);
            for (bool cut : {false, true}) farther_on_stretch(side, cut);
            count_at_open(side);
            count_inside_bar(side);
            count_at_print(side);
            for (bool later : {false, true}) waiting_after_count(side, later);
            close_after_count(side);
            count_one_close(side);
            stop_at_print(side, false, false, false);
            stop_at_print(side, false, true, false);
            stop_at_print(side, true, false, false);
            stop_at_print(side, false, false, true);
            stop_after_immediate(side);
            one_round(side);
            smaller_close(side);
            for (bool smaller : {false, true}) smaller_bars(side, smaller);
            for (bool calculate : {false, true}) resume(side, calculate);
            for (auto from : {From::ThisPoint, From::NextPoint}) {
                two_closes(side, from, false, false);
                two_closes(side, from, true, false);
                two_closes(side, from, false, true);
                two_closes(side, from, true, true);
            }
            for (bool on_close : {false, true}) {
                last_stretch(side, on_close, 1);
                last_stretch(side, on_close, 2);
                numbered_exit(side, on_close);
                trailing_exit(side, on_close);
                for (bool pair : {false, true}) staggered_orders(side, on_close, pair);
                for (bool stop : {false, true}) covered_entry(side, on_close, stop);
                each_stretch(side, on_close);
                several_targets(side, on_close);
                for (bool passed : {false, true}) newly_covered(side, on_close, passed);
                for (auto from : {From::ThisPoint, From::NextPoint}) {
                    for (bool add_first : {false, true}) {
                        close_and_add(side, on_close, false, from, add_first);
                        close_and_add(side, on_close, true, from, add_first);
                    }
                }
                for (auto path : paths) {
                    after_stop(side, on_close, path, From::ThisPoint, true);
                    for (auto from : {From::ThisPoint, From::NextPoint}) {
                        after_stop(side, on_close, path, from, false);
                        add_then_close(side, on_close, path, from);
                    }
                }
            }
        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
