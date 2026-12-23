#include <orders/call.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include <cmath>
#include <functional>
#include <iostream>
#include <string>
#include <utility>

// On its way through a bar the price doesn't see a script's order where the nearest level of its
// kind is exactly 0, nor what lies behind that one. What it has run past like this has its turn
// behind the first round of the next point, not in it.
namespace {
using namespace pineforge::order_machine;
using pineforge::NativePathPhase;
using pineforge::QuantityIntent;
constexpr double tick = 0.01;
constexpr auto buy = Side::Buy, sell = Side::Sell;

Price stop(int ticks) { return {Price::Stop, ticks * tick}; }
Price limit(int ticks) { return {Price::Limit, ticks * tick}; }
Price stop_limit(int at, int ticks) { return {Price::StopLimit, at * tick, ticks * tick}; }

struct Funds {
    double capital = 1'000'000;
    double margin = 0; // a share of the value
    bool oldest_first = true;
};

// The first closing calculation sends all orders.
struct Script final : Host {
    using Calls = std::function<void(Script&)>;
    Market market{1, tick};
    Account account;
    pine::orders::Desk desk{market, &account};
    Run run;
    Calls calls;
    std::string log; // of each trade: the name, the units with their side's sign, the price in ticks

    Script(const Funds& funds, bool on_close, Calls sends)
        : account(market, {funds.capital, 1000, funds.margin, funds.margin, Terms::Percent, 0,
                           funds.oldest_first}),
          run(desk, {false, false, on_close}, *this), calls(std::move(sends)) {}

    bool passed(double) override { return false; }
    void calculate(double, bool closing) override {
        if (closing && calls) std::exchange(calls, nullptr)(*this);
    }
    void filled(const Fill& fill) override {
        if (fill.refused) log += "refused ";
        log += (fill.margin ? "call" : fill.terms.key) + " " + std::to_string(along(fill.side, fill.steps))
             + " at " + std::to_string(std::lround(fill.price / tick)) + "; ";
    }

    void entry(const char* id, Side side, double units, Price price = {}) {
        desk.entry({id, id}, side, units, 10, price);
    }
    void order(const char* id, Side side, double units, Price price, const char* reduces = nullptr) {
        pine::orders::Call call{id, id};
        if (reduces) call.group = {Group::Reduce, reduces};
        desk.order(call, side, units, price);
    }
    void exit(const char* id, const char* from, Price price) {
        desk.exit({id, id}, {from}, QuantityIntent::all(), {{price.kind, price.level}});
    }

