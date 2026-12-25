// Run::way() goes to a price with a halt at each level on the way. Nobody looks and nothing
// calculates there. The host hears of all that one halt has traded before the next one is
// looked for, and what it sends meanwhile is asked on the rest of the way. It can name a halt
// of its own, send the way back to the price of a fill, and stop it.
//
// Derived, not measured: made-up prices, a tick of 1, no slippage and orders of whole units.
// A row is written for a buyer, in ticks from 100, and played a second time for a seller with
// the prices mirrored there.
//
// Red before the change: Run had no way(), and Host had none of its questions.
#include <pineforge/order_run.hpp>

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace om = pineforge::order_machine;
using om::Price;
using om::Side;
using om::Steps;

// What the host has heard and at which price, in ticks from 100:
//   from     a stretch of the way begins
//   halt     the way has come to a price and goes on behind the round there
//   still    the same where it stands already
//   end      it goes no farther
//   back     a fill has sent it back to this price
//   done     the round of a halt is over
// A fill has the name of its order. The test adds how the call has ended: arrived or stopped.
struct Event {
    std::string what;
    double price;

    bool operator==(const Event& other) const { return what == other.what && price == other.price; }
};
using Events = std::vector<Event>;

struct Desk : om::Machine {
    using Machine::Machine;
    using Machine::place_price;
    using Machine::set_calculation_price;
};

struct Program final : om::Host {
    const int side; // 1 for the buyer, -1 for the seller
    Desk machine;
    om::Run run;
    Events events;
    std::function<void()> first_fill;  // what the program does as it hears of it
    bool back = false;                 // it has sent the way back
    std::optional<double> own_halt;    // it always names this price
    std::optional<double> stops_at;    // it stops the way behind a halt there
    std::optional<double> seen_beyond; // the way has been farther than this price before
    std::uint64_t calls = 0;

    // A limit asks for `through` ticks beyond its level.
    explicit Program(int side, double through = 0)
        : side(side), machine(market(through)), run(machine, {}, *this) {
        machine.start_calculation(at(0));
    }

    // As in a program that has set no order rule: the stop of a trail can lie at its best price,
    // and a price there leaves it alone.
    static om::Market market(double through) {
        om::Market rules{1, 1, 0, through};
        rules.trail_meets_at_best = false;
        return rules;
    }

    double at(double ticks) const { return 100 + side * ticks; }
    double ticks(double price) const { return side * (price - 100); }
    double here() const { return machine.state().here; }
    void say(const std::string& what, double price) { events.push_back({what, ticks(price)}); }

    // Every order is a call and a batch of its own, so the one sent first has the first turn.
    om::Instruction call(const std::string& name) {
        om::Instruction terms{name, name};
        terms.batch = terms.call = ++calls;
        return terms;
    }
    // Below zero the buyer sells and the seller buys.
    void send(const std::string& name, Steps units, Price price = {}) {
        if (price.kind != Price::Market) price.level = at(price.level);
        const Side way = (units > 0) == (side > 0) ? Side::Buy : Side::Sell;
        machine.place(machine.quote(call(name), way, std::abs(units), price));
    }
    // It closes all that is held and has met no lots yet.
    void send_close(Price price) {
        price.level = at(price.level);
        machine.place_price(call("close"), Side::Sell, price, 0, om::Scope{}, true);
    }
    // Three units bought at 0, and a trail on them that starts at 5.
    void hold_with_trail(double distance) {
        send("lot", 3);
        machine.jump(at(0));
        machine.start();
        machine.protect({call("trail"), {"lot"}, pineforge::QuantityIntent::all(),
                         {{Price::Trail, at(5), false, distance}}});
    }
    void go(double to) {
        const bool arrived = run.way(at(to));
        say(arrived ? "arrived" : "stopped", here());
    }

    bool passed(double price) override {
        say("look", price);
        return false;
    }
    void calculate(double price, bool) override { say("calculation", price); }
    void filled(const om::Fill& fill) override {
        say(fill.terms.key.text(), fill.price);
        if (const auto act = std::exchange(first_fill, nullptr)) {
            machine.start();
            act();
        }
    }
    std::optional<double> halts_at(double) override {
        say("from", here());
        return own_halt;
    }
    bool arrives(double price, bool walks, bool ends) override {
        say(ends ? "end" : walks ? "halt" : "still", price);
        return price != seen_beyond;
    }
    bool goes_back() override {
        if (!std::exchange(back, false)) return false;
        say("back", here());
        return true;
    }
    bool halted(double price) override {
        say("done", price);
        return price == stops_at;
    }
};

int failures = 0;

void check(const Program& p, const std::string& what, const Events& expected) {
    if (p.events == expected) return;
    ++failures;
    std::cerr << (p.side > 0 ? "buyer, " : "seller, ") << what << ':';
    for (const auto& event : p.events) std::cerr << ' ' << event.what << ' ' << event.price << ',';
    std::cerr << '\n';
}

// The first stop trades at 3, and the program sends three orders as it hears of it. The stop at
// 6 has its turn there on the same way. The market order waits for the end, and the stop at 10
// has its turn there, too: the end is 10 for the orders and 10.25 for the chart.
void orders_sent_at_a_halt(int side) {
    Program p(side);
    p.send("first", 1, {Price::Stop, 3});
    p.first_fill = [&] {
        p.send("market", 1);
        p.send("last", 1, {Price::Stop, 10});
        p.send("second", 1, {Price::Stop, 6});
    };
    p.go(10.25);
    check(p, "orders sent at a halt",
          {{"from", 0}, {"halt", 3}, {"first", 3}, {"done", 3},
           {"from", 3}, {"halt", 6}, {"second", 6}, {"done", 6},
           {"from", 6}, {"end", 10.25}, {"market", 10}, {"last", 10}, {"arrived", 10.25}});
}

