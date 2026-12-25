// SPDX-License-Identifier: Apache-2.0
// Orders with one number were sent together: they are one batch. Of the orders a
// price has reached, the batch with the lowest number has the turn. All of it
// trades in the recorded order, then whoever listens hears of it, and only then is
// the next batch taken. A close or a trail meets a lot that its own batch has opened
// inside that batch, and any other at its own turn. First the order machine alone,
// then programs that name the number.
#include "cancel_by_number.hpp"
#include "native_current_fixture.hpp"

#include <pineforge/order_machine.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;
namespace om = pineforge::order_machine;

namespace {

using om::Price;
using om::Side;

// Whole units and whole prices. It writes down each order as it trades, and a
// stroke each time the machine says that a batch is done.
struct Book : om::Machine {
    explicit Book(double slippage = 0)
        : Machine({1, 1, slippage}) { start_calculation(100); }

    using Machine::newest_call;
    std::string told;
    std::function<void()> after_batch;
    void batch_ended(std::uint64_t) override {
        told += '|';
        if (after_batch) after_batch();
    }

    static om::Instruction call(const char* key, std::uint64_t batch, std::uint64_t rank = 0) {
        om::Instruction terms{key, key};
        terms.batch = batch;
        terms.rank = {rank, rank};
        return terms;
    }
    void send(const char* key, std::uint64_t batch, Side side, Price price = {}, om::Steps units = 1,
              std::uint64_t rank = 0) {
        place(quote(call(key, batch, rank), side, units, price));
    }
    // It sells all there is at a stop, or behind the best price since its start. The
    // stop is a program's close without an owner: it ends if its turn finds nothing.
    void send_close(const char* key, std::uint64_t batch, double stop) {
        om::Scope all;
        all.complete = true;
        place_price(call(key, batch), Side::Sell, {Price::Stop, stop}, 0, all, true);
    }
    void send_trail(const char* key, std::uint64_t batch, double start, double behind) {
        place_price(call(key, batch), Side::Sell, {Price::Trail, start, behind}, 0, om::Scope{}, true);
    }
    // A bar opens at this price.
    void open_at(double price) {
        jump(price, [this](const om::Order& order, double raw, double at, const Preferred& first,
                           const Take& take, std::size_t pending) {
            told += order.terms.key;
            as_placed(order, raw, at, first, take, pending);
        });
    }
};

struct Sent {
    const char* key;
    std::uint64_t batch;
    Side side;
    Price price = {};
    std::uint64_t rank = 0; // of a market order
};
struct Row {
    const char* name;
    std::vector<Sent> orders; // one unit each, as they are placed
    const char* told;
};

// Each order is reached at 100. The recorded order of one batch is its market
// orders and stops, purchases before sales, and then its limits: b t s l.
std::vector<Row> rows() {
    const Price limit{Price::Limit, 100}, stop{Price::Stop, 100}, both{Price::StopLimit, 100, 100};
    const auto buy = Side::Buy, sell = Side::Sell;
    std::vector<Row> all;
    for (const std::uint64_t number : {0, 7})
        all.push_back({number ? "one batch, any number" : "one batch, no number",
                       {{"l", number, buy, limit}, {"s", number, sell}, {"b", number, buy}, {"t", number, buy, stop}},
                       "btsl|"});
    all.push_back({"two batches",
                   {{"l", 5, buy, limit}, {"s", 5, sell}, {"b", 9, buy}, {"t", 9, buy, stop}}, "sl|bt|"});
    all.push_back({"the number counts, not the place",
                   {{"b", 9, buy}, {"t", 9, buy, stop}, {"l", 5, buy, limit}, {"s", 5, sell}}, "sl|bt|"});
    all.push_back({"each a batch of its own",
                   {{"l", 1, buy, limit}, {"s", 2, sell}, {"b", 3, buy}, {"t", 4, buy, stop}}, "l|s|b|t|"});
    // A stop-limit that meets its stop at 100 is a limit from there, in its own batch.
    all.push_back({"a stop-limit before a purchase", {{"q", 1, buy, both}, {"b", 2, buy}}, "q|b|"});
    all.push_back({"a stop-limit beside a purchase", {{"q", 1, buy, both}, {"b", 1, buy}}, "bq|"});
    // Where the caller ranks its market orders, the lowest rank goes first among
    // them, and its batch with it. A price that was sent before them keeps its turn.
    all.push_back({"a later batch of lower rank", {{"b", 1, buy, {}, 1}, {"s", 2, sell, {}, 0}, {"l", 3, buy, limit}},
                   "s|b|l|"});
    all.push_back({"a limit before both ranks", {{"l", 1, buy, limit}, {"b", 2, buy, {}, 1}, {"s", 3, sell, {}, 0}},
                   "l|s|b|"});
    all.push_back({"ranks inside a batch", {{"b", 1, buy, {}, 1}, {"s", 1, sell, {}, 0}, {"l", 1, buy, limit}},
                   "sbl|"});
    return all;
}

void check(const Row& row) {
    Book book;
    for (const auto& order : row.orders) book.send(order.key, order.batch, order.side, order.price, 1, order.rank);
    book.open_at(100);
    CHECK(book.told == row.told);
    CHECK(book.orders().empty());
}

// Three units are held, and a stop at 100 closes one of them. It has its turn by
// its number, between the two sales or behind both.
void exit_of_a_lot() {
    for (const bool alone : {true, false}) {
        Book book;
        book.send("h", 0, Side::Buy, {}, 3);
        book.open_at(100);
        book.told.clear();
        book.send("s", alone ? 2 : 1, Side::Sell);
        book.protect({Book::call("x", alone ? 3 : 1), {}, pineforge::QuantityIntent::units(1), {{Price::Stop, 100}}});
        book.send("u", alone ? 4 : 1, Side::Sell);
        book.open_at(100);
        CHECK(book.told == (alone ? "s|x|u|" : "sux|"));
        CHECK(book.held() == 0);
    }
}

// The next batch is still in the queue when the listener hears of the first. So
// the listener can take one of its orders back.
void cancelled_between_batches() {
    Book book;
    book.send("s", 5, Side::Sell);
    book.send("b", 9, Side::Buy);
    book.send("t", 9, Side::Buy, {Price::Stop, 100});
    book.after_batch = [&] {
        for (const auto& order : book.orders()) {
            if (order.terms.key != "b") continue;
            cancel_by_number(book, {order.place});
            return;
        }
    };
    book.open_at(100);
    CHECK(book.told == "s|t|");
    CHECK(book.held() == 0); // -1 + 1
}

// Both name one batch. The sale was sent in a later call than the last one that this
// price takes, so it waits for the next look.
void sent_too_late() {
    Book book;
    const std::pair<const char*, Side> orders[] = {{"b", Side::Buy}, {"s", Side::Sell}};
    for (const auto& [key, side] : orders) {
        auto terms = Book::call(key, 1);
        terms.call = side == Side::Buy ? 1 : 2;
        book.place(book.quote(terms, side, 1, {}));
    }
    for (const std::uint64_t newest : {1, 2}) {
        book.newest_call = newest;
        book.open_at(100);
        CHECK(book.told == (newest == 1 ? "b|" : "b|s|"));
    }
}

// b buys one unit and s sells one. A stop at 101 for everything is reached at 100
// already. In b's batch it takes that unit before s has its turn: 1 - 1 - 1 = -1.
// With the third number it comes behind s, finds nothing and ends: "With nothing
// held at that turn it ends" (docs/order-machine.md).
// expectation corrected: 1 order left -> none, because it waited on before.
void close_of_the_opening_batch(bool own) {
    Book book;
    book.send("b", 1, Side::Buy);
    book.send("s", 2, Side::Sell);
    book.send_close("c", own ? 1 : 3, 101);
    book.open_at(100);
    CHECK(book.told == (own ? "bc|s|" : "b|s|"));
    CHECK(book.held() == (own ? -1 : 0));
    CHECK(book.orders().empty());
}

// The print is 100 and the unit is booked at 101, one step of slippage above it. A
// trail that starts at 101 and sells two behind has not started there, in the batch of
// the purchase or behind it: what it sees is "the price at which that order trades,
// whatever price the fill books" (docs/pages/native-engine.md).
// expectation corrected: sold at 99 in the batch of the purchase -> held, because the
// trail took the booked price for its first one there.
void trail_of_the_opening_batch(bool own) {
    Book book(1);
    book.send("b", 1, Side::Buy);
    book.send_trail("x", own ? 1 : 2, 101, 2);
    book.open_at(100);
    REQUIRE(book.lots().size() == 1);
    CHECK(book.lots().front().opened_at == 101);
    book.open_at(99);
    CHECK(book.told == "b|");
    CHECK(book.held() == 1);
}

// What a program sends at 100, one call after the other. The next bar opens at a
// distance from there. The mirror image trades the other way, and its prices lie
// on the other side of 100.
struct Call {
    const char* label;
    double units;     // 0 closes everything
    Price price = {}; // its level is a distance too
};
enum class Names { Nothing, TheFirst, ItsReplace, OneForAll };
struct Fill {
    const char* label;
    double closed, opened;
    double held; // as its notice finds it
};
struct Program {
    const char* name;
    Names names; // the number that the last call names
    std::vector<Call> calls;
    double opens;
    std::vector<Fill> fills;
};

std::vector<Program> programs() {
    const std::vector<Call> three{{"limit", -1, {Price::Limit, 3}}, {"stop", 1, {Price::Stop, 2}},
                                  {"last", 1, {Price::Stop, 1}}};
    const std::vector<Call> close{{"buy", 1}, {"sale", -1}, {"last", 0, {Price::Stop, 1}}};
    const std::vector<Fill> joined{{"last", 0, 1, 0}, {"limit", 1, 0, 0}, {"stop", 0, 1, 1}};
    return {
        // The bar opens at 105 and reaches all three. Each has a turn of its own:
        // -1, then -1 + 1 = 0, then 1.
        {"no number", Names::Nothing, three, 5, {{"limit", 0, -1, -1}, {"stop", 1, 0, 0}, {"last", 0, 1, 1}}},
        // The last one trades with the limit, and before it, for it is a stop. The
        // program hears of both when 1 - 1 = 0 are held.
        {"the number of the first call", Names::TheFirst, three, 5, joined},
        {"the number of its replace", Names::ItsReplace, three, 5, joined},
        // Both stops, the farther one first, and then the limit: 1 + 1 - 1 = 1.
        {"one number in every call", Names::OneForAll, three, 5,
         {{"stop", 0, 1, 1}, {"last", 0, 1, 1}, {"limit", 1, 0, 1}}},
        // The stop at 101 is for everything, and 100 has reached it. Behind the sale
        // it finds nothing. In the batch of the purchase it takes that unit, and the
        // sale opens one.
        {"a close with no number", Names::Nothing, close, 0, {{"buy", 0, 1, 1}, {"sale", 1, 0, 0}}},
        {"a close with the number of the purchase", Names::TheFirst, close, 0,
         {{"buy", 0, 1, 0}, {"last", 1, 0, 0}, {"sale", 0, -1, -1}}},
    };
}

void check(const Program& program, double side) {
    Host host;
    std::vector<double> held;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        std::uint64_t first = 0;
        for (const auto& call : program.calls) {
            auto request = call.units ? tx(side * call.units, call.label) : flat(call.label);
            const double level = 100 + side * call.price.level;
            if (call.price.kind == Price::Stop) request.trigger = no::Stop{level};
            if (call.price.kind == Price::Limit) request.trigger = no::Limit{level};
            const bool last = &call == &program.calls.back();
            if (program.names == Names::OneForAll) request.batch = 1;
            else if (last && program.names != Names::Nothing) request.batch = first;
            const auto sent = h.submit(request);
            REQUIRE(sent.handle);
            if (first) continue;
            first = sent.event_ordinal;
            if (program.names == Names::ItsReplace) first = h.replace(*sent.handle, request).event_ordinal;
        }
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) {
        held.push_back(h.physical_position().signed_units);
    };
    auto setup = spec("order-batch");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100 + side * program.opens});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == program.fills.size() && held.size() == fills.size());
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const auto& wanted = program.fills[i];
        CHECK(fills[i].request().label == wanted.label);
        CHECK(fills[i].closed_units == wanted.closed);
        CHECK(fills[i].opened_units == side * wanted.opened);
        CHECK(held[i] == side * wanted.held);
    }
}

