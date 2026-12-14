// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
constexpr double tick = 0.01;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Row {
    int units, entry_ticks;
    double open, first, second, close;
    double cap, fee_per_unit;
    int exit_ticks;
};

constexpr Row rows[] = {
    // Recorded on TradingView (round 28)
    {  20, 2678, 26.78,  26.82, 26.73, 26.76,  1, 0, 2673},
    // Recorded on TradingView (round 28)
    { -50, 2814, 28.14,  28.16, 28.07, 28.105, 1, 0, 2816},
    // Recorded on TradingView (round 28)
    {  20, 2866, 28.65,  28.61, 28.82, 28.82,  1, 0, 2861},
    // Recorded on TradingView (round 28)
    {-100, 3563, 35.65,  35.715, 35.53, 35.535, 1, 0, 3565},
    // Recorded on TradingView (round 28)
    { -20, 3558, 35.59,  35.65, 35.43, 35.47,  1, 0, 3565},
    // Recorded on TradingView (round 28)
    { 100, 3830, 38.28,  38.32, 38.16, 38.22,  1, 0, 3828},
    // Recorded on TradingView (round 28)
    {  20, 2970, 29.705, 29.71, 29.565, 29.70, 43, 3.225, 2971},
    // Recorded on TradingView (round 28)
    { -20, 2958, 29.575, 29.57, 29.64, 29.63, 43, 3.225, 2957},
    // Recorded on TradingView (round 28)
    { -20, 3592, 35.925, 35.93, 35.76, 35.79, 43, 3.225, 3593},
    // Recorded on TradingView (round 28)
    {  20, 3433, 34.325, 34.32, 34.42, 34.42, 43, 3.225, 3432},
    // Recorded on TradingView (round 28)
    { -20, 3908, 39.08,  39.15, 38.94, 38.94, 43, 3.225, 3915},
    // Recorded on TradingView (round 28)
    { -20, 3563, 35.65,  35.715, 35.53, 35.535, 43, 3.225, 3565},
    // Recorded on TradingView (round 28)
    {  20, 3649, 36.495, 36.50, 36.44, 36.49, 43, 3.225, 3650},
    // Recorded on TradingView (round 28)
    { -20, 4601, 46.005, 46.00, 46.10, 46.09, 43, 3.225, 4600},
    // Recorded on TradingView (round 28)
    {  20, 4246, 42.46,  42.39, 42.54, 42.53, 43, 3.225, 4239},
    // Recorded on TradingView (round 28)
    {  20, 3830, 38.28,  38.32, 38.16, 38.22, 43, 3.225, 3828},
    // Recorded on TradingView (round 28)
    { -20, 4300, 42.995, 42.99, 43.14, 43.12, 43, 3.225, 4299},
};

struct Strategy final : source::PineStrategyHost {
    explicit Strategy(const Row& row) : units(row.units) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.process_orders_on_close = true;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = row.fee_per_unit;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_pointvalue(1);
        set_pine_risk_max_intraday_loss(row.cap, false);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("A", units > 0, none, none, std::abs(units));
        else strategy_close("A", "cleanup");
    }

    int units;
};

bool check(const Row& row) {
    const double entry = row.entry_ticks * tick;
    const Bar bars[] = {
        {entry, entry, entry, entry, 1, 900'000},
        {row.open, std::max(row.first, row.second), std::min(row.first, row.second),
         row.close, 1, 1'800'000},
    };
    Strategy s(row);
    s.run(bars, 2, "15", "15");
    if (s.last_run_status() != 0 || !s.last_error().empty() || s.closed_trade_count() != 1) {
        std::cerr << row.units << " at " << entry << " NOT COMPARED: expected status 0, no error"
                  << " and one close, got " << s.last_run_status() << " '" << s.last_error()
                  << "' and " << s.closed_trade_count() << '\n';
        return false;
    }
    const auto trade = s.closed_trade(0);
    const double units = trade.is_long ? trade.qty : -trade.qty;
    if (trade.entry_bar_index != 0 || trade.entry_price != entry || units != row.units) {
        std::cerr << "NOT COMPARED: expected " << row.units << " on bar 0 at " << entry
                  << ", got " << units << " on bar " << trade.entry_bar_index
                  << " at " << trade.entry_price << '\n';
        return false;
    }
    if (trade.exit_bar_index != 1 || trade.exit_price != row.exit_ticks * tick
        || trade.exit_comment != source::kIntradayLossComment
        || trade.close_cause != execution::CloseCause::RiskLimit) {
        std::cerr << units << " at " << entry << " FAIL: expected daily loss on bar 1 at "
                  << row.exit_ticks * tick << ", got " << trade.exit_comment << " on bar "
                  << trade.exit_bar_index << " at " << trade.exit_price << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
