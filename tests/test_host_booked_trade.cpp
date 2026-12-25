// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
constexpr double all_equity = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60000, day = 1440 * minute;

// The host books a result of its own on the first bar. The script orders on the bar `at`.
struct Host final : source::PineStrategyHost {
    double result, asked;
    int at, losing_days; // 0: no limit on them

    Host(double booked, double units, int bar, int most) : result(booked), asked(units), at(bar), losing_days(most) {
        source::PineStrategyConfig setup;
        setup.initial_capital = 10000;
        setup.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        setup.default_qty_value = 100;
        configure_pine_strategy(setup);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        if (losing_days) set_pine_risk_max_cons_loss_days(losing_days);
        if (pine_bar_index() == 0) {
            Trade row{};
            row.entry_id = row.exit_id = "own";
            row.entry_time = row.exit_time = bar.timestamp;
            row.entry_bar_index = row.exit_bar_index = 0;
            row.entry_price = row.exit_price = bar.close;
            row.qty = 1;
            row.is_long = true;
            row.pnl = result;
            record_close_trade(row);
        }
        if (pine_bar_index() == at) strategy_order("next", true, asked);
        if (pine_bar_index() == at + 1) strategy_close_all();
    }
};

bool check(const char* name, double result, double asked, double units, int at = 0, int losing_days = 0) {
    Host host(result, asked, at, losing_days);
    // The first bar has a day of its own.
    const Bar bars[] = {{100, 100, 100, 100, 1, minute}, {100, 100, 100, 100, 1, day + minute},
                        {100, 100, 100, 100, 1, day + 2 * minute}, {100, 100, 100, 100, 1, day + 3 * minute}};
    const std::size_t rows = units > 0 ? 2 : 1;
    // The second run starts from the capital again.
    for (int run = 0; run < 2; ++run) {
        host.run(bars, 4, "1", "1");
        const std::size_t closed = host.closed_trade_count();
        const double traded = closed == 2 ? host.closed_trade(1).qty : 0;
        if (host.last_error().empty() && closed == rows && traded == units) continue;
        std::cerr << "FAIL " << name << " run " << run << ": error '" << host.last_error()
                  << "'/'' rows " << closed << '/' << rows
                  << " units " << traded << '/' << units << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    // A loss of 5,000 leaves 5,000 of the capital, a gain makes it 15,000.
    bool ok = check("size after a loss", -5000, all_equity, 50);
    ok &= check("size after a gain", 5000, all_equity, 150);
    // 60 units cost 6,000. The capital alone would pay for them.
    ok &= check("order beyond the money left", -5000, 60, 0);
    // The day of that loss is a losing one. Where one is all that is allowed, the next day takes no
    // order. Where two are, or after a gain, it takes the one for all the money left.
    ok &= check("one losing day allowed", -5000, all_equity, 0, 1, 1);
    ok &= check("two losing days allowed", -5000, all_equity, 50, 1, 2);
    ok &= check("a gain and one losing day allowed", 5000, all_equity, 150, 1, 1);
    return ok ? 0 : 1;
}
