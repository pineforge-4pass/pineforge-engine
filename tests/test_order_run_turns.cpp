// A run made with `decides` asks its host about each order that has a turn at a price:
// how much of it trades, whether it may trade here at all, and whether it has met a print.
// It asks in every call that can trade. Where a bar opens and at a print it also asks for
// that price's number among the calls, which says what was sent there, and behind each price
// whether the host has booked a fill itself. Any other run asks nothing and trades each
// order as it was sent.
//
// Derived, not measured: made-up prices, a tick of 1, a slippage of one tick and
// orders of whole units. A row is written for a buyer, in ticks from 100, and played
// a second time for a seller with the prices mirrored there.
//
// Red before the change: Run took no fourth argument and had neither print() nor
// carried_open(), and Host had none of the questions.
#include <pineforge/order_run.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace om = pineforge::order_machine;
using om::Price;
using om::Side;
using om::Steps;

struct Trade {
    std::string order;
    double price; // in ticks from 100
    Steps units;  // below zero: the buyer sells, the seller buys

    bool operator==(const Trade& other) const {
        return order == other.order && price == other.price && units == other.units;
    }
};

// Where one is missing, Host's own answer counts.
struct Answers {
    std::optional<Steps> most = {}; // units that a turn takes
    std::optional<bool> trades_here = {};
    std::optional<std::uint64_t> announced = {}; // the number of the price among the calls
    std::optional<bool> met_print = {};
};

struct Desk : om::Machine {
    using Machine::Machine;
    using Machine::place_price;
};

struct Program final : om::Host, om::Money {
    const int side; // 1 for the buyer, -1 for the seller
    const Answers answers;
    Desk machine;
    om::Run run;
    std::vector<Trade> trades;
    std::vector<double> turns; // the prices at which a turn was asked about
    int questions = 0;         // the others
    int calculations = 0;
    bool books = false;        // it has booked a fill itself, and nobody has asked yet
    Steps missing = 0;         // the account's next look calls for these units
    std::optional<om::From> sends; // the next calculation sends the order with this word
    std::uint64_t calls = 0;

    // The way does not see the level `unseen`, in ticks from 100.
    Program(int side, bool decides, Answers answers, om::When when = {}, std::optional<double> unseen = {})
        : side(side), answers(answers),
          machine({1, 1, 1, 0, 0, unseen ? std::optional{at(*unseen)} : std::nullopt}, this),
          run(machine, when, *this, decides) {
        machine.start();
    }

    double at(double ticks) const { return 100 + side * ticks; }
    double ticks(double price) const { return side * (price - 100); }
    Side way(Steps units) const { return (units > 0) == (side > 0) ? Side::Buy : Side::Sell; }

    // Every order is a call and a batch of its own, so the one sent first has the first turn.
    om::Instruction call(const std::string& name) {
        om::Instruction terms{name, name};
        terms.batch = terms.call = ++calls;
        return terms;
    }
    void send(const std::string& name, Steps units, Price price = {}, om::From from = om::From::NextPoint) {
        if (price.kind != Price::Market) price.level = at(price.level);
        auto terms = call(name);
        terms.from = from;
        machine.place(machine.quote(terms, way(units), std::abs(units), price));
    }
    // It closes all that is held and has met no lots yet.
    void send_close(Price price) {
        price.level = at(price.level);
        machine.place_price(call("close"), Side::Sell, price, 0, om::Scope{}, true);
    }
    // One lot bought at 0, ahead of the run.
    void hold(Steps units) {
        send("lot", units);
        machine.jump(at(0));
        machine.start();
    }

    bool passed(double) override { return false; }
    void calculate(double, bool) override {
        ++calculations;
        if (const auto from = std::exchange(sends, {})) send("order", 3, {}, *from);
    }
    void filled(const om::Fill& fill) override {
        const Steps units = fill.refused ? 0 : fill.steps;
        trades.push_back({fill.margin ? "call" : fill.terms.key.text(), ticks(fill.price),
                          fill.side == way(1) ? units : -units});
    }
    void at_turn(const om::Order& order, double raw, double price, const om::Machine::Preferred& first,
                 const om::Machine::Take& take, std::size_t pending) override {
        turns.push_back(ticks(raw));
        if (!answers.most) return Host::at_turn(order, raw, price, first, take, pending);
        take(std::min(order.steps, *answers.most), price, first, order.terms.highest, {});
    }
    bool trades_here(const om::Order& order) override {
        ++questions;
        return answers.trades_here.value_or(Host::trades_here(order));
    }
    std::optional<std::uint64_t> announced() override {
        ++questions;
        return answers.announced ? answers.announced : Host::announced();
    }
    bool met_print(const om::Order& order) override {
        ++questions;
        return answers.met_print.value_or(Host::met_print(order));
    }
    bool has_booked() override {
        ++questions;
        return std::exchange(books, false);
    }

