// SPDX-License-Identifier: Apache-2.0
// An order spends the lots that its receiver prefers, one behind the other, and goes on with
// the others in the order of the book. A receiver that hands over the scope beside its choice
// gets the same trade, and the machine does not come to the lots ahead of those in the scope.
#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::order_action::TradeWork;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

struct Row {
    Ticket lot;
    Steps steps;
    bool operator==(const Row& other) const { return lot == other.lot && steps == other.steps; }
};
using Rows = std::vector<Row>;

struct Desk final : Machine {
    const bool hands_scope;

    explicit Desk(bool scoped) : Machine({1, 1}), hands_scope(scoped) { open_at_100(); }
    void open_at_100() {
        jump(100);
        start();
    }

    // One order that is taken at once, beside what two looks at every lot say of it.
    void trade(const std::string& id, Side side, Steps steps, const Scope& scope = {}) {
        Rows cuts, left;
        for (const auto& lot : lots()) left.push_back({lot.number, lot.steps});
        Steps rest = steps;
        for (const bool named : {true, false})
            for (std::size_t i = 0; i < left.size(); ++i) {
                const auto& lot = lots()[i];
                Steps& held = left[i].steps;
                if (!held || lot.side() == side || scope.takes(lot) != named) continue;
                const Steps used = std::min(rest, std::abs(held));
                if (used) cuts.push_back({lot.number, used});
                held -= held > 0 ? used : -used;
                rest -= used;
            }
        left.erase(std::remove_if(left.begin(), left.end(), [](const Row& row) { return !row.steps; }),
                   left.end());

        const auto first = [&](const Lot& lot) { return scope.takes(lot); };
        const Scope* const handed = hands_scope ? &scope : nullptr;
        const auto check = [&](const Deal& deal, const std::string& what) {
            Rows taken;
            for (const auto& cut : deal.taken) taken.push_back({cut.lot, cut.steps});
            require(taken == cuts && deal.opened == rest, what + " must take the lots of its scope first");
        };
        Deal quote, deal;
        allocation(quote, side == Side::Buy ? steps : -steps, first, handed);
        check(quote, "a question");
        Order order;
        order.terms = {"order", id};
        order.side = side;
        order.steps = steps;
        const auto receive = [&](const Order& due, double, double price, const Preferred&, const Take& take,
                                 std::size_t) { take.book(deal, due.steps, price, first, {}, {}, handed); };
        trade_at_once(std::move(order), 100, receive);
        check(deal, "a trade");

        if (rest) left.push_back({deal.place, side == Side::Buy ? rest : -rest});
        Rows held, projected;
        for (const auto& lot : lots()) held.push_back({lot.number, lot.steps});
        for (std::size_t i = 0; i < book().size(); ++i) {
            const auto row = book()[i];
            projected.push_back({row.lot, row.steps});
        }
        require(held == left, "a trade must leave the other lots as they were");
        require(projected == left, "the projected book must follow the lots");
    }
};

Scope listed(std::vector<Ticket> numbers, std::optional<Side> closed_by = {}) {
    std::sort(numbers.begin(), numbers.end());
    auto set = std::make_shared<Openings>();
    set->numbers.assign(numbers.begin(), numbers.end());
    Scope scope;
    scope.set = std::move(set);
    scope.closed_by = closed_by;
    return scope;
}

// A restored book can have lots on both sides, and some with nothing left.
void restored_book(bool hands_scope) {
    for (const auto side : {Side::Buy, Side::Sell})
        for (const Steps steps : {1, 2, 9})
            for (const auto& scope : {Scope{}, Scope{"5"}, Scope{"A"}, listed({3, 9}), listed({5, 9}, side)}) {
                State state;
                const auto add = [&](const char* id, Steps units) {
                    const Ticket number = ++state.tail;
                    state.lots.push_back({number, id, units, std::abs(units), 10, {}});
                    state.book.push_back({id, units, number});
                };
                add("5", 2);
                add("3", -1);
                add("8", 0);
                add("5", 1);
                add("A", 1);
                add("9", -2);
                add("7", 0);
                Desk desk(hands_scope);
                desk.restore(std::move(state));
                desk.open_at_100();
                desk.trade("new", side, steps, scope);
            }
}

// The openings come in any order, some more than once, and some ids are names. A close can name
// lots that nobody holds, ask for more than its lots have, or for more than all of them have.
void traded_book(bool hands_scope, std::uint32_t seed) {
    const auto draw = [&](std::uint32_t below) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 16) % below;
    };
    const auto opening = [&] { return draw(8) ? std::to_string(draw(40)) : "A"; };
    Desk desk(hands_scope);
    for (int i = 0; i < 600; ++i) {
        const auto opens = desk.held() < 0 ? Side::Sell : Side::Buy, closes = other_side(opens);
        if (desk.lots().size() < 3 || (desk.lots().size() < 40 && draw(2))) {
            const std::string id = opening();
            desk.trade(id, opens, 1 + draw(3));
            continue;
        }
        Scope scope;
        switch (draw(5)) {
        case 0: break; // all lots
        case 1:
        case 2: scope.id = opening(); break;
        case 3: scope = listed({draw(40), draw(40), draw(40)}); break;
        default:
            scope = listed({draw(40), draw(40)});
            scope.closed_by = draw(2) ? opens : closes;
        }
        const std::string id = opening();
        desk.trade(id, closes, 1 + draw(draw(20) ? 6 : 150), scope);
    }
}

// How many lots does a close of the last two come to, once for the question and once for
// the trade?
std::uint64_t come_to(bool hands_scope, Ticket ahead) {
    Desk desk(hands_scope);
    for (Ticket i = 1; i <= ahead + 2; ++i) desk.trade(std::to_string(i), Side::Buy, 2);
    TradeWork work;
    auto* const before = std::exchange(TradeWork::active, &work);
    desk.trade("sale", Side::Sell, 4, listed({ahead + 1, ahead + 2}));
    TradeWork::active = before;
    return work.spent_rows;
}
} // namespace

int main() {
    try {
        for (const bool hands_scope : {false, true}) {
            restored_book(hands_scope);
            for (std::uint32_t seed = 1; seed <= 20; ++seed) traded_book(hands_scope, seed);
        }
        // Only a library that is built with assertions counts them.
        if (const auto walked = come_to(false, 500)) {
            require(walked == 2 * 502, "without the scope every lot is asked: " + std::to_string(walked));
            for (const Ticket ahead : {5, 500}) {
                const auto named = come_to(true, ahead);
                require(named == 2 * 2, "with the scope two lots are enough: " + std::to_string(named));
            }
        }
    } catch (const std::exception& error) {
        std::cerr << "test_order_machine_named_lots: " << error.what() << '\n';
        return 1;
    }
}
