// SPDX-License-Identifier: Apache-2.0
// A group keeps the list of its members, and a fill goes over that list. So it reads one row
// for each of them, however many other groups stand in the book. The order machine alone,
// with groups of two: "partner" is sent before "first", and the price reaches "first" of
// group 0 alone. The prices and the units are our own.
//
// An order joins the group of its name. The names stand in a table, but for one with a number
// that has come while the table was empty. So a program with one group at a time never asks it.
#include "cancel_by_number.hpp"

#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <utility>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;
using pineforge::order_action::TradeWork;
using Names = std::set<std::string>;

int failures = 0;

void expect(const std::string& row, const char* what, std::int64_t actual, std::int64_t expected) {
    if (actual == expected) return;
    ++failures;
    std::printf("FAIL %s, %s: expected %lld, got %lld\n", row.c_str(), what,
                static_cast<long long>(expected), static_cast<long long>(actual));
}

struct Book : Machine {
    const double side; // 1: buys and long lots, -1: sells and short ones
    std::uint64_t rows = 0; // read at the last price to find members
    Names named; // whom the machine named there
    Names spent; // of those, whom the cut left nothing
    std::uint64_t calls = 0;

    explicit Book(double side)
        : Machine({1, 1}), side(side) {
        start_calculation(100);
    }

    double at(double distance) const { return 100 + side * distance; }
    Side with() const { return side > 0 ? Side::Buy : Side::Sell; }

    void hold(const std::string& id) { place(quote({id, id}, with(), 10, {})); }
    void wait(const std::string& key, double distance, Steps units, Group group) {
        place(quote({key, key, From::NextPoint, std::move(group)}, with(), units,
                    {Price::Limit, at(distance)}));
    }
    // Its size is told at its turn.
    void wait_open(const std::string& key, double distance, Group group) {
        place_price({key, key, From::NextPoint, std::move(group)}, with(), {Price::Limit, at(distance)}, 0);
    }
    // A call for one lot. Each has a number of its own, so none holds units back from another.
    void guard(const std::string& key, std::size_t lot, Leg leg, Group group, double units) {
        Cover call{{key, key, From::NextPoint, std::move(group)}, {lots().at(lot).id},
                   QuantityIntent::units(units), {leg}};
        call.terms.call = ++calls;
        protect(std::move(call));
    }

    // The order in this slot once more, as it is. It goes behind all others.
    bool send_anew(std::size_t slot) {
        const auto order = orders()[slot];
        return move_order(slot, 0, order.terms.call, order.terms.batch, order.side, order.sent, order.steps);
    }

    std::size_t reach(double price) {
        named.clear();
        spent.clear();
        TradeWork work;
        auto* const before = std::exchange(TradeWork::active, &work);
        const auto fills = jump(price, [this](const Order& order, double, double booked,
                                              const Preferred& preferred, const Take& take, std::size_t) {
            take(order.steps, booked, preferred, {}, [this](const std::string& key, bool whole) {
                named.insert(key);
                if (whole) spent.insert(key);
                return true;
            });
        });
        TradeWork::active = before;
        rows = work.member_rows;
        return fills.size();
    }

    // The units that still work under this key, none if the order is gone.
    Steps units_of(const std::string& key) const {
        for (const auto& order : orders())
            if (order.terms.key == key) return order.steps;
        for (const auto& lot : lots())
            for (const auto& exit : lot.exits)
                if (exit.terms.key == key) return exit.work.at(0).steps;
        return 0;
    }
};

struct Row {
    double side;
    Group::Kind kind;
    int groups;
    bool restored; // the book was saved and taken up again before the fill

    bool ends() const { return kind == Group::Cancel; }
    std::string text(const char* members) const {
        const char* const effect = ends() ? "end the others" : kind == Group::Reduce ? "lower one side" : "lower both sides";
        return std::string(side > 0 ? "long, " : "short, ") + std::to_string(groups) + " groups of " + members
            + " that " + effect + (restored ? ", restored" : "");
    }
};

