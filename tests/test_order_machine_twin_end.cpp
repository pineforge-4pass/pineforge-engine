#include <orders/call.hpp>

#include <cstddef>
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
    const auto check = [&](auto interrupt) {
        Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
        auto m = holding_b(side, &account);
        m.order({"Y", "Y"}, side, 3);
        expect("NOT COMPARED: second opening", m.jump(100 + 5*d).size(), 1u);
        m.start();
        m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {{Price::Limit, 20, true}});
        interrupt(m);
        m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, 10, true}});
        close_b_and_add(m, "P", 100 + 10*d);
        expect("fresh limit inherited the old name", m.lots()[1].exits.size(), 1u);
    };
    check([](Machine& m) { m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {}); });
    check([](Machine& m) {
        m.exit({"X", "X"}, {"B"}, QuantityIntent::units(0), {{Price::Limit, 20, true}});
    });
    check([](Machine& m) { m.close({"sleep", "sleep"}, {"B"}, QuantityIntent::units(0)); });
}

void unnamed_closes(Side side, bool fifo, Price::Kind leg) {
    const double d = side == Side::Buy ? 1 : -1;
    Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
    auto m = holding_b(side, &account);
    m.order({"Y", "Y"}, side, 3);
    expect("NOT COMPARED: opening fills for Y", m.jump(100 + 5*d).size(), 1u);
    m.start();
    m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {{Price::Limit, 100 + 20*d}});
    m.exit({"X", "X"}, {}, QuantityIntent::all(),
           {{Price::Limit, 100 + 10*d}, {Price::Stop, 100 - 10*d}});
    m.exit({"X", "X"}, {"Y"}, QuantityIntent::all(), {{Price::Limit, 100 + 30*d}});
    const auto named = m.lots()[1].exits.at(0).cover;
    close_b_and_add(m, "Y", leg == Price::Limit ? 100 + 10*d : 100 - 10*d);
    // expectation corrected: 2 -> 1, because the moved limit still names B:
    // three calls less B and its unnamed twin leaves Y. The stop first got
    // units unnamed, so only B ends when the stop trades (rules 9, 11a).
    const auto& children = m.lots()[1].exits;
    expect("children on P after the bracket", children.size(), leg == Price::Limit ? 1u : 2u);
    expect("P's named call", children[0].cover, named);
    expect("P's units under the named call", children[0].made, 4);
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
            unnamed_closes(side, fifo, Price::Limit);
            unnamed_closes(side, fifo, Price::Stop);
        }
    } catch (const std::exception& e) {
        std::cerr << "failed: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
