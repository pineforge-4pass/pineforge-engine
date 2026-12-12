// An id has one working order. A new call of the id ends the older order
// first; whether the new one is then sent is a separate question. So a
// refused call leaves nothing under the id, whatever refused it.
//
// One call changes nothing: an order of the same function and the same kind
// of price that costs no more than the equity at the calling close but more
// than that at its own price. There the older order stays.

#include "entry_amount_fixture.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace entry_amount;

enum class Function { None, Entry, Order };
enum class Sides { Both, Buy, Sell };
enum class Setting { None, OneDirection, Slippage };

// Levels are distances from the close in the direction of the trade: a buy
// stop at +3 is a sell stop at -3. A level that is left out is not given.
struct Call {
    Function function = Function::None;
    double units = 0, limit = missing, stop = missing;
};

struct Row {
    const char* name;
    int cap;
    bool held;         // another id's 10 units are open when the second call comes
    Call first, second;
    bool same_bar;     // both calls in one calculation
    double units, level;  // what fills of the id, no units for nothing
    Sides sides = Sides::Both;
    Setting setting = Setting::None;
};

constexpr double close_price = 100;

class Book final : public Host {
public:
    Book(const Row& row, double side)
        : Host(Amount::Fixed, false, row.cap, 100), row_(row), side_(side) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = 0;
        config.slippage = row.setting == Setting::Slippage ? 4 : 0;  // one point
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        const bool one_direction = row_.setting == Setting::OneDirection;
        if (one_direction) fixture_risk_direction_slot() = side_ > 0 ? 1 : -1;
        if (last_bar == 1) {
            send(row_.first, side_);
            if (row_.held) strategy_entry("B", side_ > 0, missing, missing, 10);
        }
        if (last_bar == (row_.same_bar ? 1 : 2)) {
            position = live_position_size();
            send(row_.second, one_direction ? -side_ : side_);
        }
    }

    double position = missing;

private:
    void send(const Call& call, double side) {
        const double limit = close_price + side * call.limit, stop = close_price + side * call.stop;
        if (call.function == Function::Entry)
            strategy_entry("A", side > 0, limit, stop, call.units);
        else if (call.function == Function::Order)
            strategy_order("A", side > 0, call.units, limit, stop);
    }
    const Row& row_;
    const double side_;
};

constexpr auto entry = Function::Entry;
constexpr auto order = Function::Order;
constexpr double none = missing;