// One unit is held, and two closes of everything are one batch. The first one takes the
// unit, so the second finds nothing at its turn and ends. "The program hears of their
// fills after the last one" (docs/pages/native-engine.md), and by then it has ended.
void close_ends_before_its_batch_is_told(double side) {
    Host host;
    no::RequestHandle first, second;
    int heard = 0;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side));
        if (h.calculations != 2) return;
        auto close = flat("first");
        const auto sent = h.submit(close);
        REQUIRE(sent.handle);
        first = *sent.handle;
        close.label = "second";
        close.batch = sent.event_ordinal;
        second = put(h, close);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != first) return;
        ++heard;
        CHECK(!h.native_working_request(second));
        const auto ended = events<no::NoEffectEvent>(h);
        CHECK(ended.size() == 1 && ended[0].handle() == second);
    };
    auto setup = spec("order-batch");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 100});
    completed(host);
    CHECK(heard == 1 && events<no::ExecutionAppliedEvent>(host).size() == 2);
}

// Two orders that no price reaches. The run's hash is another one if the second
// names the number of the first.
void number_in_the_hash() {
    const auto hash = [](bool named) {
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            auto order = tx(1);
            order.trigger = no::Limit{50};
            const auto first = h.submit(order);
            if (named) order.batch = first.event_ordinal;
            put(h, order);
        };
        run(host, spec("order-batch"), {100, 100});
        completed(host);
        return host.native_continuation_hash();
    };
    CHECK(hash(false) == hash(false));
    CHECK(hash(false) != hash(true));
}

} // namespace