    om::Due booked(const om::Booked&, Steps waiting) override { return {waiting}; }
    om::Due look(double, Steps waiting) override {
        if (const Steps units = std::exchange(missing, 0))
            return {units, std::numeric_limits<double>::infinity(), true};
        return {waiting};
    }
};

int failures = 0;

void check(bool good, const Program& p, const std::string& what) {
    if (good) return;
    ++failures;
    std::cerr << (p.side > 0 ? "buyer, " : "seller, ") << what << ':';
    for (const auto& trade : p.trades)
        std::cerr << ' ' << trade.order << ' ' << trade.units << " at " << trade.price << ',';
    for (const double turn : p.turns) std::cerr << " a turn at " << turn << ',';
    std::cerr << ' ' << p.questions << " questions, " << p.calculations << " calculations, "
              << p.machine.orders().size() << " orders wait\n";
}

// How the host answers, and how many of an order's three units then trade.
struct Case {
    const char* name;
    bool decides;
    Answers answers;
    Steps units;
};

const Case cases[] = {
    {"nobody is asked", false, {0, false, 0, false}, 3},
    {"Host's own answers", true, {}, 3},
    {"a turn takes two", true, {2}, 2},
    {"not at this price", true, {{}, false}, 0},
};

// The order has had its turn at this price. It buys, so it pays one tick more. One that
// may not trade there waits on.
void expect(const Program& p, const Case& c, double at, const std::string& what) {
    std::vector<Trade> trades;
    std::vector<double> turns;
    if (c.units) trades.push_back({"order", at + 1, c.units});
    if (c.units && c.decides) turns.push_back(at);
    const std::size_t waiting = c.units ? 0 : 1;
    check(p.trades == trades && p.turns == turns && p.machine.orders().size() == waiting
              && (c.decides || !p.questions),
          p, what + ", " + c.name);
}

// The order has its turn in one call of the run.
struct Row {
    const char* name;
    Price price;              // of the order, in ticks from 100
    void (*before)(Program&); // ahead of the order
    void (*turn)(Program&);   // the call
    double at;                // the price of the turn
    std::optional<double> unseen = {}; // a level that the way runs past without a halt
};

void opened(Program& p) { p.run.open(p.at(0)); }
void printed(Program& p) { p.run.print(p.at(0), true); }
void printed_again(Program& p) { p.run.print(p.at(0)); }
void printed_beyond(Program& p) { p.run.print(p.at(5)); }
void carried(Program& p) { p.run.carried_open(p.at(0)); }

// The trail stands on a lot of its own and starts where the move ends. Its stop is
// three ticks behind, at 2, and nothing reaches it.
void trailed(Program& p) {
    p.hold(1);
    opened(p);
    p.machine.protect({p.call("trail"), {"lot"}, pineforge::QuantityIntent::all(),
                       {{Price::Trail, p.at(5), false, 3}}});
}

// The price has gone from 0 to 5 since the last calculation, and no farther either way.
void quoted(Program& p) {
    const double from = p.at(0), to = p.at(5);
    p.run.prices({from, from, from}, {to, std::max(from, to), std::min(from, to)});
}

// A stop trades at the price that is there: at its level where a move halts at it, at 5
// where a print, a quote or a jump has gone beyond it. One that the way has run past
// unseen has its turn there as well, behind the others.
const Row rows[] = {
    {"where a bar opens", {}, nullptr, opened, 0},
    {"in the reply", {}, opened, [](Program& p) { p.run.reply(); }, 0},
    {"on the way to an extreme", {Price::Stop, 2}, opened, [](Program& p) { p.run.move(p.at(5)); }, 2},
    {"at an extreme", {Price::Stop, 5}, opened, [](Program& p) { p.run.move(p.at(5)); }, 5},
    {"where a trail starts at an extreme", {Price::Stop, 5}, trailed,
     [](Program& p) { p.run.move(p.at(5)); }, 5},
    {"where a bar closes", {Price::Stop, 5}, opened, [](Program& p) { p.run.close(p.at(5)); }, 5},
    {"where a bar closes with a jump", {Price::Stop, 2}, opened,
     [](Program& p) { p.run.jump_to_close(p.at(5)); }, 5},
    {"at a quote", {Price::Stop, 2}, opened, quoted, 5},
    {"at a quote, unseen", {Price::Stop, 2}, opened, quoted, 5, 2},
    {"at a bar's first print", {}, nullptr, printed, 0},
    {"at a later print", {Price::Stop, 2}, printed, printed_beyond, 5},
    {"at a later print, unseen", {Price::Stop, 2}, printed, printed_beyond, 5, 2},
    {"where a trail starts at a later print", {Price::Stop, 2}, trailed, printed_beyond, 5},
    {"at an opening without a print", {}, nullptr, carried, 0},
    {"at a halt of a way", {Price::Stop, 2}, opened, [](Program& p) { p.run.way(p.at(5)); }, 2},
    {"where a way ends", {Price::Stop, 5}, opened, [](Program& p) { p.run.way(p.at(5)); }, 5},
};

