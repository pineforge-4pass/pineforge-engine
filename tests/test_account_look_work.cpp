// SPDX-License-Identifier: Apache-2.0
// An account works only on the lots that a price or a cut changes, and keeps the
// same numbers as one that works out all of its lots anew at every step. The
// sums over all lots are added up when somebody reads them, and only then. A fee is
// divided only between the lots of an order.
#include "../src/order_account_turn.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
using namespace order_machine;
using order_action::TradeWork;

// The accounts take the same steps. A restore works out every lot again and
// forgets the prices it has seen, so `every` counts all of its lots at a look.
// `whole` is called as a native program's account is: the engine follows the
// excursions, and the account doesn't look for a call after each lot of a fill.
struct Books {
    Account walk, every, whole;
    TradeWork walked, counted, once;
    Ticket last = 0;
    // Where the rows of the last fill's cuts are asked for: the whole ones of the first
    // two accounts, and what the third has posted.
    bool rows = false;
    std::vector<Account::Closed> cuts;
    CutRows<Account::Posted> posted;

    explicit Books(const Terms& terms)
        : walk({{1, terms.arithmetic}, 0.25}, terms), every({{1, terms.arithmetic}, 0.25}, terms),
          whole({{1, terms.arithmetic}, 0.25}, behind_a_fill(terms)) {}

    static Terms behind_a_fill(Terms terms) {
        terms.looks_after_each_lot = false;
        return terms;
    }

    template<class Step>
    static void take(Account& account, TradeWork& work, Step step) {
        TradeWork::active = &work;
        step(account);
        TradeWork::active = nullptr;
    }
    template<class Step>
    void both(Step step) {
        take(walk, walked, step);
        every.restore(every.state());
        take(every, counted, step);
    }
    template<class Step>
    void all(Step step) {
        both(step);
        take(whole, once, step);
    }
    void book_whole(const Booked& fill) {
        posted.clear();
        take(whole, once, [&](Account& account) {
            AccountTurn::post(account, fill, 0, {1, account.arithmetic()}, rows ? &posted : nullptr);
        });
    }
    Account::ObserveCut note() {
        cuts.clear();
        return [this](const Account::Closed& cut) { cuts.push_back(cut); };
    }
    void open(Steps steps, double price) {
        ++last;
        const Booked fill{last, steps, price, true, last, std::abs(steps), {}};
        const auto told = note();
        both([&](Account& account) { account.booked(fill, 0, {}, {}, told); });
        book_whole(fill);
    }
    // The oldest lots, as many as it takes.
    void close(Steps steps, double price) {
        Cuts taken;
        const Booked fill{0, steps, price, false, 0, std::abs(steps), taken};
        Steps left = fill.whole;
        const auto& lots = walk.state().lots;
        for (std::size_t i = 0; left && i < lots.size(); ++i) {
            const Steps units = std::min<Steps>(left, std::abs(lots[i].steps));
            taken.push_back({lots[i].number, units, i});
            left -= units;
        }
        const auto told = note();
        both([&](Account& account) { account.booked(fill, 0, {}, {}, told); });
        book_whole(fill);
    }
    // The youngest lot and then the oldest, as a fill does that prefers a lot. Each gives all
    // of its units, or just one of them.
    void close_ends(double price, std::size_t oldest = 2, bool all = true) {
        const auto& lots = walk.state().lots;
        Cuts taken;
        Steps steps = 0;
        for (std::size_t cut = 0; cut <= oldest; ++cut) {
            const std::size_t i = cut ? cut - 1 : lots.size() - 1;
            const Steps units = all ? std::abs(lots[i].steps) : 1;
            taken.push_back({lots[i].number, units, i});
            steps += lots[i].steps < 0 ? -units : units;
        }
        const Booked fill{0, steps, price, false, 0, std::abs(steps), taken};
        const auto told = note();
        both([&](Account& account) { account.book_cuts(fill, 0, {}, {}, told); });
        book_whole(fill);
    }
    // A cut that is posted alone has the same numbers as the whole row.
    bool same_rows() const {
        if (!rows) return true;
        if (cuts.size() != 2 * posted.size()) return false;
        for (std::size_t i = 0; i < cuts.size(); ++i) {
            const auto alone = posted[i % posted.size()];
            const double left[]{cuts[i].entry, cuts[i].entry_fee, cuts[i].exit_fee, cuts[i].profit,
                                cuts[i].booked, cuts[i].open_fees};
            const double right[]{alone.entry, alone.entry_fee, alone.exit_fee, alone.profit,
                                 alone.booked, alone.open_fees};
            if (std::memcmp(left, right, sizeof left)) return false;
        }
        return true;
    }
    void look(double price) {
        both([&](Account& account) { account.look(price, 0); });
        take(whole, once, [&](Account& account) { AccountTurn::margin(account, price, price, 0, 1); });
    }

