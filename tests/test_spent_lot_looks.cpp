// SPDX-License-Identifier: Apache-2.0
// A sale that ends a lot puts the waiting closes of that lot to sleep. Which lots it has ended
// is found once, and not again for every waiting order.
#include <pineforge/order_machine.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <utility>

using namespace pineforge::order_machine;
using pineforge::order_action::TradeWork;

namespace {
struct Book : Machine {
    Book() : Machine({1, 1}, [](const auto&, auto, auto) { return 0; }) {}
    using Machine::match_pool;
    using Machine::sleep_prices;
    using Machine::submit;
};
} // namespace

int main() {
    constexpr int count = 10000; // so many waiting orders, and so many open lots
    constexpr std::uint64_t most = 2 * count;
    State saved;
    for (int i = 1; i <= count; ++i) {
        const Ticket number = ++saved.tail;
        const std::string id = i < count ? "other" : "last";
        saved.lots.push_back({number, id, 1, 1, 10, {}});
        saved.book.push_back({id, 1, number});
    }
    const Ticket last = saved.tail;
    for (int i = 0; i < count; ++i) {
        Order order;
        order.terms.key = "W" + std::to_string(i);
        order.place = ++saved.tail;
        order.steps = 1;
        order.price = {Price::Limit, 5};
        saved.orders.push_back(std::move(order));
    }
    Book book;
    book.restore(std::move(saved));

    // The last lot is the one that a search from the first lot on finds latest.
    storage::Index<> spent(book.match_pool());
    auto sale = book.quote({"sale", "sale"}, Side::Sell, 1, {});
    sale.order.close = Scope{"last"};
    book.submit(std::move(sale), {}, 0, &spent);
    if (spent.size() != 1 || !spent.count(last)) {
        std::cerr << "NOT COMPARED: the sale ended " << spent.size() << " lots, expected the last one alone\n";
        return 1;
    }

    TradeWork work;
    TradeWork::active = &work;
    book.sleep_prices(spent, [](const std::string& key, const Lot&) { return key == "W7"; });
    TradeWork::active = nullptr;

    const auto& exits = book.lots().back().exits;
    if (book.exit_count() != 1 || exits.size() != 1 || exits[0].terms.key != "W7" || !exits[0].asleep) {
        std::cerr << "FAIL: " << book.exit_count() << " exits in the book and " << exits.size()
                  << " at the ended lot, expected the one that belongs to it, asleep\n";
        return 1;
    }
    if (!work.spent_looks || work.spent_looks > most) {
        std::cerr << "FAIL: looked at a lot " << work.spent_looks << " times to find the ended one, expected 1 to "
                  << most << '\n';
        return 1;
    }
    std::cout << "looks at a lot: " << work.spent_looks << " of at most " << most << '\n';
}
