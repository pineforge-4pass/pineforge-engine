// SPDX-License-Identifier: Apache-2.0
// The orders that are due at a price leave the queue for the rows of its round. Each has its
// turn in its row: whoever receives the turn sees the order there. An order copied out for
// its turn would lie where the one before it has lain.
#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <set>
#include <string>

using namespace pineforge::order_machine;

static bool in_place(std::size_t count) {
    Machine machine({1, 1});
    machine.jump(100);
    machine.start();
    for (std::size_t i = 0; i < count; ++i) {
        const auto name = std::to_string(i + 1);
        machine.place(machine.quote({name, name}, Side::Buy, 1, {}));
    }
    std::set<std::uintptr_t> rows;
    const auto fills = machine.jump(101, [&](const Order& order, double raw, double price,
            const Machine::Preferred& first, const Machine::Take& take, std::size_t pending) {
        rows.insert(reinterpret_cast<std::uintptr_t>(&order));
        Machine::as_placed(order, raw, price, first, take, pending);
    });
    if (fills.size() == count && rows.size() == count) return true;
    std::cerr << "FAIL: " << count << " orders due at one price: " << fills.size() << " fills, turns in "
              << rows.size() << " rows\n";
    return false;
}

int main() {
    const bool few = in_place(2), many = in_place(50);
    return few && many ? 0 : 1;
}