    bool same(double price) const {
        const auto equal = [](const auto& left, const auto& right) {
            return !std::memcmp(&left, &right, sizeof left);
        };
        const auto& a = walk.state().lots;
        const auto& b = every.state().lots;
        if (a.empty() || a.size() != b.size() || a.size() != whole.state().lots.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const double left[]{a[i].best, a[i].worst, a[i].run_up_percent, a[i].drawdown_percent};
            const double right[]{b[i].best, b[i].worst, b[i].run_up_percent, b[i].drawdown_percent};
            if (!equal(left, right)) return false;
        }
        // Read on a copy, the sums of the account itself stay open for the next fill.
        const Account copy = whole;
        const auto& read = last % 2 ? copy : whole;
        const auto balance = walk.balance(price);
        const double average = walk.average_price(), equity = walk.equity(price);
        return equal(balance, every.balance(price)) && equal(balance, read.balance(price))
            && equal(average, every.average_price()) && equal(average, read.average_price())
            && equal(equity, every.equity(price)) && equal(equity, read.equity(price))
            && walk.held() == whole.held() && equal(walk.state().gain, whole.state().gain)
            && equal(walk.state().loss, whole.state().loss);
    }
};

// 200 lots open at 100, with a look there behind each opening. The price then
// goes to 101 and to 99 and stays between the two for 100 more looks. In the
// end the oldest lot closes, 199 times.
bool work() {
    Books books(Terms{1000, 1, 0, 0, Terms::PerUnit, 0.5});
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
    if (books.counted.lot_looks != all) {
        std::cerr << "NOT COMPARED: all lots at all looks " << books.counted.lot_looks << '/' << all << '\n';
        return false;
    }
    if (books.walked.lot_looks != moved || books.once.lot_looks || !books.same(99.25)) {
        std::cerr << "FAIL: lots counted " << books.walked.lot_looks << ", expected " << moved
                  << "; where the engine follows them " << books.once.lot_looks
                  << ", expected 0; same numbers " << books.same(99.25) << '\n';
        return false;
    }

    // Each cut works out the lot it takes from. All lots left behind each cut
    // would be 199 + 198 + ... + 1 = 19,900.
    const auto opened = books.walked.shares + books.once.shares;
    books.walked = books.once = {};
    for (int i = 0; i < 199; ++i) books.close(1, 100.75);
    const auto closed = books.walked.shares + books.once.shares;
    if (books.walked.lot_sizes != 199 || books.once.lot_sizes != 199 || !books.same(100.75)) {
        std::cerr << "FAIL: lots worked out at the cuts " << books.walked.lot_sizes << " and "
                  << books.once.lot_sizes << ", expected 199; same numbers " << books.same(100.75) << '\n';
        return false;
    }
    // Every order here is one lot, so the lot gets all of the fee, and at its close pays
    // all of both.
    if (opened || closed) {
        std::cerr << "FAIL: fees divided at the openings " << opened << " and at the cuts " << closed
                  << ", expected 0\n";
        return false;
    }
    return true;
}

// 200 lots of two units open at rising prices. One fill closes all but three of
// the 400 units: 198 lots and half of the next one.
bool one_fill() {
    Books books(Terms{1000, 1, 0, 0, Terms::Percent, 0.5});
    for (int i = 0; i < 200; ++i) books.open(2, 100 + i * 0.25);
    books.walked = books.once = {};
    books.close(397, 120);
    // Asked behind each cut: 199 + 198 + ... + 2 lots, and 2 behind the last.
    constexpr std::uint64_t each = 199 * 200 / 2 - 1 + 2;
    if (books.walked.lot_sums != each) {
        std::cerr << "NOT COMPARED: lots added up behind each cut " << books.walked.lot_sums << '/'
                  << each << '\n';
        return false;
    }
    const auto unread = books.once.lot_sums;
    // Three questions behind the fill add the two lots up once.
    Books::take(books.whole, books.once, [](Account& account) {
        account.balance(120);
        account.equity(120);
        account.average_price();
    });
    if (!unread && books.once.lot_sums == 2 && books.same(120)) return true;
    std::cerr << "FAIL: lots added up at the fill " << unread << ", expected 0; at the questions "
              << books.once.lot_sums - unread << ", expected 2; same numbers " << books.same(120) << '\n';
    return false;
}

