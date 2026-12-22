// SPDX-License-Identifier: Apache-2.0
// A look counts only the lots that its price can move, and every lot keeps the
// same extremes as in an account that counts all of its lots at every look.
#include <pineforge/order_money.hpp>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace {
using namespace pineforge;
using namespace order_machine;
using order_action::TradeWork;

// Both accounts take the same steps. A restore forgets which prices the lots
// have seen, so `every` counts all of its lots at each look.
struct Books {
    Account walk, every;
    std::uint64_t walked = 0, counted = 0;
    Ticket last = 0;

    explicit Books(const Terms& terms) : walk({1, 0.25}, terms), every({1, 0.25}, terms) {}

    template<class Step>
    void both(Step step) {
        TradeWork work;
        TradeWork::active = &work;
        step(walk);
        walked += work.lot_looks;
        work = {};
        every.restore(every.state());
        step(every);
        counted += work.lot_looks;
        TradeWork::active = nullptr;
    }
    void open(Steps steps, double price) {
        ++last;
        both([&](Account& account) {
            account.booked({last, steps, price, true, last, std::abs(steps), {}}, 0);
        });
    }
    void close(Steps steps, double price) {
        both([&](Account& account) {
            account.booked({0, steps, price, false, 0, std::abs(steps), {}}, 0);
        });
    }
    void look(double price) {
        both([&](Account& account) { account.look(price, 0); });
    }

    bool same() const {
        const auto& a = walk.state().lots;
        const auto& b = every.state().lots;
        if (a.empty() || a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const double left[]{a[i].best, a[i].worst, a[i].run_up_percent, a[i].drawdown_percent};
            const double right[]{b[i].best, b[i].worst, b[i].run_up_percent, b[i].drawdown_percent};
            if (std::memcmp(left, right, sizeof left)) return false;
        }
        return true;
    }
};

// 200 lots open at 100, with a look there behind each opening. The price then
// goes to 101 and to 99 and stays between the two for 100 more looks.
bool work() {
    Books books(Terms{1000, 1, 0, 0});
    for (int i = 0; i < 200; ++i) {
        books.open(1, 100);
        books.look(100);
    }
    books.look(101);
    books.look(99);
    for (int i = 0; i < 100; ++i) books.look(i % 2 ? 100.75 : 99.25);

    // All lots at all looks: 1 + 2 + ... + 200 behind the openings, then 200 at
    // each of the 102 later ones.
    constexpr std::uint64_t all = 200 * 201 / 2 + 102 * 200;
    // Each lot once behind its own opening, once at 101 and once at 99.
    constexpr std::uint64_t moved = 3 * 200;
    if (books.counted != all) {
        std::cerr << "NOT COMPARED: all lots at all looks " << books.counted << '/' << all << '\n';
        return false;
    }
    if (books.walked != moved || !books.same()) {
        std::cerr << "FAIL: lots counted " << books.walked << ", expected " << moved
                  << "; same extremes " << books.same() << '\n';
        return false;
    }
    return true;
}

// The price wanders through zero. Between the looks there are openings, cuts, a
// new rate, a look at the youngest lot alone and an older book put back.
bool values(Terms::Fee kind, Steps side) {
    Books books(Terms{1000, 2, 0, 0, kind, 0.5});
    Account::State saved;
    std::uint32_t seed = 1;
    double price = 2, rate = 1.37;
    const auto set_rate = [&](Account& account) { account.rate(rate); };
    books.both(set_rate);
    for (int i = 0; i < 1000; ++i) {
        seed = seed * 1103515245u + 12345u;
        price += (static_cast<int>(seed >> 16) % 9 - 4) * 0.25;
        if (i % 7 == 0) books.open(side * (1 + i % 3), price);
        if (i % 29 == 28 && std::abs(books.walk.held()) > 4) books.close(side * 4, price);
        if (i % 41 == 40)
            books.both([&](Account& account) { account.observe_lot(books.last, price + 2); });
        if (i % 97 == 96) {
            rate = rate == 1 ? 1.37 : 1;
            books.both(set_rate);
        }
        // The book is saved at a rate of 1 and put back at 1.37.
        if (i % 211 == 100) saved = books.walk.state();
        if (i % 211 == 210) books.both([&](Account& account) { account.restore(saved); });
        books.look(price);
        if (!books.same()) {
            std::cerr << "FAIL: extremes differ from those of all lots at all looks, fee kind "
                      << kind << " side " << side << " step " << i << " price " << price << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    bool good = work();
    for (const auto kind : {Terms::Percent, Terms::PerOrder, Terms::PerUnit})
        for (const Steps side : {1, -1}) good = values(kind, side) && good;
    return good ? 0 : 1;
}
