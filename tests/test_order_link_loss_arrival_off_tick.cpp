// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <iostream>

namespace {
using namespace pineforge;

class Shorts final : public source::PineStrategyHost {
public:
    Shorts() {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 1);
        set_pine_risk_max_intraday_loss(6, false);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("first", false);
        if (pine_bar_index() == 1) strategy_close_all();
        if (pine_bar_index() == 2) strategy_entry("second", false);
    }
};

bool check(double open, double previous, double high, double expected) {
    // Rules 21 and 22: the opening lot sees the prior loss of 5.
    // A high at the opening tick repeats the fill. The low then sees
    // a loss of 5 + 2 - 0.50 = 6.50, still above the cap of 6.
    const Bar bars[] = {
        {99, 99, 99, 99, 1, 60'000},
        {99, 99, 99, 99, 1, 120'000},
        {100, 100, previous, previous, 1, 180'000},
        {open, high, 99.50, 99.75, 1, 240'000},
    };
    Shorts s;
    s.run(bars, 4, "1", "1");
    if (s.last_run_status() != 0 || !s.last_error().empty() || s.closed_trade_count() != 2) {
        std::cerr << open << " NOT COMPARED: expected status 0, no error and 2 trades, got "
                  << s.last_run_status() << " '" << s.last_error() << "' and "
                  << s.closed_trade_count() << '\n';
        return false;
    }
    const auto first = s.closed_trade(0);
    const auto second = s.closed_trade(1);
    if (first.pnl != -5 || second.entry_id != "second" || second.entry_bar_index != 3
        || second.entry_price != 100) {
        std::cerr << open << " NOT COMPARED: expected P&L -5 and second on bar 3 at 100, got "
                  << first.pnl << " and " << second.entry_id << " on bar " << second.entry_bar_index
                  << " at " << second.entry_price << '\n';
        return false;
    }
    if (second.exit_bar_index != 3 || second.exit_price != expected
        || second.exit_comment != "Close Position (Max intraday Loss)") {
        std::cerr << previous << " -> " << open << " FAIL: expected daily loss close on bar 3 at "
                  << expected << ", got "
                  << second.exit_comment << " on bar " << second.exit_bar_index
                  << " at " << second.exit_price << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    // expectation corrected: 100 -> 99.50, because the high repeats the entry tick.
    // derived from recorded rules 21, 22 (machine play)
    const bool off_tick = check(99.995, 100, 100, 99.50);
    // derived from recorded rules 21, 22 (machine play)
    const bool on_tick = check(100, 100, 100, 99.50);
    // derived from recorded rules 21, 22 (machine play)
    const bool moved = check(100, 99, 100, 99.50);
    // re-pinned without a reading (rule 2)
    const bool gap = check(100, 99, 100.25, 100.25);
    return off_tick && on_tick && moved && gap ? 0 : 1;
}
