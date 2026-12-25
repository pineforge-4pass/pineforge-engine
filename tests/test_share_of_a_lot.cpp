// SPDX-License-Identifier: Apache-2.0
// How many whole steps the share of a lot has, for a close and for an exit.
// "Count a share from the lot's original units, sign and all, and cut it
// towards zero to whole steps" (docs/order-machine.md, rule 10). "The percent
// counts as the number that the script holds, exactly", and "a share that comes
// to nothing is one step" (the same place).
//
// Nothing is rounded before the cut. The double for 33.3 lies a hair below 33.3,
// so 33.3 percent of 10,000 steps is 3,329. A trade list recorded on TradingView
// has that size. Counting the percent by its digits, or adding a little before
// the cut, gives 3,330.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr double price = 100;
constexpr int bars = 4;

struct Row {
    const char* name;
    double units;  // what the one lot holds
    double step;
    std::vector<double> percents;    // one exit for each, all made on one bar
    std::vector<long long> closes;   // the steps that each of them trades
};

const std::vector<Row> rows = {
    // Recorded on TradingView: three exits, and 0.0003 is left.
    {"33.3, 33.3 and 33.4 percent of 1 at steps of 0.0001", 1, 0.0001, {33.3, 33.3, 33.4}, {3'329, 3'329, 3'339}},
    // Recorded on TradingView: 99,999.9999 steps trade 99,999.
    {"99.9999999 percent of 100,000", 100'000, 1, {99.9999999}, {99'999}},
    // The same rule without a recording. 1.16.0 closed 3.
    {"0.3 percent of 1,000", 1'000, 1, {0.3}, {2}},
    // The number for half of the lot is exact, and so is its share.
    {"50 percent of 0.0006 at steps of 0.0001", 0.0006, 0.0001, {50}, {3}},
    // At least one step.
    {"0.3 percent of 100", 100, 1, {0.3}, {1}},
};

long long steps(double units, double step) { return std::llround(units / step); }

class Book final : public source::PineStrategyHost {
public:
    Book(const Row& row, bool exit, bool is_long) : row_(row), exit_(exit), is_long_(is_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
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
        int number = 0;
        for (const double percent : row_.percents) {
            // The limit is the flat price, so an exit trades at the next opening like a close.
            if (exit_)
                strategy_exit("x" + std::to_string(++number), "a", price, omitted, omitted, omitted, omitted, percent);
            else
                strategy_close("a", "", omitted, percent);
        }
    }

    double held = 0;

private:
    const Row& row_;
    bool exit_, is_long_;
};

bool check(const Row& row, bool exit, bool is_long) {
    const char* call = exit ? "exit" : "close";
    const char* side = is_long ? "long" : "short";
    const long long sign = is_long ? 1 : -1, lot = steps(row.units, row.step);
    std::vector<Bar> feed;
    for (int i = 1; i <= bars; ++i) feed.push_back({price, price, price, price, 1, 60'000LL * i});
    Book book(row, exit, is_long);
    book.run(feed.data(), bars, "1", "1");
    if (steps(book.held, row.step) != sign * lot) {
        std::printf("NOT COMPARED %s of %s, %s: expected %lld steps held at the call, got %lld, error '%s'\n", call,
                    row.name, side, sign * lot, steps(book.held, row.step), book.last_error().c_str());
        return false;
    }

    std::vector<long long> closed;
    for (int i = 0; i < book.trade_count(); ++i) closed.push_back(steps(book.get_trade(i).qty, row.step));
    long long left = lot;
    for (const long long part : row.closes) left -= part;
    const long long remains = sign * steps(book.live_position_size(), row.step);
    if (book.last_run_status() == 0 && closed == row.closes && remains == left) {
        std::printf("PASS %s of %s, %s\n", call, row.name, side);
        return true;
    }
    std::printf("FAIL %s of %s, %s: status %d, %lld steps left, expected %lld, error '%s'; steps closed:", call,
                row.name, side, book.last_run_status(), remains, left, book.last_error().c_str());
    for (const long long part : closed) std::printf(" %lld", part);
    std::printf("; expected:");
    for (const long long part : row.closes) std::printf(" %lld", part);
    std::printf("\n");
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows)
        for (const bool is_long : {true, false}) {
            ok = check(row, true, is_long) && ok;
            // A second close of one entry on the same bar is another question than the size of a share.
            if (row.percents.size() == 1) ok = check(row, false, is_long) && ok;
        }
    return ok ? 0 : 1;
}
