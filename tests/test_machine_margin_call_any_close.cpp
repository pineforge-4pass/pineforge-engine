#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <iostream>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

// Derived from rules 3, 7, 8, 9, 10 and 21 (machine play); no outside check on these bars
struct Book final : Host {
    Market market{0.0001, 1};
    Account account{market, {999.975, 1, 1, 1, Terms::Percent, 0, false}};
    pine::orders::Desk machine{market, &account};
    std::vector<Fill> fills;
    int closes = 0;
    bool ready = false;

    bool passed(double) override { return false; }
    void filled(const Fill& fill) override { fills.push_back(fill); }
    void calculate(double, bool) override {
        if (++closes == 1) {
            machine.order({"N", "N"}, Side::Sell, 10);
        } else if (closes == 2) {
            // At 100 the short needs 1000 against 989.975. The deficit
            // buys 1002 whole steps before the multiplier of four.
            // expectation corrected: 0 -> Margin call 0, because the machine gives a call its
            // whole name. docs/order-machine.md, rule 21: "Number calls from `Margin call 0`".
            const auto& orders = machine.orders();
            if (orders.size() != 1 || !orders.front().margin
                || orders.front().terms.lot_id != "Margin call 0" || orders.front().steps != 4008) {
                std::cerr << "NOT COMPARED: expected one margin call 0 for 4008 steps, got "
                          << orders.size() << " orders";
                if (!orders.empty())
                    std::cerr << ", first margin " << orders.front().margin << " id '"
                              << orders.front().terms.lot_id << "' steps " << orders.front().steps;
                std::cerr << '\n';
                return;
            }
            machine.cancel_all();
            machine.close({"U", "U"}, {"N"}, QuantityIntent::units(0.2004), true);
            ready = machine.projected() == -97996;
            if (!ready)
                std::cerr << "NOT COMPARED: expected -97996 after U, got " << machine.projected() << '\n';
        } else {
            machine.close({"all", "all"}, {}, QuantityIntent::all(), true);
        }
    }
};

bool play() {
    Book book;
    Run run(book.machine, {}, book);
    auto& fills = book.fills;
    run.open(99);
    run.close(99);
    run.open(99);
    if (fills.size() != 1 || !fills.front().lot || book.machine.held() != -100000) {
        std::cerr << "NOT COMPARED: expected one opening lot, -100000 held; got " << fills.size()
                  << " fills, " << book.machine.held() << " held\n";
        return false;
    }
    const auto lot = fills.front().lot;
    fills.clear();
    run.close(100);
    if (!book.ready) return false;

    const auto buy = [&](double price, const char* id, bool margin, Steps steps, Steps held) {
        run.open(price);
        if (fills.size() != 1) {
            std::cerr << "FAIL at " << price << ": expected only '" << id << "' for " << steps
                      << " steps, got " << fills.size() << " fills; details NOT COMPARED\n";
            for (const auto& f : fills)
                std::cerr << "  '" << f.terms.lot_id << "' " << f.steps << " at " << f.price << '\n';
            return false;
        }
        const auto& f = fills.front();
        if (f.terms.lot_id != id || f.margin != margin || f.side != Side::Buy || f.owner != lot
            || f.steps != steps || f.price != price || book.machine.held() != held) {
            std::cerr << "FAIL: expected '" << id << "' margin " << margin << " buy " << steps
                      << " at " << price << " on lot " << lot << ", " << held << " held; got '"
                      << f.terms.lot_id << "' margin " << f.margin << (f.side == Side::Buy ? " buy " : " sell ")
                      << f.steps << " at " << f.price << " on lot " << f.owner << ", " << book.machine.held()
                      << " held\n";
            return false;
        }
        fills.clear();
        return true;
    };
    if (!buy(98, "Margin call 1", true, 4008, -95992)) return false;
    run.close(98);
    // U sleeps but still claims 2004 of the remaining 95992 steps.
    if (!buy(97, "all", false, 93988, -2004)) return false;
    for (int repeat = 1; repeat <= 3; ++repeat) {
        run.close(97);
        run.open(97);
        if (!fills.empty() || book.machine.held() != -2004 || book.closes != 3 + repeat) {
            std::cerr << "FAIL after close " << 3 + repeat << ": expected no fills, -2004 held; got "
                      << book.closes << " closes, " << fills.size() << " fills, "
                      << book.machine.held() << " held\n";
            return false;
        }
    }
    return true;
}
} // namespace

int main() { return play() ? 0 : 1; }
