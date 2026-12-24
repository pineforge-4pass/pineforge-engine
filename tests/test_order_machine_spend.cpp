#include "global_allocation_replacement.hpp"
#include <pineforge/order_machine.hpp>

#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
using namespace pineforge::order_machine;

struct Book : Machine {
    Book() : Machine({1, 1}) {}
    using Machine::allocation;
};

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void add(State& state, const std::string& id, Steps steps) {
    const Ticket number = ++state.tail;
    state.lots.push_back({number, id, steps, std::abs(steps), 10, {}});
    state.book.push_back({id, steps, number});
}

void trade(Steps sign, Steps units, bool named, std::initializer_list<Taken> cuts,
           std::initializer_list<Taken> remaining, Steps opened = 0) {
    State state;
    add(state, "same", -sign);
    add(state, "A", 2 * sign);
    add(state, "B", 0);
    add(state, "B", 3 * sign);
    add(state, "A", 4 * sign);
    add(state, "B", sign);
    Book m;
    m.restore(std::move(state));
    const auto check = [&](const auto& fill) {
        require(fill.opened == opened && fill.taken.size() == cuts.size(), "wrong opening or cut count");
        std::size_t i = 0;
        for (auto cut : cuts) {
            const auto part = fill.taken[i++];
            require(part.lot == cut.lot && part.steps == cut.steps, "wrong cut or priority");
        }
    };
    Deal quote;
    m.allocation(quote, -sign * units, [named](const Lot& lot) { return !named || lot.id == "B"; });
    check(quote);
    auto order = m.quote({"trade", "new"}, sign > 0 ? Side::Sell : Side::Buy, units, {});
    if (named) order.order.close = Scope{"B"};
    m.place(std::move(order));
    require(m.book().size() == remaining.size() && m.lots().size() == 6, "wrong projection size");
    std::size_t i = 0;
    for (auto left : remaining) {
        const auto row = m.book()[i++];
        require(row.lot == left.lot && row.steps == sign * left.steps, "wrong projected balance");
    }
    const auto fills = m.jump(10);
    require(fills.size() == 1, "expected one fill");
    check(fills.front());
    require(m.lots().size() == remaining.size(), "wrong surviving lot count");
    i = 0;
    for (auto left : remaining) {
        const auto& lot = m.lots()[i++];
        require(lot.number == (left.lot ? left.lot : fills.front().lot)
                && lot.steps == sign * left.steps, "wrong live balance");
    }
}

// Only the skipped names change length. Loading a long name builds a heap string.
std::size_t append(Steps sign, const std::string& id) {
    State state;
    add(state, id, sign);
    add(state, id, 0);
    add(state, id, 2 * sign);
    Book m;
    m.restore(std::move(state));
    auto order = m.quote({"add", "new"}, sign > 0 ? Side::Buy : Side::Sell, 4, {});
    const auto before = global_allocation::allocations;
    m.place(std::move(order));
    const auto cost = global_allocation::allocations - before;
    require(m.book().size() == 3 && m.book()[1].lot == 3 && m.book().back().steps == 4 * sign,
            "same side must drop the empty row and append the full change");
    const auto fills = m.jump(10);
    require(fills.size() == 1 && fills.front().taken.empty() && fills.front().opened == 4
            && m.lots().size() == 3 && m.held() == 7 * sign, "same side must not cut a lot");
    return cost;
}

// Three lots with an exit each open and leave, beside one that stays. The next three
// take over the memory of those exits, so the second costs no more than the first.
void exits_use_their_memory_again(Steps sign) {
    const auto opens = sign > 0 ? Side::Buy : Side::Sell;
    const auto closes = sign > 0 ? Side::Sell : Side::Buy;
    Book m;
    m.start_calculation(10);
    const auto open = [&](const char* id) {
        m.place(m.quote({"open", id}, opens, 2, {}));
        const auto before = global_allocation::allocations;
        const auto fills = m.jump(10).size();
        const auto cost = global_allocation::allocations - before;
        require(fills == 1 && m.lots().back().exits.size() == (m.lots().size() > 1), "wrong opening");
        return cost;
    };
    open("stays");
    m.protect({{"exit", "exit"}, {}, pineforge::QuantityIntent::all(), {{Price::Limit, 10 + 5.0 * sign}}});
    for (bool again : {false, true}) {
        m.start_calculation(10);
        const auto first = open("A"), second = open("B"), third = open("C");
        require(!again || (second == first && third == first), "an exit asked for memory that a lot had left");
        for (const auto* id : {"A", "B", "C"}) {
            auto order = m.quote({"close", "close"}, closes, 2, {});
            order.order.close = Scope{id};
            m.place(std::move(order));
            require(m.jump(10).size() == 1, "expected one fill");
        }
        require(m.lots().size() == 1, "one lot must stay");
    }
}

// The size of a change is found by asking its lots one by one: for a close up to the lot in which
// it ends, for an opening only whether there is one.
void asks_no_lot_without_a_say(Steps sign) {
    State state;
    for (int i = 0; i < 1000; ++i) add(state, "lot", 2 * sign);
    Book m;
    m.restore(std::move(state));
    const auto asks = [&](const Machine::Action& action, std::size_t lots, Steps closed, Steps opened) {
        std::size_t asked = 0;
        Deal quote;
        Machine::AskedSizes sizes;
        sizes.lot = [](std::size_t) { return 0.0; };
        const auto status = m.allocation(quote, action, {}, [&](std::size_t) { ++asked; return 2.0; },
                                         0, 0, sizes);
        require(status == pineforge::execution::Status::Applied && quote.steps == closed + opened
                    && quote.opened == opened, "a change has another size");
        require(asked == lots, "a lot was asked that has no say");
    };
    using pineforge::order_action::Reduce;
    using pineforge::order_action::Transact;
    asks(Reduce{5}, 3, 5, 0);
    asks(Transact{-5.0 * sign}, 3, 5, 0);
    asks(Reduce{2000}, 1000, 2000, 0);
    asks(Transact{-2001.0 * sign}, 1000, 2000, 1);
    asks(Transact{1.0 * sign}, 1, 0, 1);
}
} // namespace

int main() {
    for (Steps sign : {1, -1}) {
        asks_no_lot_without_a_say(sign);
        exits_use_their_memory_again(sign);
        trade(sign, 4, false, {{2, 2}, {4, 2}}, {{1, -1}, {4, 1}, {5, 4}, {6, 1}});
        // All ten of the other side and no more: every lot goes and nothing opens.
        trade(sign, 10, false, {{2, 2}, {4, 3}, {5, 4}, {6, 1}}, {{1, -1}});
        trade(sign, 5, true, {{4, 3}, {6, 1}, {2, 1}}, {{1, -1}, {2, 1}, {5, 4}});
        trade(sign, 12, true, {{4, 3}, {6, 1}, {2, 2}, {5, 4}}, {{1, -1}, {0, -2}}, 2);
        require(append(sign, std::string(512, 'x')) == append(sign, "x"), "loaded skipped lot names");
    }
}
