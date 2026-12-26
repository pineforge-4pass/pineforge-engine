// SPDX-License-Identifier: Apache-2.0
// The table of accepted orders looks a few rows through by their keys and finds more of them by
// two indexes. The orders of a script come and go, so one table passes from the one form to the
// other and back. Random calls, as the link makes them, are held against a plain list of rows.
#include "../src/source/memlink_a.hpp"

#include <orders/call.hpp>

#include <cstddef>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {
namespace om = pineforge::order_machine;
namespace no = pineforge::native_order;
using om::Ticket;
using pineforge::source::memlink_a::Accepted;

constexpr std::size_t room = 1 << 20;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

// An order or, with a parent, a leg that waits for one.
struct Row {
    Ticket incarnation;
    double units;
    Ticket parent;
};

struct Twins {
    std::map<Ticket, Row> rows; // by place
    Accepted table{om::storage::make_pool(room)};
    Ticket last = 0;

    void set(Ticket place, const Row& row) {
        Accepted::Record record;
        record.place = place;
        record.incarnation = row.incarnation;
        record.parent = row.parent;
        record.signed_units = row.units;
        record.trigger = no::Limit{row.units};
        table.set(record);
        rows[place] = row;
    }

    void compare(const Accepted& asked, const std::string& when) const {
        const auto why = " " + when + " with " + std::to_string(rows.size()) + " rows";
        std::set<Ticket> incarnations;
        std::size_t parents = 0;
        for (const auto& [place, row] : rows) {
            incarnations.insert(row.incarnation);
            parents += !row.parent;
            const auto units = row.parent ? std::nullopt : std::optional{row.units};
            require(asked.count(place) && asked.contains(row.incarnation)
                        && asked.incarnation(place) == row.incarnation && asked.placed_units(place) == units,
                    "FAIL: place " + std::to_string(place) + " has another row" + why);
            const auto leg = asked.child(place);
            require(row.parent ? leg && std::get<no::Limit>(leg->request.trigger).price == row.units : !leg,
                    "FAIL: place " + std::to_string(place) + " has another leg" + why);
        }
        for (Ticket place = last > 40 ? last - 40 : 1; place <= last; ++place) {
            require(asked.contains(place) == (incarnations.count(place) != 0),
                    "FAIL: incarnation " + std::to_string(place) + why);
            if (!rows.count(place))
                require(!asked.count(place) && asked.incarnation(place) == place,
                        "FAIL: place " + std::to_string(place) + " still has a row" + why);
        }
        std::size_t visited = 0, known = 0;
        asked.each([&](const Accepted::Record& record) {
            const auto row = rows.find(record.place);
            ++visited;
            known += row != rows.end() && row->second.incarnation == record.incarnation;
        });
        require(visited == rows.size() && known == visited && asked.parents() == parents,
                "FAIL: the table visits " + std::to_string(visited) + " rows" + why);
    }

    void step(std::mt19937& random, std::size_t aim) {
        const auto roll = [&](std::size_t sides) { return random() % sides; };
        if (rows.size() < aim) {
            ++last;
            set(last, {last, double(1 + roll(9)), Ticket(roll(2))});
        }
        if (rows.empty()) return;
        const auto at = std::next(rows.begin(), static_cast<std::ptrdiff_t>(roll(rows.size())));
        const auto place = at->first;
        auto row = at->second;
        switch (rows.size() > aim ? 0 : roll(4)) {
        case 0: // it trades or is taken back
            rows.erase(at);
            if (row.parent) {
                om::Fill fill{};
                fill.owner = row.parent;
                fill.place = place;
                table.filled(fill);
            } else {
                const auto taken = table.take(place);
                require(taken && taken->handle.incarnation == row.incarnation,
                        "FAIL: another order was taken from place " + std::to_string(place));
            }
            break;
        case 1: // the same order with other units
            ++row.units;
            set(place, row);
            break;
        case 2: // it moves
            rows.erase(at);
            table.requeue(place, ++last);
            rows[last] = row;
            break;
        default: // another order takes its place
            row.incarnation = ++last;
            set(place, row);
        }
    }
};

// Up to 32 rows are looked through, more have the indexes. The numbers of rows lie on both sides of that.
void random_calls() {
    std::mt19937 random(1);
    Twins twins;
    for (const std::size_t aim : {3, 32, 33, 80, 33, 32, 20, 16, 0, 48, 0, 31, 40, 100, 1}) {
        for (int i = 0; i < 100; ++i) {
            twins.step(random, aim);
            twins.compare(twins.table, "after a call");
        }
        twins.table = Accepted(twins.table, om::storage::make_pool(room));
        twins.compare(twins.table, "in another pool");
    }
}

// The machine can withdraw orders without a call under their ids. The rows of the others stay.
void withdrawn_by_the_machine() {
    std::mt19937 random(2);
    for (int count = 0; count <= 50; ++count) {
        pine::orders::Desk desk({1, 1});
        desk.start_calculation(100);
        Twins twins;
        std::vector<Ticket> places;
        for (int i = 0; i < count; ++i) {
            const auto name = std::to_string(i);
            places.push_back(desk.order({name, name, pine::orders::Order}, om::Side::Buy, 1,
                                        {om::Price::Limit, 10}).front().place);
            twins.last = places.back();
            twins.set(twins.last, {twins.last, 1, 0});
        }
        twins.table.retire(desk, desk.state().tail, 0, true);
        twins.compare(twins.table, "before a withdrawal");
        for (int i = 0; i < count; ++i) {
            if (random() % 2) continue;
            desk.cancel(std::to_string(i));
            twins.rows.erase(places[i]);
        }
        twins.table.retire(desk, desk.state().tail, 0, true);
        twins.compare(twins.table, "behind a withdrawal");
    }
}
} // namespace

int main() try {
    random_calls();
    withdrawn_by_the_machine();
    std::cout << "PASS: few rows and many answer alike\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
