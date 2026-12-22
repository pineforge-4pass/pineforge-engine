#include <orders/call.hpp>

#include <cstddef>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pineforge::QuantityIntent;

template<class T, class U>
void expect(const char* what, T actual, U expected) {
    if (actual != expected) {
        std::cerr << what << ": expected " << expected << ", got " << actual << '\n';
        throw std::runtime_error(what);
    }
}

Machine holding_b(Side side, Money* money) {
    Machine m({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; }, money);
    m.start_calculation(100);
    m.order({"B", "B"}, side, 2);
    expect("NOT COMPARED: opening fills for B", m.jump(100).size(), 1u);
    m.start();
    return m;
}

void close_b_and_add(Machine& m, const char* id, double price) {
    const auto side = m.held() > 0 ? Side::Buy : Side::Sell;
    const auto b = m.lots().at(0).number;
    const auto y = m.lots().at(1).exits.at(0).number;
    m.restore(m.snapshot());
    const auto fills = m.point(price);
    expect("NOT COMPARED: fills at B's price", fills.size(), 1u);
    expect("NOT COMPARED: closing exit", fills[0].terms.key, "X");
    expect("NOT COMPARED: owner of X", fills[0].owner, b);
    expect("NOT COMPARED: lots closed", fills[0].taken.size(), 1u);
    expect("NOT COMPARED: lot closed by X", fills[0].taken[0].lot, b);
    expect("NOT COMPARED: units taken from B", fills[0].taken[0].steps, 2);
    m.start();
    m.order({"P", id}, side, 4);
    expect("NOT COMPARED: opening fills for P", m.jump(price).size(), 1u);
    expect("NOT COMPARED: open lots Y and P", m.lots().size(), 2u);
    // Rule 9: exits on other lots stay. Y keeps the very same child.
    expect("children on Y", m.lots()[0].exits.size(), 1u);
    expect("Y's exit ticket", m.lots()[0].exits[0].number, y);
    expect("working units on Y", m.lots()[0].exits[0].work.at(0).steps, 3);
}

void named_closes(Side side, bool fifo, const char* other) {
    const double d = side == Side::Buy ? 1 : -1;
    Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
    auto m = holding_b(side, &account);
    m.order({"Y", other}, side, 3);
    expect("NOT COMPARED: opening fills for Y", m.jump(100 + 5*d).size(), 1u);
    m.start();
    m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, 100 + 30*d}});
    const auto general = m.lots()[0].exits.at(0).cover;
    // Each lot named B gets a limit ten ticks from its own opening.
    m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {{Price::Limit, 10, true}});
    close_b_and_add(m, "B", 100 + 10*d);
    // expectation corrected: 0 -> 1, because the limit began unnamed.
    // Of two calls only the one naming B ends (rules 9, 11a).
    expect("children on P after moving the unnamed limit", m.lots()[1].exits.size(), 1u);
    expect("P's unnamed call", m.lots()[1].exits[0].cover, general);
}

// Rule 9: a named leg only ends its unnamed twin on the last lot of that name.
void another_b_remains(Side side, bool fifo) {
    const double d = side == Side::Buy ? 1 : -1;
    Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
    auto m = holding_b(side, &account);
    m.order({"Y", "B"}, side, 3);
    expect("NOT COMPARED: second B", m.jump(100 + 5*d).size(), 1u);
    m.start();
    m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {{Price::Limit, 20, true}});
    m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, 30, true}});
    const auto general = m.lots()[0].exits.at(0).cover;
    m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {{Price::Limit, 10, true}});
    close_b_and_add(m, "B", 100 + 10*d);
    expect("only the named instruction ended", m.lots()[1].exits.size(), 1u);
    expect("another B kept the general instruction", m.lots()[1].exits[0].cover, general);
}

void zero_units(Side side, bool fifo, const Group& next) {
    const double d = side == Side::Buy ? 1 : -1;
    Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
    auto m = holding_b(side, &account);
    const Group pair{Group::Reduce, "pair"};
    m.exit({"X", "X", 0, 0, From::NextPoint, pair}, {},
           QuantityIntent::all(), {{Price::Limit, 100 + 30*d}});
    m.order({"Y", "Y", 0, 0, From::NextPoint, pair}, side, 3, {Price::Stop, 100 + 5*d});
    expect("NOT COMPARED: opening fills for Y", m.point(100 + 5*d).size(), 1u);
    expect("NOT COMPARED: unnamed X on B", m.lots()[0].exits.at(0).work.at(0).steps, 0);
    m.start();
    // Keep Y outside the reduction so only B's original name decides P's cover.
    m.exit({"X", "X"}, {"Y"}, QuantityIntent::all(), {{Price::Limit, 100 + 30*d}});
    m.exit({"X", "X", 0, 0, From::NextPoint, next}, {"B"},
           QuantityIntent::all(), {{Price::Limit, 100 + 10*d}});
    close_b_and_add(m, "B", 100 + 10*d);
    // A group change gives the new order B's name. A cut alone does not.
    expect("children on P after the reduction", m.lots()[1].exits.size(), next == pair ? 1u : 0u);
}

