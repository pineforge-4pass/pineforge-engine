// SPDX-License-Identifier: Apache-2.0
// "An id that is a number has no place in the table: such lots go as they opened."
// (Machine::ranked in include/pineforge/order_machine.hpp)
//
// Three lots open one after the other, and an exit covers them all. A script that calls its
// orders "30", "7" and "12" gave three names. Their places in the table are 1629 & 15 = 13,
// 55 & 15 = 7 and 1569 & 15 = 1, so its lots leave the other way round. The numbers 30, 7
// and 12 are no names.
#include "native_current_fixture.hpp"

#include <pineforge/order_machine.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace r4_test;
namespace om = pineforge::order_machine;

void play(bool texts) {
    const std::array<std::uint64_t, 3> orders{30, 7, 12};
    om::Machine book({1, 1});
    book.start_calculation(100);
    for (const auto number : orders) {
        const om::Name id = texts ? om::Name(std::to_string(number)) : om::Name(number);
        book.place(book.quote({id, id}, om::Side::Buy, 1, {}));
    }
    REQUIRE(book.jump(100).size() == orders.size());
    CHECK(book.state().seen.size() == (texts ? orders.size() : 0));

    std::vector<om::Ticket> lots;
    for (const auto& lot : book.lots()) lots.push_back(lot.number);
    book.protect({{"exit", "exit"}, {}, QuantityIntent::all(), {{om::Price::Limit, 110}}});
    const auto fills = book.point(110);
    REQUIRE(fills.size() == lots.size());
    for (std::size_t i = 0; i < lots.size(); ++i) {
        const om::Fill fill = fills[i];
        REQUIRE(fill.taken.size() == 1);
        CHECK(fill.taken[0].lot == lots[texts ? lots.size() - 1 - i : i]);
        CHECK(fill.taken[0].opening == (texts ? 0 : orders[i]));
    }
}

// A short name lies in place, a long one on the heap. Either can take the place of the other.
void copies_and_moves() {
    const auto names = [] {
        return std::array<om::Name, 5>{om::Name(), om::Name("short"), om::Name(77),
                                       om::Name("longer than fifteen letters"),
                                       om::Name("another name of many letters")};
    };
    const std::array<std::string, 5> words{"", "short", "77", "longer than fifteen letters",
                                           "another name of many letters"};
    for (std::size_t from = 0; from < words.size(); ++from) {
        for (std::size_t to = 0; to < words.size(); ++to) {
            auto copied = names(), moved = names();
            copied[to] = copied[from];
            CHECK(copied[to].text() == words[from] && copied[from].text() == words[from]);
            CHECK(copied[to].number() == copied[from].number());
            moved[to] = std::move(moved[from]);
            CHECK(moved[to].text() == words[from] && (to == from || moved[from].empty()));
        }
        auto given = names();
        const om::Name copy(given[from]), taken(std::move(given[from]));
        CHECK(copy.text() == words[from] && taken.text() == words[from] && given[from].empty());
    }
}
} // namespace

int main() {
    test("texts by their names", [] { play(true); });
    test("numbers as they opened", [] { play(false); });
    test("a name is copied and moved whole", copies_and_moves);
    std::printf("test_order_machine_number_names: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
