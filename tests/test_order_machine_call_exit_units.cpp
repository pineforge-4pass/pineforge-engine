// Under ANY a margin call has an exit on every lot. Each exit trades with its
// own units, like any other exit, and not with the count of the call. A call
// that is counted anew is a new call, under both close rules.
#include <pineforge/order_money.hpp>

#include "order_words.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

struct ScriptMoney final : Money {
    Account account;

    ScriptMoney(const Market& market, const Terms& terms) : account(market, terms) {}
    Allowed asked(const Asked& call) override { return account.asked(call); }
    Due booked(const Booked& lot, Steps waiting) override { return account.booked(lot, waiting); }
    Due look(double price, Steps waiting) override { return account.look(price, waiting); }
    std::string margin_call_id(Ticket number) const override {
        return "Margin call " + std::to_string(number);
    }
};

// One lot, opened at 100. Half of its value is margin, and that takes all the
// money. The prices and sizes here are our own.
struct Desk {
    bool is_long;
    Side against;
    Market market{1, 1};
    ScriptMoney money;
    pine::orders::Desk machine;

    Desk(Side side, int units, bool fifo)
        : is_long(side == Side::Buy), against(is_long ? Side::Sell : Side::Buy),
          money(market, {50.0 * units, 1, 0.5, 0.5, Terms::Percent, 0, fifo}),
          machine(market, order_words::lot_rank, &money) {
        machine.jump(100);
        machine.start();
        machine.order({"L", "L"}, side, units);
        const auto opened = machine.jump(100);
        CHECK(opened.size() == 1 && opened.front().opened == units && held() == units);
        CHECK(machine.orders().empty());
    }

    // The position, positive on the side of the first lot.
    Steps held() const { return is_long ? machine.held() : -machine.held(); }

    // Ten units at 80 need 400 against 300. One needs 40, so the call is for
    // 4 * floor(100 / 40) = 8. Ten short at 108 need 540 against 420. One
    // needs 54, so that call is for 4 * floor(120 / 54) = 8.
    double short_of_money() const { return is_long ? 80 : 108; }

    // What the call's exit on the first lot would trade.
    Steps exit_units() const {
        for (const auto& x : machine.lots().front().exits)
            if (is_account_call(x.terms)) return x.work.empty() ? 0 : x.work.front().steps;
        return -1;
    }

    // The script's exit on the first lot.
    const Exit& script_exit() const {
        for (const auto& x : machine.lots().front().exits)
            if (x.terms.key == "X") return x;
        throw std::runtime_error("the script's exit is gone");
    }

    // The last call of the test trades `steps`, and `opened` of them open a lot.
    void check_call(const Fill& fill, Steps steps, Steps opened, Ticket number = 0) const {
        CHECK(fill.margin && !fill.refused && fill.side == against);
        CHECK(fill.terms.lot_id == "Margin call " + std::to_string(number));
        CHECK(machine.state().margin_calls == number + 1);
        CHECK(fill.steps == steps && fill.opened == opened);
        CHECK(fill.taken.size() == 1 && fill.taken.front().steps == steps - opened);
    }
};

// The call for 8 waits. The script sends an order for 7 of the 10 and then an
// exit, which looks at the lot. That look makes the call's exit anew with the
// 3 the order leaves, so both together close the lot. Under FIFO the call is
// one order. It sells its 8, and the script's 7 find only 2.
void script_makes_it_anew(Side side, bool fifo) {
    Desk d(side, 10, fifo);
    auto& m = d.machine;
    const double price = d.short_of_money();
    m.point(price);
    m.look(price);
    m.start();
    m.order({"J", "J"}, d.against, 7);
    m.exit({"X", "X"}, {"L"}, QuantityIntent::all(), {{Price::Limit, d.is_long ? 120.0 : 80.0}});
    CHECK(m.orders().size() == 2 && m.orders().front().margin && m.orders().front().steps == 8);
    if (!fifo) CHECK(d.exit_units() == 3);

    const auto call = m.margin_call(price);
    CHECK(call.size() == 1);
    d.check_call(call.front(), fifo ? 8 : 3, 0);
    CHECK(d.held() == (fifo ? 2 : 7));

    const auto script = m.jump(price);
    CHECK(script.size() == 1 && script.front().terms.key == "J" && script.front().steps == 7);
    CHECK(script.front().opened == (fifo ? 5 : 0) && d.held() == (fifo ? -5 : 0));
}

