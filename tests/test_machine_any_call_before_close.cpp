// SPDX-License-Identifier: Apache-2.0
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

// What the script sends beside its close of N.
struct Script {
    bool cancels = false;    // cancel_all just before that close
    bool closes_all = false; // everything at the next close, not the distant limit
};

// Derived from rules 3, 6, 7, 10 and 21 (machine play); no outside check on these bars
struct Book final : Host {
    Market market{0.0001, 1};
    Account account;
    pine::orders::Desk machine{market, &account};
    QuantityIntent wish;
    Script script;
    std::vector<Fill> fills;
    int closes = 0;
    Steps waiting = 0;

    Book(double capital, QuantityIntent size, Script calls)
        : account(market, {capital, 1, 0.5, 0.5, Terms::Percent, 0, false}), wish(size), script(calls) {}

    bool passed(double) override { return false; }
    void filled(const Fill& fill) override { fills.push_back(fill); }
    void calculate(double, bool) override {
        if (++closes == 1) {
            const auto& orders = machine.orders();
            if (orders.size() == 1 && orders.front().margin
                && orders.front().terms.lot_id == "Margin call 0")
                waiting = orders.front().steps;
            if (script.cancels) machine.cancel_all();
            machine.close({"U", "U"}, {"N"}, wish, true);
        } else if (script.closes_all) {
            machine.close({"all", "all"}, {}, QuantityIntent::all(), true);
        } else {
            // Give N's sleeping exits a look. This limit is never reached.
            machine.exit({"limit", "limit"}, {"N"}, QuantityIntent::all(), {{Price::Limit, 120}});
        }
    }
};

struct Sale {
    double price;
    std::string lot;
    std::string id;
    Steps steps;
};

bool play(const char* name, const std::vector<std::string>& lots, double capital,
          QuantityIntent wish, const std::vector<Sale>& expected, Steps left, Ticket calls,
          Script script = {}) {
    Book book(capital, wish, script);
    auto& machine = book.machine;
    Run run(machine, {}, book);
    machine.jump(104);
    machine.start();
    for (const auto& id : lots) machine.order({id, id}, Side::Buy, 10);
    run.open(104);
    const auto entries = book.fills;
    if (entries.size() != lots.size()) {
        std::cerr << name << " NOT COMPARED: expected " << lots.size() << " entries, got "
                  << entries.size() << '\n';
        return false;
    }
    for (std::size_t i = 0; i < lots.size(); ++i) {
        const auto& f = entries[i];
        if (!f.lot || f.terms.lot_id != lots[i] || f.opened != 100000 || f.price != 104
            || f.side != Side::Buy) {
            std::cerr << name << " NOT COMPARED: expected " << lots[i] << " buy 100000 at 104, got "
                      << f.terms.lot_id << (f.side == Side::Buy ? " buy " : " sell ") << f.opened
                      << " at " << f.price << " lot " << f.lot << '\n';
            return false;
        }
    }
    book.fills.clear();
    run.close(100);
    if (book.waiting != 8008) {
        std::cerr << name << " NOT COMPARED: expected call 0 for 8008 steps before U, got "
                  << book.waiting << " steps for that call\n";
        return false;
    }
    run.open(101);
    run.close(102);
    run.open(103);

    if (book.fills.size() != expected.size()) {
        std::cerr << name << " FAIL: expected " << expected.size() << " sales, got "
                  << book.fills.size() << "; details NOT COMPARED\n";
        for (const auto& f : book.fills)
            std::cerr << "  " << f.terms.lot_id << " sold " << f.steps << " at " << f.price << '\n';
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& want = expected[i];
        const auto& f = book.fills[i];
        Ticket lot = 0;
        for (const auto& entry : entries)
            if (entry.terms.lot_id == want.lot) lot = entry.lot;
        if (!lot || f.owner != lot || f.taken.size() != 1 || f.taken.front().lot != lot
            || f.taken.front().steps != want.steps || f.side != Side::Sell || f.opened
            || f.margin != (want.id != "U" && want.id != "all") || f.terms.lot_id != want.id
            || f.price != want.price || f.steps != want.steps) {
            std::cerr << name << " FAIL sale " << i << ": expected " << want.id << " on "
                      << want.lot << " (" << lot << ") for " << want.steps << " at " << want.price
                      << ", got " << f.terms.lot_id << " on " << f.owner << " for " << f.steps
                      << " at " << f.price << ", cuts " << f.taken.size() << '\n';
            return false;
        }
    }
    if (machine.held() != left || machine.state().margin_calls != calls) {
        std::cerr << name << " FAIL: expected " << left << " held, " << calls << " calls; got "
                  << machine.held() << " held, " << machine.state().margin_calls << " calls\n";
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Each lot loses 40 and needs 500 at the close. In both accounts the
    // deficit is 10.0125, so the call gets 4 * floor(10.0125 / 50 / 0.0001) = 8008.
    // expectation corrected in the rows below: 0 -> Margin call 0 and 1 -> Margin call 1,
    // because the machine gives a call its whole name. docs/order-machine.md, rule 21:
    // "Number calls from `Margin call 0`".
    const std::vector<Sale> capped{{100, "M", "Margin call 0", 8008}, {101, "N", "U", 91992},
                                   {102, "N", "Margin call 0", 8008}};
    bool ok = play("all of N", {"N", "M"}, 1069.9875, QuantityIntent::all(), capped, 91992, 1);
    ok &= play("less than the call left", {"N", "M"}, 1069.9875, QuantityIntent::units(9.6),
               capped, 91992, 1);
    ok &= play("small close, N alone", {"N"}, 529.9875, QuantityIntent::units(0.4004),
               {{101, "N", "Margin call 1", 8008}, {103, "N", "U", 4004}}, 87988, 2);
    ok &= play("small close, two lots", {"N", "M"}, 1069.9875, QuantityIntent::units(0.4004),
               {{100, "M", "Margin call 0", 8008}, {101, "N", "U", 4004},
                {102, "N", "Margin call 0", 8008}},
               179980, 1);
    // Call 1 spends its own exit only. Call 0 and U sleep on N with their
    // units, so closing everything gets 100000 - 8008 - 8008 - 4004 = 79980.
    ok &= play("call 0 keeps its units", {"N"}, 529.9875, QuantityIntent::units(0.4004),
               {{101, "N", "Margin call 1", 8008}, {103, "N", "all", 79980}}, 12012, 2,
               {false, true});
    // cancel_all takes call 0 off N, which leaves 100000 - 8008 - 4004 = 87988.
    ok &= play("call 0 cancelled", {"N"}, 529.9875, QuantityIntent::units(0.4004),
               {{101, "N", "Margin call 1", 8008}, {103, "N", "all", 87988}}, 4004, 2,
               {true, true});
    return ok ? 0 : 1;
}
