// SPDX-License-Identifier: Apache-2.0
// One price can reach the limits of many exits. They trade one at a time, the harder price
// first and of equal ones the one sent first. One walk over the lots finds them all, and no
// fill needs another. An order that fills at the same price opens a lot with exits of its
// own; then this lot is asked, and no other one again. The order machine alone, with prices
// and units of our own.
#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;
using pineforge::order_action::TradeWork;

constexpr std::size_t lot_count = 300; // lots of two units each

struct Book : Machine {
    struct Sent {
        std::string key;
        double level;
    };
    std::vector<Sent> sent; // the exits, in the order of their calls
    std::uint64_t turns = 0; // made ready for an exit, whether it then trades or not

    explicit Book(std::size_t on_each_lot) : Machine({1, 1}) {
        start_calculation(100);
        for (std::size_t i = 0; i < lot_count; ++i) {
            const auto id = "lot" + std::to_string(i);
            place(quote({id, id}, Side::Buy, 2, {}));
        }
        jump(100);
        start();
        for (std::size_t i = 0; i < lot_count * on_each_lot; ++i) {
            // Nine prices in turn: the harder ones stand all over the book.
            sent.push_back({"exit" + std::to_string(i), 101.0 + static_cast<double>(i * 5 % 9)});
            const auto& [key, level] = sent.back();
            Cover call{{key, key}, {lots().at(i % lot_count).id},
                       QuantityIntent::units(2.0 / static_cast<double>(on_each_lot)),
                       {{Price::Limit, level}, {Price::Stop, 50}}};
            call.terms.call = i + 1; // so none of them holds units back from another
            protect(std::move(call));
        }
    }

    void collected(const Exit&, const Working&) override { ++turns; }
};

bool bounded(const char* what, std::uint64_t counted, std::uint64_t most) {
    const bool ok = counted <= most;
    std::printf("%s%s: %llu (at most %llu)\n", ok ? "" : "FAIL ", what,
                static_cast<unsigned long long>(counted), static_cast<unsigned long long>(most));
    return ok;
}

bool play(std::size_t on_each_lot) {
    Book book(on_each_lot);
    const auto exits = book.sent.size();
    std::printf("%zu lots, %zu exits\n", book.lots().size(), book.exit_count());
    if (book.lots().size() != lot_count || book.exit_count() != exits) return false;

    TradeWork work;
    auto* const before = std::exchange(TradeWork::active, &work);
    const auto fills = book.jump(110);
    TradeWork::active = before;

    auto wanted = book.sent;
    std::stable_sort(wanted.begin(), wanted.end(),
                     [](const auto& a, const auto& b) { return a.level > b.level; });
    bool ok = fills.size() == exits && book.lots().empty();
    for (std::size_t i = 0; ok && i < exits; ++i) {
        const auto fill = fills[i];
        ok = fill.terms.key == wanted[i].key && fill.steps == static_cast<Steps>(2 / on_each_lot);
    }
    if (!ok) std::printf("FAIL %zu fills, not the wanted ones in their order\n", fills.size());
    ok &= bounded("turns made ready", book.turns, 2 * exits);
    // Only a library that is built with assertions counts them. This program always has its own.
    if (work.exit_rows) ok &= bounded("exits gone over", work.exit_rows, 4 * exits);
    return ok;
}