// "first" trades two units.
void waiting_orders(const Row& row) {
    const auto text = row.text("waiting orders");
    Book book(row.side);
    for (int i = 0; i < row.groups; ++i) {
        const auto name = std::to_string(i);
        book.wait("partner" + name, -5, 5, {row.kind, name});
        book.wait("first" + name, i ? -5 : -1, 2, {row.kind, name});
    }
    if (row.restored) book.restore(book.state());
    expect(text, "orders filled", book.reach(book.at(-1)), 1);
    expect(text, "rows read", book.rows, 1);
    expect(text, "the partner's units", book.units_of("partner0"), row.ends() ? 0 : 3); // 5 - 2
    expect(text, "orders left", book.orders().size(), 2 * row.groups - (row.ends() ? 2 : 1));
}

// Each group has a lot of ten of its own. "first" closes two units of it. "An exit's group
// always reduces." (docs/order-machine.md, rule 14.)
void exits_of_a_lot(const Row& row) {
    const auto text = row.text("exits");
    Book book(row.side);
    for (int i = 0; i < row.groups; ++i) book.hold("lot" + std::to_string(i));
    expect(text, "openings filled", book.reach(100), row.groups);
    book.start();
    for (int i = 0; i < row.groups; ++i) {
        const auto name = std::to_string(i);
        book.guard("partner" + name, i, {Price::Limit, book.at(5)}, {row.kind, name}, 4);
        book.guard("first" + name, i, {Price::Limit, book.at(i ? 5 : 1)}, {row.kind, name}, 2);
    }
    if (row.restored) book.restore(book.state());
    expect(text, "exits filled", book.reach(book.at(1)), 1);
    expect(text, "rows read", book.rows, 1); // the partner's exit
    expect(text, "the partner's units", book.units_of("partner0"), 2); // 4 - 2
    expect(text, "exits left", book.exit_count(), 2 * row.groups - 1);
}

// A lot and an order that stood in front of the members have gone since these joined. The fill
// still finds every member, and nobody of another group. It lowers the order on its own side
// and ends the exit on the other one. A trail that waits for its start is no member yet.
void rows_in_front_have_gone(double side) {
    const std::string text = side > 0 ? "long, rows in front have gone" : "short, rows in front have gone";
    const Group pair{Group::Reduce, "7"}, other{Group::Reduce, "8"};
    Book book(side);
    book.hold("gone");
    book.hold("held");
    expect(text, "openings filled", book.reach(100), 2);
    book.start();
    book.guard("closes the lot", 0, {Price::Limit, book.at(1)}, {}, 10);
    book.wait("withdrawn", -5, 5, {});
    const auto withdrawn = book.orders().back().place;
    book.guard("stranger's exit", 1, {Price::Limit, book.at(5)}, other, 4);
    book.wait("stranger", -5, 5, other);
    book.guard("exit", 1, {Price::Limit, book.at(5)}, pair, 4);
    book.guard("waiting trail", 1, {Price::Trail, book.at(20), false, 5}, pair, 4);
    book.wait("order", -5, 5, pair);
    book.wait("first", -1, 2, pair);

    expect(text, "exits filled", book.reach(book.at(1)), 1);
    book.start();
    cancel_by_number(book, {withdrawn});
    expect(text, "lots held", book.lots().size(), 1);
    expect(text, "orders filled", book.reach(book.at(-1)), 1);
    // expectation corrected: the waiting trail named as well -> not named, and no unit of the
    // order left -> 3 of 5, because the group ended its members and now reduces them, as the
    // group of an exit always does.
    expect(text, "members named", book.named == Names{"exit", "order"}, true);
    expect(text, "the order's units", book.units_of("order"), 3); // 5 - 2
    expect(text, "the exit's units", book.units_of("exit"), 0);
    expect(text, "the stranger's units", book.units_of("stranger"), 5);
    expect(text, "the units of the stranger's exit", book.units_of("stranger's exit"), 4);
}

// The partner was sent anew and stands behind many orders that came later. The fill reads the
// row where it stood last, and then finds it at the end.
void partner_was_sent_anew(double side) {
    const std::string text = side > 0 ? "long, the partner was sent anew" : "short, the partner was sent anew";
    const Group pair{Group::Cancel, "7"};
    Book book(side);
    book.wait("partner", -5, 5, pair);
    book.wait("first", -1, 2, pair);
    expect(text, "sent anew", book.send_anew(0), true); // it looks for the name of its group once
    for (int i = 0; i < 200; ++i) book.wait("stranger" + std::to_string(i), -5, 5, {});
    expect(text, "sent anew again", book.send_anew(1), true);
    expect(text, "orders filled", book.reach(book.at(-1)), 1);
    expect(text, "rows read", book.rows, 2);
    expect(text, "the partner's units", book.units_of("partner"), 0);
    expect(text, "orders left", book.orders().size(), 200);
}

