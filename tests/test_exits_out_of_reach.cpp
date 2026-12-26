// SPDX-License-Identifier: Apache-2.0
// Many open lots can have exits that no price comes near. While orders at market trade, each of these exits is gone
// over at most twice for a price, and not once more for every fill. One that the price reaches has its turn all the
// same, whatever has brought it there: a trail has moved its stop, a close has left units for it, a fill is answered
// with a close, the price has jumped over its stop, its lot has opened at this very price, or the price comes in small
// steps. The order machine alone, with prices and units of our own.
#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>
#include <utility>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;
using pineforge::order_action::TradeWork;

constexpr std::size_t far_lots = 40; // no price here comes near their exits
constexpr double high = 1000, low = 1;

std::string name(std::size_t number) { return "lot " + std::to_string(number); }

struct Book : Machine {
    std::ostringstream traded; // the key and the price of each fill, in their order

    Book() : Machine({1, 1}) {
        start_calculation(100);
        for (std::size_t i = 0; i < far_lots; ++i) {
            enter(name(i));
            exit(name(i), {{Price::Limit, high}, {Price::Stop, low}});
        }
        jump(100);
        start();
    }

    void enter(const std::string& id, Steps units = 1) { place(quote({id, id}, Side::Buy, units, {})); }
    // For all units of the lot with this id, whether it is held or still has to open.
    void exit(const std::string& id, storage::Held<Leg> prices) {
        const auto key = "exit of " + id;
        protect({{key, key}, {id}, QuantityIntent::all(), std::move(prices)});
    }
    void close(const std::string& id, const QuantityIntent& units) {
        const auto key = "close of " + id;
        place(closing({key, key}, {id}, units));
    }
    // A lot of its own, opened at 100, with these prices for its exit.
    void open(const std::string& id, storage::Held<Leg> prices, Steps units = 1) {
        enter(id, units);
        exit(id, std::move(prices));
        jump(100);
        start();
    }

    void tell(const Fills& fills) {
        for (const auto fill : fills) traded << fill.terms.key << " at " << fill.price << "; ";
    }
    void to(double price) { tell(jump(price)); }
};

// `left`: so many lots are held at the end, beside those whose exits are far away.
bool check(const char* scene, const Book& book, const std::string& wanted, std::size_t left = 0) {
    const auto traded = book.traded.str();
    const bool ok = traded == wanted && book.lots().size() == far_lots + left;
    std::printf("%s%s: %s\n", ok ? "" : "FAIL ", scene, traded.empty() ? "no fill" : traded.c_str());
    if (!ok)
        std::printf("  wanted: %s and %zu lots, held are %zu\n", wanted.c_str(), far_lots + left, book.lots().size());
    return ok;
}

// On each bar the oldest lot closes and a new one opens.
bool nobody_asks_again() {
    constexpr std::size_t bars = 20;
    Book book;
    TradeWork work;
    std::size_t fills = 0;
    for (std::size_t bar = 0; bar < bars; ++bar) {
        const double price = 100 + static_cast<double>(bar % 3);
        book.close(name(bar), QuantityIntent::all());
        book.enter(name(far_lots + bar));
        book.exit(name(far_lots + bar), {{Price::Limit, high}, {Price::Stop, low}});
        auto* const before = std::exchange(TradeWork::active, &work);
        fills += book.jump(price).size();
        TradeWork::active = before;
        book.start_calculation(price);
    }
    bool ok = fills == 2 * bars && book.lots().size() == far_lots && book.exit_count() == far_lots;
    const auto most = 2 * bars * far_lots;
    // Only a library that is built with assertions counts them. This program always has its own.
    ok &= work.exit_rows <= most;
    std::printf("%s%zu bars with %zu lots: %zu fills, %llu exits gone over (at most %zu)\n", ok ? "" : "FAIL ", bars,
                far_lots, fills, static_cast<unsigned long long>(work.exit_rows), most);
    return ok;
}

// The trail starts at 110 and sells five points behind the best price: 120 - 5 = 115.
bool behind_a_trail() {
    Book book;
    book.open("own", {{Price::Trail, 110, false, 5}});
    for (const double price : {112, 120, 113}) book.to(price);
    return check("a trail has moved its stop", book, "exit of own at 113; ");
}

// The close takes one of the two units. While it waits, the exit has to leave them to it.
bool behind_a_close() {
    Book book;
    book.open("own", {{Price::Limit, 105}}, 2);
    book.close("own", QuantityIntent::units(1));
    book.to(110);
    return check("a close has left a unit", book, "close of own at 110; exit of own at 110; ");
}

// The price reaches two limits, which trade one at a time. A close at market goes ahead of the one that still waits.
bool in_the_notice_of_a_fill() {
    Book book;
    book.open("own", {{Price::Limit, high}});
    book.place(book.quote({"first", "first"}, Side::Buy, 1, {Price::Limit, 104}));
    book.place(book.quote({"second", "second"}, Side::Buy, 1, {Price::Limit, 105}));
    book.tell(book.jump(100, [&](const Order& order, double raw, double price, const Machine::Preferred& lots,
                                 const Machine::Take& take, std::size_t pending) {
        Machine::as_placed(order, raw, price, lots, take, pending);
        if (order.terms.key == "first")
            book.protect({{"answer", "answer", From::ThisPoint}, {"own"}, QuantityIntent::all(), {{Price::Market}}});
    }));
    return check("a fill is answered with a close", book, "first at 100; answer at 100; second at 100; ", 2);
}

bool behind_a_jump() {
    Book book;
    book.open("own", {{Price::Stop, 95}});
    book.to(90);
    return check("the price has jumped over the stop", book, "exit of own at 90; ");
}

// The price stands beyond the limit already when the lot opens there.
bool on_a_new_lot() {
    Book book;
    book.enter("own");
    book.exit("own", {{Price::Limit, 90}, {Price::Stop, low}});
    book.to(100);
    return check("the lot opens at this price", book, "own at 100; exit of own at 100; ");
}

bool in_small_steps() {
    Book book;
    book.open("own", {{Price::Limit, 103}});
    book.open("other", {{Price::Limit, 106}});
    for (const double price : {101, 102, 103, 104, 105, 106, 107}) book.tell(book.point(price));
    return check("the price comes in small steps", book, "exit of own at 103; exit of other at 106; ");
}
} // namespace

int main() {
    bool ok = nobody_asks_again();
    ok &= behind_a_trail();
    ok &= behind_a_close();
    ok &= in_the_notice_of_a_fill();
    ok &= behind_a_jump();
    ok &= on_a_new_lot();
    ok &= in_small_steps();
    return ok ? 0 : 1;
}
