// Under ANY a margin call has an exit on every lot. Each exit trades with its
// own units, like any other exit, and not with the count of the call. A call
// that is counted anew is a new call, under both close rules.
#include <pineforge/order_money.hpp>

#include "order_words.hpp"

#include <exception>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

#define CHECK(test) \
    do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

// One lot, opened at 100. Half of its value is margin, and that takes all the
// money. The prices and sizes here are our own.
struct Desk {
    bool is_long;
    Side against;
    Market market{1, 1};
    Account money;
    pine::orders::Desk machine;

    Desk(Side side, int units, bool fifo)
        : is_long(side == Side::Buy), against(is_long ? Side::Sell : Side::Buy),
          money(market, {50.0 * units, 1, 0.5, 0.5, Terms::Percent, 0, fifo}),
          machine(market, &money) {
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

// The machine by itself, with two lots of ten opened at 100. The order for 7 goes first and
// leaves 3 of the first lot. The call was collected with ten on each lot, so its exit on the
// first takes 7 of the second, too. The call has then had its units there: when the turn of
// its exit on the second comes, that exit has left the lot.
void takes_from_a_lot_once(Side side) {
    const bool is_long = side == Side::Buy;
    const Market market{1, 1};
    Account account(market, {1000, 1, 0.5, 0.5, Terms::Percent, 0, false});
    Machine m(market, &account);
    m.jump(100);
    for (const char* id : {"A", "B"}) {
        m.start();
        m.place(m.quote({id, id}, side, 10, {}));
        CHECK(m.jump(100).size() == 1);
    }
    // Twenty at 80 need 800 against 600, and one needs 40: 4 * 5 = 20. Twenty short at 108
    // need 1080 against 840, and one needs 54: 4 * floor(240 / 54) = 16.
    const double price = is_long ? 80 : 108;
    m.point(price);
    m.start();
    m.place(m.quote({"J", "J"}, is_long ? Side::Sell : Side::Buy, 7, {}));
    m.look(price);
    int turns = 0;
    m.jump(price, [&](const Order& order, double raw, double at, const auto& first,
                      const auto& take, std::size_t pending) {
        if (++turns == 3) {
            CHECK(m.lots().size() == 1 && m.held() == (is_long ? 3 : -3));
            CHECK(m.lots().front().exits.empty());
        }
        Machine::as_placed(order, raw, at, first, take, pending);
    });
    CHECK(turns == 3);
}

// The machine by itself. The key of a call is its name, so an exit without a key is not the
// call's own (Instruction::counts_as_one_with). It is sent while the call for 8 of the ten waits,
// or after the call has traded. Either way the call trades its 8, and the exit trades the 2 that
// are left at its own price. The counts are those of Desk::short_of_money.
void exit_without_a_key(Side side, bool call_waits) {
    const bool is_long = side == Side::Buy;
    const double price = is_long ? 80 : 108, limit = is_long ? 120 : 80;
    const Market market{1, 1};
    Account account(market, {500, 1, 0.5, 0.5, Terms::Percent, 0, false});
    Machine m(market, &account);
    m.jump(100);
    m.start();
    m.place(m.quote({"A", "A"}, side, 10, {}));
    CHECK(m.jump(100).size() == 1);
    m.point(price);
    m.look(price);
    const auto trade_call = [&] {
        const auto call = m.margin_call(price);
        CHECK(call.size() == 1 && call.front().steps == 8);
    };
    if (!call_waits) trade_call();
    m.start();
    Instruction keyless;
    keyless.once_per_lot = true;
    m.protect({keyless, {}, QuantityIntent::units(10), {{Price::Limit, limit}}});
    if (call_waits) trade_call();
    const auto last = m.jump(limit);
    CHECK(last.size() == 1 && last.front().steps == 2 && last.front().price == limit);
    CHECK(m.lots().empty());
}

// The machine by itself, with an account that calls for all but one step. A size of 2^53 + 1 has
// no double of its own, so the exits get the count of the call and not a size to divide again.
void keeps_every_step(Side side) {
    constexpr Steps called = (Steps{1} << 53) + 1;
    struct ShortMoney final : Money {
        Steps missing = 0;
        Due booked(const Booked&, Steps) override { return {}; }
        Due look(double, Steps) override { return {missing, std::nullopt, missing != 0}; }
    } money;
    Machine m({1, 1}, &money);
    m.jump(100);
    m.start();
    m.place(m.quote({"A", "A"}, side, called + 1, {}));
    CHECK(m.jump(100).size() == 1);
    money.missing = called;
    m.look(100);
    const auto call = m.margin_call(100);
    CHECK(call.size() == 1 && call.front().steps == called);
    CHECK(m.held() == (side == Side::Buy ? 1 : -1));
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
        {"from a lot once, ANY", takes_from_a_lot_once},
        {"an exit without a key, the call waits", [](Side side) { exit_without_a_key(side, true); }},
        {"an exit without a key, the call has traded", [](Side side) { exit_without_a_key(side, false); }},
        {"every step of a large call", keeps_every_step},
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
