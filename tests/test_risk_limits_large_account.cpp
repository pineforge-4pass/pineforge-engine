// SPDX-License-Identifier: Apache-2.0
// A risk limit reads the account's equity as it is, not rounded: on 500,000,000,000 two cents still
// decide (docs/order-machine.md, rule 22). Recorded on TradingView in these three shapes. All prices
// are made up.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t first_day = 2'051'222'400'000; // 2035-01-01 00:00 UTC
constexpr std::int64_t day = 24 * 60 * 60'000LL;
constexpr std::int64_t quarter = 15 * 60'000LL;

// Every price is a number of cents in favour of A, counted from 1,000: up for a long and down for a
// short.
struct Prices {
    int day, slot, open, close;
};

struct Closed {
    const char* exit;
    int bar; // one unit of A each time
};

struct Row {
    const char* name;
    double drawdown; // in money, 0 for no such limit
    int losing_days; // 0 for no such limit
    int units;       // of A. The script sells one of two at the third bar's open.
    std::vector<Prices> prices;
    std::vector<Closed> closed;
    std::uint64_t fills; // orders that traded
    int held;            // at the end, with one unit called at the third bar's close
};

struct Book final : source::PineStrategyHost {
    Book(const Row& row, int direction) : side(direction), units(row.units) {
        source::PineStrategyConfig config;
        config.initial_capital = 500'000'000'000;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("qty_step", 1);
        if (row.drawdown) set_pine_risk_max_drawdown(row.drawdown, false);
        if (row.losing_days) set_pine_risk_max_cons_loss_days(row.losing_days);
    }

    double price(int cents) const { return (100'000 + side * cents) / 100.0; }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_order("A", side > 0, units);
        if (bar == 1 && units == 2) strategy_order("cut", side < 0, 1);
        if (bar == 2) strategy_order("later", side > 0, 1);
    }
    std::uint64_t fills() const { return broker_fill_event_seq_; }

    const int side, units;
};

const Row rows[] = {
    // A's two units have lost 2 * 499.99 = 999.98 where one of them is sold, and 2 * 500.01 = 1,000.02.
    {"a drawdown two cents under the limit", 1'000, 0, 2,
     {{0, 0, 0, 0}, {0, 1, 0, 0}, {0, 2, -49'999, -49'999}, {0, 3, -49'999, -49'999}}, {{"cut", 2}}, 3, 2},
    {"a drawdown two cents over the limit", 1'000, 0, 2,
     {{0, 0, 0, 0}, {0, 1, 0, 0}, {0, 2, -50'001, -50'001}, {0, 3, -50'001, -50'001}},
     {{"cut", 2}, {"Close Position (Max Drawdown)", 2}}, 3, 0},
    {"a day that has lost two cents", 0, 1, 1, {{0, 0, 0, 0}, {0, 1, 0, -2}, {1, 0, -2, -2}, {1, 1, -2, -2}},
     {{"Close Position (Max consecutive loss days)", 2}}, 2, 0},
};

const std::string& exit_of(const Trade& trade) {
    return trade.exit_comment.empty() ? trade.exit_id : trade.exit_comment;
}

bool check(const Row& row, int side) {
    Book book(row, side);
    std::vector<Bar> bars;
    for (const auto& p : row.prices) {
        const double open = book.price(p.open), close = book.price(p.close);
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        first_day + p.day * day + p.slot * quarter});
    }
    const int count = static_cast<int>(bars.size());
    book.run(bars.data(), count, "15", "15");
    const std::string name = std::string(row.name) + (side > 0 ? ", long" : ", short");
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != count) {
        std::cerr << "NOT COMPARED " << name << ": status " << book.last_run_status() << "/0, error '"
                  << book.last_error() << "'/'', bars " << book.script_bars_processed() << '/' << count << '\n';
        return false;
    }
    bool same = book.closed_trade_count() == row.closed.size() && book.fills() == row.fills
        && book.live_position_size() == side * row.held;
    for (std::size_t i = 0; same && i < row.closed.size(); ++i) {
        const auto got = book.get_trade(static_cast<int>(i));
        same = got.is_long == (side > 0) && got.entry_id == "A" && got.qty == 1
            && exit_of(got) == row.closed[i].exit && got.exit_bar_index == row.closed[i].bar;
    }
    if (same) return true;
    std::cerr << "FAIL " << name << ": expected";
    for (const auto& want : row.closed)
        std::cerr << " [1 A -> " << want.exit << " on bar " << want.bar << ']';
    std::cerr << ", fills " << row.fills << ", held " << side * row.held << "; got";
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto got = book.get_trade(i);
        std::cerr << " [" << (got.is_long ? "long " : "short ") << got.qty << ' ' << got.entry_id
                  << " -> " << exit_of(got) << " on bar " << got.exit_bar_index << ']';
    }
    std::cerr << ", fills " << book.fills() << ", held " << book.live_position_size() << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        for (const int side : {1, -1}) {
            try {
                if (!check(row, side)) ok = false;
            } catch (const std::exception& error) {
                std::cerr << "NOT COMPARED " << row.name << ": " << error.what() << '\n';
                ok = false;
            }
        }
    }
    return ok ? 0 : 1;
}
