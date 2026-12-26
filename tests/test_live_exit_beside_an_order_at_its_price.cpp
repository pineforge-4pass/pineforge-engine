// SPDX-License-Identifier: Apache-2.0
// Several orders wait at one price, and a single trade of a live run jumps over it. The first to trade
// cuts a lot, so the exit of that lot, which waits there too, gets fewer units. It has met its price
// all the same: "All orders that are due at one place with one price trade first", and "on a move from
// 100 to 95 a resting bid pays 98" (docs/order-machine.md, rule 13). So each of them trades at the
// price for which it waits, and none at the price of the trade behind it.
// The prices are made up.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;

// A lot of 8 units from 100. Prices are ticks in its favour, counted from there. At the last close of
// the history all orders are sent, each with its limit at 4. The live bar has three trades: 0, 2 and 7.
constexpr double lot_units = 8;
constexpr int target = 4, trades[] = {0, 2, 7};

struct Row {
    const char* name;
    std::vector<double> orders; // units of the plain orders that take from the lot
    std::vector<double> exits;  // percent of the lot for each strategy.exit
    bool exits_first = false;   // called ahead of the plain orders, so they trade first as well
};

const std::vector<Row> rows = {
    {"an order, then the exit", {2}, {100}},
    {"two orders, then the exit", {2, 1}, {100}},
    {"an order, then two exits of half the lot", {2}, {50, 50}},
    // Nothing makes an exit smaller here.
    {"the exit alone", {}, {100}},
    {"two exits of half the lot", {}, {50, 50}},
    {"the exit, then an order", {2}, {100}, true},
};

struct Live final : source::PineStrategyHost {
    const Row& row;
    const int side; // of the lot, 1 for a long
    std::int64_t stamp = 2 * minute;
    std::uint64_t sequence = 0;

    Live(const Row& scene, int direction) : row(scene), side(direction) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    double price(int ticks) const { return 100 + side * ticks; }

    void send_exits() {
        for (std::size_t i = 0; i < row.exits.size(); ++i)
            strategy_exit("exit " + std::to_string(i + 1), "lot", price(target), none, none, none, none, row.exits[i]);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_order("lot", side > 0, lot_units);
        if (pine_bar_index() != 1) return;
        if (row.exits_first) send_exits();
        for (std::size_t i = 0; i < row.orders.size(); ++i)
            strategy_order("order " + std::to_string(i + 1), side < 0, row.orders[i], price(target));
        if (!row.exits_first) send_exits();
    }

    void check(bool ok, const char* step) const {
        if (!ok) throw std::runtime_error(std::string(step) + ": " + last_error());
    }

    // Without markers each trade stands in for a state of the chart, otherwise the marker behind it is one.
    void play(bool marks) {
        const Bar history[] = {{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, minute}};
        check(stream_begin(history, 2, "1", "1"), "begin");
        if (marks) check(stream_push_calculation(price(1), stamp), "the first marker");
        for (const int ticks : trades) {
            check(stream_push_tick({++stamp, ++sequence, price(ticks), 1}), "trade");
            if (marks) check(stream_push_calculation(price(ticks), stamp), "marker");
        }
        check(stream_end(false), "end");
    }

    bool compare(const std::string& name) const {
        double closed = 0;
        bool ok = true;
        for (int i = 0; i < trade_count(); ++i) {
            const auto trade = get_trade(i);
            closed += trade.qty;
            if (trade.exit_price == price(target)) continue;
            std::cerr << "FAIL " << name << ": '" << trade.exit_id << "' closes " << trade.qty << " units at "
                      << trade.exit_price << ", expected " << price(target) << '\n';
            ok = false;
        }
        if (closed == lot_units) return ok;
        std::cerr << "FAIL " << name << ": " << closed << " units closed, expected " << lot_units << '\n';
        return false;
    }
};
} // namespace

int main() {
    bool ok = true;
    for (const int side : {1, -1})
        for (const bool marks : {false, true})
            for (const auto& row : rows) {
                const auto name = std::string(side > 0 ? "long, " : "short, ")
                    + (marks ? "with markers, " : "single trades, ") + row.name;
                try {
                    Live live(row, side);
                    live.play(marks);
                    ok &= live.compare(name);
                } catch (const std::exception& error) {
                    std::cerr << "NOT COMPARED " << name << ": " << error.what() << '\n';
                    ok = false;
                }
            }
    return ok ? 0 : 1;
}
