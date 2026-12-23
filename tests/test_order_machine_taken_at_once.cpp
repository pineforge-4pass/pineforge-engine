// SPDX-License-Identifier: Apache-2.0
// An order that is taken at once opens a lot, and a close that waits for lots covers it
// there and then. No round of the queue is on at that moment: the close stands on the lot
// and has its turn at the next price.
#include <pineforge/order_machine.hpp>

#include <iostream>
#include <utility>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

struct Desk final : Machine {
    using Machine::Machine;
    using Machine::trade_at_once;
};
} // namespace

int main() {
    Desk desk({1, 1});
    desk.jump(100);
    desk.start();
    // The close is accepted because this buy can still open a lot. It waits far below the price.
    desk.place(desk.quote({"low", "low"}, Side::Buy, 1, {Price::Limit, 90}));
    desk.protect({{"out", "out", From::ThisPoint}, {}, QuantityIntent::all(), {{Price::Market}}});
    if (desk.cover().size() != 1 || !desk.cover().front().waiting) {
        std::cerr << "NOT COMPARED: expected one close that waits for lots, got " << desk.cover().size() << '\n';
        return 1;
    }
    Order order;
    order.terms = {"now", "now"};
    order.steps = 2;
    const auto taken = desk.trade_at_once(std::move(order), 100);
    if (taken.size() != 1 || taken[0].refused || taken[0].opened != 2 || desk.held() != 2
        || desk.exit_count() != 1) {
        std::cerr << "FAIL: expected 2 bought at once and covered by one close; got " << taken.size()
                  << " fills, " << desk.held() << " held, " << desk.exit_count() << " closes\n";
        return 1;
    }
    const auto fills = desk.jump(101);
    if (fills.size() != 1 || fills[0].terms.key != "out" || fills[0].side != Side::Sell
        || fills[0].steps != 2 || fills[0].price != 101 || desk.held() != 0) {
        std::cerr << "FAIL: expected the close to sell 2 at 101; got " << fills.size() << " fills, "
                  << desk.held() << " held\n";
        return 1;
    }
    return 0;
}
