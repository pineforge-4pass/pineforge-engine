#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <cmath>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

struct Desk final : Host {
    Market market{1, 1};
    Account account;
    Machine machine{market, order_words::lot_rank, &account};
    Run run{machine, {}, *this};
    std::vector<Fill> fills;
    Ticket first, second;

    Desk(Side side, bool fifo, double close)
        : account(market, {9600, 1, 0.5, 0.5, Terms::Percent, 0, fifo}) {
        machine.jump(240);
        machine.start();
        // The younger lot ranks first. Together they just fit at 240.
        machine.order({"B", "B"}, side, 78);
        machine.order({"A", "A"}, side, 2);
        const auto opened = machine.jump(240);
        CHECK(opened.size() == 2 && opened[0].opened == 78 && opened[1].opened == 2);
        first = opened[0].lot;
        second = opened[1].lot;
        CHECK(machine.point(close).empty());
        machine.look(close);
    }

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill& fill) override { fills.push_back(fill); }

    void refused_at_open() {
        CHECK(machine.orders().size() == 1);
        const auto old = machine.orders().front();
        CHECK(old.margin && old.steps == 4 && old.terms.highest && *old.terms.highest < 251);
        run.open(251);
        CHECK(fills.size() == 1 && fills[0].place == old.place);
        CHECK(fills[0].margin && fills[0].refused && fills[0].steps == 0);
        CHECK(fills[0].price == 251 && fills[0].taken.empty() && account.closed().empty());
    }
};

// The rule is recorded on TradingView; the prices here are our own.
void short_gap_fifo() {
    Desk d(Side::Sell, true, 242);
    d.refused_at_open();
    // At 242 the shortage is 240. At 251 it is 1320, or ten whole steps.
    CHECK(d.machine.held() == -80 && d.machine.orders().size() == 1);
    const auto next = d.machine.orders().front();
    CHECK(next.margin && next.place != d.fills[0].place && next.steps == 40);
    d.run.move(250); // the second round at the open runs before the move
    CHECK(d.fills.size() == 2);
    const auto& fill = d.fills[1];
    CHECK(fill.margin && !fill.refused && fill.place == next.place && fill.price == 251);
    CHECK(fill.side == Side::Buy && fill.steps == 40 && d.machine.held() == -40);
    CHECK(fill.taken.size() == 1 && fill.taken[0].lot == d.first);
}

// The rule is recorded on TradingView; the prices here are our own.
void long_gap_fifo() {
    Desk d(Side::Buy, true, 236);
    d.refused_at_open();
    // The rise has put equity above the margin on all eighty units.
    CHECK(d.machine.orders().empty());
    d.run.move(250);
    CHECK(d.fills.size() == 1 && d.machine.held() == 80 && d.machine.orders().empty());
}

// Under ANY the call covers every lot and is never tested against a price.
// The synthetic gap asks for four, and the younger lot has only two.
// The units each lot gives and their order.
void short_gap_any() {
    Desk d(Side::Sell, false, 242);
    d.run.open(251);
    CHECK(d.fills.size() == 2);
    for (const auto& fill : d.fills) {
        CHECK(fill.margin && !fill.refused && !fill.terms.highest);
        CHECK(fill.side == Side::Buy && fill.price == 251);
        CHECK(fill.taken.size() == 1 && fill.taken[0].lot == fill.owner);
    }
    CHECK(d.fills[0].owner == d.second && d.fills[0].steps == 2);
    CHECK(d.fills[1].owner == d.first && d.fills[1].steps == 4);
    CHECK(d.machine.held() == -74);
}

// The rule is recorded on TradingView; the prices here are our own.
void call_at_most_held() {
    // Supply the raw shortfall from a host account and check the issued amount.
    struct Funds final : Money {
        Allowed asked(const Asked& call) override { return {call.units}; }
        Due booked(const Booked&, Steps waiting) override { return {waiting}; }
        Due look(double, Steps) override {
            // At 270 the shortage is 3600, or 26 whole steps at half margin.
            return {4 * 26, std::numeric_limits<double>::infinity(), true};
        }
    } funds;
    Machine m({1, 1}, order_words::lot_rank, &funds);
    m.jump(240);
    m.start();
    m.order({"held", "held"}, Side::Sell, 80);
    CHECK(m.jump(240).size() == 1 && m.held() == -80);
    m.look(270);
    CHECK(m.orders().size() == 1 && m.orders()[0].margin && m.orders()[0].steps == 80);
    const auto call = m.margin_call(270);
    CHECK(call.size() == 1 && call[0].steps == 80 && !call[0].opened && !m.held());
}

