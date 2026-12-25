// SPDX-License-Identifier: Apache-2.0
// A long queue of limits waits far below the market, and orders at market fill above it. Such a
// fill asks none of the limits whether the price has come to it, and puts none of them on its
// tick again: with one order at a price or several, and whether they name the calculation that
// sent them, a number of their own or nothing. When the price comes down, those limits trade
// that it reaches, as in a book in which nothing has filled before, and then the next order at
// market costs as little as before.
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

enum class Naming { Nothing, Calculation, Order };

struct Book : Machine {
    const Naming naming;
    std::uint64_t next_number = 1;

    explicit Book(Naming how) : Machine({1, 1}), naming(how) {
        jump(10000);
        for (std::size_t i = 0; i < resting; ++i)
            send(Side::Buy, {Price::Limit, 1000.0 + static_cast<double>(i)});
        next_calculation();
    }
    void send(Side side, Price price = {}) {
        Instruction terms{"order", "order"};
        if (naming != Naming::Nothing) terms.batch = next_number;
        next_number += naming == Naming::Order;
        place(quote(std::move(terms), side, 1, price));
    }
    void next_calculation() {
        ++next_number;
        start();
    }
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

std::vector<double> levels_of(const Fills& fills) {
    std::vector<double> levels;
    for (const auto& fill : fills) levels.push_back(fill.price_order.level);
    return levels;
}

bool same(const char* what, std::uint64_t seen, std::uint64_t wanted) {
    if (seen != wanted)
        std::printf("FAIL %s: %llu, not %llu\n", what, static_cast<unsigned long long>(seen),
                    static_cast<unsigned long long>(wanted));
    return seen == wanted;
}

bool bounded(const char* what, std::uint64_t counted, std::uint64_t most) {
    const bool ok = counted <= most;
    std::printf("%s%s: %llu (at most %llu)\n", ok ? "" : "FAIL ", what,
                static_cast<unsigned long long>(counted), static_cast<unsigned long long>(most));
    return ok;
}

bool check(const char* title, Naming naming, std::size_t together) {
    std::printf("%s, %zu at a price\n", title, together);
    Book book(naming);
    std::size_t filled = 0;
    const auto turn = [&](double price) {
        for (std::size_t i = 0; i < together; ++i) book.send(i % 2 ? Side::Sell : Side::Buy);
        filled += book.jump(price).size();
        book.next_calculation();
    };
    const auto above = work_of([&] {
        for (std::size_t i = 0; i < turns; ++i) turn(10000.0 + static_cast<double>(i));
    });
    bool ok = same("orders filled above the limits", filled, turns * together);
    ok &= same("limits left", book.orders().size(), resting);
    // An order is looked at when it is found, when it is armed and when it is collected.
    ok &= bounded("  waiting orders gone over", above.queue_rows, 8 * filled);
    ok &= bounded("  orders put on their tick", above.indexed, 2 * filled);

    // The ten nearest are reached.
    Book fresh(naming);
    const double fall = 990.0 + static_cast<double>(resting);
    const auto traded = levels_of(book.jump(fall));
    ok &= same("limits filled", traded.size(), 10);
    ok &= same("the same limits in the same order", traded == levels_of(fresh.jump(fall)), true);
    book.next_calculation();
    filled = 0;
    const auto below = work_of([&] { turn(fall); });
    ok &= same("orders filled at the last limit's price", filled, together);
    ok &= same("limits left behind the fall", book.orders().size(), resting - 10);
    ok &= bounded("  waiting orders gone over behind the fall", below.queue_rows, 8 * filled);
    return ok;
}
} // namespace

int main() try {
    bool ok = true;
    for (const std::size_t together : {1, 2, 3}) {
        ok &= check("orders that name nothing", Naming::Nothing, together);
        ok &= check("orders with the number of their calculation", Naming::Calculation, together);
        ok &= check("orders with a number of their own", Naming::Order, together);
    }
    return ok ? 0 : 1;
} catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL test_fill_order_looks: %s\n", error.what());
    return 1;
}
