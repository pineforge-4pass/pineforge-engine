// Derived from a recorded reading's shape (two risk limits reached at one look; rule 22, mark "Margin call waiting"); made-up prints
// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <iterator>

namespace {
using namespace pineforge;

constexpr std::int64_t day1 = 2'051'222'400'000; // 2035-01-01 00:00 UTC
constexpr std::int64_t day2 = day1 + 24 * 60 * 60'000;
constexpr std::int64_t bar_ms = 15 * 60'000;
constexpr Bar bars[] = {
    { 90, 110,  80, 100, 1, day1},
    {100, 120,  90, 100, 1, day1 + bar_ms},
    {100, 130,  90, 120, 1, day1 + 2 * bar_ms},
    {120, 130, 100, 110, 1, day1 + 3 * bar_ms},
    {110, 120,  90, 100, 1, day1 + 4 * bar_ms},
    {100, 120,  90, 110, 1, day1 + 5 * bar_ms},
    {110, 140, 100, 130, 1, day2},
    {120, 120, 120, 120, 1, day2 + bar_ms}, // Final exit print.
};

struct Book final : source::PineStrategyHost {
    Book() {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000'000;
        config.margin_long = config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 1'000'000;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_pine_risk_max_intraday_filled_orders(3);
        set_pine_risk_max_intraday_loss(1'500'000, false);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_order("P1", true, 1);
        if (i == 1) strategy_order("P2", false, 1);
        // The first two fees have posted. Opening two units is fill three.
        if (i == 2) strategy_order("P3", true, 2);
        if (i == 3) {
            after_close = signed_position_size();
            fills = broker_fill_event_seq_;
        }
        if (i == 6) strategy_order("Z", true, 1);
        if (i == 7 && signed_position_size() != 0)
            strategy_order("Fl", signed_position_size() < 0, std::abs(signed_position_size()));
    }

    double after_close = 0;
    std::uint64_t fills = 0;
};

struct Expected {
    const char* entry;
    const char* exit;
    int first, last, units;
    double buy, sell;
};

// Each fill carries its bar's opening time, even when it trades at the close.
constexpr Expected trades[] = {
    // P2 sells P1's one unit at the same close price: only the two fees are lost.
    {"P1", "P2", 0, 1, 1, bars[0].close, bars[1].close},
    // P3 buys two at the close. The one compulsory sale takes both at the next open.
    {"P3", "Close Position (Max number of filled orders in one day)", 2, 3, 2, bars[2].close, bars[3].open},
    // The daily block has lifted. Z buys one at the close and Fl sells it at the final print.
    {"Z", "Fl", 6, 7, 1, bars[6].close, bars[7].close},
};
} // namespace

int main() {
    Book book;
    constexpr int count = std::size(bars);
    book.run(bars, count, "15", "15");
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != count) {
        std::cerr << "NOT COMPARED: status " << book.last_run_status() << "/0, error '"
                  << book.last_error() << "'/'', bars " << book.script_bars_processed() << '/' << count << '\n';
        return 1;
    }
    if (book.fills != 4 || book.after_close != 0 || book.trade_count() != 3 || book.live_position_size() != 0) {
        std::cerr << "FAIL: fills after P3 close " << book.fills << "/4, held " << book.after_close
                  << "/0, closed trades " << book.trade_count() << "/3, final held "
                  << book.live_position_size() << "/0; individual trades NOT COMPARED\n";
        return 1;
    }
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto t = book.get_trade(i);
        const auto& w = trades[i];
        const auto& exit = t.exit_comment.empty() ? t.exit_id : t.exit_comment;
        if (t.entry_id != w.entry || exit != w.exit || !t.is_long || t.qty != w.units
            || t.entry_time != bars[w.first].timestamp || t.exit_time != bars[w.last].timestamp
            || std::abs(t.entry_price - w.buy) > 1e-8 || std::abs(t.exit_price - w.sell) > 1e-8
            || t.commission != 2'000'000) {
            std::cerr << "FAIL trade " << i + 1 << ": entry " << t.entry_id << '/' << w.entry
                      << ", exit " << exit << '/' << w.exit << ", long " << t.is_long << "/1, units "
                      << t.qty << '/' << w.units << ", times " << t.entry_time << '/' << bars[w.first].timestamp
                      << ' ' << t.exit_time << '/' << bars[w.last].timestamp << ", prices "
                      << t.entry_price << '/' << w.buy << ' ' << t.exit_price << '/' << w.sell
                      << ", fees " << t.commission << "/2000000\n";
            return 1;
        }
    }
    return 0;
}
