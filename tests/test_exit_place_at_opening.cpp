// SPDX-License-Identifier: Apache-2.0
// Two sales are called on one bar while the position is flat, and one tick
// reaches both after the lot has opened. Measured on TradingView with owned
// scripts (2026-12-22): an exit takes its place in the queue when its lot
// opens. Two exits then follow the order of their calls, by price or by
// distance, and a plain order called before the opening is ahead of both.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double opening = 100, lot = 6;

struct Sale {
    enum Kind { Limit, Profit, Plain } kind;
    double units;
    double ticks; // past the opening price, on the winning side
};

struct Sold {
    std::string id;
    double units, price;
    int bar;
};

struct Row {
    const char* name;
    Sale first, second;      // in the order of the calls
    std::vector<Sold> fills; // in the order of the fills
    double left;             // below zero once the position has turned
};

struct Script final : source::PineStrategyHost {
    Script(const Row& row, bool buy) : row(row), buy(buy) {
        source::PineStrategyConfig config;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    const Row& row;
    const bool buy;
    std::vector<Sold> fills;

    // The short rows are the long ones reflected about the opening price.
    double price(double p) const { return buy ? p : 2 * opening - p; }
    Bar bar(int i, double open, double high, double low, double close) const {
        return {price(open), price(buy ? high : low), price(buy ? low : high),
                price(close), 100, (i + 1) * 60'000LL};
    }

    void send(const Sale& sale) {
        const double level = price(opening + sale.ticks);
        switch (sale.kind) {
        case Sale::Limit:
            strategy_exit("limit", "lot", level, none, none, none, none, none, {}, sale.units);
            break;
        case Sale::Profit:
            strategy_exit("profit", "lot", none, none, none, none, none, none, {}, sale.units, {}, sale.ticks);
            break;
        case Sale::Plain:
            strategy_order("plain", !buy, sale.units, level);
            break;
        }
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("lot", buy, none, none, lot);
        send(row.first);
        send(row.second);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label == "lot") return;
        fills.push_back({fill.request().label, fill.filled_working, fill.resolved_price, fill.interval_index()});
    }
};

bool check(const Row& row, bool buy) {
    Script s(row, buy);
    const Bar bars[] = {s.bar(0, 100, 101, 99, 100), s.bar(1, opening, 101, 99, 100),
                        s.bar(2, 101, 110, 100, 103)};
    s.run(bars, 3, "1", "1");
    const double left = (buy ? 1 : -1) * s.physical_position().signed_units;
    bool ok = !s.last_run_status() && s.last_error().empty() && s.script_bars_processed() == 3
        && s.fills.size() == row.fills.size() && left == row.left;
    for (std::size_t i = 0; ok && i < row.fills.size(); ++i) {
        const auto& got = s.fills[i];
        const auto& want = row.fills[i];
        ok = got.id == want.id && got.units == want.units
            && got.price == s.price(want.price) && got.bar == want.bar;
    }
    std::cout << (ok ? "PASS " : "FAIL ") << row.name << (buy ? ", long:" : ", short:");
    for (const auto& got : s.fills)
        std::cout << ' ' << got.id << ' ' << got.units << " at " << got.price << " on bar " << got.bar << ';';
    std::cout << " left " << left << '/' << row.left << ' ' << s.last_error() << '\n';
    return ok;
}
} // namespace

int main() {
    // 108 is due for both sales. In the last two rows the plain order sells
    // more than the lot, so the exit has nothing left to close.
    const Row rows[] = {
        {"exit by limit, then exit by profit", {Sale::Limit, 2, 8}, {Sale::Profit, 3, 8},
         {{"limit", 2, 108, 2}, {"profit", 3, 108, 2}}, 1},
        {"exit by profit, then exit by limit", {Sale::Profit, 3, 8}, {Sale::Limit, 2, 8},
         {{"profit", 3, 108, 2}, {"limit", 2, 108, 2}}, 1},
        {"exit by profit, then plain order", {Sale::Profit, lot, 8}, {Sale::Plain, 8, 8},
         {{"plain", 8, 108, 2}}, -2},
        {"plain order, then exit by profit", {Sale::Plain, 8, 8}, {Sale::Profit, lot, 8},
         {{"plain", 8, 108, 2}}, -2},
    };
    bool ok = true;
    for (const auto& row : rows)
        for (const bool buy : {true, false}) ok &= check(row, buy);
    // At different prices the nearer one goes first, whatever the calls' order.
    ok &= check({"nearer price first", {Sale::Limit, 2, 9}, {Sale::Profit, 3, 7},
                 {{"profit", 3, 107, 2}, {"limit", 2, 109, 2}}, 1}, true);
    return ok ? 0 : 1;
}
