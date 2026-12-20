#include "global_allocation_replacement.hpp"
#include <pineforge/order_machine.hpp>

#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
using namespace pineforge::order_machine;

struct Book : Machine {
    Book() : Machine({1, 1}, [](const auto&, auto, auto) { return 0u; }) {}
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
    const auto check = [&](const Fill& fill) {
        require(fill.opened == opened && fill.taken.size() == cuts.size(), "wrong opening or cut count");
        std::size_t i = 0;
        for (auto cut : cuts) {
            const auto part = fill.taken[i++];
            require(part.lot == cut.lot && part.steps == cut.steps, "wrong cut or priority");
        }
    };
    check(m.allocation(-sign * units, [named](const Lot& lot) { return !named || lot.id == "B"; }));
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
} // namespace

int main() {
    for (Steps sign : {1, -1}) {
        trade(sign, 4, false, {{2, 2}, {4, 2}}, {{1, -1}, {4, 1}, {5, 4}, {6, 1}});
        trade(sign, 5, true, {{4, 3}, {6, 1}, {2, 1}}, {{1, -1}, {2, 1}, {5, 4}});
        trade(sign, 12, true, {{4, 3}, {6, 1}, {2, 2}, {5, 4}}, {{1, -1}, {0, -2}}, 2);
        require(append(sign, std::string(512, 'x')) == append(sign, "x"), "loaded skipped lot names");
    }
}