// 500 lots of three units stand at 100, and the next price is 80. It reaches the stops of 300
// of them, the limits of 100 and nothing of the others. It reaches 300 orders too. Each opens
// a lot, and on every second one it reaches three exits. The lots have numbers for names: when
// the stops have traded, most rows in the table of openings are of lots that have left, and the
// next lot that opens has the table written anew. For lots of sold units every price is
// mirrored at 100.
bool beside_orders(Side side) {
    constexpr std::uint64_t stopped = 300, limited = 400, standing = 500, all = 800; // the last of each
    struct Call {
        std::string key;
        double limit, stop;
        Steps units;
    };
    const auto exits_of = [&](std::uint64_t lot) {
        std::vector<Call> exits;
        const auto add = [&](std::uint64_t limit, double stop, Steps units) {
            exits.push_back({"exit" + std::to_string(lot) + "." + std::to_string(exits.size()),
                             static_cast<double>(limit), stop, units});
        };
        if (lot <= stopped) {
            add(150, 90, 3);
        } else if (lot <= limited) {
            add(71 + lot * 5 % 9, 50, 3);
        } else if (lot <= standing || lot % 2) {
            add(150, 50, 3);
        } else {
            for (std::uint64_t i = 0; i < 3; ++i) add(72 + (lot * 5 + i * 4) % 9, 50, 1);
        }
        return exits;
    };
    const auto at = [side](double price) { return side == Side::Buy ? price : 200 - price; };

    Machine book({1, 1});
    book.start_calculation(100);
    for (std::uint64_t lot = 1; lot <= standing; ++lot)
        book.place(book.quote({Name(lot), Name(lot)}, side, 3, {}));
    book.jump(100);
    book.start();
    std::vector<std::pair<double, std::uint64_t>> orders; // the price of each and its lot
    for (std::uint64_t lot = standing + 1; lot <= all; ++lot) {
        orders.push_back({static_cast<double>(81 + lot * 5 % 9), lot});
        book.place(book.quote({Name(lot), Name(lot)}, side, 3, {Price::Limit, at(orders.back().first)}));
    }
    std::uint64_t exits = 0;
    for (std::uint64_t lot = 1; lot <= all; ++lot) {
        for (const auto& exit : exits_of(lot)) {
            Cover call{{exit.key, exit.key}, {Name(lot)},
                       QuantityIntent::units(static_cast<double>(exit.units)),
                       {{Price::Limit, at(exit.limit)}, {Price::Stop, at(exit.stop)}}};
            call.terms.call = ++exits;
            book.protect(std::move(call));
        }
    }

    TradeWork work;
    auto* const before = std::exchange(TradeWork::active, &work);
    const auto fills = book.jump(at(80));
    TradeWork::active = before;

    // The stops go first. Of the limits all that buy go before all that sell, whether of an
    // order or of an exit.
    std::vector<std::pair<Name, Steps>> wanted;
    std::vector<Call> due; // limits that wait for their turn, the older first
    const auto reach = [&](std::uint64_t lot) {
        for (auto& exit : exits_of(lot))
            if (exit.limit <= 80) due.push_back(std::move(exit));
    };
    const auto trade = [&] {
        std::stable_sort(due.begin(), due.end(),
                         [](const auto& a, const auto& b) { return a.limit > b.limit; });
        for (const auto& exit : due) wanted.push_back({exit.key, exit.units});
        due.clear();
    };
    for (std::uint64_t lot = 1; lot <= stopped; ++lot) wanted.push_back({exits_of(lot).front().key, 3});
    for (std::uint64_t lot = stopped + 1; lot <= limited; ++lot) reach(lot);
    const bool exits_buy = side == Side::Sell;
    if (exits_buy) trade();
    std::sort(orders.begin(), orders.end());
    for (const auto& order : orders) {
        wanted.push_back({Name(order.second), 3});
        reach(order.second);
        if (exits_buy) trade();
    }
    trade();

    std::size_t same = 0;
    while (same < fills.size() && same < wanted.size()) {
        const auto fill = fills[same];
        if (!(fill.terms.key == wanted[same].first) || fill.steps != wanted[same].second) break;
        ++same;
    }
    const std::size_t left = standing - limited + (all - standing) / 2;
    bool ok = same == wanted.size() && same == fills.size() && book.orders().empty()
        && book.lots().size() == left && book.exit_count() == left;
    std::printf("%sorders that %s, beside exits: %zu fills, %zu wanted, the first %zu the same; %zu lots left\n",
                ok ? "" : "FAIL ", exits_buy ? "sell" : "buy", fills.size(), wanted.size(), same,
                book.lots().size());
    if (work.exit_rows) ok &= bounded("exits gone over", work.exit_rows, 4 * exits);
    return ok;
}
} // namespace

int main() {
    const bool one = play(1), two = play(2);
    const bool bought = beside_orders(Side::Buy), sold = beside_orders(Side::Sell);
    return one && two && bought && sold ? 0 : 1;
}