// A price made without a level or grant, or put to sleep, loses its name.
void fresh_price(Side side, bool fifo) {
    const double d = side == Side::Buy ? 1 : -1;
    const auto check = [&](unsigned later, auto interrupt) {
        Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
        auto m = holding_b(side, &account);
        m.order({"Y", "Y"}, side, 3);
        expect("NOT COMPARED: second opening", m.jump(100 + 5*d).size(), 1u);
        m.start();
        m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {{Price::Limit, 20, true}});
        interrupt(m);
        m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, 10, true}});
        close_b_and_add(m, "P", 100 + 10*d);
        expect("children on P after the limit of B", m.lots()[1].exits.size(), later);
    };
    // Nothing between the calls: the limit only moves and stays B's, so both
    // calls end (docs/order-machine.md, "What an exit covers").
    check(0, [](Machine&) {});
    check(1, [](Machine& m) { m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {}); });
    check(1, [](Machine& m) {
        m.exit({"X", "X"}, {"B"}, QuantityIntent::units(0), {{Price::Limit, 20, true}});
    });
    check(1, [](Machine& m) { m.close({"sleep", "sleep"}, {"B"}, QuantityIntent::units(0)); });
}

// docs/order-machine.md, "What an exit covers": a later call with the same kind
// of price (a limit, or a stop and trail) only moves it. The trail of the second
// call moves the stop of the first, so the first decides whether both end.
void trail_moves_stop(Side side, bool fifo, bool named) {
    const double d = side == Side::Buy ? 1 : -1;
    Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
    auto m = holding_b(side, &account);
    m.order({"Y", "Y"}, side, 3);
    expect("NOT COMPARED: opening fills for Y", m.jump(100 + 5*d).size(), 1u);
    m.start();
    const Scope first{named ? "B" : ""}, second{named ? "" : "B"};
    m.exit({"X", "X"}, first, QuantityIntent::all(), {{Price::Stop, 100 - 10*d}});
    // The trail starts at the present price, 100 + 5d. Its stop is five ticks behind, at 100.
    m.exit({"X", "X"}, second, QuantityIntent::all(), {{Price::Trail, 100 + 5*d, false, 5}});
    m.exit({"X", "X"}, {"Y"}, QuantityIntent::all(), {{Price::Limit, 100 + 30*d}});
    close_b_and_add(m, "P", 100);
    expect("children on P after the trail", m.lots()[1].exits.size(), named ? 0u : 1u);
}

// docs/order-machine.md, "Cancels": from each lot a cancel by id takes one exit
// of that id, the first in the lot's list. A second cancel takes the next.
void cancels_take_turns(Side side, bool fifo, bool again) {
    const double d = side == Side::Buy ? 1 : -1;
    Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
    auto m = holding_b(side, &account);
    m.order({"Y", "Y"}, side, 3);
    const auto both = [&] {
        m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, 100 + 20*d}});
        m.exit({"X", "X"}, {"Y"}, QuantityIntent::all(), {{Price::Limit, 100 + 10*d}});
    };
    // Y opens with an exit from each call, the named one first.
    both();
    expect("NOT COMPARED: opening fills for Y", m.jump(100 + 5*d).size(), 1u);
    m.start();
    // On an open lot both calls move the first exit. The second stays.
    both();
    expect("NOT COMPARED: exits on B", m.lots()[0].exits.size(), 1u);
    expect("NOT COMPARED: exits on Y", m.lots()[1].exits.size(), 2u);
    const auto next = m.lots()[1].exits[1].number;
    m.cancel("X");
    expect("calls after the cancel", m.cover().size(), 0u);
    expect("exits on B after the cancel", m.lots()[0].exits.size(), 0u);
    expect("exits on Y after the cancel", m.lots()[1].exits.size(), 1u);
    expect("Y's second exit", m.lots()[1].exits[0].number, next);
    if (again) m.cancel("X");
    expect("exits on Y at the end", m.lots()[1].exits.size(), again ? 0u : 1u);
    expect("fills at the first exit's price", m.point(100 + 10*d).size(), 0u);
    const auto fills = m.point(100 + 20*d);
    expect("fills at the second exit's price", fills.size(), again ? 0u : 1u);
    if (!again) expect("units of the second exit", fills[0].steps, 3);
}

// docs/order-machine.md, "What an exit covers": a price belongs to the call that
// first made it. B's call makes one of the two prices, the unnamed call the other.
void unnamed_closes(Side side, bool fifo, Price::Kind made, Price::Kind leg) {
    const double d = side == Side::Buy ? 1 : -1;
    Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
    auto m = holding_b(side, &account);
    m.order({"Y", "Y"}, side, 3);
    expect("NOT COMPARED: opening fills for Y", m.jump(100 + 5*d).size(), 1u);
    m.start();
    m.exit({"X", "X"}, {"B"}, QuantityIntent::all(),
           {{made, made == Price::Limit ? 100 + 20*d : 100 - 20*d}});
    m.exit({"X", "X"}, {}, QuantityIntent::all(),
           {{Price::Limit, 100 + 10*d}, {Price::Stop, 100 - 10*d}});
    m.exit({"X", "X"}, {"Y"}, QuantityIntent::all(), {{Price::Limit, 100 + 30*d}});
    const auto named = m.lots()[1].exits.at(0).cover;
    close_b_and_add(m, "Y", leg == Price::Limit ? 100 + 10*d : 100 - 10*d);
    // expectation corrected: 2 -> 1, because the moved limit still names B:
    // three calls less B and its unnamed twin leaves Y. The stop first got
    // units unnamed, so only B ends when the stop trades (rules 9, 11a).
    // When B's call makes the stop, it is the other way round.
    const auto& children = m.lots()[1].exits;
    expect("children on P after the bracket", children.size(), leg == made ? 1u : 2u);
    expect("P's named call", children[0].cover, named);
    expect("P's units under the named call", children[0].made, 4);
}

