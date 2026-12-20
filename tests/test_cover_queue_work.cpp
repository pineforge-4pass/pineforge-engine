// SPDX-License-Identifier: Apache-2.0
#include <pineforge/order_machine.hpp>

#include <iostream>

using namespace pineforge::order_machine;

namespace {
struct Book : Machine {
    Book() : Machine({1, 1}, [](const auto&, auto, auto) { return 0; }) {}
    using Machine::queued;

    std::size_t candidates() const { return orders().end() - first_possible_call(); }
};
}

int main() {
    Book book;
    for (const auto count : {1000, 2500, 5000}) {
        State saved;
        saved.orders.resize(count);
        for (auto& order : saved.orders) {
            order.place = ++saved.tail;
            order.steps = 1;
            order.price = {Price::Limit, 10};
        }
        const auto cover = ++saved.tail;
        book.restore(saved);
        book.start();
        if (book.orders().size() != saved.orders.size()) {
            std::cerr << "NOT COMPARED: resting orders " << book.orders().size() << '/' << count << '\n';
            return 1;
        }
        if (book.candidates() || book.queued(cover)) {
            std::cerr << "FAIL: cover search spans " << book.candidates() << " rows, expected 0\n";
            return 1;
        }
        // A restore invalidates the index. The last ticket must be found
        // both before and after the next calculation rebuilds it.
        auto& call = saved.orders.back();
        call.margin = true;
        call.price = {};
        book.restore(saved);
        if (!book.queued(call.place)) return 1;
        book.start();
        if (!book.queued(call.place) || book.queued(cover)) return 1;
    }
}
