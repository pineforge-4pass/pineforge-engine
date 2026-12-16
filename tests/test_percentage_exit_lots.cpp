// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct PercentageExits final : source::PineStrategyHost {
    PercentageExits(bool buy, bool by_id) : buy(buy), by_id(by_id) {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        config.close_entries_rule_any = by_id;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    const bool buy, by_id;
    double price(double p) const { return buy ? p : 200 - p; }
    Bar bar(int i, double open, double high, double low, double close) const {
        return {price(open), price(buy ? high : low), price(buy ? low : high),
                price(close), 100, (i + 1) * 60'000LL};
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("older", buy, none, none, by_id ? 4 : 2);
            break;
        case 1:
            strategy_entry("newer", buy, none, none, by_id ? 6 : 10);
            if (!by_id)
                strategy_exit("half", "newer", none, none, none, none, none, 50, {}, none, {}, 4);
            break;
        case 2:
            if (by_id) {
                strategy_exit("quarter", "older", price(110), none, none, none, none, 25);
                strategy_exit("half", "newer", price(106), none, none, none, none, 50);
            }
            break;
        }
    }

    bool ready(int count, double remaining) const {
        if (!last_run_status() && last_error().empty() && script_bars_processed() == count
            && closed_trade_count() == 2 && live_position_size() == (buy ? remaining : -remaining))
            return true;
        std::cerr << "FAIL percentage exits, long=" << buy << " by id=" << by_id
                  << " closed=" << closed_trade_count() << " position=" << live_position_size()
                  << " " << last_error() << '\n';
        return false;
    }

    bool trade(std::size_t i, const char* entry, int start, const char* exit,
               int end, double limit, double units) const {
        const auto t = closed_trade(i);
        if (t.entry_id == entry && t.entry_bar_index == start && t.is_long == buy
            && t.exit_id == exit && t.exit_bar_index == end && t.exit_price == price(limit)
            && t.qty == units) return true;
        std::cerr << "FAIL trade " << i << ": " << t.entry_id << " -> " << t.exit_id
                  << " qty " << t.qty << " at " << t.exit_price << " bars "
                  << t.entry_bar_index << " -> " << t.exit_bar_index << '\n';
        return false;
    }
};

// Expected trades derived from the order rules: the nearer target closes
// half of six even though four older units are open. Their own target
// takes a quarter of four on the following bar.
bool percentage_by_entry(bool buy) {
    PercentageExits h(buy, true);
    const Bar bars[] = {h.bar(0, 100, 101, 99, 100), h.bar(1, 100, 101, 99, 100),
                        h.bar(2, 102, 103, 101, 102), h.bar(3, 102, 107, 101, 105),
                        h.bar(4, 105, 111, 104, 110)};
    h.run(bars, 5, "1", "1");
    return h.ready(5, 6) && h.trade(0, "newer", 2, "half", 3, 106, 3)
        && h.trade(1, "older", 1, "quarter", 4, 110, 1);
}

// Expected trades derived from the order rules: the opening fill arms
// the four-tick target. Its five units close the two older units first,
// then three units from the lot opened on this very bar.
bool percentage_same_bar_fifo(bool buy) {
    PercentageExits h(buy, false);
    const Bar bars[] = {h.bar(0, 100, 101, 99, 100), h.bar(1, 100, 101, 99, 100),
                        h.bar(2, 102, 107, 101, 105)};
    h.run(bars, 3, "1", "1");
    return h.ready(3, 5) && h.trade(0, "older", 1, "half", 2, 106, 2)
        && h.trade(1, "newer", 2, "half", 2, 106, 3);
}
} // namespace

int main() {
    bool ok = true;
    for (bool buy : {true, false}) {
        ok &= percentage_by_entry(buy);
        ok &= percentage_same_bar_fifo(buy);
    }
    return ok ? 0 : 1;
}
