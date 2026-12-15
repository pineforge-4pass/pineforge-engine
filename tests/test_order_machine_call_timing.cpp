#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;

struct Desk final : Host {
    Market market{1, 1};
    Account account{market, {1404}};
    Machine machine{market, order_words::lot_rank, &account};
    Run run{machine, {}, *this};
    std::vector<Fill> fills;

    bool passed(double) override { return false; }
    void calculate(double, bool) override { machine.cancel_all(); }
    void filled(const Fill& fill) override { fills.push_back(fill); }

    Desk() {
        machine.jump(78);
        machine.start();
        machine.order({"small", "small"}, Side::Sell, 1);
        machine.order({"large", "large"}, Side::Sell, 17);
        run.open(78);
    }

    void check_first_call() const {
        if (fills.size() != 3 || !fills.back().margin || fills.back().steps != 8
            || fills.back().price != 84 || fills.back().taken.size() != 2
            || machine.held() != -10)
            throw std::runtime_error("expected the high to cut both short lots");
    }
};

// The rule is recorded on TradingView; the prices here are our own.
// At 84 the short needs 1512 against 1296, calling for eight units.
// After the first cut, 17 need 1428 against 1302, calling for four.
// The second cut restores cover. The close cancels the waiting call.
void cancelled_at_close() {
    Desk d;
    d.run.move(75);
    d.run.move(84);
    d.run.close(79);
    d.check_first_call();
    d.run.open(81);
    if (d.fills.size() != 3 || d.machine.held() != -10)
        throw std::runtime_error("the cancelled call traded at the next open");
}

// The rule is recorded on TradingView; the prices here are our own.
// The same high comes one halt earlier. The low gets its second round
// before the closing calculation can cancel the order.
void due_at_low() {
    Desk d;
    d.run.move(84);
    d.run.move(69);
    d.check_first_call();
    d.run.close(79);
    if (d.fills.size() != 4 || !d.fills.back().margin || d.fills.back().side != Side::Buy
        || d.fills.back().steps != 4 || d.fills.back().price != 69 || d.machine.held() != -6)
        throw std::runtime_error("expected the waiting call to buy four at the low");
}
} // namespace

int main() {
    try {
        due_at_low();
        cancelled_at_close();
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
    return 0;
}
