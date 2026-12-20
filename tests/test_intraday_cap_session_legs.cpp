// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;

struct Reading {
    std::int64_t time;
    bool first;
};

struct Orders final : source::PineStrategyHost {
    std::vector<Reading> seen;

    explicit Orders(const char* session) {
        source::PineStrategyConfig cfg{};
        cfg.initial_capital = 10000;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.commission_value = 0;
        cfg.slippage = 0;
        cfg.process_orders_on_close = false;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session(session);
        set_pine_risk_max_intraday_filled_orders(2);
    }

    void on_source_bar(const Bar& bar) override {
        seen.push_back({bar.timestamp, session_isfirstbar_});
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("morning", true);
        if (i == 4) strategy_entry("reopen", true);
        if (i == 1 || i == 5) strategy_close_all();
    }
};

// Only a comma starts another day. Both U and S keep the morning's fills.
bool joined_day_parts(const char* session) {
    constexpr std::int64_t start = 978'912'000'000LL;
    constexpr int morning = 9 * 60, reopen = 11 * 60;
    std::vector<Bar> bars;
    for (int minute : {morning, morning + 15, morning + 30, morning + 45,
                       reopen, reopen + 15, reopen + 30}) {
        bars.push_back({100, 100, 100, 100, 10, start + minute * 60'000LL});
    }
    Orders host(session);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (host.last_run_status() || !host.last_error().empty() || host.seen.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << session << ": expected status 0, no error, "
                  << bars.size() << " bars; got " << host.last_run_status() << ", '"
                  << host.last_error() << "', " << host.seen.size() << " bars\n";
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (host.seen[i].time == bars[i].timestamp) continue;
        std::cerr << "NOT COMPARED " << session << " bar " << i << ": expected "
                  << bars[i].timestamp << ", got " << host.seen[i].time << '\n';
        return false;
    }

    // One day starts at 09:00. There are zero commas before 11:00.
    const bool flags = host.seen[0].first && !host.seen[4].first;
    if (!flags) {
        std::cerr << "FAIL " << session << " first at 09:00/11:00: expected 1/0, got "
                  << host.seen[0].first << '/' << host.seen[4].first << '\n';
    }
    // 2 - 1 buy - 1 sale = 0 fills left. The only trade fills at
    // 09:00 + 15 and 09:15 + 15, earning (100 - 100) * 1 = 0.
    if (host.closed_trade_count() != 1) {
        std::cerr << "FAIL " << session << ": expected 1 trade, got "
                  << host.closed_trade_count() << "; fills NOT COMPARED\n";
        return false;
    }
    const auto t = host.closed_trade(0);
    if (t.entry_id != "morning" || !t.is_long || t.qty != 1 || t.entry_price != 100
        || t.exit_price != 100 || t.pnl != 0 || t.entry_time != bars[1].timestamp
        || t.exit_time != bars[2].timestamp || host.live_position_size() != 0) {
        std::cerr << "FAIL " << session << ": expected morning +1 at 100/100 on "
                  << bars[1].timestamp << '/' << bars[2].timestamp << ", net 0, flat; got "
                  << t.entry_id << ' ' << (t.is_long ? t.qty : -t.qty) << " at "
                  << t.entry_price << '/' << t.exit_price << " on " << t.entry_time << '/'
                  << t.exit_time << ", net " << t.pnl << ", position " << host.live_position_size() << '\n';
        return false;
    }
    return flags;
}
} // namespace

int main() {
    bool ok = joined_day_parts("0900-1000U1100-1200");
    ok &= joined_day_parts("0900-1000S1100-1200");
    return ok ? 0 : 1;
}
