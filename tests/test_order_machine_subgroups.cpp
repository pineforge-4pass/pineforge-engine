// SPDX-License-Identifier: Apache-2.0
// "Members with the same sub-group number leave each other alone." (docs/order-machine.md,
// rule 14.) The order machine alone: "first" trades two units. "friend" has its number and
// keeps all units. "other" has another number, or none, and ends or loses the two units.
// The prices and the units are our own.
#include <pineforge/order_machine.hpp>

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;
using Number = std::optional<std::int64_t>;

int failures = 0;

void expect(const std::string& row, const char* what, Steps actual, Steps expected) {
    if (actual == expected) return;
    std::printf("FAIL %s, %s: expected %lld, got %lld\n", row.c_str(), what,
                static_cast<long long>(expected), static_cast<long long>(actual));
    ++failures;
}

// The units that still work under this key, none if the order is gone.
Steps working(const Machine& book, const std::string& key) {
    for (const auto& order : book.orders())
        if (order.terms.key == key) return order.steps;
    for (const auto& lot : book.lots())
        for (const auto& exit : lot.exits)
            if (exit.terms.key == key) return exit.work.at(0).steps;
    return 0;
}

struct Row {
    std::string name;
    Group::Kind kind;
    Number other; // the number of "other"; the other two have 1
    double side;  // 1: buys and a long lot, -1: sells and a short one

    double at(double distance) const { return 100 + side * distance; }
    Side with() const { return side > 0 ? Side::Buy : Side::Sell; }
    bool ends() const { return kind == Group::Cancel; }
    Instruction terms(const char* key, Number number) const {
        return {key, key, From::NextPoint, {kind, "7", number}};
    }
};

struct Book : Machine {
    Book() : Machine({1, 1}) { start_calculation(100); }
};

// The price reaches "first" alone.
void waiting_orders(const Row& row) {
    Book book;
    const auto send = [&](const char* key, double distance, Steps units, Number number) {
        book.place(book.quote(row.terms(key, number), row.with(), units, {Price::Limit, row.at(distance)}));
    };
    send("first", -1, 2, 1);
    send("friend", -5, 5, 1);
    send("other", -5, 5, row.other);
    expect(row.name, "orders filled", book.jump(row.at(-1)).size(), 1);
    expect(row.name, "waiting friend", working(book, "friend"), 5);
    expect(row.name, "waiting other", working(book, "other"), row.ends() ? 0 : 3); // 5 - 2
}

// One price reaches all three, so the last two already have their turn when "first"
// trades. "friend" trades one unit, and "other" loses that one as well.
void orders_at_one_price(const Row& row) {
    Book book;
    const auto send = [&](const char* key, Steps units, Number number) {
        book.place(book.quote(row.terms(key, number), row.with(), units, {Price::Stop, row.at(1)}));
    };
    send("first", 2, 1);
    send("friend", 1, 1);
    send("other", 5, row.other);
    const auto fills = book.jump(row.at(1));
    const Steps left = row.ends() ? 0 : 2; // 5 - 2 - 1
    expect(row.name, "orders filled at one price", fills.size(), left ? 3 : 2);
    if (fills.size() > 1) expect(row.name, "friend's units at one price", fills[1].steps, 1);
    expect(row.name, "units held", book.held(), static_cast<Steps>(row.side) * (2 + 1 + left));
}

// Three limits close parts of one lot of ten. "An exit's group always reduces." (The same rule.)
void exits_of_one_lot(const Row& row) {
    Book book;
    book.place(book.quote({"lot", "lot"}, row.with(), 10, {}));
    expect(row.name, "openings filled", book.jump(100).size(), 1);
    book.start();
    std::uint64_t calls = 0;
    const auto send = [&](const char* key, double distance, Steps units, Number number) {
        Cover exit{row.terms(key, number), {"lot"}, QuantityIntent::units(static_cast<double>(units)),
                   {{Price::Limit, row.at(distance)}}};
        exit.terms.call = ++calls;
        book.protect(std::move(exit));
    };
    send("first", 1, 2, 1);
    send("friend", 5, 3, 1);
    send("other", 5, 4, row.other);
    expect(row.name, "exits filled", book.jump(row.at(1)).size(), 1);
    expect(row.name, "friend's exit", working(book, "friend"), 3);
    expect(row.name, "other's exit", working(book, "other"), 2); // 4 - 2
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        for (const auto kind : {Group::Cancel, Group::ReduceAll, Group::Reduce}) {
            for (const Number other : {Number{2}, Number{}}) {
                const Row row{std::string(side > 0 ? "long, " : "short, ")
                                  + (kind == Group::Cancel ? "ends the others, "
                                     : kind == Group::ReduceAll ? "lowers the others, " : "lowers its own side, ")
                                  + (other ? "another number" : "no number"),
                              kind, other, side};
                if (kind == Group::Reduce) {
                    exits_of_one_lot(row);
                    continue;
                }
                waiting_orders(row);
                orders_at_one_price(row);
            }
        }
    }
    std::printf("test_order_machine_subgroups: %d failures\n", failures);
    return failures ? 1 : 0;
}
