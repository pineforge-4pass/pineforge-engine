// SPDX-License-Identifier: Apache-2.0
// A walk to a price that a waiting order reaches asks for the tick of that price and for the
// tick of the one it has left, more than once each. The machine works each tick out once. The
// order machine and its walk alone, with prices and units of our own.
#include <pineforge/order_action.hpp>
#include <pineforge/order_run.hpp>

#include <cstddef>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::order_action::TradeWork;

struct Walk : Host {
    Machine book{{1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; }};
    Run run{book, When{}, *this};
    std::vector<double> trades;

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill& fill) override { trades.push_back(fill.price); }
};

// A limit waits at each of `count` prices, one tick below the other. The walk stops at each.
bool one_tick_a_price(std::size_t count) {
    const double top = 1000;
    Walk walk;
    walk.run.jump(top);
    walk.book.start();
    for (std::size_t i = 1; i <= count; ++i) {
        const auto id = std::to_string(i);
        const Price limit{Price::Limit, top - static_cast<double>(i)};
        walk.book.place(walk.book.quote({id, id}, Side::Buy, 1, limit));
    }
    TradeWork work;
    auto* const before = std::exchange(TradeWork::active, &work);
    for (std::size_t i = 1; i <= count; ++i) walk.run.move(top - static_cast<double>(i));
    TradeWork::active = before;

    bool each = walk.trades.size() == count;
    for (std::size_t i = 0; each && i < count; ++i) each = walk.trades[i] == top - static_cast<double>(i + 1);
    if (!each || !work.marks) {
        std::cerr << "NOT COMPARED: " << walk.trades.size() << " trades"
                  << (each ? "" : ", not each limit at its own price") << ", " << work.marks
                  << " ticks counted, expected " << count << " trades and a library that counts\n";
        return false;
    }
    const bool once = work.marks <= count;
    (once ? std::cout : std::cerr) << (once ? "" : "FAIL ") << count << " prices with a trade at each: "
                                   << work.marks << " ticks worked out, expected one a price at most\n";
    return once;
}
} // namespace

int main() {
    bool good = true;
    for (const std::size_t count : {10, 100}) good &= one_tick_a_price(count);
    return good ? 0 : 1;
}