// The same 200 lots where each holds its fee. Three fills of many cuts, and every row says
// what the lots still hold behind its cut.
bool fills_with_rows() {
    Terms terms{1000, 1, 0, 0, Terms::Percent, 0.5};
    terms.arithmetic = order_action::Arithmetic::Plain;
    Books books(terms);
    books.rows = true;
    for (int i = 0; i < 200; ++i) books.open(2, 100 + i * 0.25);
    const auto right = [&](std::size_t cuts, double price) {
        if (books.posted.size() == cuts && books.same_rows() && books.same(price)) return true;
        std::cerr << "FAIL: cuts " << books.posted.size() << ", expected " << cuts << "; same rows "
                  << books.same_rows() << ", same numbers " << books.same(price) << '\n';
        return false;
    };
    // One unit of 12 lots, then all that 21 lots have, then all but three units of the rest.
    books.close_ends(118, 11, false);
    if (!right(12, 118)) return false;
    books.close_ends(119, 20);
    if (!right(21, 119)) return false;
    books.once = {};
    books.close(355, 120);
    if (!right(178, 120)) return false;
    // A walk over all 179 lots for each of the 178 cuts would add up 31,862.
    constexpr std::uint64_t most = 23 * 179;
    if (books.once.lot_sums && books.once.lot_sums <= most) return true;
    std::cerr << "FAIL: lots added up at the fill " << books.once.lot_sums << ", expected at most "
              << most << '\n';
    return false;
}

// The price wanders through zero. Between the looks there are openings, cuts, a
// new rate, a look at the youngest lot alone and an older book put back.
bool values(Terms::Fee kind, Steps side, order_action::Arithmetic how) {
    Terms terms{1000, 2, 0, 0, kind, 0.5};
    terms.arithmetic = how;
    Books books(terms);
    books.rows = true;
    Account::State saved;
    std::uint32_t seed = 1;
    double price = 2, rate = 1.37;
    const auto set_rate = [&](Account& account) { account.rate(rate); };
    books.all(set_rate);
    for (int i = 0; i < 1000; ++i) {
        seed = seed * 1103515245u + 12345u;
        price += (static_cast<int>(seed >> 16) % 9 - 4) * 0.25;
        if (i % 7 == 0) books.open(side * (1 + i % 3), price);
        if (i % 29 == 28 && std::abs(books.walk.held()) > 4) books.close(side * 4, price);
        if (i % 53 == 52 && books.walk.state().lots.size() > 3) books.close_ends(price);
        if (i % 41 == 40)
            books.both([&](Account& account) { account.observe_lot(books.last, price + 2); });
        if (i % 97 == 96) {
            rate = rate == 1 ? 1.37 : 1;
            books.all(set_rate);
        }
        // The book is saved at a rate of 1 and put back at 1.37.
        if (i % 211 == 100) saved = books.walk.state();
        if (i % 211 == 210) books.all([&](Account& account) { account.restore(saved); });
        books.look(price);
        if (!books.same_rows() || !books.same(price)) {
            std::cerr << (books.same_rows() ? "FAIL: not the numbers of all lots worked out anew, fee kind "
                                            : "FAIL: a cut posts other numbers than its row has, fee kind ") << kind
                      << " side " << side << " lot by lot " << terms.lot_by_lot() << " step " << i
                      << " price " << price << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    bool good = work();
    good = one_fill() && good;
    good = fills_with_rows() && good;
    for (const auto kind : {Terms::Percent, Terms::PerOrder, Terms::PerUnit})
        for (const Steps side : {1, -1})
            for (const auto how : {order_action::Arithmetic::TenDigits, order_action::Arithmetic::Plain})
                good = values(kind, side, how) && good;
    return good ? 0 : 1;
}
