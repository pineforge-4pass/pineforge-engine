// SPDX-License-Identifier: Apache-2.0
// An order that is sent again leaves the letters of its names behind in the pool of the order
// tables. From time to time the rows that stand are written anew there. So the pool keeps one size
// however many calls a run makes, and nothing else changes: no fill, and no state that was saved
// before.
#include <orders/call.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

constexpr int lot_count = 10; // and as many orders wait
constexpr std::size_t small = 16 * 1024;
constexpr std::size_t whole_run = std::size_t{1} << 30; // no run here fills it, so no row moves

std::string lot_name(int k) { return "lot number " + std::to_string(k) + " of the book"; }
std::string exit_name(int k) { return "the way out of lot number " + std::to_string(k); }
std::string order_name(int k) { return "waiting order " + std::to_string(k) + std::string(200, '.'); }

struct Book final : pine::orders::Desk {
    explicit Book(std::size_t window) : Desk({1, 1}) {
        pineforge::CacheDefaults policy;
        policy.order_cache_bytes = window;
        set_order_cache_policy(policy);
        start_calculation(100);
        for (int k = 0; k < lot_count; ++k) order({lot_name(k), lot_name(k)}, Side::Buy, 4);
        require(jump(100).size() == lot_count, "NOT COMPARED: ten lots expected");
    }
    // Where the next row of the order tables goes.
    std::uint64_t pool_end() const { return order_pool()->allocate(0); }
};

// A limit and a stop for each lot, and an order far below the price that waits in a group of its
// own. All of them move with every call.
void call_all(Book& book, int i) {
    for (int k = 0; k < lot_count; ++k) {
        book.exit({exit_name(k), exit_name(k), 0, std::size_t(100 * i + k)}, Scope{lot_name(k)},
                  QuantityIntent::all(),
                  std::vector<Leg>{{Price::Limit, 120.0 + k + i % 5}, {Price::Stop, 80.0 - i % 3}});
        const auto name = order_name(k);
        book.order({name, name, 0, 0, From::NextPoint, Group{Group::Cancel, name}}, Side::Buy, 1,
                   {Price::Limit, 50.0 + k - i % 4});
    }
}

void calls() {
    constexpr int count = 5000;
    Book book(small);
    std::uint64_t first_tenth = 0, later = 0, most_added = 0, added = 0;
    for (int i = 0; i < count; ++i) {
        book.start_calculation(100);
        const auto before = book.pool_end();
        call_all(book, i);
        require(book.jump(100).empty(), "NOT COMPARED: a fill");
        const auto end = book.pool_end();
        auto& most = i < count / 10 ? first_tenth : later;
        most = std::max(most, end);
        most_added = std::max(most_added, end - before);
        added += end - before;
    }
    std::cout << count << " calculations with ten orders and ten exits each: " << added
              << " bytes added, the order tables end at " << first_tenth << " at most in the first tenth and at "
              << later << " later" << std::endl;
    require(added > std::uint64_t{1000} * count,
            "NOT COMPARED: the calls add only " + std::to_string(added) + " bytes");
    // They are written anew at the first calculation beyond one size. That is twice what stood
    // there the last time and 64 KiB more, so it is the same from the second time on. The first
    // tenth adds more than three times 64 KiB.
    require(later <= first_tenth + most_added, "FAIL: the order tables grow with the calls");
}

// Everything that the exits show of themselves, the lots of the projected book, and the orders
// with the number that the table of groups has for each.
std::vector<std::string> words(const State& state) {
    std::vector<std::string> told;
    for (const auto& lot : state.lots) {
        for (const auto& exit : lot.exits) {
            told.push_back(lot.id.text() + ' ' + exit.terms.key.text());
            for (const auto& leg : exit.legs) told.push_back(std::to_string(leg.level));
            for (const auto& price : exit.work)
                told.push_back(std::to_string(price.level.value_or(0)) + ' ' + std::to_string(price.steps) + ' '
                               + std::to_string(price.place));
        }
    }
    for (const auto& lot : state.book) told.push_back(lot.id.text() + ' ' + std::to_string(lot.steps));
    for (const auto& order : state.orders)
        told.push_back(order.terms.key.text() + ' ' + std::to_string(order.place) + " in group "
                       + std::to_string(state.groups.at({Group::Cancel, order.terms.group.name.letters()})));
    return told;
}

// A state that was kept is read, and another machine takes it, after the tables have moved many times.
void saved() {
    Book book(small);
    book.start_calculation(100);
    call_all(book, 1);
    require(book.jump(100).empty(), "NOT COMPARED: a fill");
    const auto kept = book.state();
    const auto before = words(kept);
    // For each lot its exit, two legs and two working prices, and its row in the projected book.
    // Then the orders.
    require(before.size() == lot_count * 7, "NOT COMPARED: " + std::to_string(before.size()) + " words of the state");
    int moves = 0;
    for (int i = 2; i < 1000; ++i) {
        const auto end = book.pool_end();
        book.start_calculation(100);
        if (book.pool_end() < end) ++moves;
        call_all(book, i);
        require(book.jump(100).empty(), "NOT COMPARED: a fill");
    }
    require(moves > 1, "FAIL: the tables have moved " + std::to_string(moves) + " times");
    require(words(book.state()) != before, "NOT COMPARED: the exits are where they were");
    require(words(kept) == before, "FAIL: the kept state reads otherwise than before");
    Machine other({1, 1});
    other.restore(kept);
    require(words(other.state()) == before, "FAIL: the other machine has another state");
    other.start_calculation(100);
    const auto fills = other.jump(121); // the limit of the first lot since call 1
    require(fills.size() == 1 && fills.front().terms.key == exit_name(0) && fills.front().price == 121,
            "FAIL: the other machine trades otherwise");
}