// A close has no side before it has met the lots that it closes. One that is sent at a halt
// meets them as the way goes on, so it has its turn at its limit.
void a_close_sent_at_a_halt(int side) {
    Program p(side);
    p.send("first", 3, {Price::Stop, 3});
    p.first_fill = [&] { p.send_close({Price::Limit, 6}); };
    p.go(10);
    check(p, "a close sent at a halt",
          {{"from", 0}, {"halt", 3}, {"first", 3}, {"done", 3},
           {"from", 3}, {"halt", 6}, {"close", 6}, {"done", 6},
           {"from", 6}, {"end", 10}, {"arrived", 10}});
}

// A limit to buy at 5 is sent at 3, a price that has reached it already. So the machine has no
// halt for it, and the host names 5. It says so each time. That counts while 5 lies ahead and
// nearer than the machine's own next level.
void a_halt_of_the_host(int side) {
    Program p(side);
    p.own_halt = p.at(5);
    p.send("first", 1, {Price::Stop, 3});
    p.first_fill = [&] { p.send("limit", 1, {Price::Limit, 5}); };
    p.go(10);
    check(p, "a halt that the host names",
          {{"from", 0}, {"halt", 3}, {"first", 3}, {"done", 3},
           {"from", 3}, {"halt", 5}, {"limit", 5}, {"done", 5},
           {"from", 5}, {"end", 10}, {"arrived", 10}});
}

// A limit that asks for three ticks more has its turn at -5 and pays its level, -2. The program
// sends the way back there. Its stop at -2 has its turn at once, the one at -4 on the rest of
// the way. A way that ends at -5 comes to its end a second time.
void back_to_the_price_of_a_fill(int side) {
    for (const double to : {-10.0, -5.0}) {
        Program p(side, 3);
        p.send("limit", 2, {Price::Limit, -2});
        p.first_fill = [&] {
            p.machine.set_calculation_price(p.at(-2));
            p.back = true;
            p.send("here", -1, {Price::Stop, -2});
            p.send("lower", -1, {Price::Stop, -4});
        };
        p.go(to);
        const char* const turn = to == -5 ? "end" : "halt";
        check(p, std::string("back to the price of a fill, its turn at the ") + turn,
              {{"from", 0}, {turn, -5}, {"limit", -2}, {"back", -2}, {"here", -2}, {"done", -2},
               {"from", -2}, {"halt", -4}, {"lower", -4}, {"done", -4},
               {"from", -4}, {"end", to}, {"arrived", to}});
    }
}

// The host stops the way behind its first halt. The second stop has had no turn, and the same
// call goes on from there.
void stopped_at_a_halt(int side) {
    Program p(side);
    p.stops_at = p.at(3);
    p.send("first", 1, {Price::Stop, 3});
    p.send("second", 1, {Price::Stop, 6});
    p.go(10);
    p.go(10);
    check(p, "a way that the host stops",
          {{"from", 0}, {"halt", 3}, {"first", 3}, {"done", 3}, {"stopped", 3},
           {"from", 3}, {"halt", 6}, {"second", 6}, {"done", 6},
           {"from", 6}, {"end", 10}, {"arrived", 10}});
}

// A trail starts at 5 on a way up to 10, and a way down to 5 follows.
//   - Two ticks behind, its stop is at 8 and trades there.
//   - If the host says of 10 that the way has been farther before, that price is none for the
//     trail. Its best one is still 5, and nothing reaches the stop at 3.
//   - Without a distance the stop lies at 10 itself. The price there leaves it alone, and it has
//     its turn as the way goes on.
void a_running_trail(int side) {
    const struct {
        const char* name;
        double distance;
        bool seen_beyond;
        Events down;
    } trails[] = {
        {"a trail that sees the end of a way", 2, false,
         {{"from", 10}, {"halt", 8}, {"trail", 8}, {"done", 8}, {"from", 8}, {"end", 5}, {"arrived", 5}}},
        {"a trail that has seen more than the end of a way", 2, true,
         {{"from", 10}, {"end", 5}, {"arrived", 5}}},
        {"a trail with its stop where a way begins", 0, false,
         {{"from", 10}, {"still", 10}, {"trail", 10}, {"done", 10},
          {"from", 10}, {"end", 5}, {"arrived", 5}}},
    };
    for (const auto& trail : trails) {
        Program p(side);
        p.hold_with_trail(trail.distance);
        if (trail.seen_beyond) p.seen_beyond = p.at(10);
        p.go(10);
        p.go(5);
        Events expected{{"from", 0}, {"halt", 5}, {"done", 5}, {"from", 5}, {"end", 10}, {"arrived", 10}};
        expected.insert(expected.end(), trail.down.begin(), trail.down.end());
        check(p, trail.name, expected);
    }
}
} // namespace

int main() {
    for (const int side : {1, -1}) {
        orders_sent_at_a_halt(side);
        a_close_sent_at_a_halt(side);
        a_halt_of_the_host(side);
        back_to_the_price_of_a_fill(side);
        stopped_at_a_halt(side);
        a_running_trail(side);
    }
    return failures != 0;
}