int main() {
    for (const auto& row : rows()) test(row.name, [&] { check(row); });
    test("an exit has its turn by its number", exit_of_a_lot);
    test("an order is cancelled between two batches", cancelled_between_batches);
    test("an order is sent after the price was reached", sent_too_late);
    for (const bool own : {true, false}) {
        test(own ? "a close of the opening's batch" : "a close of a later batch",
             [=] { close_of_the_opening_batch(own); });
        test(own ? "a trail of the opening's batch" : "a trail of a later batch",
             [=] { trail_of_the_opening_batch(own); });
    }
    for (const double side : {1.0, -1.0}) {
        const std::string way = side > 0 ? "long, " : "short, ";
        for (const auto& program : programs()) test((way + program.name).c_str(), [&] { check(program, side); });
        test((way + "a close ends before the program hears of its batch").c_str(),
             [=] { close_ends_before_its_batch_is_told(side); });
    }
    // Of two market orders with one number the purchase goes first, though the sale
    // was sent before it.
    test("a purchase before a sale", [] {
        check({"", Names::OneForAll, {{"sale", -1}, {"buy", 1}}, 0, {{"buy", 0, 1, 0}, {"sale", 1, 0, 0}}}, 1);
    });
    test("the number is part of the hash", number_in_the_hash);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
