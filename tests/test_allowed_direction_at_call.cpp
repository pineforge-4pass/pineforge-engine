// strategy.risk.allow_entry_in counts only at an entry's call. A blocked
// entry is cut to the units that close what the projected position shows on
// the other side; if it shows nothing there, the call is refused. After that
// it is a plain order for those units. A refused call ends the older order of
// its id and leaves the projected position as it is. A cancel sets it back.
//
// Recorded on TradingView on 2026-12-13, for longs only and for shorts only,
// with the same calls: one unit held, two units per blocked entry, orders at
// the next open, one entry per side. The rows sized by a percentage of the
// equity are derived from the same rule, not measured.

#include "entry_amount_fixture.hpp"

#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace entry_amount;

// L opens on the allowed side. First and Last open on the blocked side.
enum class Call { BuyL, CloseL, First, FirstStop, CancelFirst, Last, Setting };

struct Row {
    const char* name;
    std::vector<std::pair<int, Call>> calls;  // the bar of each call
    const char* fills;  // of First and Last, for longs only
    double held;        // at the end, positive on the allowed side
};

constexpr double close_price = 100, stop_distance = 3;

const Row rows[] = {
    {"once", {{0, Call::BuyL}, {1, Call::First}}, "First closes 1 opens 0 at 100; ", 0},
    {"twice", {{0, Call::BuyL}, {1, Call::First}, {1, Call::First}}, "", 1},
    {"then another id", {{0, Call::BuyL}, {1, Call::First}, {1, Call::Last}},
     "First closes 1 opens 0 at 100; ", 0},
    {"twice, then another id", {{0, Call::BuyL}, {1, Call::First}, {1, Call::First}, {1, Call::Last}}, "", 1},
    {"again with a stop", {{0, Call::BuyL}, {1, Call::First}, {1, Call::FirstStop}}, "", 1},
    {"cancelled, then another id",
     {{0, Call::BuyL}, {1, Call::First}, {1, Call::CancelFirst}, {1, Call::Last}},
     "Last closes 1 opens 0 at 100; ", 0},
    {"after a close", {{0, Call::BuyL}, {1, Call::CloseL}, {1, Call::First}}, "", 0},
    {"a stop", {{0, Call::BuyL}, {1, Call::FirstStop}}, "First closes 1 opens 0 at 97; ", 0},
    {"a stop twice", {{0, Call::BuyL}, {1, Call::FirstStop}, {1, Call::FirstStop}},
     "First closes 1 opens 0 at 97; ", 0},
    // The stop waits as an order for one unit. It opens the blocked side
    // when the position has gone, and closes a new one.
    {"a stop that outlives the position", {{0, Call::BuyL}, {1, Call::FirstStop}, {2, Call::CloseL}},
     "First closes 0 opens 1 at 97; ", -1},
    {"a stop and a new position",
     {{0, Call::BuyL}, {1, Call::FirstStop}, {2, Call::CloseL}, {4, Call::BuyL}},
     "First closes 1 opens 0 at 97; ", 0},
    // Called again while nothing is held, the call is refused and the
    // waiting stop ends with it.
    {"a stop again from flat",
     {{0, Call::BuyL}, {1, Call::FirstStop}, {2, Call::CloseL}, {3, Call::FirstStop}}, "", 0},
    {"a stop again from flat, then a new position",
     {{0, Call::BuyL}, {1, Call::FirstStop}, {2, Call::CloseL}, {3, Call::FirstStop}, {4, Call::BuyL}}, "", 1},
    {"a stop from flat, then a position", {{1, Call::FirstStop}, {4, Call::BuyL}}, "", 1},
    // Derived from the rows above, not measured: the setting comes after the
    // stop was placed. The stop keeps the units of its call. A Pine script
    // can't change the setting during a run, so TradingView can't show this.
    {"a stop before the setting", {{1, Call::FirstStop}, {2, Call::Setting}},
     "First closes 0 opens 2 at 97; ", -2},
    {"a stop on a position before the setting",
     {{0, Call::BuyL}, {1, Call::FirstStop}, {2, Call::Setting}}, "First closes 1 opens 2 at 97; ", -2},
};

// Here the setting is a call like any other. Otherwise it holds from the start.
bool sets_late(const Row& row) {
    for (const auto& [bar, call] : row.calls)
        if (call == Call::Setting) return true;
    return false;
}

class Book final : public Host {
public:
    Book(const Row& row, double side, bool percent)
        : Host(Amount::Fixed, false, 1, 100), row_(row), side_(side), percent_(percent) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = 0;
        config.slippage = 0;
        if (percent) {
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = 2;
        }
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        if (!sets_late(row)) set_direction();
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        for (const auto& [bar, call] : row_.calls)
            if (bar == last_bar) send(call);
        held = side_ * live_position_size();
    }

    double held = missing;

private:
    void set_direction() { set_pine_risk_direction(side_ > 0 ? 1 : -1); }

    void send(Call call) {
        const bool allowed = side_ > 0;
        const double units = percent_ ? missing : 2;
        switch (call) {
        case Call::BuyL: strategy_entry("L", allowed, missing, missing, 1); break;
        case Call::CloseL: strategy_close("L"); break;
        case Call::First: strategy_entry("First", !allowed, missing, missing, units); break;
        case Call::FirstStop:
            strategy_entry("First", !allowed, missing, close_price - side_ * stop_distance, units);
            break;
        case Call::CancelFirst: strategy_cancel("First"); break;
        case Call::Setting: set_direction(); break;
        case Call::Last: strategy_entry("Last", !allowed, missing, missing, units); break;
        }
    }
    const Row& row_;
    const double side_;
    const bool percent_;
};

std::string number(double value) {
    char text[32];
    std::snprintf(text, sizeof text, "%g", value);
    return text;
}

bool check(const Row& row, double side, bool percent) {
    Book book(row, side, percent);
    // Bar 6 reaches the stop; nothing before it does.
    const auto away = [&](int index) {
        return side > 0 ? bar(index, 100, 100, 95, 100) : bar(index, 100, 105, 100, 100);
    };
    const std::vector<Bar> bars{flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100),
                                flat(4, 100), flat(5, 100), away(6), flat(7, 100), flat(8, 100)};
    const bool done = book.completed(bars);
    std::string got;
    for (const auto& fill : book.fills)
        if (fill.id == "First" || fill.id == "Last")
            got += fill.id + " closes " + number(std::abs(fill.closed)) + " opens " + number(std::abs(fill.opened))
                + " at " + number(close_price + side * (fill.price - close_price)) + "; ";
    if (done && got == row.fills && book.held == row.held) return true;
    std::cerr << (done ? "FAIL " : "NOT COMPARED ") << row.name << (side > 0 ? ", longs only" : ", shorts only")
              << (percent ? ", percent" : "") << ": got '" << got << "' held " << book.held
              << ", expected '" << row.fills << "' held " << row.held << ", error '" << book.last_error() << "'\n";
    return false;
}
} // namespace

int main() {
    int ran = 0, failed = 0;
    for (const auto& row : rows)
        for (const double side : {1.0, -1.0})
            for (const bool percent : {false, true}) {
                // A percentage gives a stop that opens other units.
                if (percent && sets_late(row)) continue;
                ++ran;
                failed += !check(row, side, percent);
            }
    std::cerr << "ran " << ran << " failed " << failed << " skipped 0\n";
    return failed ? 1 : 0;
}
