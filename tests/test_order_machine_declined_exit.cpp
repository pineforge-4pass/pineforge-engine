#include <pineforge/order_machine.hpp>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

static int declined_limit() {
    using namespace pineforge::order_machine;
    Machine book({1, 1});
    book.jump(100);
    book.start();
    book.place(book.quote({"open", "lot"}, Side::Buy, 1, {}));
    if (book.jump(100).size() != 1 || book.lots().size() != 1 || book.held() != 1) {
        std::cerr << "Expected one open lot before placing the exit\n";
        return 1;
    }

    book.start();
    book.protect({{"target", "lot"}, {"lot"}, pineforge::QuantityIntent::all(),
                  {{Price::Limit, 105}}});

    int offers = 0;
    const auto decline = [&](const Order&, double, double, const Machine::Preferred&,
                             const Machine::Take&, std::size_t pending) {
        if (++offers > 1 || pending != 0) {
            std::cerr << "Expected one limit offer with no pending peers\n";
            std::exit(EXIT_FAILURE);
        }
    };
    const auto declined = book.jump(105, decline);
    if (offers != 1 || !declined.empty() || book.held() != 1 || book.lots().size() != 1
        || book.lots().front().exits.size() != 1 || book.lots().front().exits.front().asleep) {
        std::cerr << "Declining the reached exit must leave it working on the lot\n";
        return 1;
    }

    // The same price at a new point must offer the exit to the default taker.
    const auto next = book.jump(105);
    if (next.size() != 1 || next.front().terms.key != "target" || book.held() != 0) {
        std::cerr << "Expected the declined exit to fill at the next eligible point\n";
        return 1;
    }
    return 0;
}

static int declined_stop_with_peer() {
    using namespace pineforge::order_machine;
    Machine book({1, 1});
    book.jump(100);
    book.start();
    book.place(book.quote({"open", "lot"}, Side::Buy, 2, {}));
    if (book.jump(100).size() != 1 || book.lots().size() != 1 || book.held() != 2) {
        std::cerr << "Expected one two-unit lot for the paired stops\n";
        return 1;
    }

    book.start();
    for (const char* key : {"defer", "peer"})
        book.protect({{key, "lot"}, {"lot"}, pineforge::QuantityIntent::units(1),
                      {{Price::Stop, 95}}});

    // Both stops are collected together. Spending the peer's unit leaves
    // the declined stop's price and one-unit reservation unchanged.
    int declined_offers = 0;
    const auto receive = [&](const Order& order, double raw, double price,
                             const Machine::Preferred& first, const Machine::Take& take, std::size_t pending) {
        if (order.terms.key == "peer") {
            if (declined_offers != 1 || pending != 0) {
                std::cerr << "Expected the first stop to be declined before its peer fills\n";
                std::exit(EXIT_FAILURE);
            }
            Machine::as_placed(order, raw, price, first, take, pending);
            return;
        }
        if (++declined_offers > 1 || pending != 1) {
            std::cerr << "Declined stop offered again at the peer's point\n";
            std::exit(EXIT_FAILURE);
        }
    };
    const auto fills = book.jump(95, receive);
    if (declined_offers != 1 || fills.size() != 1 || fills.front().terms.key != "peer"
        || book.held() != 1) {
        std::cerr << "Expected only the peer to fill at the first point\n";
        return 1;
    }
    const auto next = book.jump(95);
    if (next.size() != 1 || next.front().terms.key != "defer" || book.held() != 0) {
        std::cerr << "Expected the declined stop to fill at the next point\n";
        return 1;
    }
    return 0;
}