void has_its_turn(const Row& row, int side) {
    for (const auto& c : cases) {
        Program p(side, c.decides, c.answers, {}, row.unseen);
        if (row.before) row.before(p);
        p.send("order", 3, row.price);
        row.turn(p);
        expect(p, c, row.at, row.name);
    }
}

// A calculation sends the order. One for this very point trades right behind the
// calculation. Where a bar closes any other has its turn with the orders on close.
void sent_in_a_calculation(int side) {
    const auto closes = [](Program& p) { p.run.close(p.at(5)); };
    const struct {
        const char* name;
        om::From from;
        bool on_close;
        void (*turn)(Program&);
        double at;
    } calls[] = {
        {"right behind a closing calculation", om::From::ThisPoint, false, closes, 5},
        {"with the orders on close", om::From::NextPoint, true, closes, 5},
        {"right behind a calculation at a live price", om::From::ThisPoint, false,
         [](Program& p) { p.run.calculate(p.at(0)); }, 0},
    };
    for (const auto& call : calls) {
        for (const auto& c : cases) {
            Program p(side, c.decides, c.answers, {false, false, call.on_close});
            opened(p);
            p.sends = call.from;
            call.turn(p);
            expect(p, c, call.at, call.name);
        }
    }
}

// Three units are held, and a trail without a distance starts at 2. The first trade of a
// live bar jumps over that start to 5, so the stop lies at 5 as well and has its turn as
// the run leaves the opening. It sells one tick lower, at 4.
void a_trail_at_the_first_trade(int side) {
    const struct {
        const char* name;
        bool decides;
        Answers answers;
        Steps units;
    } hosts[] = {
        {"nobody is asked", false, {0, false}, 3},
        {"Host's own answers", true, {}, 3},
        {"not at this price", true, {{}, false}, 0},
    };
    for (const auto& host : hosts) {
        Program p(side, host.decides, host.answers);
        p.hold(3);
        p.machine.protect({p.call("trail"), {"lot"}, pineforge::QuantityIntent::all(),
                           {{Price::Trail, p.at(2), false, 0}}});
        p.run.open(p.at(5));
        check(p.trades.empty(), p, std::string("a trail where a live bar opens, ") + host.name);
        p.run.leave_opening(p.at(5));
        std::vector<Trade> trades;
        if (host.units) trades.push_back({"trail", 4, -host.units});
        check(p.trades == trades && p.turns.size() == std::size_t{host.decides && host.units}, p,
              std::string("a trail as a live bar's opening is left, ") + host.name);
    }
}

// The account calls for three units as it looks at the opening. That order has its turn
// at the chart's next state, here at the same price. Its units are the host's to say. Nobody
// asks whether it may trade there.
void the_accounts_call(int side) {
    for (const bool decides : {false, true}) {
        Program p(side, decides, {2, false});
        p.hold(3);
        p.missing = 3;
        opened(p);
        const om::Run::Quote still{p.at(0), p.at(0), p.at(0)};
        p.run.prices(still, still, true);
        const Steps units = decides ? 2 : 3;
        const std::vector<Trade> trades{{"call", -1, -units}};
        check(p.trades == trades && p.turns.size() == std::size_t{decides}, p, "the account's call");
    }
}

// The run makes the account's look behind a print of a live bar, and the two units that are missing
// there wait as a call. Whether it asks its host about each turn plays no part.
// include/pineforge/order_run.hpp, Run::print: "Behind the orders the account looks (Machine::look),
// whoever the host is."
// expectation corrected: with a host that it asks, two units missing and no call -> none missing and
// one call, because the run left that look to such a host. Red before the change with that host.
void the_look_behind_a_print(int side) {
    const struct {
        const char* name;
        void (*turn)(Program&);
    } calls[] = {
        {"at a bar's first print", printed},
        {"at a later print", printed_again},
        {"at an opening without a print", carried},
    };
    for (const auto& call : calls)
        for (const bool decides : {false, true}) {
            Program p(side, decides, {});
            p.hold(3);
            p.missing = 2;
            call.turn(p);
            check(p.missing == 0 && p.machine.orders().size() == 1, p, std::string("the look ") + call.name);
        }
}

