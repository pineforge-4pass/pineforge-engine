// SPDX-License-Identifier: Apache-2.0
// A script reads its position and the default size of an order in the units that its money
// takes. The report's rows keep the sizes as booked. Only a very large size shows the difference.
#include <pineforge/order_money.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
using order_machine::Steps;

constexpr double absent = std::numeric_limits<double>::quiet_NaN();

struct Script : source::PineStrategyHost {
    explicit Script(double step, QtyType kind = QtyType::FIXED, double size = 1) {
        source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 0;
        config.pyramiding = 10;
        config.default_qty_type = static_cast<int>(kind);
        config.default_qty_value = size;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", step);
    }
    // What the first bar sends trades at 8, what the second sends at 9.
    bool plays(const char* name) {
        const Bar bars[] = {
            {8, 8, 8, 8, 1,  60000},
            {8, 9, 8, 9, 1, 120000},
            {9, 9, 9, 9, 1, 180000},
        };
        run(bars, 3, "1", "1");
        if (!last_run_status() && last_error().empty() && script_bars_processed() == 3) return true;
        std::cerr << name << " NOT COMPARED: status " << last_run_status() << "/0 error '" << last_error()
                  << "'/'' bars " << script_bars_processed() << "/3\n";
        return false;
    }
};

struct Row {
    const char* name;
    double step;
    double order; // units
    double reads;
    double listed;
};

// "N the whole number nearest to (k × step) / 1e-8", "each result on the way as a double", and
// from 2^51 on the quotient itself is N (docs/order-machine.md). That was recorded on
// TradingView. The sizes here are made up, and what they come to follows from it.
constexpr Row rows[] = {
    // A script that holds these 210000000008 units reads a last bit less. "The rows of the report
    // write the whole steps as a decimal" (the same page), which is the size as the script named
    // it.
    {"a last bit less", 1, 210'000'000'008, 210'000'000'007.99997, 210'000'000'008},
    // The quotient is 2370886150920000.5 and stays. Rounded it would read 23708861.50920001.
    {"above 2^51", 0.0001, 23'708'861.5092, 23'708'861.509200007, 23'708'861.5092},
    // The quotient is 2251799812910000.25. Left alone it would read 22517998.129100002.
    {"below 2^51", 0.0001, 22'517'998.1291, 22'517'998.1291, 22'517'998.1291},
    // An ordinary script reads what its report lists.
    {"one unit", 1, 1, 1, 1},
};

struct Reader final : Script {
    Reader(const Row& row, bool is_long) : Script(row.step), row(row), is_long(is_long) {}

    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() == 0) strategy_order("lot", is_long, row.order);
        if (pine_bar_index() == 1) {
            position = signed_position_size();
            average = position_avg_price();
            profit = open_profit(bar.close);
            most = max_contracts_held_all();
            open_size = open_trade_size(0);
            strategy_close_all();
        }
        if (pine_bar_index() == 2) closed_size = closed_trade_size(0);
    }

    const Row& row;
    bool is_long;
    double position = absent, average = absent, profit = absent, most = absent;
    double open_size = absent, closed_size = absent;
};

bool check(const Row& row, bool is_long) {
    Reader script(row, is_long);
    if (!script.plays(row.name)) return false;
    if (script.trade_count() != 1) {
        std::cerr << row.name << " NOT COMPARED: closed rows " << script.trade_count() << "/1\n";
        return false;
    }
    const auto trade = script.get_trade(0);
    const double read = is_long ? row.reads : -row.reads;
    const struct {
        const char* name;
        double got, expected;
    } facts[] = {
        {"position", script.position, read},
        // Derived: no recording names the last digit of the average price, the open profit,
        // the largest position or a trade's size. They follow the position.
        {"average price", script.average, 8},
        {"open profit", script.profit, read},
        {"largest position", script.most, row.reads},
        {"size of the open trade", script.open_size, read},
        {"size of the closed trade", script.closed_size, read},
        {"report's row, profit", trade.pnl, read},
        {"report's row, size", trade.qty, row.listed},
    };
    bool good = true;
    for (const auto& fact : facts) {
        if (fact.got == fact.expected) continue;
        std::cerr << row.name << (is_long ? ", long" : ", short") << " FAIL: " << fact.name << ' '
                  << fact.got << '/' << fact.expected << '\n';
        good = false;
    }
    return good;
}

