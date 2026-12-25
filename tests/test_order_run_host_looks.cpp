// With When::host_looks the run leads its host over the prices of a made bar and makes no look
// itself. What the host has sent where a way begins, or at a halt on it, has a turn there before
// the way goes on. A print is a jump from the price before. Each price ends in passed().
//
// Derived, not measured: made-up prices, a tick of 1, no slippage, buys of one unit. The ways go up
// from 100, so a limit at the price where it was sent has its turn only in a look there.
//
// Red before the change: Host had no looks_again() and no sets_out().
#include <pineforge/order_run.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;

// Counts the looks that the run makes itself.
struct Looks final : Money {
    int count = 0;
    Due booked(const Booked&, Steps waiting) override { return {waiting}; }
    Due look(double, Steps waiting) override {
        ++count;
        return {waiting};
    }
};

struct Sent {
    std::string name;
    Price price;
};

struct Desk final : Host {
    Looks money;
    Machine machine;
    Run run;
    std::string heard;
    std::vector<std::vector<Sent>> replies; // to the first fill, to the second, and so on
    std::size_t fills = 0;
    int looks = 0;             // how many the host still wants where the way stands
    bool looks_at_end = false; // and one where a way ends
    bool goes = true;          // what it says to a way
    bool sent = false;         // since the last look, or since the way has set out
    std::uint64_t calls = 0;

    explicit Desk(bool every_point = false)
        : machine({1, 1}, &money), run(machine, {false, every_point, false, true}, *this) {}

    void hear(const char* what, double price) {
        if (!heard.empty()) heard += ", ";
        heard += what + (' ' + std::to_string(static_cast<int>(price)));
    }
    void send(const std::vector<Sent>& orders) {
        machine.start();
        for (const auto& [name, price] : orders) {
            Instruction terms{name, name};
            terms.batch = terms.call = ++calls;
            machine.place(machine.quote(terms, Side::Buy, 1, price));
            sent = true;
        }
    }

    bool passed(double price) override {
        hear("passed", price);
        if (looks_at_end && sent) {
            sent = false;
            hear("look", price);
            run.way(price);
        }
        return false;
    }
    void calculate(double price, bool) override { hear("calculation", price); }
    void filled(const Fill& fill) override {
        const std::string name = fill.terms.key.text();
        hear(name.c_str(), fill.price);
        if (fills++ < replies.size()) send(replies[fills - 1]);
    }
    std::optional<double> looks_again() override {
        if (!sent || !looks) return {};
        --looks;
        sent = false;
        hear("look", machine.state().here);
        return machine.state().here;
    }
    bool sets_out() override {
        hear("way", machine.state().here);
        sent = false;
        looks = 1;
        return goes;
    }
    bool halted(double) override { return sent; }
};

int failures = 0;

void check(const Desk& desk, const char* what, const std::string& heard, Steps held) {
    if (desk.heard == heard && desk.machine.held() == held && !desk.money.count) return;
    ++failures;
    std::cerr << "FAIL: " << what << ": heard " << desk.heard << "; wanted " << heard << "; held "
              << desk.machine.held() << ", wanted " << held << "; looks of the run " << desk.money.count
              << ", wanted 0\n";
}

// A limit is sent behind the opening, at its very price. In a look there it trades. Without one the
// way sets out at once, and nothing on the way up comes back to the limit.
void sent_at_an_opening() {
    for (const bool looks : {true, false}) {
        Desk desk;
        desk.run.made_print(100, true);
        desk.send({{"limit", {Price::Limit, 100}}});
        desk.looks = looks;
        desk.run.move(110);
        check(desk, looks ? "sent at an opening, with a look" : "sent at an opening, without a look",
              looks ? "passed 100, look 100, limit 100, way 100, passed 110"
                    : "passed 100, way 100, passed 110",
              looks ? 1 : 0);
    }
}

// The run asks for a look until the host wants none. What the first one makes it send trades in the
// second. What that one makes it send waits.
void two_looks() {
    Desk desk;
    desk.replies = {{{"second", {Price::Limit, 100}}}, {{"waiting", {Price::Limit, 100}}}};
    desk.run.made_print(100, true);
    desk.send({{"first", {Price::Limit, 100}}});
    desk.looks = 2;
    desk.run.move(110);
    check(desk, "two looks", "passed 100, look 100, first 100, look 100, second 100, way 100, passed 110", 2);
}

// The host hears of a stop at 103 and sends a limit at that price. The way stops for it, and it
// trades in the look there. What the host sends as it hears of that has no other look: the way
// asks the stop at 106, and the limit waits.
void sent_at_a_halt() {
    Desk desk;
    desk.replies = {{{"limit", {Price::Limit, 103}}},
                    {{"waiting", {Price::Limit, 103}}, {"second", {Price::Stop, 106}}}};
    desk.run.made_print(100, true);
    desk.send({{"first", {Price::Stop, 103}}});
    desk.run.move(110);
    check(desk, "sent at a halt",
          "passed 100, way 100, first 103, look 103, limit 103, way 103, second 106, passed 110", 3);
}

// The stop trades where the way ends. The host hears of it and sends a limit at that price. In
// passed() it can call way() for a look there, ahead of the calculation.
void sent_at_the_end() {
    for (const bool looks : {true, false}) {
        Desk desk(/*every_point=*/true);
        desk.replies = {{{"limit", {Price::Limit, 110}}}};
        desk.looks_at_end = looks;
        desk.run.made_print(100, true);
        desk.send({{"stop", {Price::Stop, 110}}});
        desk.run.move(110);
        check(desk, looks ? "sent at the end, with a look" : "sent at the end, without a look",
              looks ? "passed 100, calculation 100, way 100, stop 110, passed 110, look 110, limit 110, "
                      "calculation 110"
                    : "passed 100, calculation 100, way 100, stop 110, passed 110, calculation 110",
              looks ? 2 : 1);
    }
}

// A host whose run has ended says no to the way. No price follows.
void the_host_says_no() {
    Desk desk;
    desk.run.made_print(100, true);
    desk.goes = false;
    desk.run.move(110);
    check(desk, "no way", "passed 100, way 100", 0);
}

// A limit at 97 that the next print jumps over trades at that print, 95. At a later print of a
// live bar it would trade at 97.
void a_print_is_a_jump() {
    Desk desk;
    desk.run.made_print(100, true);
    desk.send({{"limit", {Price::Limit, 97}}});
    desk.run.made_print(95);
    check(desk, "a print that jumps over a limit", "passed 100, limit 95, passed 95", 1);
}

// A quote at which the chart closes apart from its smaller bars has no turn for an order. It has
// no calculation either, not even where every point has one. The next opening has both.
void a_quote_apart() {
    Desk desk(/*every_point=*/true);
    desk.run.made_print(100, true);
    desk.send({{"limit", {Price::Limit, 97}}});
    desk.run.made_quote(95, false);
    desk.run.made_print(96, true);
    check(desk, "a quote apart from the way",
          "passed 100, calculation 100, passed 95, limit 96, passed 96, calculation 96", 1);
}
} // namespace

int main() {
    sent_at_an_opening();
    two_looks();
    sent_at_a_halt();
    sent_at_the_end();
    the_host_says_no();
    a_print_is_a_jump();
    a_quote_apart();
    return failures != 0;
}
