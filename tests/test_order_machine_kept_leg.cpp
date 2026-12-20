#include <orders/call.hpp>

#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

// A Reduce group cut leaves an exit's stop below its reservation. A later
// call of the same exit with fewer legs keeps that stop's level and steps;
// its leg must then index the new, shorter list of legs.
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

const Exit& exit_of(const Machine& m, const std::string& key) {
    for (const auto& x : m.lots().at(0).exits)
        if (x.terms.key == key) return x;
    throw std::runtime_error("no exit " + key);
}

void fewer_legs_after_cut(Side side, bool fifo) {
    const double d = side == Side::Buy ? 1 : -1;
    Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
    Machine m({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; }, &account);
    m.start_calculation(100);
    m.order({"L", "L"}, side, 9);
    expect("opening fills for L", m.jump(100).size(), 1u);
    m.start();
    const Group g{Group::Reduce, "g"};
    const double near_stop = 100 - 4*d, far_stop = 100 - 8*d;
    m.exit({"A", "A", 0, 0, From::NextPoint, g}, {}, QuantityIntent::units(2), {{Price::Stop, near_stop}});
    m.exit({"B", "B", 0, 0, From::NextPoint, g}, {}, QuantityIntent::all(),
           {{Price::Limit, 100 + 20*d}, {Price::Stop, far_stop}});
    expect("B's prices", exit_of(m, "B").work.size(), 2u);
    expect("B's stop is its second leg", exit_of(m, "B").work.at(1).leg, 1u);
    expect("B's stop before the cut", exit_of(m, "B").work.at(1).steps, 7);

    // A trades two of nine; the group cuts B's prices by the same two.
    const auto fills = m.point(near_stop);
    expect("fills at A's stop", fills.size(), 1u);
    expect("A's units", fills.at(0).steps, 2);
    expect("B's stop after the cut", exit_of(m, "B").work.at(1).steps, 5);

    // The same exit again with only its stop: the cut steps stay.
    m.start();
    m.exit({"B", "B", 0, 0, From::NextPoint, g}, {}, QuantityIntent::all(), {{Price::Stop, far_stop}});
    const auto& b = exit_of(m, "B");
    expect("B's legs after the call", b.legs.size(), 1u);
    expect("B's prices after the call", b.work.size(), 1u);
    expect("B's stop level", b.work.at(0).level.value_or(0), far_stop);
    expect("B's stop keeps the cut steps", b.work.at(0).steps, 5);

    const auto last = m.point(far_stop);
    expect("fills at B's stop", last.size(), 1u);
    expect("B fills", last.at(0).terms.key, std::string("B"));
    expect("B's fill price", last.at(0).price, far_stop);
    expect("B's units", last.at(0).steps, 5);
    expect("B's filled leg", last.at(0).leg, 0u);
    expect("position after both stops", m.held(), static_cast<Steps>(2*d));
}
} // namespace

int main() {
    try {
        for (auto side : {Side::Buy, Side::Sell}) for (bool fifo : {true, false})
            fewer_legs_after_cut(side, fifo);
    } catch (const std::exception& e) {
        std::cerr << "failed: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