// strategy.default_entry_qty answers in the same units, with a declared size and with the units
// that the declared cash buys at the price of 8. The rule was recorded on TradingView: a very
// large size is the whole units over 1e-8, not rounded, times 1e-8.
struct Quoter final : Script {
    Quoter(const Row& row, QtyType kind)
        : Script(row.step, kind, kind == QtyType::CASH ? row.order * 8 : row.order) {}

    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() == 0) quote = default_entry_qty(bar.close);
    }

    double quote = absent;
};

bool quotes(const Row& row) {
    bool good = true;
    for (const auto kind : {QtyType::FIXED, QtyType::CASH}) {
        Quoter script(row, kind);
        if (!script.plays(row.name)) return false;
        if (script.quote == row.reads) continue;
        std::cerr << row.name << " FAIL: the default size" << (kind == QtyType::CASH ? " in cash " : " in units ")
                  << script.quote << '/' << row.reads << '\n';
        good = false;
    }
    return good;
}

// On a step of 0.0001 a script holds so many steps and orders its own position and one unit more.
// The size is cut to whole steps by its digits, so what fills shows the last digit of the position:
// 1.0047, 1.0089000000000001 and 1.0038. The rule was recorded on TradingView, these
// counts are made up. A position read as the double nearest to 1.0089 would fill 20,088 steps.
struct NextOrder {
    int held, fills; // steps
};
constexpr NextOrder next_orders[] = {{10'047, 20'046}, {10'089, 20'089}, {10'038, 20'038}};

struct Follower final : Script {
    explicit Follower(int held) : Script(step), held(held) {}

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_order("unit", true, 1);
            strategy_order("steps", true, (held - 10'000) / 10'000.0);
        }
        if (pine_bar_index() == 1) strategy_order("next", true, std::abs(signed_position_size()) + 1);
        if (pine_bar_index() == 2) filled = open_trade_size(2);
    }

    static constexpr double step = 0.0001;
    int held;
    double filled = absent;
};

bool check(const NextOrder& row) {
    Follower script(row.held);
    if (!script.plays("next order")) return false;
    if (std::abs(script.filled / Follower::step - row.fills) < 0.5) return true;
    std::cerr << "next order FAIL: behind " << row.held << " steps it fills " << script.filled
              << " units, not " << row.fills << " steps\n";
    return false;
}

// Below ten million units the position and the report's rows have the same bits, so an ordinary
// script reads and reports what it did when both went by the count alone. N worked out by its
// definition (above) says that number as well.
bool ordinary() {
    std::size_t compared = 0;
    for (const double step : {1e-8, 1e-6, 1e-5, 0.0001, 0.001, 0.01, 0.1, 0.25, 1.0, 5.0, 100.0}) {
        const order_action::SizeStep grid(step);
        for (Steps count = 1; static_cast<double>(count) * step < 1e7; count += 1 + count / 1000) {
            const double booked = order_machine::book_units(count, grid);
            const double read = order_machine::money_units(count, grid, grid.arithmetic());
            const double defined = std::round(static_cast<double>(count) * step / 1e-8) * 1e-8;
            ++compared;
            if (read == booked && read == defined) continue;
            std::cerr << "ordinary FAIL: " << count << " steps of " << step << " read " << read << '/'
                      << booked << ", by the definition " << defined << '\n';
            return false;
        }
    }
    if (compared > 10'000) return true;
    std::cerr << "ordinary NOT COMPARED: only " << compared << " sizes\n";
    return false;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    bool good = ordinary();
    for (const auto& row : rows) {
        for (const bool is_long : {true, false}) good = check(row, is_long) && good;
        good = quotes(row) && good;
    }
    for (const auto& row : next_orders) good = check(row) && good;
    return good ? 0 : 1;
}