// One unit is held. A close with a limit at -4 is sent, and behind it an order that sells
// two at market. A close meets its lots at its first turn. If it was sent at the price of
// the round, the market order goes first: 1 - 2 = -1, and the close waits to buy that unit
// back at -4. If it was sent before, it goes first and sells the unit held at 0, which is
// above its limit. The two of the market order, one tick lower, then open a new position.
// The lot is call 1, the close 2 and the market order 3.
void a_close_sent_here(int side) {
    const struct {
        const char* name;
        void (*round)(Program&);
    } calls[] = {
        {"where a bar opens", opened},
        {"at a bar's first print", printed},
        {"at a later print", printed_again},
        {"at an opening without a print", carried},
    };
    for (const auto& call : calls) {
        for (const bool here : {true, false}) {
            Program p(side, true, {{}, {}, here ? 1 : 3});
            p.hold(1);
            p.send_close({Price::Limit, -4});
            p.send("turn", -2);
            call.round(p);
            const Trade closes{"close", 0, -1}, turns{"turn", -1, -2};
            const auto& orders = p.machine.orders();
            if (here) {
                const bool waits = orders.size() == 1 && orders[0].has_side() && orders[0].side == p.way(1);
                check(waits && p.trades == std::vector<Trade>{turns}, p,
                      std::string(call.name) + ", a close sent here");
            } else {
                check(orders.empty() && p.trades == std::vector<Trade>{closes, turns}, p,
                      std::string(call.name) + ", a close sent before");
            }
        }
    }
}

// The first price is 0, short of a limit at -2. The print behind it, at -3, jumps over that
// level. An order that has met a print before trades at its own level, -2, and any other at
// the price of this one, -3. An opening without a print is none.
void a_limit_meets_a_print(int side) {
    const struct {
        const char* name;
        void (*first)(Program&);
        bool decides;
        std::optional<bool> met;
        double price;
    } limits[] = {
        {"nobody is asked", printed, false, false, -2},
        {"Host's own answer", printed, true, {}, -2},
        {"it has not met the print", printed, true, false, -3},
        {"a quiet print", [](Program& p) { p.run.print(p.at(0), true, true); }, true, {}, -2},
        {"an opening without a print", carried, true, {}, -3},
    };
    for (const auto& limit : limits) {
        Program p(side, limit.decides, {{}, {}, {}, limit.met});
        p.send("limit", 3, {Price::Limit, -2});
        limit.first(p);
        p.run.print(p.at(-3));
        check(p.trades == std::vector<Trade>{{"limit", limit.price, 3}}, p,
              std::string("a limit behind the first price, ") + limit.name);
    }
}

// The host books a fill itself, and filled() never hears of it. The run asks as it leaves the
// price, and one calculation follows. The next price finds nothing new. A run that asks
// nothing can't know of the fill.
void the_host_books(int side) {
    const struct {
        const char* name;
        void (*price)(Program&);
    } calls[] = {
        {"where a bar opens", opened},
        {"at a bar's first print", printed},
        {"at a later print", printed_again},
        {"at an opening without a print", carried},
    };
    for (const auto& call : calls) {
        for (const bool decides : {true, false}) {
            Program p(side, decides, {}, {true});
            p.books = true;
            call.price(p);
            check(p.calculations == int{decides}, p, std::string(call.name) + ", a fill that the host books");
            printed_again(p);
            check(p.calculations == int{decides}, p, std::string(call.name) + ", the price behind it");
        }
    }
}

// An order waits at market behind the first print. At a price that is called quiet no round
// opens: the order waits on, and nobody is asked about its turn. Whether a print is quiet
// or not, a run that calculates at every point does so there. An opening without a print is
// no such point.
void a_quiet_price(int side) {
    const struct {
        const char* name;
        void (*price)(Program&, bool quiet);
        int calculations;
    } calls[] = {
        {"a bar's first print", [](Program& p, bool quiet) { p.run.print(p.at(0), true, quiet); }, 1},
        {"a later print", [](Program& p, bool quiet) { p.run.print(p.at(0), false, quiet); }, 1},
        {"an opening without a print", [](Program& p, bool quiet) { p.run.carried_open(p.at(0), quiet); }, 0},
    };
    for (const auto& call : calls) {
        for (const bool quiet : {true, false}) {
            Program p(side, true, {}, {false, true});
            printed(p);
            p.calculations = 0;
            p.send("order", 3);
            call.price(p, quiet);
            std::vector<Trade> trades;
            if (!quiet) trades.push_back({"order", 1, 3});
            check(p.trades == trades && p.turns.size() == trades.size()
                      && p.machine.orders().size() == std::size_t{quiet} && p.calculations == call.calculations,
                  p, std::string(call.name) + (quiet ? ", quiet" : ", not quiet"));
        }
    }
}
} // namespace

int main() {
    for (const int side : {1, -1}) {
        for (const auto& row : rows) has_its_turn(row, side);
        sent_in_a_calculation(side);
        a_trail_at_the_first_trade(side);
        the_accounts_call(side);
        the_look_behind_a_print(side);
        a_close_sent_here(side);
        a_limit_meets_a_print(side);
        the_host_books(side);
        a_quiet_price(side);
    }
    return failures != 0;
}