// "first" trades two units. That is all of an order for one and of one for two, and an order
// for three keeps one. An order whose size is still open has none to lose yet.
void whom_a_cut_leaves_nothing(double side) {
    const std::string text = side > 0 ? "long, a cut of two units" : "short, a cut of two units";
    const Group group{Group::ReduceAll, "7"};
    Book book(side);
    for (const Steps units : {1, 2, 3}) book.wait(std::to_string(units), -5, units, group);
    book.wait_open("open", -5, group);
    book.wait("first", -1, 2, group);

    expect(text, "orders filled", book.reach(book.at(-1)), 1);
    expect(text, "members named", book.named == Names{"1", "2", "3", "open"}, true);
    expect(text, "members without a unit", book.spent == Names{"1", "2"}, true);
    expect(text, "the units that stay", book.units_of("3"), 1); // 3 - 2
    expect(text, "orders left", book.orders().size(), 2);
}

// A stop and a target share a group. When both have gone the next two come.
void one_group_at_a_time() {
    const char* const text = "one group at a time";
    Book book(1);
    TradeWork work;
    auto* const before = std::exchange(TradeWork::active, &work);
    for (Ticket name = 1; name <= 10; ++name) {
        for (const char* const key : {"stop", "target"}) book.wait(key, -5, 1, {Group::Cancel, Name(name)});
        expect(text, "both in one group", book.orders()[0].team == book.orders()[1].team, true);
        while (!book.orders().empty()) cancel_by_number(book, {book.orders().front().place});
        expect(text, "no name is left", book.state().groups.empty(), true);
    }
    TradeWork::active = before;
    expect(text, "names looked for in the table", work.group_names, 0);
}

// Two numbers, one of them for groups of two kinds, and a text that reads like it. When the
// first of the four groups has gone, its name begins another one.
void each_name_finds_its_group(bool restored) {
    const char* const text = restored ? "four groups, restored" : "four groups";
    const Group groups[] = {{Group::Cancel, Name(Ticket{1})}, {Group::Cancel, Name(Ticket{2})},
                            {Group::Reduce, Name(Ticket{1})}, {Group::Cancel, "1"}};
    Book book(1);
    const auto send = [&](const char* key) {
        for (const auto& group : groups) book.wait(key, -5, 1, group);
    };
    send("first");
    if (restored) book.restore(book.state());
    send("second");
    const auto team = [&](std::size_t slot) { return book.orders()[slot].team; };
    std::set<Ticket> teams;
    for (std::size_t i = 0; i < 4; ++i) {
        teams.insert(team(i));
        expect(text, "the group of the second order", team(i + 4), team(i));
    }
    expect(text, "groups", teams.size(), 4);

    cancel_by_number(book, {book.orders()[0].place});
    cancel_by_number(book, {book.orders()[3].place}); // the first and the fifth of eight
    send("third");
    expect(text, "a new group", team(6), book.orders()[6].place);
    for (std::size_t i = 0; i < 3; ++i) expect(text, "the group of the third order", team(i + 7), team(i));
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        for (const auto kind : {Group::Cancel, Group::Reduce, Group::ReduceAll}) {
            for (const int groups : {2, 200}) {
                for (const bool restored : {false, true}) {
                    const Row row{side, kind, groups, restored};
                    waiting_orders(row);
                    if (kind == Group::Reduce) exits_of_a_lot(row);
                }
            }
        }
        rows_in_front_have_gone(side);
        partner_was_sent_anew(side);
        whom_a_cut_leaves_nothing(side);
    }
    one_group_at_a_time();
    for (const bool restored : {false, true}) each_name_finds_its_group(restored);
    std::printf("test_order_machine_group_members: %d failures\n", failures);
    return failures ? 1 : 0;
}
