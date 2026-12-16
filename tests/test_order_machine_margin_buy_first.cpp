#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

// Rule 13; recorded by TradingView. Prices, sizes and fees are synthetic.
struct Desk final : Host {
    Market market{1, 1};
    Account account;
    Machine machine{market, order_words::lot_rank, &account};
    Run run{machine, {false, true}, *this};
    std::vector<Fill> fills;

    explicit Desk(Terms terms) : account(market, terms) {}

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill& fill) override { fills.push_back(fill); }

    Order waiting(double ceiling, bool fifo) const {
        CHECK(machine.held() == 20);
        const auto& call = machine.orders().back();
        CHECK(call.margin && call.side == Side::Sell && call.steps == 4);
        if (fifo) CHECK(call.terms.highest == ceiling);
        // Derived from the machine. The order keeps no owner, so the owner
        // of its first sale is checked against this oldest lot.
        else CHECK(!call.terms.highest && machine.lots().front().number == fills.front().lot);
        return call;
    }

    void check_round(const Order& waiting, Price::Kind kind, double price, bool fifo, bool refused) {
        const auto& buy = fills.at(0);
        CHECK(!buy.refused && !buy.margin && buy.side == Side::Buy && buy.terms.key == "add");
        CHECK(buy.price_order.kind == kind && buy.price == price && buy.opened == 3);
        const auto& sale = fills.at(1);
        CHECK(sale.margin && sale.side == Side::Sell && sale.price == price);
        // Derived from the machine.
        // Under ANY an exit trades at the call's turn, with a place of its own.
        CHECK(fifo ? sale.place == waiting.place : sale.place > waiting.place);
        CHECK(sale.terms.highest == waiting.terms.highest);
        // Derived from the machine. Under ANY the first sale is the oldest lot's exit.
        CHECK(fifo || sale.owner == machine.lots().front().number);
        CHECK(sale.refused == refused && !sale.opened);
        if (refused) {
            CHECK(!sale.steps && sale.taken.empty());
        } else {
            CHECK(sale.steps == 4 && sale.taken.size() == 1);
            CHECK(sale.taken.front().lot == machine.lots().front().number);
        }

        // Rules 16 and 21c: only an exit per lot covers the new lot.
        if (fifo) {
            CHECK(fills.size() == 2 && machine.held() == (refused ? 23 : 19));
            CHECK(machine.lots().back().number == buy.lot && machine.lots().back().steps == 3);
        } else {
            // The call sells its own size from every lot, the new one last.
            // Every old lot gives the call's four, then the new one its three.
            const auto old = machine.lots().size();
            if (fills.size() != old + 2)
                throw std::runtime_error("expected a sale of the new lot after the old ones; fills "
                                         + std::to_string(fills.size()) + "/" + std::to_string(old + 2));
            for (std::size_t i = 0; i < old; ++i) {
                const auto& cut = fills[i + 1];
                CHECK(cut.margin && cut.steps == 4 && cut.price == price);
                CHECK(cut.owner == machine.lots()[i].number);
            }
            const auto& next = fills.back();
            CHECK(next.margin && !next.refused && next.side == Side::Sell && next.price == price);
            CHECK(next.owner == buy.lot && next.steps == 3 && next.taken.size() == 1);
            CHECK(next.taken.front().lot == buy.lot);
            CHECK(machine.held() == 20 - 4 * static_cast<Steps>(old));
        }
    }
};

// Two stops fill on the way up. At 64 the shortage is 640 - 600,
// so four steps wait. At 86 equity is 1040, enough for all 23 steps.
// Rule 21b keeps the call. Its FIFO ceiling is 1040 / (16 * 0.5).
void recovered(bool fifo, Price buy, bool at_high) {
    Desk d({600, 1, 0.5, 0.5, Terms::Percent, 0, fifo});
    d.run.open(at_high ? 60 : 84);
    if (!at_high) d.run.move(88);
    d.run.move(58);
    d.machine.order({"first", "A"}, Side::Buy, 10, {Price::Stop, 64});
    d.machine.order({"second", "B"}, Side::Buy, 10, {Price::Stop, 64});
    d.run.move(86); // high or smaller bar's close
    CHECK(d.fills.size() == 2 && d.machine.orders().size() == 1);
    const auto call = d.waiting(130, fifo);
    d.fills.clear();
    d.machine.order({"add", "C"}, Side::Buy, 3, buy);
    if (at_high) d.run.move(85); // the move starts with round two at 86
    else d.run.open(83);
    d.check_round(call, buy.kind, at_high ? 86 : 83, fifo, false);
    if (!fifo) CHECK(d.fills.size() == 4 && d.machine.held() == 12);
}

