// SPDX-License-Identifier: Apache-2.0
// Orders sent one by one are batches of one order. When several of them are due at a price,
// the look at the queue that finds the next one is the only look it needs: its leave to
// trade is asked once, and it goes from the queue straight to its turn, without a row in the
// lists of the round. They trade in the order in which they were sent.
#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <iostream>
#include <string>
#include <utility>

using namespace pineforge::order_machine;
using pineforge::order_action::TradeWork;

static bool one_look(const char* kind, Price price, double opens, std::size_t count) {
    Machine machine({1, 1});
    machine.jump(100);
    machine.start();
    for (std::size_t i = 1; i <= count; ++i) {
        const auto name = std::to_string(i);
        Instruction terms{name, name};
        terms.batch = i;
        machine.place(machine.quote(terms, Side::Buy, 1, price));
    }
    std::size_t admitted = 0;
    TradeWork work;
    auto* const before = std::exchange(TradeWork::active, &work);
    const auto fills = machine.jump(opens, Machine::as_placed, [&](const Order&) { return ++admitted != 0; });
    TradeWork::active = before;
    bool in_order = fills.size() == count;
    for (std::size_t i = 0; in_order && i < count; ++i)
        in_order = fills[i].terms.key == std::to_string(i + 1);
    if (in_order && admitted == count && !work.round_rows) return true;
    std::cerr << "FAIL: " << count << " orders " << kind << " due at one price: " << fills.size() << " fills"
              << (in_order ? "" : ", not as they were sent") << ", leaves asked " << admitted << " times, "
              << work.round_rows << " rows in the lists\n";
    return false;
}

// An order at market that says nothing but its units waits in a short row.
struct ShortRows : Machine {
    explicit ShortRows(std::size_t count) : Machine({1, 1}) {
        jump(100);
        start();
        for (std::size_t i = 1; i <= count; ++i) wait_at_market(i, i, Side::Buy, 1, State::AtMarket::Plain, {});
    }
};

// If it may not trade here yet it is asked once as well, and goes on waiting.
static bool short_rows(bool may_trade, std::size_t count) {
    ShortRows machine(count);
    std::size_t asked = 0;
    const auto fills = machine.jump(101, Machine::as_placed, [&](const Order&) {
        ++asked;
        return may_trade;
    });
    const auto waiting = machine.state().at_market.size();
    if (asked == count && fills.size() + waiting == count && fills.empty() != may_trade) return true;
    std::cerr << "FAIL: " << count << " orders in short rows that " << (may_trade ? "may" : "may not")
              << " trade here: " << fills.size() << " fills, " << waiting << " go on waiting, leaves asked "
              << asked << " times\n";
    return false;
}

// Whoever knows that all of them that were sent before a call may trade here says so, and is asked
// about the later ones alone.
static bool known_to_trade(std::size_t count) {
    ShortRows machine(count);
    const std::size_t later = count / 2, first_later = count - later + 1;
    std::size_t asked = 0;
    const auto fills = machine.jump(101, Machine::as_placed, [&](const Order& order) {
        ++asked;
        return order.terms.call < first_later;
    }, {}, true, first_later);
    const auto waiting = machine.state().at_market.size();
    if (asked == later && waiting == later && fills.size() == count - later) return true;
    std::cerr << "FAIL: " << count << " orders in short rows, the last " << later << " may not trade here: "
              << fills.size() << " fills, " << waiting << " go on waiting, leaves asked " << asked << " times\n";
    return false;
}

int main() {
    bool good = true;
    for (const std::size_t count : {2, 50}) {
        good &= short_rows(true, count);
        good &= short_rows(false, count);
        good &= known_to_trade(count);
        good &= one_look("at market", {}, 101, count);
        good &= one_look("at a stop", {Price::Stop, 101}, 102, count);
        good &= one_look("at a limit", {Price::Limit, 99}, 98, count);
    }
    return good ? 0 : 1;
}
