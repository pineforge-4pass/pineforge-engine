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

Machine holding_b() {
    Machine m({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    m.start();
    m.order({"B", "B"}, Side::Buy, 2);
    expect("NOT COMPARED: opening fills for B", m.jump(100).size(), 1u);
    m.start();
    return m;
}

void close_b_and_add(Machine& m, const char* id) {
    const auto b = m.lots().at(0).number;
    const auto y = m.lots().at(1).exits.at(0).number;
    const auto fills = m.point(110);
    expect("NOT COMPARED: fills at B's limit", fills.size(), 1u);
    expect("NOT COMPARED: closing exit", fills[0].terms.key, "X");
    expect("NOT COMPARED: owner of X", fills[0].owner, b);
    expect("NOT COMPARED: lots closed", fills[0].taken.size(), 1u);
    expect("NOT COMPARED: lot closed by X", fills[0].taken[0].lot, b);
    expect("NOT COMPARED: units taken from B", fills[0].taken[0].steps, 2);
    m.start();
    m.order({"P", id}, Side::Buy, 4);
    expect("NOT COMPARED: opening fills for P", m.jump(110).size(), 1u);
    expect("NOT COMPARED: open lots Y and P", m.lots().size(), 2u);
    // Rule 9: exits on other lots stay. Y keeps the very same child.
    expect("children on Y", m.lots()[0].exits.size(), 1u);
    expect("Y's exit ticket", m.lots()[0].exits[0].number, y);
    expect("working units on Y", m.lots()[0].exits[0].work.at(0).steps, 3);
}

void named_closes() {
    auto m = holding_b();
    m.order({"Y", "B"}, Side::Buy, 3);
    expect("NOT COMPARED: opening fills for Y", m.jump(105).size(), 1u);
    m.start();
    m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, 130}});
    // B and Y share an entry id. Their limits are 110 and 115.
    m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {{Price::Limit, 10, true}});
    close_b_and_add(m, "B");
    // Rule 9: the named call ends at the whole close and ends its unnamed twin.
    expect("children on P after the named close", m.lots()[1].exits.size(), 0u);
}

void zero_units() {
    auto m = holding_b();
    const Group pair{Group::Reduce, "pair"};
    m.exit({"X", "X", 0, 0, From::NextPoint, pair}, {},
           QuantityIntent::all(), {{Price::Limit, 130}});
    m.order({"Y", "Y", 0, 0, From::NextPoint, pair}, Side::Buy, 3, {Price::Stop, 105});
    expect("NOT COMPARED: opening fills for Y", m.point(105).size(), 1u);
    expect("NOT COMPARED: unnamed X on B", m.lots()[0].exits.at(0).work.at(0).steps, 0);
    m.start();
    m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {{Price::Limit, 110}});
    close_b_and_add(m, "B");
    // Rule 9: the unnamed twin loses future cover even at zero units.
    expect("children on P after the reduction", m.lots()[1].exits.size(), 0u);
}

void unnamed_closes() {
    auto m = holding_b();
    m.order({"Y", "Y"}, Side::Buy, 3);
    expect("NOT COMPARED: opening fills for Y", m.jump(105).size(), 1u);
    m.start();
    m.exit({"X", "X"}, {"B"}, QuantityIntent::all(), {{Price::Limit, 120}});
    m.exit({"X", "X"}, {}, QuantityIntent::all(), {{Price::Limit, 110}});
    m.exit({"X", "X"}, {"Y"}, QuantityIntent::all(), {{Price::Limit, 130}});
    const auto named = m.lots()[1].exits.at(0).cover;
    close_b_and_add(m, "Y");
    // Rule 9: only a named close ends its twin. Both calls still cover Y.
    const auto& children = m.lots()[1].exits;
    expect("children on P after the unnamed close", children.size(), 2u);
    expect("P's named call", children[0].cover, named);
    expect("P's units under the named call", children[0].made, 4);
}
} // namespace

int main() {
    try {
        named_closes();
        zero_units();
        unnamed_closes();
    } catch (const std::exception& e) {
        std::cerr << "failed: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