const std::string half = "one half of a lot";

// Ten lots with their exits, an exit of half a lot that trades once, and an order in its group.
std::string play(Book& book) {
    std::string told;
    const auto tell = [&](const Fills& fills) {
        for (const auto& fill : fills) {
            told += fill.terms.key.text() + " at " + std::to_string(fill.price) + ' ' + std::to_string(fill.steps);
            for (const auto& cut : fill.taken)
                told += " of " + std::to_string(cut.lot) + ' ' + std::to_string(cut.steps);
            told += '\n';
        }
    };
    const Group group{Group::Reduce, "a group with a long name"};
    for (int i = 0; i < 2000; ++i) {
        book.start_calculation(100);
        book.exit({half, half, 0, 0, From::NextPoint, group}, Scope{lot_name(3)}, QuantityIntent::units(2),
                  std::vector<Leg>{{Price::Limit, 105}});
        call_all(book, i);
        book.order({"beside the half", "beside the half", 0, 0, From::NextPoint, group}, Side::Buy, 3,
                   {Price::Limit, 60.0 + i % 4});
        if (i == 700) tell(book.point(105));
        tell(book.jump(100));
    }
    tell(book.jump(200));
    return told;
}

void same() {
    Book moved(small), whole(whole_run);
    const auto told = play(moved), other = play(whole);
    const auto first = other.find(half + " at 105");
    require(first != std::string::npos && other.find(half, first + 1) == std::string::npos
                && std::count(other.begin(), other.end(), '\n') == lot_count + 1,
            "NOT COMPARED: the half once and each lot once expected\n" + other);
    require(moved.pool_end() < whole.pool_end() / 20,
            "FAIL: the tables have not moved: they end at " + std::to_string(moved.pool_end()) + ", and at "
                + std::to_string(whole.pool_end()) + " where they never move");
    require(told == other, "FAIL: other fills than where the tables never move\n" + told + "\nthere\n" + other);
}

// A machine without a script. It counts how often its rows are written anew.
struct Plain final : Machine {
    int written = 0;

    Plain() : Machine({1, 1}) {
        pineforge::CacheDefaults policy;
        policy.order_cache_bytes = small;
        set_order_cache_policy(policy);
        start_calculation(100);
    }
    void trade(int number, Side side) {
        const auto name = std::to_string(number);
        place_price({name, name}, side, {}, 4);
        jump(100);
    }
    void wait(int number) {
        const auto name = std::to_string(number);
        place_price({name, name, From::NextPoint, Group{Group::Cancel, name}}, Side::Buy, {Price::Limit, 50.0}, 4);
    }
    void withdraw_oldest() {
        storage::Index<> tickets(match_pool());
        tickets.insert(orders().front().place);
        cancel_selected(tickets, nullptr);
    }
    void move_rows(const storage::Shared& pool) override {
        ++written;
        Machine::move_rows(pool);
    }
};

// At every calculation one row comes and the oldest one leaves, in a long list of lots and in a
// table of groups that is nearly full. Rows written anew keep room for those that come next. A
// full list would double with the first of them, and be written anew at the next calculation.
void turns() {
    constexpr int count = 300, held = 4000;
    constexpr int waiting = 1535; // a table with 2,048 slots takes one more
    const auto seldom = [](const std::string& rows, int written) {
        std::cout << count << " calculations: " << rows << " written anew " << written << " times" << std::endl;
        require(written > 0, "NOT COMPARED: " + rows + " are never written anew");
        require(written <= count / 10, "FAIL: " + rows + " are written anew too often");
    };
    Plain lots, groups;
    for (int i = 0; i < held + count; ++i) {
        lots.trade(i, Side::Buy);
        if (i < held) continue;
        lots.trade(i, Side::Sell);
        lots.start();
    }
    require(lots.lots().size() == held && lots.held() == 4 * held, "NOT COMPARED: another number of lots");
    seldom("the lots", lots.written);
    for (int i = 0; i < waiting + count; ++i) {
        groups.wait(i);
        if (i < waiting) continue;
        groups.withdraw_oldest();
        groups.start();
    }
    require(groups.orders().size() == waiting, "NOT COMPARED: another number of orders");
    seldom("the groups", groups.written);
}
} // namespace

int main(int argc, char** argv) try {
    const std::string row = argc == 2 ? argv[1] : "";
    if (row == "calls") calls();
    else if (row == "saved") saved();
    else if (row == "same") same();
    else if (row == "turns") turns();
    else {
        std::cerr << "usage: test_order_pool_renewal calls|saved|same|turns\n";
        return 2;
    }
    std::cout << "PASS " << row << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
