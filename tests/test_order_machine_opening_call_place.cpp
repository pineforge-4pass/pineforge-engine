#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

// Derived from rules 21 c and 21 d: the call takes its queue place at the open.
struct Book final : Host {
    Market market{0.25, 1};
    Account account{market, {515, 1, 1, 1, Terms::PerOrder, 55, false}};
    Machine machine{market, [](const std::string&, std::size_t n, std::size_t younger) {
        return n - younger;
    }, &account};
    std::vector<Fill> fills;

    bool passed(double) override { return false; }
    void filled(const Fill& fill) override { fills.push_back(fill); }
    void calculate(double, bool) override {
        // CS waits. Closing the other lot immediately incurs the fee
        // that first puts the account short, after CS was placed.
        machine.close_lots(0, {{"CS", "CS"}, {"B"}, QuantityIntent::units(0.75),
                               {{Price::Market}}}, {{fills[1].lot, 0}});
        machine.close_lots(0, {{"now", "now", From::ThisPoint}, {"A"}, QuantityIntent::all(),
                               {{Price::Market}}}, {{fills[0].lot, 0}});
    }
};
} // namespace

int main() {
    Book book;
    auto& m = book.machine;
    auto& fills = book.fills;
    Run run(m, {}, book);
    m.jump(50);
    m.start();
    m.place(m.quote({"A", "A"}, Side::Sell, 2, {}));
    m.place(m.quote({"B", "B"}, Side::Sell, 30, {}));
    run.open(50);
    // Sell 0.5 and 7.5 at 50. Equity 515 - 2 * 55 = 405 covers 400.
    if (fills.size() != 2 || fills[0].opened != 2 || fills[1].opened != 30
        || fills[0].price != 50 || fills[1].price != 50 || m.held() != -32) {
        std::cerr << "NOT COMPARED: expected 2 shorts (2 and 30 steps at 50), -32 held; got "
                  << fills.size() << " fills, " << m.held() << " held\n";
        return 1;
    }
    run.close(50);
    // Buy A's 0.5 at 50. B needs 375 against 350, so the look orders
    // 4 * floor(25 / 50 / 0.25) = 8 steps. CS already claims 3 of 30.
    if (fills.size() != 3 || fills.back().terms.key != "now" || fills.back().price != 50
        || fills.back().steps != 2 || m.held() != -30 || m.orders().size() != 1
        || !m.orders().front().margin || m.orders().front().steps != 8) {
        std::cerr << "NOT COMPARED: expected 3 fills, -30 held, one waiting call for 8 steps; got "
                  << fills.size() << " fills, " << m.held() << " held, " << m.orders().size()
                  << " orders, first steps " << (m.orders().empty() ? 0 : m.orders().front().steps) << '\n';
        return 1;
    }
    const auto lot = fills[1].lot;
    Ticket cs = 0, call = 0;
    for (const auto& exit : m.lots().front().exits) {
        if (exit.work.empty()) continue;
        const auto leg = exit.work.front();
        if (exit.terms.key == "CS" && leg.steps == 3) cs = leg.place;
        if (exit.cover == m.orders().front().place && leg.steps == 8) call = leg.place;
    }
    if (!cs || cs >= call) {
        std::cerr << "NOT COMPARED: expected CS (3 steps) before call (8 steps) on B; got places "
                  << cs << " and " << call << '\n';
        return 1;
    }
    fills.clear();
    run.open(40);
    // Recovery: equity 425 covers 300. Buy CS 0.75 at 40, then call 0
    // buys its original 2 at 40. The remaining short is 4.75 (19 steps).
    const auto bought = [lot](const Fill& f, Steps steps) {
        return !f.refused && f.side == Side::Buy && f.price == 40 && f.steps == steps
            && f.owner == lot && !f.opened;
    };
    if (fills.size() != 2 || fills[0].margin || fills[0].terms.key != "CS" || !bought(fills[0], 3)
        || !fills[1].margin || fills[1].terms.lot_id != "0" || !bought(fills[1], 8)
        || fills[0].place != cs || fills[1].place != call || m.held() != -19) {
        std::cerr << "FAIL: expected CS 3 then call 0 8 at 40, -19 held; got " << fills.size()
                  << " fills, " << m.held() << " held\n";
        if (fills.size() != 2) std::cerr << "NOT COMPARED: fill details require 2 fills, got "
                                        << fills.size() << '\n';
        for (const auto& f : fills)
            std::cerr << "  " << f.terms.lot_id << " steps " << f.steps << " at " << f.price
                      << " place " << f.place << '\n';
        return 1;
    }
    return 0;
}