// The account holds 20,000: 200 units at the close of 100. 400 units cost
// too much at once. 199 units can be paid at 100, but not at 103.
const Row rows[] = {
    // Recorded on TradingView: the older order waits from an earlier bar,
    // another entry has filled the cap, and the id is called again.
    {"no second call, the cap full", 1, true, {entry, 10, none, 3}, {}, false, 10, 3},
    {"no second call, a limit, the cap full", 1, true, {entry, 10, -3, none}, {}, false, 10, -3},
    {"cap, market after a stop", 1, true, {entry, 10, none, 3}, {entry, 10}, false, 0, 0},
    {"cap, market after a limit", 1, true, {entry, 10, -3, none}, {entry, 10}, false, 0, 0},
    {"cap, a stop at another price", 1, true, {entry, 10, none, 3}, {entry, 10, none, 5}, false, 0, 0},
    {"cap, a limit after a stop", 1, true, {entry, 10, none, 3}, {entry, 10, -3, none}, false, 0, 0},
    {"cap, the same stop", 1, true, {entry, 10, none, 3}, {entry, 10, none, 3}, false, 0, 0},
    {"cap, the same limit", 1, true, {entry, 10, -3, none}, {entry, 10, -3, none}, false, 0, 0},
    // Recorded with free places, but more units than the equity pays.
    {"money, market after a stop", 3, true, {entry, 10, none, 3}, {entry, 400}, false, 0, 0},
    {"money, market after a limit", 3, true, {entry, 10, -3, none}, {entry, 400}, false, 0, 0},
    {"money, a stop at another price", 3, true, {entry, 10, none, 3}, {entry, 400, none, 5}, false, 0, 0},
    {"money, the same stop", 3, true, {entry, 10, none, 3}, {entry, 400, none, 3}, false, 0, 0},
    {"money, nothing held", 3, false, {entry, 10, none, 3}, {entry, 400}, false, 0, 0},
    // Recorded with half a quantity step.
    {"step, market after a stop", 3, true, {entry, 10, none, 3}, {entry, 0.5}, false, 0, 0},
    {"step, a stop at another price", 3, true, {entry, 10, none, 3}, {entry, 0.5, none, 5}, false, 0, 0},
    {"step, nothing held", 3, false, {entry, 10, none, 3}, {entry, 0.5}, false, 0, 0},

    // Recorded from flat, buy stops and sell limits: the second order can be
    // paid at the calling close, but not at its own price. It changes
    // nothing, whatever its distance, on the same bar or on the next.
    {"price, a buy stop after a stop", 3, false, {entry, 100, none, 5}, {entry, 199, none, 3}, false, 100, 5, Sides::Buy},
    {"price, a buy stop after a stop, same bar", 3, false, {entry, 100, none, 5}, {entry, 199, none, 3}, true, 100, 5, Sides::Buy},
    {"price, a further buy stop", 3, false, {entry, 100, none, 3}, {entry, 199, none, 5}, true, 100, 3, Sides::Buy},
    {"price, the same buy stop", 3, false, {entry, 100, none, 3}, {entry, 199, none, 3}, true, 100, 3, Sides::Buy},
    {"price, a sell limit after a limit", 3, false, {entry, 100, -5, none}, {entry, 199, -3, none}, false, 100, -5, Sides::Sell},
    {"price, a sell limit after a limit, same bar", 3, false, {entry, 100, -5, none}, {entry, 199, -3, none}, true, 100, -5, Sides::Sell},
    {"price, the same sell limit", 3, false, {entry, 100, -3, none}, {entry, 199, -3, none}, true, 100, -3, Sides::Sell},
    // The same second call after an order of another kind is no change.
    {"price, a buy stop after a stop-limit", 3, false, {entry, 100, 5, 4}, {entry, 199, none, 3}, false, 0, 0, Sides::Buy},
    {"price, a buy stop after a market order", 3, false, {entry, 100}, {entry, 199, none, 3}, true, 0, 0, Sides::Buy},
    {"price, a sell limit after a market order", 3, false, {entry, 100}, {entry, 199, -3, none}, true, 0, 0, Sides::Sell},
    {"price, a buy stop after a limit", 3, false, {entry, 100, -3, none}, {entry, 199, none, 3}, true, 0, 0, Sides::Buy},
    {"price, a sell limit after a stop", 3, false, {entry, 100, none, 3}, {entry, 199, -3, none}, true, 0, 0, Sides::Sell},
    // A second stop that can be paid replaces the first. One that costs too
    // much at the calling close ends it.
    {"a smaller buy stop", 3, false, {entry, 100, none, 5}, {entry, 40, none, 3}, false, 40, 3, Sides::Buy},
    {"a smaller sell limit", 3, false, {entry, 100, -5, none}, {entry, 40, -3, none}, false, 40, -3, Sides::Sell},
    {"a buy stop too dear at the close", 3, false, {entry, 100, none, 5}, {entry, 220, none, 3}, false, 0, 0, Sides::Buy},

    // Derived from the same rule, not measured.
    {"plain order, money", 1, true, {order, 10, none, 3}, {order, 400}, false, 0, 0},
    {"plain order, money, the same stop", 1, true, {order, 10, none, 3}, {order, 400, none, 3}, false, 0, 0},
    {"plain order, step", 1, true, {order, 10, none, 3}, {order, 0.5}, false, 0, 0},
    {"plain order, price, a buy stop after a stop", 3, false, {order, 100, none, 5}, {order, 199, none, 3}, false, 100, 5, Sides::Buy},
    {"plain order after an entry, price", 3, false, {entry, 100, none, 5}, {order, 199, none, 3}, false, 0, 0, Sides::Buy},
    {"entry after a plain order, price", 3, false, {order, 100, none, 5}, {entry, 199, none, 3}, false, 0, 0, Sides::Buy},
    {"entry after a plain order, cap", 1, true, {order, 10, none, 3}, {entry, 10}, false, 0, 0},
    {"direction not allowed", 3, false, {entry, 10, none, 3}, {entry, 10}, false, 0, 0, Sides::Both, Setting::OneDirection},
    {"price with slippage, two market orders", 3, false, {entry, 100}, {entry, 199}, true, 100, 1, Sides::Buy, Setting::Slippage},
};

std::string line(double units, double price) {
    return std::to_string(units + 0.0) + " at " + std::to_string(price) + "; ";
}

bool check(const Row& row, double side) {
    Book book(row, side);
    // After the calls the price reaches every level, first above, then below.
    const std::vector<Bar> bars{flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100),
                                bar(4, 100, 107, 100, 100), bar(5, 100, 100, 93, 100), flat(6, 100)};
    const bool done = book.completed(bars);
    std::string got, want;
    for (const auto& fill : book.fills)
        if (fill.id == "A") got += line(side * fill.opened, fill.price);
    if (row.units > 0) want = line(row.units, close_price + side * row.level);
    const double held = row.held ? side * 10 : 0;
    const bool compared = done && book.position == held;
    if (compared && got == want) return true;
    std::cerr << (compared ? "FAIL " : "NOT COMPARED ") << row.name << (side > 0 ? ", buy" : ", sell")
              << ": held " << book.position << '/' << held << ", got " << got << "expected " << want
              << "error '" << book.last_error() << "'\n";
    return false;
}
} // namespace

int main() {
    int ran = 0, failed = 0;
    for (const auto& row : rows)
        for (const double side : {1.0, -1.0}) {
            if (row.sides == (side > 0 ? Sides::Sell : Sides::Buy)) continue;
            ++ran;
            failed += !check(row, side);
        }
    std::cerr << "ran " << ran << " failed " << failed << " skipped 0\n";
    return failed ? 1 : 0;
}