// The rule is recorded on TradingView for a position that turned; the prices here are our own.
// The shortage after a lot is a count, not yet a sale. Eight units at 100 need 800
// against 500. Four times three steps are twelve, but only eight are held.
// expectation corrected: 12 -> 8, because a call counts "at most as what is held at that look"
// (docs/order-machine.md, "The margin call").
void count_before_issue() {
    Account account({1, 1}, {500});
    const auto due = account.booked({1, 8, 100, true, 0, 8, {}}, 0);
    CHECK(due.sent && due.steps == 8);
    CHECK(due.highest && std::isinf(*due.highest));
}

// Derived from rule 21 (machine play); no TradingView reading
// A host can return the amount alone. It has supplied no price cap
// and has not asked for separate exits on the individual lots.
void amount_only() {
    struct Funds final : Money {
        Allowed asked(const Asked& call) override { return {call.units}; }
        Due booked(const Booked&, Steps waiting) override { return {waiting}; }
        Due look(double, Steps) override { return {2}; }
    } funds;
    Machine m({1, 1}, order_words::lot_rank, &funds);
    m.jump(100);
    m.start();
    m.order({"first", "first"}, Side::Buy, 1);
    m.order({"next", "next"}, Side::Buy, 1);
    CHECK(m.jump(100).size() == 2);
    m.look(100);
    const auto call = m.margin_call(100);
    CHECK(call.size() == 1 && !call.front().refused && call.front().steps == 2);
    CHECK(!m.held());
}
// Derived from rule 17 and rule 21 (machine play); no TradingView reading
// The second opening needs 1000 against 900. At 120 the two lots
// have earned 400 and need only 1200. The first look at that halt
// still issues the eight-unit call. Under FIFO it puts both exits to
// sleep. Under ANY it gives each lot its own exit of eight ahead of
// them, and they are made anew, awake, with the two that are left.
void issue_after_recovery() {
    for (const bool fifo : {true, false}) {
        Account account({1, 1}, {900, 1, 0.5, 0.5, Terms::Percent, 0, fifo});
        Machine m({1, 1}, order_words::lot_rank, &account);
        m.jump(100);
        m.start();
        m.order({"a", "a"}, Side::Buy, 10);
        m.order({"b", "b"}, Side::Buy, 10);
        m.exit({"profit", "profit"}, {}, pineforge::QuantityIntent::all(), {{Price::Limit, 150}});
        CHECK(m.jump(100).size() == 2 && m.held() == 20);
        CHECK(m.state().margin_calls == 0 && m.orders().size() == 1);
        CHECK(m.orders().front().steps == 8);
        for (const auto& lot : m.lots()) CHECK(!lot.exits.at(0).asleep);
        m.look(120);
        // Rule 21: the look of a pause makes the order of a call found after
        // a lot and gives it its number, also when nothing is missing by then.
        CHECK(m.state().margin_calls == 1 && m.orders().size() == 1);
        CHECK(m.orders().front().steps == 8);
        const auto at_issue = [&] {
            for (const auto& lot : m.lots()) {
                CHECK(lot.exits.size() == (fifo ? 1u : 2u) && lot.exits.back().terms.key == "profit");
                CHECK(lot.exits.back().asleep == fifo);
                if (fifo) continue;
                CHECK(!lot.exits.front().asleep && lot.exits.front().work.at(0).steps == 8);
                CHECK(lot.exits.back().work.at(0).steps == 2);
            }
            CHECK(m.projected() == (fifo ? 20 : 4));
        };
        at_issue();
        const auto fills = m.margin_call(120, [&](const Order& order, double raw, double price,
                const Machine::Preferred& first, const Machine::Take& take, std::size_t pending) {
            CHECK(m.state().margin_calls == 1 && order.margin && order.steps == 8);
            if (m.held() == 20) at_issue();
            Machine::as_placed(order, raw, price, first, take, pending);
        });
        CHECK(fills.size() == (fifo ? 1u : 2u));
        CHECK(m.held() == (fifo ? 12 : 4));
    }
}

