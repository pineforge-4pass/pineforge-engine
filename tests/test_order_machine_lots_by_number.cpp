// SPDX-License-Identifier: Apache-2.0
// The order machine finds the lots that a close takes by the numbers of their
// openings. They are those that a look at every lot finds, each once and in the
// order of the book, whatever has opened, closed or been restored before. What the
// machine needs for a list it keeps for the next one.
#include <pineforge/order_machine.hpp>

#include "global_allocation_replacement.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Places = std::vector<std::size_t>;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

struct Book : Machine {
    Book() : Machine({1, 1}) { start_calculation(10); }
    using Machine::side_against;

    void buy(const std::string& id) {
        place(quote({"order", id}, Side::Buy, 2, {}));
        require(jump(10).size() == 1, "a purchase must open a lot");
    }
    // One unit of the first lot with this id.
    void sell(const std::string& id) {
        auto order = quote({"order", "sale"}, Side::Sell, 1, {});
        order.order.close = Scope{id};
        place(std::move(order));
        require(jump(10).size() == 1, "a sale must take a unit");
    }
};

Scope openings(const std::vector<Ticket>& numbers, std::optional<Side> closed_by = {}) {
    auto set = std::make_shared<Openings>();
    set->numbers.assign(numbers.begin(), numbers.end());
    Scope scope;
    scope.set = std::move(set);
    scope.closed_by = closed_by;
    return scope;
}

Places found(const Machine& book, const Scope& scope) {
    Places places;
    book.each_lot(scope, [&](std::size_t place, const Lot& lot) {
        require(&lot == &book.lots()[place], "a lot must come with its own place");
        places.push_back(place);
    });
    return places;
}

void restored_book() {
    State state;
    const auto add = [&](const char* id, Steps steps) {
        const Ticket number = ++state.tail;
        state.lots.push_back({number, id, steps, std::abs(steps), 10, {}});
        state.book.push_back({id, steps, number});
    };
    add("5", 2);
    add("3", -1);
    add("5", 1);
    add("A", 1);
    add("9", -2);
    add("07", 1);
    Book book;
    book.restore(std::move(state));

    require(found(book, {"5"}) == Places{0, 2}, "opening 5 has two lots");
    require(found(book, {"4"}).empty(), "opening 4 has no lot");
    require(found(book, {"A"}) == Places{3}, "an id can be a name");
    require(found(book, {"7"}).empty(), "an id is compared as a text");
    require(found(book, {"07"}) == Places{5}, "an id can begin with a zero");
    require(found(book, {}) == Places{0, 1, 2, 3, 4, 5}, "no id and no list take everything");
    require(found(book, openings({3, 5})) == Places{0, 1, 2}, "the book gives the order, not the list");
    require(found(book, openings({4, 9, 9})) == Places{4}, "a lot comes once, however often it is named");
    require(found(book, openings({7})) == Places{5}, "a list names numbers");
    require(found(book, openings({1, 2, 3, 4, 5, 6, 7, 8, 9})) == Places{0, 1, 2, 4, 5},
            "a list can be longer than the book");
    require(found(book, openings({3, 5, 9}, Side::Buy)) == Places{1, 4}, "a buy closes the short lots");
    auto sold = Scope{"3"};
    sold.closed_by = Side::Sell;
    require(found(book, sold).empty(), "a sale closes no short lot");

    for (const auto& scope : {Scope{"5"}, openings({3, 5}), Scope{}}) {
        int visits = 0;
        book.each_lot(scope, [&](std::size_t, const Lot&) {
            ++visits;
            return false;
        });
        require(visits == 1, "the answer false must end the walk");
    }
}

// What a look at every lot finds.
void compare(const Machine& book, const Scope& scope) {
    Places places;
    for (std::size_t i = 0; i < book.lots().size(); ++i)
        if (scope.takes(book.lots()[i])) places.push_back(i);
    if (found(book, scope) == places) return;
    std::string named = scope.id;
    if (scope.set)
        for (const auto number : scope.set->numbers) named += ' ' + std::to_string(number);
    throw std::runtime_error("wrong lots for '" + named + "' among " + std::to_string(book.lots().size()));
}

