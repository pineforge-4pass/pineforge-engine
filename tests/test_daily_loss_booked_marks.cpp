// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
constexpr double tick = 0.25;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Row {
    int units, entry_ticks;
    double open, first, second, close;
    double cap, fee_per_unit;
    int exit_ticks;
};

// Check the daily loss exit price on the bar after entry, including when
// the entry fee alone exceeds the loss limit.
constexpr Row rows[] = {
    {  15, 290, 72.50,  72.75, 71.75, 72.00,  9, 0,     287},
    { -35, 321, 80.25,  80.50, 79.50, 79.75,  9, 0,     322},
    {  15, 344, 85.75,  85.25, 86.75, 86.50,  9, 0,     341},
    { -45, 365, 91.75,  92.00, 90.50, 90.75,  9, 0,     367},
    { -15, 311, 78.00,  78.50, 77.00, 77.25,  9, 0,     314},
    {  45, 334, 83.00,  82.75, 84.25, 84.00,  9, 0,     332},
    // Fee rows derived from rules 21a and 22.
    // expectation corrected: 297 -> 294, because 74.25 loses 15 and 73.50 loses 75.
    {  40, 296, 74.125, 74.25, 73.50, 74.00, 30, 0.875, 294},
    // expectation corrected: 354 -> 357, because 88.50 loses 15 and 89.25 loses 75.
    { -40, 355, 88.625, 88.50, 89.25, 89.00, 30, 0.875, 357},
    { -40, 317, 79.375, 79.50, 78.75, 79.00, 30, 0.875, 318},
    {  40, 374, 93.375, 93.25, 94.00, 93.75, 30, 0.875, 373},
    { -40, 283, 70.75,  71.25, 70.00, 70.25, 30, 0.875, 285},
    { -40, 365, 91.75,  92.00, 90.50, 90.75, 30, 0.875, 367},
    // expectation corrected: 340 -> 337, because 85.00 loses 15 and 84.25 loses 75.
    {  40, 339, 84.875, 85.00, 84.25, 84.75, 30, 0.875, 337},
    // expectation corrected: 380 -> 383, because 95.00 loses 15 and 95.75 loses 75.
    { -40, 381, 95.125, 95.00, 95.75, 95.50, 30, 0.875, 383},
    {  40, 305, 76.25,  75.50, 77.25, 77.00, 30, 0.875, 302},
    {  40, 334, 83.00,  82.75, 84.25, 84.00, 30, 0.875, 332},
    // expectation corrected: 323 -> 326, because 80.75 loses 15 and 81.50 loses 75.
    { -40, 324, 80.875, 80.75, 81.50, 81.25, 30, 0.875, 326},
};

struct Strategy final : source::PineStrategyHost {
    explicit Strategy(const Row& row) : units(row.units) {
        source::PineStrategyConfig config;
        config.initial_capital = 250'000;
        config.process_orders_on_close = true;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = row.fee_per_unit;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 5);
        set_syminfo_pointvalue(2);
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
