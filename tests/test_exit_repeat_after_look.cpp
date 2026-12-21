#include <orders/call.hpp>

#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

template<class T, class U>
void expect(const char* what, T actual, U expected) {
    if (actual != expected) {
        std::cerr << what << ": expected " << expected << ", got " << actual << '\n';
        throw std::runtime_error(what);
    }
}

void repeat_after_look() {
    pine::orders::Desk desk({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    const Group group{Group::Reduce, "pair"};
    const auto call_x = [&] {
        desk.exit({"X", "X", 0, 0, From::NextPoint, group}, {"L"}, QuantityIntent::units(6),
                  {{Price::Limit, 120, false, 0, 7}});
    };
    desk.start_calculation(100);
    desk.order({"L", "L"}, Side::Buy, 10);
    // Rule 4: start with ten units on L.
    expect("NOT COMPARED: opening fills", desk.jump(100).size(), 1u);
    desk.start();
    desk.exit({"reserve", "reserve"}, {"L"}, QuantityIntent::units(6), {{Price::Stop, 90}});
    call_x();
    const auto original = desk.lots().at(0).exits.at(1).work.at(0);
    // Rule 10: the earlier reservation leaves four for X.
    expect("NOT COMPARED: original X", original.steps, 4);

    desk.order({"B", "B", 0, 0, From::NextPoint, group}, Side::Buy, 3, {Price::Stop, 105});
    // Rule 14: an opposite fill zeros X without releasing its claim.
    expect("NOT COMPARED: B fills", desk.point(105).size(), 1u);
    // Rule 11c: the group took all of X's units; the four-unit terms stay on record.
    expect("NOT COMPARED: zeroed X", desk.lots().at(0).exits.at(1).work.at(0).steps, 0);
    desk.start();
    desk.cancel("reserve");
    const auto remade = desk.lots().at(0).exits.at(0).work.at(0);
    // Rule 10: cancelling the earlier claim makes the lot look and grant X six.
    expect("NOT COMPARED: remade X", remade.steps, 6);
    // Rule 11c: the new order stands beside the old record, at the back.
    expect("NOT COMPARED: X moved back", remade.place > original.place, true);

    desk.exit({"cut", "cut", 0, 0, From::NextPoint, group}, {"B"}, QuantityIntent::units(1),
              {{Price::Limit, 110}});
    // Rule 15: take one from B; a group sale from B is no look at L.
    expect("NOT COMPARED: cut fills", desk.point(110).size(), 1u);
    desk.start();
    // Rule 14: the group sale leaves X five standing.
    expect("NOT COMPARED: reduced X", desk.lots().at(0).exits.at(0).work.at(0).steps, 5);
    desk.order({"Y", "Y"}, Side::Sell, 1, {Price::Limit, 120});
    call_x();
    const auto fills = desk.point(120);
    expect("fills at 120", fills.size(), 2u);
    // Rule 11c: no look at L since the remake, so the record still holds the
    // four-unit terms, and a call for six is not what stands on record.
    // Rule 11a: X's standing order has other units (five), so a new order
    // goes to the back, behind Y at the same price: Y fills first.
    expect("first fill", fills[0].terms.key, "Y");
    expect("second fill", fills[1].terms.key, "X");
    // Rule 11a: the new order carries the called six units.
    expect("X units", fills[1].steps, 6);
}
} // namespace

int main() {
    try {
        repeat_after_look();
    } catch (const std::exception& e) {
        std::cerr << "failed: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