    void walk(int open, int first, int second) {
        run.open(open * tick);
        run.move(first * tick);
        run.move(second * tick);
    }
    void bar(int open, int first, int second, int last) {
        walk(open, first, second);
        run.close(last * tick);
    }
};

struct Row {
    const char* name;
    Funds funds;
    int start; // the quiet bar before the way
    Script::Calls calls, way;
    std::string log;
    bool on_close = false;
};

int failures = 0;

void check(const Row& row) {
    Script script(row.funds, row.on_close, row.calls);
    script.run.open(row.start * tick);
    script.run.close(row.start * tick);
    row.way(script);
    if (script.log == row.log) return;
    ++failures;
    std::cerr << "FAIL " << row.name << ": expected '" << row.log << "', got '" << script.log << "'\n";
}

// Measured. At the low the account looks behind the first round, and the call that it finds trades
// before all that the fall has run past. The rows with ten times the capital are controls, derived:
// there is no call.
void behind_a_margin_call() {
    struct Shape {
        const char* name;
        Funds funds;
        Script::Calls more; // beside a lot A of 72 and a lot B of 48
        const char* called;
        const char* rich;
    };
    const Funds tenth{1'000'000, 0.10, true}, tenth_by_id{1'000'000, 0.10, false};
    const Funds quarter_by_id{1'000'000, 0.25, false};
    const auto stops = [](int x, int y) {
        return [x, y](Script& s) {
            s.exit("X", "A", stop(x));
            s.exit("Y", "B", stop(y));
        };
    };
    const Shape shapes[] = {
        {"an entry's limit at 0", tenth, [](Script& s) { s.entry("L", buy, 7, limit(0)); },
         "call -120 at -160; L 7 at 0; call -7 at -160; ", "L 7 at 0; "},
        {"an order's limit at 0", quarter_by_id, [](Script& s) { s.order("L", buy, 7, limit(0)); },
         "call -72 at -160; call -48 at -160; L 7 at 0; call -7 at -160; ", "L 7 at 0; "},
        {"two stops at 0", tenth, stops(0, 0),
         "call -120 at -160; ", "X -72 at -160; Y -48 at -160; "},
        {"a stop behind an older one at 0", tenth_by_id, stops(0, -40),
         "call -72 at -160; call -48 at -160; ", "Y -48 at -160; X -72 at -160; "},
        {"a stop behind a younger one at 0", quarter_by_id, stops(-30, 0),
         "call -72 at -160; call -48 at -160; ", "X -72 at -160; Y -48 at -160; "},
        // Derived, not measured. It meets its stop behind the call, and its limit allows the price there.
        {"a stop-limit at 0", tenth, [](Script& s) { s.order("S", sell, 7, stop_limit(0, -200)); },
         "call -120 at -160; S -7 at -160; call 7 at -160; ", "S -7 at -160; "},
    };
    for (const auto& shape : shapes) {
        for (const bool rich : {false, true}) {
            Funds funds = shape.funds;
            if (rich) funds.capital *= 10;
            const auto calls = [&](Script& s) {
                s.entry("A", buy, 72);
                s.entry("B", buy, 48);
                shape.more(s);
            };
            check({shape.name, funds, 1000, calls, [](Script& s) { s.bar(1000, 1010, -160, -160); },
                   std::string("A 72 at 1000; B 48 at 1000; ") + (rich ? shape.rich : shape.called)});
        }
    }
}

// Measured. The limit L alone gives the way a point. It fills there, then the two stops that the way
// has run past, the harder level first. The third stop is seen again.
void behind_another_order() {
    const auto lots = [](Side side, int y, int z, int l) {
        return [=](Script& s) {
            for (const char* id : {"A", "B", "C"}) s.entry(id, side, 1);
            s.exit("X", "A", stop(0));
            s.exit("Y", "B", stop(y));
            s.exit("Z", "C", stop(z));
            s.order("L", side, 1, limit(l));
        };
    };
    check({"a limit on the fall", {}, 50, lots(buy, -3, -8, -5), [](Script& s) { s.bar(50, 53, -30, -20); },
           "A 1 at 50; B 1 at 50; C 1 at 50; L 1 at -5; Y -1 at -5; X -1 at -5; Z -1 at -8; "});
    check({"a limit on the rise", {}, -50, lots(sell, 3, 8, 5), [](Script& s) { s.bar(-50, -53, 30, 20); },
           "A -1 at -50; B -1 at -50; C -1 at -50; L -1 at 5; Y 1 at 5; X 1 at 5; Z 1 at 8; "});
}

// Derived, not measured: the first round takes what stands at its very tick and what its fills
// bring into being, before all that has been run past.
void the_first_round() {
    const auto fall = [](Script& s) { s.bar(50, 53, -30, -20); };
    check({"a limit at the low", {}, 50, [](Script& s) {
               s.entry("A", buy, 1);
               s.exit("X", "A", stop(0));
               s.order("L", buy, 1, limit(-30));
           }, fall, "A 1 at 50; L 1 at -30; X -1 at -30; "});
    check({"an exit made there", {}, 50, [](Script& s) {
               s.entry("A", buy, 1);
               s.exit("X", "A", stop(0));
               s.entry("E", buy, 1, limit(-5));
               s.exit("Y", "E", stop(-3));
           }, fall, "A 1 at 50; E 1 at -5; Y -1 at -5; X -1 at -5; "});
    // Its group lowers K, which gets a new place. It pays the price here, not its level.
    check({"an order lowered there", {}, 50, [](Script& s) {
               s.order("L", buy, 1, limit(-30), "G");
               s.order("K", buy, 3, limit(0), "G");
           }, fall, "L 1 at -30; K 2 at -30; "});
}

// Derived, not measured: a close has no second round. What the last stretch has run past waits
// for the next opening, and there it is an order like any other. Where orders fill on the close it
// has its turn behind the closing calculation, at the price there, a limit too.
void behind_a_close() {
    const Script::Calls stop_at_0 = [](Script& s) {
        s.entry("E", buy, 1, stop(10));
        s.exit("X", "E", stop(0));
    };
    const Script::Calls limit_at_0 = [](Script& s) {
        s.entry("E", sell, 1, limit(20));
        s.exit("X", "E", limit(0));
    };
    const Script::Calls once = [](Script& s) { s.bar(-50, -53, 30, -20); };
    const Script::Calls beyond = [](Script& s) {
        s.bar(-50, -53, 30, -20);
        s.bar(-10, -8, -30, -25);
    };
    const Script::Calls back = [](Script& s) {
        s.bar(-50, -53, 30, -20);
        s.bar(10, 8, 12, 11);
    };
    const Script::Calls smaller = [](Script& s) {
        s.walk(-50, -53, 30);
        s.run.move(-20 * tick, NativePathPhase::Close);
        s.bar(-10, -8, -30, -25);
    };
    check({"a stop, opening beyond", {}, -50, stop_at_0, beyond, "E 1 at 10; X -1 at -10; "});
    check({"a stop, opening before it", {}, -50, stop_at_0, back, "E 1 at 10; "});
    check({"a stop, a smaller close", {}, -50, stop_at_0, smaller, "E 1 at 10; X -1 at -10; "});
    check({"a stop, orders on the close", {}, -50, stop_at_0, once, "E 1 at 10; X -1 at -20; ", true});
    check({"a limit, opening beyond", {}, -50, limit_at_0, beyond, "E -1 at 20; X 1 at -10; "});
    check({"a limit, opening before it", {}, -50, limit_at_0, back, "E -1 at 20; "});
    check({"a limit, a smaller close", {}, -50, limit_at_0, smaller, "E -1 at 20; X 1 at -10; "});
    check({"a limit, orders on the close", {}, -50, limit_at_0, once, "E -1 at 20; X 1 at -20; ", true});
}

// Derived, not measured: no second round follows a live leg. What it has run past has its turn
// right at its end, behind what stands at that price.
void a_live_leg() {
    const auto update = [](const char* name, int high, int level, const char* log) {
        check({name, {}, 10, [=](Script& s) {
                   s.entry("A", buy, 1);
                   s.exit("X", "A", stop(0));
                   s.order("L", buy, 1, limit(level));
               }, [=](Script& s) {
                   s.run.open(10 * tick);
                   s.run.prices({10 * tick, 10 * tick, 10 * tick}, {-20 * tick, high * tick, -20 * tick});
               }, log});
    };
    update("a second leg", 53, 0, "A 1 at 10; X -1 at -20; L 1 at 0; ");
    update("a second leg, a limit at its end", 53, -20, "A 1 at 10; L 1 at -20; X -1 at -20; ");
    // The first leg of an update is a jump for a new limit, which pays its end.
    update("a first leg", 10, 0, "A 1 at 10; X -1 at -20; L 1 at -20; ");
    update("a first leg, a limit at its end", 10, -20, "A 1 at 10; L 1 at -20; X -1 at -20; ");
}
} // namespace

int main() {
    behind_a_margin_call();
    behind_another_order();
    the_first_round();
    behind_a_close();
    a_live_leg();
    return failures ? 1 : 0;
}