// The openings come in any order, some more than once, and some ids are names. Somebody
// asks after each step, or only after one of so many: lots that nobody has asked for yet
// have come and gone by then.
void traded_book(std::uint32_t steps) {
    Book book;
    std::uint32_t seed = 1;
    const auto draw = [&](std::uint32_t below) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 16) % below;
    };
    const auto compare_all = [&] {
        for (Ticket number = 0; number <= 50; ++number) compare(book, {std::to_string(number)});
        compare(book, {"A"});
        compare(book, {});
        const Ticket first = draw(40), second = first + draw(3), third = second + draw(10);
        compare(book, openings({first, second, third}));
    };
    const auto traded = [&] {
        if (steps == 1 || !draw(steps)) compare_all();
    };
    const auto trade_until = [&](std::size_t lots) {
        while (book.lots().size() < lots) {
            book.buy(draw(10) ? std::to_string(draw(51)) : "A");
            traded();
        }
        while (book.lots().size() > lots) {
            const auto id = book.lots()[draw(static_cast<std::uint32_t>(book.lots().size()))].id;
            // Every lot has two units. With the first sale it keeps its place, with the second it leaves.
            for (int sale = 0; sale < 2; ++sale) {
                book.sell(id);
                traded();
            }
        }
        require(book.lots().size() == lots, "the book must have the size asked for");
        compare_all();
    };
    for (const std::size_t lots : {40, 3, 25, 0, 1, 30}) trade_until(lots);
    book.restore(book.state());
    compare_all();
    for (const std::size_t lots : {8, 60, 5}) trade_until(lots);
}

// A walk over a list asks for memory once. So does the first round with a close at
// a list. After it such a close costs what a close at one opening does.
void lists_use_their_memory_again() {
    Book book;
    for (const auto* id : {"1", "2", "3", "4", "5"}) book.buy(id);
    const auto asked = [](const auto& work) {
        const auto before = global_allocation::allocations;
        work();
        return global_allocation::allocations - before;
    };

    const auto list = openings({1, 2});
    std::size_t lots = 0;
    const auto walk = [&] { book.each_lot(list, [&](std::size_t, const Lot&) { ++lots; }); };
    walk();
    require(asked(walk) == 0, "a walk over a list must use its memory again");
    require(lots == 4, "each walk must meet both lots");

    // One unit of the first lot in the scope. That lot keeps the other one.
    const auto sale = [&](const Scope& scope) {
        auto order = book.quote({"order", "sale"}, Side::Sell, 1, {});
        order.order.close = scope;
        book.place(std::move(order));
        std::size_t fills = 0;
        const auto requests = asked([&] { fills = book.jump(10).size(); });
        require(fills == 1, "a sale must take a unit");
        return requests;
    };
    sale(list);
    const auto one = sale({"3"});
    require(sale(openings({4, 5})) == one, "a round must use its list of scopes again");
}

// A close of everything takes each lot as it comes. Only a scope that names some is asked
// about one. A build without assertions counts neither.
void everything_asks_about_no_lot() {
    using pineforge::order_action::TradeWork;
    Book book;
    for (const auto* id : {"1", "2", "A"}) book.buy(id);
    const auto looks = [&](const Scope& scope, const Places& places) {
        TradeWork work;
        auto* const before = std::exchange(TradeWork::active, &work);
        const auto lots = found(book, scope);
        TradeWork::active = before;
        require(lots == places, "a counted walk must meet the same lots");
        return work.scope_looks;
    };
    require(looks({}, {0, 1, 2}) == 0, "a close of everything must ask about no lot");
    const auto named = looks({"A"}, {2});
    require(named == 0 || named == 1, "the table of names finds the one lot that is asked about");
    // Its side is that of the book. One that names a lot is asked about the oldest first.
    const auto side = [&](const Scope& scope) {
        TradeWork work;
        auto* const before = std::exchange(TradeWork::active, &work);
        const auto against = book.side_against(scope);
        TradeWork::active = before;
        require(against == Side::Sell, "a close of lots that were bought must sell");
        return work.scope_looks;
    };
    require(side({}) == 0, "the side of a close of everything must ask about no lot");
    const auto oldest = side({"1"});
    require(oldest == 0 || oldest == 1, "the side of the oldest lot must ask about no other");
    require(!Book().side_against({}), "with nothing held a close of everything has no side");
}
} // namespace

int main() {
    try {
        restored_book();
        for (const std::uint32_t steps : {1, 9, 60}) traded_book(steps);
        lists_use_their_memory_again();
        everything_asks_about_no_lot();
    } catch (const std::exception& error) {
        std::cerr << "test_order_machine_lots_by_number: " << error.what() << '\n';
        return 1;
    }
}