// Both stops were affordable when sent. The first fills at the smaller
// close. Its fee leaves 1168 for 20 steps. Rule 21e lets the four-step
// sale trade at 1168 / 16, but not one tick above it.
void gap(bool fifo, double open) {
    Desk d({1280, 1, 1, 1, Terms::PerOrder, 112, fifo});
    d.run.open(84);
    d.run.move(88);
    d.run.move(58);
    d.machine.order({"first", "A"}, Side::Buy, 20, {Price::Stop, 64});
    d.machine.order({"add", "C"}, Side::Buy, 3, {Price::Stop, 69});
    d.run.move(64);
    CHECK(d.fills.size() == 1 && d.machine.orders().size() == 2);
    const auto call = d.waiting(73, fifo);
    d.fills.clear();
    d.run.open(open);
    d.check_round(call, Price::Stop, open, fifo, fifo && open > 73);
    if (!fifo) CHECK(d.fills.size() == 3 && d.machine.held() == 16);
}

// Derived from rules 4, 7 and 21c. At 44 the long needs 352 against
// 320, calling for four. Only the per-lot sales spend the book before
// the next entry is sized. Its own five steps fit either way.
void split_projection(bool fifo) {
    Desk d({384, 1, 0.5, 0.5, Terms::Percent, 0, fifo});
    auto& m = d.machine;
    m.jump(48);
    m.start();
    m.order({"first", "A"}, Side::Buy, 3);
    m.order({"second", "B"}, Side::Buy, 13);
    const auto opened = m.jump(48);
    CHECK(opened.size() == 2 && m.held() == 16);
    CHECK(m.point(44).empty());
    m.look(44);
    m.entry({"sell", "sell"}, Side::Sell, 5, 1);
    const auto b = m.lots().at(1);
    const auto fills = m.jump(44);
    CHECK(fills.size() == 2u);
    CHECK(fills[0].margin && fills[0].side == Side::Sell && fills[0].price == 44);
    if (fifo) {
        CHECK(fills[0].steps == 4);
    } else {
        // Derived from the machine; a Pine script cannot reach this order of events.
        CHECK(fills[0].owner == opened[0].lot && fills[0].steps == 3);
        // Derived from the machine. B's exit waits: the sale's play put it
        // to sleep before the call's turn.
        CHECK(b.number == opened[1].lot && b.exits.size() == 1);
        CHECK(b.exits.front().asleep && is_account_call(b.exits.front().terms));
    }
    const auto& sale = fills.back();
    CHECK(sale.terms.key == "sell" && sale.side == Side::Sell && sale.price == 44);
    CHECK(sale.steps == (fifo ? 21 : 14));
    CHECK(sale.opened == (fifo ? 9 : 1) && m.held() == -sale.opened);
}

// Derived from the machine.
void calculation_between_call_and_entry(bool fifo) {
    Desk d({384, 1, 0.5, 0.5, Terms::Percent, 0, fifo});
    auto& m = d.machine;
    m.jump(48);
    m.start();
    m.order({"first", "A"}, Side::Buy, 3);
    m.order({"second", "B"}, Side::Buy, 13);
    const auto opened = m.jump(48);
    CHECK(opened.size() == 2 && m.held() == 16);
    CHECK(m.point(44).empty());
    m.look(44);
    m.start();
    m.entry({"sell", "sell"}, Side::Sell, 5, 1);
    const auto fills = m.jump(44);
    CHECK(fills.size() == (fifo ? 2u : 1u));
    if (fifo) CHECK(fills[0].margin && fills[0].side == Side::Sell && fills[0].steps == 4);
    const auto& sale = fills.back();
    CHECK(!sale.margin && sale.terms.key == "sell" && sale.side == Side::Sell && sale.price == 44);
    CHECK(sale.steps == 21);
    CHECK(sale.opened == (fifo ? 9 : 5) && m.held() == -sale.opened);
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(bool); } cases[] = {
        {"next open, market", [](bool fifo) { recovered(fifo, {}, false); }},
        {"next open, stop", [](bool fifo) { recovered(fifo, {Price::Stop, 82}, false); }},
        {"high, market", [](bool fifo) { recovered(fifo, {}, true); }},
        {"high, stop", [](bool fifo) { recovered(fifo, {Price::Stop, 82}, true); }},
        {"gap to ceiling", [](bool fifo) { gap(fifo, 73); }},
        {"gap above ceiling", [](bool fifo) { gap(fifo, 74); }},
        {"entry after a split call", split_projection},
        {"calculation between a split call and the entry", calculation_between_call_and_entry},
    };
    bool good = true;
    for (bool fifo : {true, false}) {
        for (const auto& test : cases) {
            try {
                test.run(fifo);
            } catch (const std::exception& error) {
                std::cerr << "FAIL " << (fifo ? "FIFO " : "ANY ") << test.name
                          << ": " << error.what() << '\n';
                good = false;
            }
        }
    }
    return good ? 0 : 1;
}
