// SPDX-License-Identifier: Apache-2.0
// How many whole steps the share of a lot has, for a close and for an exit.
// The percent counts by the digits it is written with: 0.3 percent of 1,000
// units is 3, though the double for 0.3 is a hair smaller. A share that ends a
// millionth of a step or less below a whole step has that step, as in 1.16.0.
// The sentences quoted below are from docs/order-machine.md.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr double price = 100;
constexpr int bars = 4;

struct Row {
    const char* name;
    double units;   // what the one lot holds
    double percent;
    double closes;  // the units that trade
    double step = 1;
};

const Row rows[] = {
    {"0.3 percent of 1,000", 1000, 0.3, 3},
    {"28.7 percent of 1,000", 1000, 28.7, 287},
    {"33.3 percent of 1,000", 1000, 33.3, 333},
    {"99.9 percent of 5,000", 5000, 99.9, 4995},
    // 10,000,000,000,000,000 steps, more than a double tells apart one by one.
    {"0.3 percent of 1,000,000,000,000 at steps of 0.0001", 1e12, 0.3, 3e9, 0.0001},
    // The script's own product is 56.99999999999999.
    {"0.57 * 100 percent of 100", 100, 0.57 * 100, 57},
    // Recorded on TradingView: 99,999.9999 steps trade 99,999.
    {"99.9999999 percent of 100,000", 100'000, 99.9999999, 99'999},
    // "Cut it to whole steps, with a minimum of one step"
    {"0.3 percent of 100", 100, 0.3, 1},
};

class Book final : public source::PineStrategyHost {
public:
    Book(const Row& row, bool exit, bool is_long, bool any) : row_(row), exit_(exit), is_long_(is_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.close_entries_rule_any = any;
        config.initial_capital = 1e6;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", row.step);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_order("a", is_long_, row_.units);
        if (bar != 1) return;
        held = live_position_size();
        // The limit is the flat price, so the exit trades at the next opening like the close.
        if (exit_) strategy_exit("x", "a", price, omitted, omitted, omitted, omitted, row_.percent);
        else strategy_close("a", "", omitted, row_.percent);
    }

    double held = 0;

private:
    const Row& row_;
    bool exit_, is_long_;
};

bool check(const Row& row, bool exit, bool is_long, bool any) {
    const char* call = exit ? "exit" : "close";
    const char* side = is_long ? any ? "long, ANY" : "long" : any ? "short, ANY" : "short";
    const double sign = is_long ? 1 : -1;
    std::vector<Bar> feed;
    for (int i = 1; i <= bars; ++i) feed.push_back({price, price, price, price, 1, 60'000LL * i});
    Book book(row, exit, is_long, any);
    book.run(feed.data(), bars, "1", "1");
    if (book.held != sign * row.units) {
        std::printf("NOT COMPARED %s of %s, %s: expected %.4f units held at the call, got %.4f, error '%s'\n",
                    call, row.name, side, sign * row.units, book.held, book.last_error().c_str());
        return false;
    }

    double closed = 0;
    for (int i = 0; i < book.trade_count(); ++i) closed += book.get_trade(i).qty;
    const double left = sign * (row.units - row.closes);
    if (book.last_run_status() == 0 && closed == row.closes && book.live_position_size() == left) {
        std::printf("PASS %s of %s, %s\n", call, row.name, side);
        return true;
    }
    std::printf("FAIL %s of %s, %s: expected %.4f units closed and %.4f left, got status %d, "
                "%.4f closed and %.4f left, error '%s'\n",
                call, row.name, side, row.closes, left, book.last_run_status(), closed,
                book.live_position_size(), book.last_error().c_str());
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows)
        for (const bool exit : {false, true})
            for (const bool is_long : {true, false})
                for (const bool any : {false, true}) ok = check(row, exit, is_long, any) && ok;
    return ok ? 0 : 1;
}