// docs/order-machine.md, "What an exit covers": B's price fills after a close has
// taken B in the same round. No lot of that name is left, so the unnamed call ends.
void own_lot_gone(Side side, bool fifo) {
    const double d = side == Side::Buy ? 1 : -1;
    Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
    auto m = holding_b(side, &account);
    m.order({"Y", "Y"}, side, 3);
    m.order({"Z", "Z"}, side, 5);
    expect("NOT COMPARED: opening fills for Y and Z", m.jump(100 + 5*d).size(), 2u);
    m.start();
    m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, 100 + 30*d}});
    m.close({"end", "end"}, {"B"}, QuantityIntent::all());
    // The next price is there already.
    m.exit({"X", "X"}, {"B"}, QuantityIntent::units(1), {{Price::Stop, 100 + 10*d}});
    const auto z = m.lots().at(2).exits.at(0).number;
    const auto fills = m.jump(100 + 5*d);
    expect("NOT COMPARED: fills of the close and of X", fills.size(), 2u);
    expect("NOT COMPARED: first fill", fills[0].terms.key, "end");
    expect("NOT COMPARED: units of the close", fills[0].steps, 2);
    expect("NOT COMPARED: second fill", fills[1].terms.key, "X");
    expect("NOT COMPARED: units of X", fills[1].steps, 1);
    expect("NOT COMPARED: open lots Y and Z", m.lots().size(), 2u);
    expect("NOT COMPARED: units left on Y", std::abs(m.lots()[0].steps), 2);
    m.start();
    m.order({"P", "P"}, side, 4);
    expect("NOT COMPARED: opening fills for P", m.jump(100 + 5*d).size(), 1u);
    expect("children on P after B had gone", m.lots().at(2).exits.size(), 0u);
    // X has traded on Y and leaves it. On Z it stays.
    expect("children on Y", m.lots()[0].exits.size(), 0u);
    expect("children on Z", m.lots()[1].exits.size(), 1u);
    expect("Z's exit", m.lots()[1].exits[0].number, z);
}

// The same with the later lot in the same round. The shape is recorded on
// TradingView; sizes and prices are our own. C closes, X from C takes its units
// from B, and the entry opens a lot that the unnamed X must not cover any more.
void lot_opened_in_the_round(bool fifo) {
    Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
    Machine m({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; }, &account);
    m.start_calculation(100);
    m.order({"C", "C"}, Side::Sell, 6);
    m.order({"B", "B"}, Side::Sell, 5);
    expect("NOT COMPARED: opening fills for C and B", m.jump(100).size(), 2u);
    m.start();
    // Each price is reached at the next open already.
    m.order({"more", "B"}, Side::Sell, 2, {Price::Stop, 104});
    m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, 103}});
    m.close({"end", "end"}, {"C"}, QuantityIntent::all());
    m.exit({"X", "X"}, {"C"}, QuantityIntent::fraction(1, 2), {{Price::Stop, 96}});
    const auto fills = m.jump(100);
    expect("fills of the round", fills.size(), 3u);
    expect("units of the close", fills[0].steps, 6);
    expect("units of X from C", fills[1].steps, 3);
    expect("units of the entry", fills[2].steps, 2);
    expect("units held", m.held(), -4);
    expect("lots open", m.lots().size(), 2u);
    for (const auto& lot : m.lots()) expect("exits on the lots of B", lot.exits.size(), 0u);
}
} // namespace

int main() {
    try {
        for (auto side : {Side::Buy, Side::Sell}) for (bool fifo : {true, false}) {
            named_closes(side, fifo, "B");
            named_closes(side, fifo, "Y");
            another_b_remains(side, fifo);
            zero_units(side, fifo, {});
            zero_units(side, fifo, {Group::Reduce, "pair"});
            fresh_price(side, fifo);
            for (auto made : {Price::Limit, Price::Stop})
                for (auto leg : {Price::Limit, Price::Stop}) unnamed_closes(side, fifo, made, leg);
            for (bool named : {true, false}) trail_moves_stop(side, fifo, named);
            for (bool again : {false, true}) cancels_take_turns(side, fifo, again);
            own_lot_gone(side, fifo);
        }
        for (bool fifo : {true, false}) lot_opened_in_the_round(fifo);
    } catch (const std::exception& e) {
        std::cerr << "failed: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
