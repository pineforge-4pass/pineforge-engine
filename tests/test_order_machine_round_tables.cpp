// SPDX-License-Identifier: Apache-2.0
// The round of a price makes each of its tables with the first row. An order at market writes
// none, so the machine stays the only owner of their pool. An exit that has its turn is noted
// there, and the round then holds the pool, whatever its receiver does meanwhile.
#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <iostream>

using namespace pineforge::order_machine;

struct Book : Machine {
    using Machine::Machine;
    using Machine::match_pool;
};

int main() {
    Book book({1, 1});
    long owners = 0; // while an order has its turn
    const auto count = [&](const Order& order, double raw, double price, const Machine::Preferred& first,
                           const Machine::Take& take, std::size_t pending) {
        owners = book.match_pool().use_count();
        Machine::as_placed(order, raw, price, first, take, pending);
    };
    const auto expect = [&](const char* who, std::size_t fills, long wanted) {
        if (fills == 1 && owners == wanted) return true;
        std::cerr << "FAIL: " << who << ": " << fills << " fills, " << owners << " owners of the pool, not "
                  << wanted << "\n";
        return false;
    };
    book.jump(100);
    book.start();
    book.place(book.quote({"lot", "lot"}, Side::Buy, 2, {}));
    const bool market = expect("an order at market", book.jump(101, count).size(), 1);
    book.start();
    book.protect({{"exit", "lot"}, {"lot"}, pineforge::QuantityIntent::all(), {{Price::Stop, 90}}});
    const bool exit = expect("an exit", book.jump(89, count).size(), 2);
    return market && exit ? 0 : 1;
}