void growth_before_collection() {
    for (bool fifo : {true, false}) {
        Market grid{1, 1};
        Account account(grid, {300, 1, 0.5, 0.5, Terms::Percent, 0, fifo});
        Machine m(grid, order_words::lot_rank, &account);
        m.jump(100);
        m.start();
        m.order({"first", "first"}, Side::Buy, 5);
        m.order({"second", "second"}, Side::Buy, 5);
        // The rule is recorded on TradingView for a position that turned; the prices here are our own.
        // Ten need 500 against 300. Four times four steps are sixteen, but only ten are held.
        // expectation corrected: 16 -> 10, because a call counts "at most as what is held at that
        // look" (docs/order-machine.md, "The margin call").
        CHECK(m.jump(100).size() == 2 && m.held() == 10);
        CHECK(m.orders().size() == 1 && m.orders().front().steps == 10);
        // At 200 the gain covers two more units without a fresh shortage.
        CHECK(m.point(200).empty());
        m.start();
        m.order({"add", "add"}, Side::Buy, 2);
        CHECK(m.point(200).size() == 1 && m.held() == 12);
        const auto calls = m.margin_call(200);
        CHECK(calls.size() == (fifo ? 1u : 3u));
        Steps cut = 0;
        for (const auto& fill : calls) {
            CHECK(fill.margin && !fill.refused && !fill.opened);
            cut += fill.steps;
        }
        // Under FIFO the call sells its ten, and the two added units stay. Under ANY it sells up
        // to ten of every lot, so all twelve go.
        // expectation corrected, FIFO: sold 12 -> 10, held 0 -> 2, because the count of ten stands
        // when the position grows (docs/order-machine.md, "The margin call").
        CHECK(cut == (fifo ? 10 : 12) && m.held() == (fifo ? 2 : 0));
    }
}

void every_lot_by_id_order() {
    Account account({1, 1}, {450, 1, 0.5, 0.5, Terms::Percent, 0, false});
    Machine m({1, 1}, order_words::lot_rank, &account);
    m.jump(100);
    m.start();
    m.order({"C", "C"}, Side::Buy, 5);
    m.order({"B", "B"}, Side::Buy, 5);
    const auto opened = m.jump(100);
    CHECK(opened.size() == 2 && m.held() == 10);
    // Rule 21b: 500 required less 450 funds one step, so four wait.
    CHECK(m.orders().size() == 1 && m.orders().front().steps == 4);
    CHECK(m.point(200).empty());
    m.start();
    m.order({"A", "A"}, Side::Buy, 2);
    const auto added = m.point(200);
    CHECK(added.size() == 1 && m.held() == 12);
    const auto fills = m.margin_call(200);
    // The call sells its own size from every lot, in map-slot order.
    // Every lot gives four, A its two. The lots go by name, not by age.
    CHECK(fills.size() == 3);
    // Derived from the machine.
    CHECK(fills[0].taken.at(0).lot == added[0].lot && fills[0].steps == 2);
    CHECK(fills[1].taken.at(0).lot == opened[1].lot && fills[1].steps == 4);
    CHECK(fills[2].taken.at(0).lot == opened[0].lot && fills[2].steps == 4);
    CHECK(m.lots().size() == 2);
    CHECK(m.lots()[0].id == "C" && m.lots()[0].steps == 1);
    CHECK(m.lots()[1].id == "B" && m.lots()[1].steps == 1);
}

void partial_call_after_growth() {
    Account account({1, 1}, {300, 1, 0.5, 0.5, Terms::Percent, 0, false});
    Machine m({1, 1}, order_words::lot_rank, &account);
    m.jump(100);
    m.start();
    m.order({"C", "C"}, Side::Buy, 5);
    m.order({"B", "B"}, Side::Buy, 5);
    const auto first = m.jump(100);
    CHECK(first.size() == 2 && m.held() == 10);
    // Ten wait, all that is held. At 500 the gain funds seven more units.
    CHECK(m.point(500).empty());
    m.start();
    m.order({"A", "A"}, Side::Buy, 7);
    const auto added = m.point(500);
    CHECK(added.size() == 1 && m.held() == 17);
    const auto fills = m.margin_call(500);
    // A call larger than every lot takes each lot whole, in map-slot order.
    // No lot holds ten, so every lot goes whole, by name again.
    CHECK(fills.size() == 3);
    CHECK(fills[0].taken.at(0).lot == added[0].lot && fills[0].steps == 7);
    CHECK(fills[1].taken.at(0).lot == first[1].lot && fills[1].steps == 5);
    CHECK(fills[2].taken.at(0).lot == first[0].lot && fills[2].steps == 5);
    CHECK(m.lots().empty() && m.held() == 0);
}

} // namespace

int main() {
    const struct { const char* name; void (*run)(); } cases[] = {
        {"short gap FIFO", short_gap_fifo},
        {"long gap FIFO", long_gap_fifo},
        {"short gap ANY", short_gap_any},
        {"call at most held", call_at_most_held},
        {"count before issue", count_before_issue},
        {"amount only", amount_only},
        {"issue after recovery", issue_after_recovery},
        {"growth before collection", growth_before_collection},
        {"every lot by id order", every_lot_by_id_order},
        {"partial call after growth", partial_call_after_growth},
    };
    bool good = true;
    for (const auto& test : cases) {
        try {
            test.run();
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << test.name << ": " << error.what() << '\n';
            good = false;
        }
    }
    return good ? 0 : 1;
}