// The call stands behind the script's order for 7, and one round collects both.
// The order leaves 3 of the 10, but the exit was collected with 8 and sells 8.
// It takes the 3. There is no other lot to take, so the other 5 open one.
void collected_before_the_cut(Side side) {
    Desk d(side, 10, false);
    auto& m = d.machine;
    const double price = d.short_of_money();
    m.point(price);
    m.start();
    m.order({"J", "J"}, d.against, 7);
    m.look(price);
    CHECK(d.exit_units() == 8);

    const auto fills = m.jump(price);
    CHECK(fills.size() == 2);
    CHECK(fills[0].terms.key == "J" && fills[0].steps == 7 && !fills[0].opened);
    d.check_call(fills[1], 8, 5);
    CHECK(d.held() == -5 && m.lots().size() == 1 && m.lots().front().id == "Margin call 0");
}

// The call for 4 waits when a stop of the script takes 2 of the 20 and more
// money is missing. That takes the call away, its exits with it. The next one
// has the new count, a new place and the next number.
void counted_anew(Side side, bool fifo) {
    Desk d(side, 20, fifo);
    auto& m = d.machine;
    const double first = d.is_long ? 94 : 102, second = d.is_long ? 78 : 108;
    m.start();
    m.order({"K", "K"}, d.against, 2, {Price::Stop, second});
    // Long: 940 needed at 94 against 880, 4 * floor(60 / 47) = 4.
    // Short: 1020 needed at 102 against 960, 4 * floor(60 / 51) = 4.
    CHECK(m.point(first).empty());
    m.look(first);
    CHECK(m.orders().size() == 2 && m.orders().back().steps == 4);
    CHECK(m.orders().back().terms.lot_id == "Margin call 0");
    const auto place = m.orders().back().place;

    // Long: the 18 left need 702 at 78 against 604, 4 * floor(98 / 39) = 8.
    // Short: they need 972 at 108 against 856, 4 * floor(116 / 54) = 8.
    const auto cut = m.point(second);
    CHECK(cut.size() == 1 && cut.front().terms.key == "K" && cut.front().steps == 2);
    CHECK(m.orders().size() == 1 && m.orders().front().steps == 8);
    CHECK(m.orders().front().terms.lot_id.empty() && m.orders().front().place > place);
    CHECK(d.exit_units() == -1);

    const auto call = m.margin_call(second);
    CHECK(call.size() == 1);
    d.check_call(call.front(), 8, 0, 1);
    CHECK(d.held() == 10);
}

// The same two calls, with an exit of the script. Making a call puts the exit
// to sleep. The next calculation wakes it, and the second call puts it to sleep
// again. Under ANY the call's own exits wake it at once, with what they leave.
void exits_sleep_again(Side side, bool fifo) {
    Desk d(side, 20, fifo);
    auto& m = d.machine;
    const double first = d.is_long ? 94 : 102, second = d.is_long ? 78 : 108;
    const auto send_exit = [&] {
        m.start();
        m.exit({"X", "X"}, {"L"}, QuantityIntent::all(), {{Price::Limit, d.is_long ? 120.0 : 80.0}});
    };
    send_exit();
    m.order({"K", "K"}, d.against, 2, {Price::Stop, second});
    CHECK(m.point(first).empty());
    m.look(first);
    CHECK(d.script_exit().asleep == fifo);
    send_exit();
    CHECK(!d.script_exit().asleep);

    CHECK(m.point(second).size() == 1 && d.held() == 18 && !d.script_exit().asleep);
    // At 100 the 18 need 900. The long has 1000 - 2 * 22 = 956 and the short
    // 1000 - 2 * 8 = 984, so nothing is missing. The waiting call is made all
    // the same.
    CHECK(m.point(100).empty());
    m.look(100);
    CHECK(m.orders().size() == 1 && m.orders().front().steps == 8);
    CHECK(m.orders().front().terms.lot_id == "Margin call 1" && m.state().margin_calls == 2);
    CHECK(d.script_exit().asleep == fifo);
    if (!fifo) CHECK(d.exit_units() == 8 && d.script_exit().work.front().steps == 10);
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(Side); } cases[] = {
        {"made anew by the script, ANY", [](Side side) { script_makes_it_anew(side, false); }},
        {"made anew by the script, FIFO", [](Side side) { script_makes_it_anew(side, true); }},
        {"collected before the cut, ANY", collected_before_the_cut},
        {"counted anew before its turn, ANY", [](Side side) { counted_anew(side, false); }},
        {"counted anew before its turn, FIFO", [](Side side) { counted_anew(side, true); }},
        {"the exits sleep again, ANY", [](Side side) { exits_sleep_again(side, false); }},
        {"the exits sleep again, FIFO", [](Side side) { exits_sleep_again(side, true); }},
    };
    bool good = true;
    for (const auto& test : cases) {
        for (const auto side : {Side::Buy, Side::Sell}) {
            try {
                test.run(side);
            } catch (const std::exception& error) {
                std::cerr << "FAIL " << test.name << (side == Side::Buy ? ", long: " : ", short: ")
                          << error.what() << '\n';
                good = false;
            }
        }
    }
    return good ? 0 : 1;
}
