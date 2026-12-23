// SPDX-License-Identifier: Apache-2.0
// One cancel in a long queue: no order that stays is looked up by its ticket,
// and only the order that leaves and the one that comes are put on their tick.
// An order that moves to another price puts only itself there.
#include "cancel_by_number.hpp"

#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <utility>
#include <vector>

using namespace pineforge::order_machine;
using pineforge::order_action::TradeWork;

namespace {
constexpr std::size_t resting = 1000, turns = 100;

struct Book : Machine {
    Book() : Machine({1, 1}) {
        jump(10000);
        for (std::size_t i = 0; i < resting; ++i) send();
        start();
    }
    // Each buy stands one tick nearer to the market than the one before it.
    // The newest sets the bound of the queue, the oldest never does.
    void send() {
        const double level = 1000.0 + static_cast<double>(sent.size());
        sent.push_back(place(quote({"waiting", "waiting"}, Side::Buy, 1, {Price::Limit, level}))
                           .front().place);
    }
    // The order in this slot goes to another price, and behind all others.
    bool move(std::size_t slot, double level) {
        const Order old = orders()[slot];
        return move_order(slot, 0, old.terms.call, old.terms.batch, old.side, {Price::Limit, level},
                          old.steps);
    }
    std::vector<Ticket> sent;
};

template<class Action>
TradeWork work_of(Action action) {
    TradeWork work;
    struct Borrowed {
        TradeWork* before;
        ~Borrowed() { TradeWork::active = before; }
    } borrowed{std::exchange(TradeWork::active, &work)};
    action();
    return work;
}

bool bounded(const char* what, std::uint64_t counted, std::uint64_t most) {
    const bool ok = counted <= most;
    std::printf("%s%s: %llu (at most %llu)\n", ok ? "" : "FAIL ", what,
                static_cast<unsigned long long>(counted), static_cast<unsigned long long>(most));
    return ok;
}
} // namespace

int main() try {
    Book book;
    const auto turn = work_of([&] {
        for (std::size_t i = 0; i < turns; ++i) {
            cancel_by_number(book, {book.sent[i]});
            book.send();
            book.start();
        }
    });
    const auto three = work_of([&] {
        cancel_by_number(book, {book.sent[500], book.sent[501], book.sent[502]});
    });
    // The first of these sets the bound. The others leave before anybody asks.
    const auto nearest = work_of([&] {
        for (std::size_t i = 1; i <= 10; ++i) cancel_by_number(book, {book.sent[book.sent.size() - i]});
        book.start();
    });
    const auto left = book.orders().size();
    if (left != resting - 3 - 10 || !turn.indexed || !three.lookups) {
        std::fprintf(stderr, "NOT COMPARED: orders %zu/%zu, put on a tick %llu, looked up %llu\n",
                     left, resting - 3 - 10, static_cast<unsigned long long>(turn.indexed),
                     static_cast<unsigned long long>(three.lookups));
        return 1;
    }
    // On quiet bars the nearest one moves, a tick up and down. Then the farthest one does, on
    // bars whose low reaches the queue.
    Book moving;
    bool answers = moving.quiet(9000, 11000);
    const auto near = work_of([&] {
        for (std::size_t i = 0; i < turns; ++i)
            answers &= moving.move(resting - 1, 2000.0 + static_cast<double>(i % 2))
                && moving.quiet(9000, 11000);
    });
    answers &= !moving.quiet(1500, 11000);
    const auto far = work_of([&] {
        for (std::size_t i = 0; i < turns; ++i)
            answers &= moving.move(0, 500.0 + static_cast<double>(i)) && !moving.quiet(1500, 11000);
    });
    if (!answers || !near.indexed || !far.indexed) {
        std::fprintf(stderr, "NOT COMPARED: quiet bars as expected %d, put on a tick %llu and %llu\n", answers,
                     static_cast<unsigned long long>(near.indexed),
                     static_cast<unsigned long long>(far.indexed));
        return 1;
    }
    bool ok = bounded("a hundred turns, orders looked up", turn.lookups, 0);
    ok &= bounded("the nearest moves a hundred times, orders put on their tick", near.indexed, 2 * turns);
    ok &= bounded("a far one moves a hundred times, orders put on their tick", far.indexed, 2 * turns);
    ok &= bounded("a hundred turns, orders put on their tick", turn.indexed, 2 * turns);
    ok &= bounded("three neighbours, orders looked up", three.lookups, 3);
    ok &= bounded("ten from the bound on, orders put on their tick", nearest.indexed, left + 1);
    return ok ? 0 : 1;
} catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL test_order_cancel_work: %s\n", error.what());
    return 1;
}
