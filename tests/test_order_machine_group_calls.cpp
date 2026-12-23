// SPDX-License-Identifier: Apache-2.0
// "An exit's group always reduces." "An exit joins when it has both a working price and units.
// An unstarted trail alone holds no group." (docs/order-machine.md, rule 14.) So the call
// behind an exit is no member itself. The order machine alone. One lot is held, the other is
// still to come. Each has a trail that waits for its start. The prices and the units are our own.
#include "cancel_by_number.hpp"

#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
using namespace pineforge::order_machine;
using Names = std::set<std::string>;
using Number = std::optional<std::int64_t>;

struct Book : Machine {
    Book() : Machine({1, 1}) { start_calculation(100); }
};

// "first" trades. Whom of its group does the machine name to its receiver? `side` is 1 for buys
// and long lots, -1 for sells and short ones. "first" has number 1.
Names named(double side, Number number) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    const Side with = side > 0 ? Side::Buy : Side::Sell;
    Book book;
    book.place(book.quote({"held", "held"}, with, 10, {}));
    book.jump(100);
    book.start();
    book.place(book.quote({"coming", "coming"}, with, 10, {Price::Limit, at(-50)}));

    std::uint64_t calls = 0;
    const auto trail = [&](const char* key, const char* lot, Number own) {
        Cover call{{key, key, From::NextPoint, {Group::Reduce, "7", own}}, {lot}, pineforge::QuantityIntent::all(),
                   {{Price::Trail, at(20), false, 5}}};
        call.terms.call = ++calls;
        book.protect(std::move(call));
    };
    trail("on the held lot", "held", number);
    trail("on the coming lot", "coming", number);
    trail("with the same number", "held", Number{1});
    book.place(book.quote({"first", "first", From::NextPoint, {Group::Reduce, "7", Number{1}}}, with, 2,
                          {Price::Limit, at(-1)}));

    Names result;
    const auto fills = book.jump(at(-1), [&](const Order& order, double, double price,
                                             const Machine::Preferred& lots, const Machine::Take& take,
                                             std::size_t) {
        take(order.steps, price, lots, {}, [&](const std::string& key, bool) {
            result.insert(key);
            return true;
        });
    });
    if (fills.size() != 1) result.insert(std::to_string(fills.size()) + " fills in place of one");
    return result;
}

// The trail never starts here, and nobody else names the group. The moments at which the name
// is in use, looked at after each step of the trail's life.
Names in_use(double side) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    Book book;
    Names result;
    const auto look = [&](const std::string& moment) {
        if (!book.state().groups.empty()) result.insert(moment);
    };
    const auto trail = [&](const char* name) {
        return Cover{{"trail", "trail", From::NextPoint, {Group::Reduce, name}}, {"lot"},
                     pineforge::QuantityIntent::all(), {{Price::Trail, at(20), false, 5}}};
    };
    const auto call = [&] { return book.cover().at(0).number; };
    const auto exit = [&] { return book.lots().at(0).exits.at(0).number; };

    book.place(book.quote({"lot", "lot"}, side > 0 ? Side::Buy : Side::Sell, 10, {Price::Limit, at(-1)}));
    book.protect(trail("7"));
    look("its lot is still to come");
    book.jump(at(-1));
    book.start();
    look("its lot is held");
    book.amend(call(), trail("8"));
    look("it has another name");
    cancel_by_number(book, {call(), exit()});
    look("it is withdrawn");
    book.protect(trail("7"));
    look("it is sent again");
    book.place(book.quote({"close", "close"}, side > 0 ? Side::Sell : Side::Buy, 10, {}));
    book.jump(at(-1));
    look("its lot is closed");
    return result;
}

// What the machine says to an exit in a group that ends the others, or lowers both sides. It
// takes nothing over from such a call, also where the call changes one that stands.
Names refused(double side, Group::Kind kind, bool stands) {
    Book book;
    const auto exit = [&](Group group) {
        return Cover{{"exit", "exit", From::NextPoint, std::move(group)}, {"lot"},
                     pineforge::QuantityIntent::all(), {{Price::Limit, 100 + side * 5}}};
    };
    book.place(book.quote({"lot", "lot"}, side > 0 ? Side::Buy : Side::Sell, 10, {}));
    book.jump(100);
    book.start();
    if (stands) book.protect(exit({Group::Reduce, "7"}));
    Names result;
    try {
        if (stands) book.amend(book.cover().at(0).number, exit({kind, "7"}));
        else book.protect(exit({kind, "7"}));
        result.insert("taken");
    } catch (const std::invalid_argument& error) {
        result.insert(error.what());
    }
    if (book.cover().size() != std::size_t(stands) || book.exit_count() != std::size_t(stands))
        result.insert("other exits stand than before");
    return result;
}

int failures = 0;

void expect(const std::string& row, const Names& actual, const Names& expected) {
    if (actual == expected) return;
    ++failures;
    std::printf("FAIL %s: got", row.c_str());
    for (const auto& name : actual) std::printf(" [%s]", name.c_str());
    std::printf(", expected");
    for (const auto& name : expected) std::printf(" [%s]", name.c_str());
    std::printf("\n");
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string row = side > 0 ? "long, " : "short, ";
        for (const Number number : {Number{2}, Number{}})
            expect(row + (number ? "another number" : "no number"), named(side, number), {});
        expect(row + "the name is in use", in_use(side), {});
        for (const auto kind : {Group::Cancel, Group::ReduceAll}) {
            const std::string sentence = "order machine: Group::kind of an exit must be None or Reduce (a close in a "
                "group of another kind is sent as an order, with Order::close), got " + std::to_string(int(kind));
            for (const bool stands : {false, true})
                expect(row + (kind == Group::Cancel ? "ends the others" : "lowers both sides")
                           + (stands ? ", in place of one that stands" : ""), refused(side, kind, stands), {sentence});
        }
    }
    std::printf("test_order_machine_group_calls: %d failures\n", failures);
    return failures ? 1 : 0;
}
