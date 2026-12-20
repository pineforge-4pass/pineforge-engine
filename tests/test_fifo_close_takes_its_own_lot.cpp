// Under FIFO a close of one id takes the lots of that id first, then the
// oldest lots, while the list of trades still shows the oldest lot as closed
// (the order rules, copy j, rule 15). The machine's lots are the real book and
// the account's closed rows are the list. The named id C is not the oldest.
// The market, the units and the prices are our own.
#include "order_words.hpp"

#include <orders/closes.hpp>
#include <pineforge/order_money.hpp>

#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace om = pineforge::order_machine;
namespace orders = pine::orders;
using om::Price;
using om::Side;
using om::Steps;
using om::Ticket;
using pineforge::QuantityIntent;
using Lots = std::vector<std::pair<std::string, Steps>>;

// The bar-1 book: First, A, B, C and D, opened in this order. One step is
// one unit.
const Lots opening{{"First", 12}, {"A", 4}, {"B", 5}, {"C", 9}, {"D", 11}};

// Source: derived: rules-j.md :92 and :94, pending a reference run of :190:
// after close("C") the real book is First, A, B and D, each whole, 32 steps.
const Lots after_close{{"First", 12}, {"A", 4}, {"B", 5}, {"D", 11}};
constexpr Steps position_after_close = 32;

struct Book {
    om::Market market{1, 1};
    // The close rule is FIFO: the account books a close on the oldest lots.
    om::Account account{market, {1'000'000, 1, 0, 0, om::Terms::Percent, 0, true}};
    orders::Desk desk{market, order_words::lot_rank, &account};
    orders::Settings settings{1, 1, 1};
    std::map<std::string, Ticket> lot; // the lot each id opened

    // Bar 0's calculation sends five buys. Bar 1 opens at 100 and fills them;
    // its calculation calls an exit of C, a sell limit at 110 for the whole lot.
    Book() {
        desk.jump(100);
        desk.start();
        for (const auto& [id, units] : opening)
            desk.order({id, id}, Side::Buy, static_cast<double>(units));
        desk.jump(100);
        desk.start();
        desk.exit({"XC", "XC"}, {"C"}, QuantityIntent::all(), {{Price::Limit, 110}});
        for (const auto& held : desk.lots()) lot[held.id] = held.number;
    }
    Book(const Book&) = delete;
    Book& operator=(const Book&) = delete;

    // strategy.close("C") from one place in the script, sent as the order
    // link sends it (src/source/order_link_calls.cpp:291-297).
    void close_c() {
        const orders::CloseCall call{"C"};
        orders::send_close(desk, settings, call, orders::close_event(call, false));
    }
};

Lots real_lots(const orders::Desk& desk) {
    Lots lots;
    for (const auto& held : desk.lots()) lots.emplace_back(held.id, held.steps);
    return lots;
}

Lots book_lots(const orders::Desk& desk) {
    Lots lots;
    for (const auto& row : desk.book()) lots.emplace_back(row.id, row.steps);
    return lots;
}

// The lots still open are the ones their ids opened, not new ones.
bool same_lots(const Book& b) {
    for (const auto& held : b.desk.lots()) {
        const auto opened = b.lot.find(held.id);
        if (opened == b.lot.end() || opened->second != held.number) return false;
    }
    return true;
}

// Without the close the exit of C works: a bar that opens beyond 110 fills
// it from C's lot. The rows compare nothing unless it does.
bool exit_works_without_close() {
    Book b;
    b.desk.jump(101);
    b.desk.start();
    b.desk.jump(102);
    b.desk.start();
    const auto fills = b.desk.jump(112);
    return fills.size() == 1 && fills[0].steps == 9 && fills[0].taken.size() == 1
        && fills[0].taken[0].lot == b.lot.at("C");
}
} // namespace

int main() {
    {
        const Book b;
        if (real_lots(b.desk) != opening || !exit_works_without_close()) {
            std::printf("NOT COMPARED: expected the lots First 12, A 4, B 5, C 9, D 11 "
                        "and an exit of C that fills without the close\n");
            return 1;
        }
    }

    bool good = true;
    const auto row = [&good](const char* name, bool ok) {
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
        good = good && ok;
    };

    Book b;
    auto& desk = b.desk;
    // Bar 2 opens at 101, below the exit's 110. Its calculation calls the close.
    desk.jump(101);
    desk.start();
    b.close_c();
    // Source: derived: rules-j.md :92 (rule 6) and :94, pending a reference run
    // of :190: a market call trades into the book at once, a close first the
    // lots of its id; First, A, B and D whole.
    row("the close plays C's own lot in the book", book_lots(desk) == after_close);

    // Bar 3 opens at 102. The close fills there.
    const auto fills = desk.jump(102);
    // Source: derived: rules-j.md :189 (rule 15) and :94, pending a reference
    // run of :190: a close under FIFO takes the lots of its id first, so the
    // close of C takes C's own lot, its 9 steps.
    row("the fill takes C's own lot",
        fills.size() == 1 && fills[0].steps == 9 && fills[0].opened == 0
            && fills[0].taken.size() == 1 && fills[0].taken[0].lot == b.lot.at("C")
            && fills[0].taken[0].steps == 9);
    // Source: derived: rules-j.md :94, pending a reference run of :190: the
    // real book is First 12, A 4, B 5 and D 11, the same lots.
    row("the real lots are First, A, B and D, whole",
        real_lots(desk) == after_close && same_lots(b) && desk.held() == position_after_close);

    // Source: measured on the reference, olvf1: under FIFO the list of trades
    // shows the oldest lot closed first (rules-j.md :189), First's row closed
    // by the close of C for C's units.
    // Source: derived: rules-j.md :198, the row's entry 100 is its lot's price
    // and its exit 102 the fill's. The values are what the engine writes
    // today: the account books a FIFO close on the oldest lots
    // (src/order_money.cpp:251-257) and the trade list takes its rows in that
    // order (src/source/order_link.cpp:409-410, src/source/order_link_book.cpp:430-433).
    const auto rows = b.account.closed();
    row("the list shows First's lot closed",
        rows.size() == 1 && rows[0].lot == b.lot.at("First") && rows[0].steps == 9
            && rows[0].entry == 100 && rows[0].exit == 102);

    // Bar 3's calculation sends nothing. Bar 4 opens at 112, beyond the exit's 110.
    desk.start();
    const auto at_exit = desk.jump(112);
    // rules-j.md :189: the lots that are gone are taken away with their exits.
    // rules-j.md :94: all exits of the lots of the close's id fall asleep.
    // Source: derived: rules-j.md :94 and :189, pending a reference run of :190.
    row("the exit of C does not fill", at_exit.empty() && desk.held() == position_after_close);

    // Bar 4's calculation calls the close again. Bar 5 opens at 113.
    desk.start();
    b.close_c();
    const bool placed = !desk.orders().empty();
    const auto later = desk.jump(113);
    // rules-j.md :190: a second close of the id has the units of its newer
    // lot, and C has none. rules-j.md :95: without units the call does nothing.
    // rules-j.md :94: only lots that are really open count.
    // Source: derived: rules-j.md :94, :95 and :190, pending a reference run of :190.
    row("a later close of C gets no units",
        !placed && later.empty() && desk.held() == position_after_close);
    // Source: derived: rules-j.md :94 and :190, pending a reference run of :190:
    // nothing after the close adds a row.
    row("the list keeps its one row", b.account.closed().empty());

    return good ? 0 : 1;
}
