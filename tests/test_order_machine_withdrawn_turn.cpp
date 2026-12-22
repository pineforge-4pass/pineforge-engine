// A fill can take a collected exit's turn away through their group. When a cut
// of the lot then gives the exit units again, it trades in the same round.
#include <pineforge/order_money.hpp>

#include "order_words.hpp"

#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pine::orders::Call;
using pineforge::QuantityIntent;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

const Group pair{Group::Reduce, "pair"};
const Call exit_call{"X", "X", 0, 0, From::NextPoint, pair};
const Call entry_call{"E", "E", 0, 0, From::NextPoint, pair};

// Enough money for every order. The prices and sizes here are our own.
Terms rich(bool fifo) { return {10000, 1, 1, 1, Terms::Percent, 0, fifo}; }

// Asks for three units at its look and lets every order pass. Here only the
// turns count, not the money.
struct OneCall final : Money {
    Allowed asked(const Asked& call) override { return {call.units}; }
    Due booked(const Booked&, Steps waiting) override { return {waiting}; }
    Due look(double, Steps) override {
        return {3, std::numeric_limits<double>::infinity(), true};
    }
};

// Long ten and five at 100, and the close is at 90.
Machine two_longs(Money& money) {
    Machine m({1, 1}, order_words::lot_rank, &money);
    m.jump(100);
    m.start();
    m.order({"L", "L"}, Side::Buy, 10);
    m.order({"M", "M"}, Side::Buy, 5);
    CHECK(m.jump(100).size() == 2 && m.held() == 15);
    CHECK(m.point(90).empty());
    return m;
}

// The exit covers the lot of ten with a sell stop at 95. The buy stop at 85 is
// in the same group. At 90 both are reached, and buys trade first.
void send_long_pair(Machine& m) {
    m.exit(exit_call, {"L"}, QuantityIntent::all(), {{Price::Stop, 95}});
    m.order(entry_call, Side::Buy, 4, {Price::Stop, 85});
    CHECK(m.lots().front().exits.at(0).work.at(0).steps == 10);
}

// The last fill of the round is the exit with the seven units that are left.
void check_exit(const Fill& fill, Side side) {
    CHECK(fill.terms.key == "X" && fill.side == side && !fill.refused);
    CHECK(fill.steps == 7 && fill.price == 90 && !fill.opened);
}

// The buy of four takes the exit to zero. Then three units are sold, by a
// margin call or by a market order of the script. They come from the lot of
// ten, so the exit is made anew with 10 - 3 = 7.
void cut_after_the_buy(Money& money, bool call) {
    auto m = two_longs(money);
    if (call) m.look(90);
    m.start();
    if (!call) m.order({"J", "J"}, Side::Sell, 3);
    send_long_pair(m);

    const auto fills = m.after_close();
    CHECK(fills.size() == 3);
    CHECK(fills[0].terms.key == "E" && fills[0].opened == 4);
    CHECK(fills[1].margin == call && fills[1].side == Side::Sell && fills[1].steps == 3);
    check_exit(fills[2], Side::Sell);
    CHECK(m.held() == 15 + 4 - 3 - 7);
}

// Buys trade first, so the exit of an open short would trade before the group
// can take it away. This short opens in the round itself. Its exit, a buy stop
// at 85, is due at once at 90 and waits for its turn while the sell stop at 95
// trades and takes it to zero. The bid takes its turn last and buys three.
void short_opened_in_the_round(bool fifo, bool bid) {
    Account account({1, 1}, rich(fifo));
    Machine m({1, 1}, order_words::lot_rank, &account);
    m.jump(90);
    m.start();
    m.order({"S", "S"}, Side::Sell, 10);
    m.exit(exit_call, {"S"}, QuantityIntent::all(), {{Price::Stop, 85}});
    m.order(entry_call, Side::Sell, 4, {Price::Stop, 95});
    if (bid) m.order({"B", "B"}, Side::Buy, 3, {Price::Limit, 95});

    const auto fills = m.after_close();
    CHECK(fills.size() == (bid ? 4u : 2u));
    CHECK(fills[0].terms.key == "S" && fills[0].opened == 10);
    CHECK(fills[1].terms.key == "E" && fills[1].opened == 4);
    if (bid) {
        CHECK(fills[2].terms.key == "B" && fills[2].steps == 3);
        check_exit(fills[3], Side::Buy);
    }
    CHECK(m.held() == (bid ? -10 - 4 + 3 + 7 : -10 - 4));
    CHECK(m.jump(90).empty()); // without new units it doesn't trade later either
}

// Nothing cuts the lot after the buy. The exit stays at zero.
void no_new_units(bool fifo) {
    Account account({1, 1}, rich(fifo));
    auto m = two_longs(account);
    m.start();
    send_long_pair(m);
    const auto fills = m.after_close();
    CHECK(fills.size() == 1 && fills[0].terms.key == "E" && fills[0].opened == 4);
    CHECK(m.held() == 15 + 4 && m.jump(90).empty());
}
} // namespace

int main() {
    const auto order_cut = [](bool fifo) {
        Account account({1, 1}, rich(fifo));
        cut_after_the_buy(account, false);
    };
    const struct { const char* name; void (*run)(bool); } cases[] = {
        {"long, cut by a market order", order_cut},
        {"short, cut by a limit", [](bool fifo) { short_opened_in_the_round(fifo, true); }},
        {"long, no cut", no_new_units},
        {"short, no cut", [](bool fifo) { short_opened_in_the_round(fifo, false); }},
    };
    bool good = true;
    const auto check = [&](const std::string& name, auto run) {
        try {
            run();
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
            good = false;
        }
    };
    for (const auto& test : cases)
        for (const bool fifo : {true, false})
            check(test.name + std::string(fifo ? ", FIFO" : ", ANY"), [&] { test.run(fifo); });
    // Under ANY the call's own exit on a lot brings no look at that lot.
    check("long, cut by a margin call, FIFO", [] {
        OneCall money;
        cut_after_the_buy(money, true);
    });
    return good ? 0 : 1;
}
