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

// The rule is recorded on TradingView; the prices here are our own.
void short_gap_any() {
    Desk d(Side::Sell, false, 242);
    d.run.open(251);
    CHECK(d.fills.size() == 2);
    CHECK(d.fills[0].owner == d.second && d.fills[1].owner == d.first);
    for (const auto& fill : d.fills) {
        CHECK(fill.margin && !fill.refused && !fill.terms.highest);
        CHECK(fill.side == Side::Buy && fill.steps == 2 && fill.price == 251);
        CHECK(fill.taken.size() == 1 && fill.taken[0].lot == fill.owner);
    }
    CHECK(d.machine.held() == -76);
}

// The rule is recorded on TradingView; the prices here are our own.
void call_at_most_held() {
    // Supply the raw shortfall from a host account.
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

// Derived from rule 21 (machine play); no TradingView reading
// The shortage after a lot is a count, not yet
// a sale. Eight units at 100 need 800 against 500, hence twelve.
void count_before_issue() {
    Account account({1, 1}, {500});
    const auto due = account.booked({1, 8, 100, true, 0, 8, {}}, 0);
    CHECK(due.sent && due.steps == 12);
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
// still issues the eight-unit call and puts both exits to sleep.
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
        CHECK(m.state().margin_calls == 1 && m.orders().front().steps == 8);
        for (const auto& lot : m.lots()) CHECK(lot.exits.at(0).asleep);
        CHECK(m.projected() == (fifo ? 20 : 12));
    }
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