// An order that is offered and not taken is gone. "The name finds the group while it has a
// member." (docs/order-machine.md, rule 14.) So with the only member the name goes too, and
// with one of two it stays.
static int declined_order() {
    using namespace pineforge::order_machine;
    const Group pair{Group::Cancel, "pair"};
    int offers = 0;
    const auto decline = [&](const Order&, double, double, const Machine::Preferred&,
                             const Machine::Take&, std::size_t) { ++offers; };
    for (const auto side : {Side::Buy, Side::Sell}) {
        const double far = side == Side::Buy ? 50 : 150;
        for (const auto& price : {Price{}, Price{Price::Limit, 100}, Price{Price::Stop, 100}}) {
            for (const bool partner : {false, true}) {
                Machine book({1, 1});
                book.jump(100);
                book.start();
                book.place(book.quote({"offered", "offered", From::NextPoint, pair}, side, 1, price));
                if (partner)
                    book.place(book.quote({"waits", "waits", From::NextPoint, pair}, side, 1, {Price::Limit, far}));
                offers = 0;
                const auto fills = book.jump(100, decline);
                if (offers != 1 || !fills.empty() || book.orders().size() != std::size_t(partner)) {
                    std::cerr << "NOT COMPARED: expected one offer and " << (partner ? "the partner" : "nobody")
                              << " left, got " << offers << " offers and " << book.orders().size() << " orders\n";
                    return 1;
                }
                if (book.state().groups.empty() == partner) {
                    std::cerr << "Behind a declined order the name of its group is "
                              << (partner ? "gone, but the partner waits\n" : "still in use without a member\n");
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int peers_of_a_requeued_fill() {
    using namespace pineforge::order_machine;
    Machine book({1, 1});
    book.start();
    const Group pair{Group::Reduce, "pair"};
    const Price stop{Price::Stop, 100};
    book.place(book.quote({"A", "A", From::NextPoint, pair}, Side::Buy, 1, stop));
    book.place(book.quote({"B", "B"}, Side::Buy, 1, stop));
    book.place(book.quote({"D", "D", From::NextPoint, pair}, Side::Sell, 1, stop));
    book.place(book.quote({"Q", "Q", From::NextPoint, pair}, Side::Buy, 3, {Price::StopLimit, 100, 100}));
    book.place(book.quote({"L", "L"}, Side::Buy, 1, {Price::Limit, 100}));
    book.place(book.quote({"S", "S"}, Side::Sell, 1, stop));

    // Rule 13: all stops touch at 100. A sees B, D and S waiting.
    // Rule 14: A withdraws D. B ends the buy pass with only S waiting.
    // S has its own pass; each limit then trades alone (no peers).
    std::string pending;
    const auto listen = [&](const Order& order, double, double price, const Machine::Preferred& first,
                            const Machine::Take& take, std::size_t peers) {
        pending += std::to_string(peers);
        take(order.steps, price, first, order.terms.highest, {});
    };
    const auto fills = book.jump(100, listen);
    // Q arms at 4 -> 7, loses one of three to A and goes to 8, then
    // arms again at 9. Equal bids trade singly, L at 5 before Q at 9.
    if (fills.size() != 5) {
        std::cerr << "NOT COMPARED: expected 5 fills, got " << fills.size() << '\n';
        return 1;
    }
    const struct { const char* key; Ticket place; Side side; Steps steps; } expected[] = {
        {"A", 1, Side::Buy, 1}, {"B", 2, Side::Buy, 1}, {"S", 6, Side::Sell, 1},
        {"L", 5, Side::Buy, 1}, {"Q", 9, Side::Buy, 2},
    };
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const auto fill = fills[i];
        const auto& want = expected[i];
        if (fill.place != want.place || fill.terms.key != want.key || fill.side != want.side
            || fill.price != 100 || fill.steps != want.steps) {
            std::cerr << "Unexpected fill at index " << i << '\n';
            return 1;
        }
    }
    if (pending != "31000") {
        std::cerr << "Expected peers 31000, got " << pending << '\n';
        return 1;
    }
    return 0;
}

static int new_member_during_fill() {
    using namespace pineforge::order_machine;
    Machine book({1, 1});
    book.start();
    const Group pair{Group::Reduce, "pair"};
    const Price bid{Price::Limit, 100};
    book.place(book.quote({"A", "A", From::NextPoint, pair}, Side::Buy, 1, {Price::Stop, 100}));
    book.place(book.quote({"B", "B", From::NextPoint, pair}, Side::Buy, 2, bid));
    const auto fills = book.jump(100, [&](const Order& order, double raw, double price,
            const Machine::Preferred& first, const Machine::Take& take, std::size_t peers) {
        Machine::as_placed(order, raw, price, first, take, peers);
        if (order.terms.key == "A")
            book.place(book.quote({"C", "C", From::NextPoint, pair}, Side::Buy, 2, bid));
    });
    // A cuts B from 2 to 1 (place 2 -> 3). C joins at 4, so B cuts
    // C to 1 (4 -> 5) but C's first eligible point is the next jump.
    if (fills.size() != 2 || fills[1].terms.key != "B" || fills[1].place != 3 || fills[1].steps != 1) {
        std::cerr << "Expected only A and B at the first jump, got " << fills.size() << " fills\n";
        return 1;
    }
    const auto next = book.jump(100);
    if (next.size() != 1 || next.front().terms.key != "C" || next.front().place != 5
        || next.front().steps != 1) {
        std::cerr << "Expected the reduced new member at the next jump\n";
        return 1;
    }
    return 0;
}

static int armed_by_a_fill() {
    using namespace pineforge::order_machine;
    struct Host final : Machine {
        using Machine::Machine;
        using Machine::activate;
    };
    Host book({1, 0.01}); // step 1, tick 0.01
    book.set_slippage(0.02); // two ticks
    book.start();
    book.place(book.quote({"A", "A"}, Side::Buy, 1, {}));
    book.place(book.quote({"S", "S"}, Side::Buy, 1, {Price::StopLimit, 100.01, 100.05}));
    // The print of 100 does not reach the stop at 100.01. A pays two ticks
    // more, 100.02, and its callback arms the stop at that price. S goes
    // from place 2 to 3 and its limit of 100.05 is open at this print.
    bool armed = false;
    const auto fills = book.jump(100, [&](const Order& order, double raw, double price,
            const Machine::Preferred& first, const Machine::Take& take, std::size_t peers) {
        Machine::as_placed(order, raw, price, first, take, peers);
        if (order.terms.key == "A") armed = book.activate(2, price);
    });
    if (!armed || fills.empty() || fills[0].terms.key != "A" || std::abs(fills[0].price - 100.02) > 1e-9) {
        std::cerr << "NOT COMPARED: the market order must fill at 100.02 and arm the stop\n";
        return 1;
    }
    // A limit pays the print, without slippage.
    if (fills.size() != 2 || fills[1].terms.key != "S" || fills[1].place != 3
        || std::abs(fills[1].price - 100) > 1e-9) {
        std::cerr << "Expected the armed limit at the same print, got " << fills.size() << " fills\n";
        return 1;
    }
    return 0;
}

int main() {
    return declined_stop_with_peer() || declined_limit() || declined_order() || peers_of_a_requeued_fill()
        || new_member_during_fill() || armed_by_a_fill();
}
