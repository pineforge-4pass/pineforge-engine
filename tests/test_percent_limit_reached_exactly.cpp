// SPDX-License-Identifier: Apache-2.0
// A loss limit in percent that is reached exactly. A script goes on only while less is lost than
// start * (percent / 100), and percent / 100 is worked out and rounded first: 0.9 percent of 1,000
// is the number just above 9, but 32.2 percent of it is 322. Every row was recorded on TradingView,
// there with a long.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <string>

namespace {
using namespace pineforge;

// Two fees are exactly so many percent of the capital of 1,000.
struct Row {
    bool of_day; // the daily loss, or else the drawdown
    double percent, fee;
    bool reached;
};

constexpr Row rows[] = {
    {true, 0.9, 4.5, false},
    {true, 32.2, 161, true},
    {true, 34.9, 174.5, true},
    {true, 49.7, 248.5, false},
    {false, 0.9, 4.5, false},
    {false, 1.1, 5.5, false},
    {false, 16.1, 80.5, true},
    {false, 32.2, 161, true},
    {false, 34.9, 174.5, true},
    {false, 49.7, 248.5, false},
};

// A and a trade a unit at one price, so nothing but their fees is lost. Then B is called, and
// "noon" would close it.
struct Book final : source::PineStrategyHost {
    Book(const Row& row, int side) : side_(side) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000;
        config.margin_long = config.margin_short = 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = row.fee;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("qty_step", 1);
        if (row.of_day) set_pine_risk_max_intraday_loss(row.percent, true);
        else set_pine_risk_max_drawdown(row.percent, true);
    }

    double price(int ticks) const { return 10'000 + side_ * ticks; }
    std::uint64_t fills() const { return broker_fill_event_seq_; }

    void on_source_bar(const Bar&) override {
        const bool buy = side_ > 0;
        const int bar = pine_bar_index();
        if (bar == 0) {
            strategy_order("A", buy, 1);
            strategy_order("a", !buy, 1);
        }
        if (bar == 2) strategy_order("B", buy, 1);
        if (bar == 3) strategy_order("noon", !buy, 1);
    }

private:
    const int side_;
};

bool check(const Row& row, int side) {
    // The price stays until B has traded at the fourth bar's open, and then loses a tick.
    constexpr std::int64_t start = 20'000LL * 86'400'000;
    constexpr int count = 5;
    Book book(row, side);
    Bar bars[count];
    for (int i = 0; i < count; ++i) {
        const double open = book.price(i > 3 ? -1 : 0), close = book.price(i < 3 ? 0 : -1);
        bars[i] = {open, std::max(open, close), std::min(open, close), close, 1,
                   start + i * 900'000LL};
    }
    book.run(bars, count, "15", "15");

    // The daily loss is asked at B's fill and closes B there if it is reached, or else at the next
    // price. The drawdown was asked at the fill before. If it is reached, B doesn't trade.
    const std::size_t trades = row.of_day || !row.reached ? 2 : 1;
    const std::string name = row.of_day ? source::kIntradayLossComment : "noon";
    const int bar = row.of_day ? 3 : 4;
    const double price = book.price(row.of_day && row.reached ? 0 : -1);
    const auto second = [&] { return book.get_trade(1); };
    if (!book.last_run_status() && book.last_error().empty()
        && book.closed_trade_count() == trades && book.fills() == 2 * trades
        && book.live_position_size() == 0
        && (trades == 1 || (second().exit_id == name && second().exit_bar_index == bar
                            && second().exit_price == price))) return true;

    std::cerr << "FAIL " << (row.of_day ? "daily loss of " : "drawdown of ") << row.percent
              << " percent, " << (side > 0 ? "long" : "short") << ": expected " << trades
              << " trades and " << 2 * trades << " fills";
    if (trades == 2) std::cerr << ", the second by " << name << " on bar " << bar << " at " << price;
    std::cerr << "; got status " << book.last_run_status() << ", error '" << book.last_error()
              << "', held " << book.live_position_size() << ", " << book.closed_trade_count()
              << " trades and " << book.fills() << " fills";
    if (book.closed_trade_count() > 1)
        std::cerr << ", the second by " << second().exit_id << " on bar "
                  << second().exit_bar_index << " at " << second().exit_price;
    std::cerr << '\n';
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
                std::cerr << "FAIL " << row.percent << " percent: " << error.what()
                          << "; trades NOT COMPARED\n";
                ok = false;
            }
        }
    }
    return ok ? 0 : 1;
}
