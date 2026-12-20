// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;

constexpr int night = 15 * 60;
constexpr int midnight = 24 * 60;
constexpr int morning = midnight + 8 * 60 + 45;

struct Chart final : source::PineStrategyHost {
    std::vector<Bar> bars;
    std::vector<const char*> buys;
    std::vector<std::int64_t> seen;

    Chart() {
        source::PineStrategyConfig cfg{};
        cfg.initial_capital = 10000;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.commission_value = 0;
        cfg.slippage = 0;
        cfg.process_orders_on_close = false;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("1500-0500,0845-1345");
        set_pine_risk_max_intraday_loss(50, false);
        // The 15:00 buy fills at 15:00 + 15 minutes, one unit at 100.
        add(night, 100, "night");
        add(night + 15, 100);
    }

    void add(int minute, double price, const char* buy = nullptr) {
        constexpr std::int64_t start = 978'912'000'000LL;
        bars.push_back({price, price, price, price, 10, start + minute * 60'000LL});
        buys.push_back(buy);
    }

    void on_source_bar(const Bar& bar) override {
        seen.push_back(bar.timestamp);
        if (const auto buy = buys.at(pine_bar_index())) strategy_entry(buy, true);
    }

    bool play(const char* row, std::size_t sales) {
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        if (last_run_status() || !last_error().empty() || seen.size() != bars.size()) {
            std::cerr << "NOT COMPARED " << row << ": expected status 0, no error, "
                      << bars.size() << " bars; got " << last_run_status() << ", '"
                      << last_error() << "', " << seen.size() << " bars\n";
            return false;
        }
        for (std::size_t i = 0; i < seen.size(); ++i) {
            if (seen[i] == bars[i].timestamp) continue;
            std::cerr << "NOT COMPARED " << row << " bar " << i << ": expected "
                      << bars[i].timestamp << ", got " << seen[i] << '\n';
            return false;
        }
        if (closed_trade_count() == sales) return true;
        std::cerr << "FAIL " << row << ": expected " << sales << " sales, got "
                  << closed_trade_count() << "; fills NOT COMPARED\n";
        return false;
    }

    bool sold(const char* row, int exit, double pnl) {
        const auto t = closed_trade(0);
        if (t.entry_id == "night" && t.is_long && t.qty == 1 && t.entry_price == 100
            && t.entry_time == bars[1].timestamp && t.exit_time == bars[exit].timestamp
            && t.exit_price == bars[exit].open && t.pnl == pnl
            && t.exit_comment == source::kIntradayLossComment
            && t.close_cause == execution::CloseCause::RiskLimit) return true;
        std::cerr << "FAIL " << row << ": expected night +1 at 100 on " << bars[1].timestamp
                  << ", daily loss at " << bars[exit].open << " on " << bars[exit].timestamp
                  << ", net " << pnl << "; got " << t.entry_id << ' ' << (t.is_long ? t.qty : -t.qty)
                  << " at " << t.entry_price << " on " << t.entry_time << ", " << t.exit_comment
                  << " at " << t.exit_price << " on " << t.exit_time << ", net " << t.pnl << '\n';
        return false;
    }

    bool holding(const char* row, int entry, const char* id) {
        if (live_position_size() == 1 && open_trade_entry_id(0) == id
            && open_trade_entry_time(0) == bars[entry].timestamp
            && open_trade_entry_price(0) == bars[entry].open) return true;
        std::cerr << "FAIL " << row << ": expected +1 " << id << " at " << bars[entry].open
                  << " on " << bars[entry].timestamp << ", got " << live_position_size()
                  << ' ' << open_trade_entry_id(0) << " at " << open_trade_entry_price(0)
                  << " on " << open_trade_entry_time(0) << '\n';
        return false;
    }
};

// Midnight keeps the loss block. The first bar after a comma lifts it.
bool night_lock() {
    constexpr char row[] = "night loss block";
    Chart chart;
    chart.add(night + 30, 50);
    chart.add(midnight + 4 * 60 + 30, 50, "retry");
    chart.add(midnight + 4 * 60 + 45, 50);
    chart.add(morning, 100, "day");
    chart.add(morning + 15, 100);
    // (50 - 100) * 1 = -50: one forced sale. No 04:45 fill; the only
    // open unit is the 08:45 buy at 08:45 + 15 minutes = 09:00.
    return chart.play(row, 1) && chart.sold(row, 2, -50) && chart.holding(row, 6, "day");
}

// A carried unit uses the new window's open as its daily loss base.
bool opening_base(const char* row, double next) {
    Chart chart;
    chart.add(morning, 170);
    chart.add(morning + 15, next);
    // 170 - 121 = 49 < 50: no sale, so the original unit remains.
    if (next == 121) return chart.play(row, 0) && chart.holding(row, 1, "night");
    // 170 - 120 = 50: sell the unit for (120 - 100) * 1 = +20. 1 - 1 = 0 left.
    if (!chart.play(row, 1) || !chart.sold(row, 3, 20)) return false;
    if (chart.live_position_size() == 0) return true;
    std::cerr << "FAIL " << row << ": expected flat, got " << chart.live_position_size() << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = night_lock();
    ok &= opening_base("at the daily limit", 120);
    ok &= opening_base("one below the daily limit", 121);
    return ok ? 0 : 1;
}
