// SPDX-License-Identifier: Apache-2.0
// A script buys more than eight million units at a time, sells a part of its oldest entry and
// closes everything. As doubles the parts don't add up: 12000000.1 and 9000000.1 less 250000.1
// come to 20750000.099999998, and a close for that would leave 0.0000000019 units of the last
// entry. That rest would be a trade of its own, and pyramiding would refuse the entry that comes
// later. On TradingView such an entry fills (recorded). The sizes here are made up. The book
// counts whole steps, so nothing stays.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

struct Row {
    const char* name;
    double step;
    std::vector<double> entries, sales; // units
    int trades;                         // in the list behind the close of everything
};

const Row rows[] = {
    {"twelve and nine million units", 0.1, {12'000'000.1, 9'000'000.1}, {250'000.1}, 3},
    // As doubles the last bit is on the other side here, and in the next row: the close would ask
    // for more than the lots hold.
    {"forty-five and fifty-two million units", 0.1, {45'000'000.1, 52'000'000.1}, {3'000'000.1}, 3},
    {"a step of 0.0001", 0.0001, {12'000'000.2345, 9'500'000.1357}, {1'250'000.9753}, 3},
    // The second sale takes the 11750000 units left of the first entry and 1250000.2 of the next.
    {"three entries and two unlike sales", 0.1, {12'000'000.1, 9'000'000.1, 10'500'000.7},
     {250'000.1, 13'000'000.2}, 5},
};

// One order on each bar, and it fills at the close of that bar: the entries, the sales, the
// close of everything and the entries again. The next bar reads what it did.
struct Script final : source::PineStrategyHost {
    Script(const Row& row, bool is_long) : row(row), is_long(is_long) {
        source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 1;
        config.initial_capital = 1e12;
        config.pyramiding = static_cast<int>(row.entries.size());
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", row.step);
    }

    std::size_t closes_at() const { return row.entries.size() + row.sales.size(); }

    void on_source_bar(const Bar&) override {
        const auto bar = static_cast<std::size_t>(pine_bar_index());
        const auto entries = row.entries.size();
        if (bar < entries) {
            enter(bar);
        } else if (bar < closes_at()) {
            strategy_order("sale", !is_long, row.sales[bar - entries]);
        } else if (bar == closes_at()) {
            held = steps();
            strategy_close_all();
        } else {
            if (bar == closes_at() + 1) {
                left = pyramid_entries_.size();
                trades = trade_count();
            }
            if (bar <= closes_at() + entries) enter(bar - closes_at() - 1);
            again = steps();
            lots = pyramid_entries_.size();
        }
    }

    void enter(std::size_t place) {
        const double none = std::numeric_limits<double>::quiet_NaN();
        strategy_entry("entry " + std::to_string(place), is_long, none, none, row.entries[place]);
    }
    std::int64_t steps() const {
        return std::llround((is_long ? signed_position_size() : -signed_position_size()) / row.step);
    }

    const Row& row;
    bool is_long;
    std::int64_t held = 0, again = 0;
    std::size_t left = 0, lots = 0;
    int trades = 0;
};

bool check(const Row& row, bool is_long) {
    Script script(row, is_long);
    std::vector<Bar> bars;
    const std::size_t count = script.closes_at() + row.entries.size() + 2;
    for (std::size_t i = 0; i < count; ++i)
        bars.push_back({10, 10, 10, 10, 1, static_cast<std::int64_t>(i + 1) * 60'000});
    script.run(bars.data(), static_cast<int>(count), "1", "1");
    const std::string name = row.name + std::string(is_long ? ", long" : ", short");
    if (script.last_run_status() || !script.last_error().empty()
        || script.script_bars_processed() != static_cast<int>(count)) {
        std::cerr << name << " NOT COMPARED: status " << script.last_run_status() << "/0 error '"
                  << script.last_error() << "'/'' bars " << script.script_bars_processed() << '/' << count << '\n';
        return false;
    }
    std::int64_t bought = 0, sold = 0;
    for (const double units : row.entries) bought += std::llround(units / row.step);
    for (const double units : row.sales) sold += std::llround(units / row.step);
    const auto entries = static_cast<std::int64_t>(row.entries.size());
    const struct {
        const char* name;
        std::int64_t got, expected;
    } facts[] = {
        {"steps held at the close", script.held, bought - sold},
        {"trades still open behind it", static_cast<std::int64_t>(script.left), 0},
        {"trades in the list behind it", script.trades, row.trades},
        {"steps held at the end", script.again, bought},
        {"trades open at the end", static_cast<std::int64_t>(script.lots), entries},
    };
    bool good = true;
    for (const auto& fact : facts) {
        if (fact.got == fact.expected) continue;
        std::cerr << name << " FAIL: " << fact.name << ' ' << fact.got << '/' << fact.expected << '\n';
        good = false;
    }
    return good;
}
} // namespace

int main() {
    bool good = true;
    for (const auto& row : rows)
        for (const bool is_long : {true, false}) good = check(row, is_long) && good;
    return good ? 0 : 1;
}
