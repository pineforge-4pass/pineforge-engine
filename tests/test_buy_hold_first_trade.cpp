// SPDX-License-Identifier: Apache-2.0
// Buying and holding in the report of a converted script, worked out by docs/pages/metrics.md,
// "A converted Pine script". The rule itself is recorded.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>

namespace {
using namespace pineforge;

// A run whose first listed trade enters at `entry` and whose chart ends at a close of `last`.
// `earlier` is the entry of a trade that opens before that one and closes after it, or 0 for none.
struct Run {
    const char* name;
    double capital, tick, point, step, earlier, entry, last, money;
};

constexpr Run runs[] = {
    // 1000 / 80 is 12 whole units, and 12 * (110 - 80) = 360. From the first fill it would be 100.
    {"the first to close opened later", 1000, 1, 1, 1, 100, 80, 110, 360},
    // 104.125 is 416.5 ticks and counts as 417, which are 104.25: 10 * 4.25.
    {"last close in the middle of two ticks", 1000, .25, 1, 1, 0, 100, 104.125, 42.5},
    // 104.0625 is 416.25 ticks and counts as 416, which are 104: 10 * 4.
    {"last close below the middle", 1000, .25, 1, 1, 0, 100, 104.0625, 40},
    // Three ticks of 0.1 are 0.30000000000000004, and ten units earn the last digit too.
    {"last close as ticks", 1, .1, 1, 1, 0, .1, .3, 2.0000000000000004},
    // 1000 / (-8 * 10) is -12 whole units, and -12 * (4 + 8) * 10 = -1440.
    {"price below zero", 1000, 1, 10, 1, 0, -8, 4, -1440},
    // At a price of zero an order has no units, so it is one step: 1 * 4 * 10.
    {"price of zero", 1000, 1, 10, 1, 0, 0, 4, 40},
    // One unit costs a last digit more than 3, so 6 buys one whole unit and not two: -1 * (0.5 + 0.3) * 10.
    {"a last digit less than two units", 6, .1, 10, 1, 0, -.3, .5, -8},
    // 6e19 steps of 0.5 are 3 * 2^64 + 4659767778871345152. That many are left, and each earns 0.5 * 2.
    {"more steps than 64 bits count", 3e19, 1, 1, .5, 0, 1, 3, 4659767778871345152},
    // 2e100 steps are a multiple of 2^64. None is left, so it is one step: 0.5 * 2.
    {"steps that come back as none", 1e100, 1, 1, .5, 0, 1, 3, 1},
};

class Entries final : public source::PineStrategyHost {
public:
    explicit Entries(const Run& run) : earlier_(run.earlier != 0) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = run.capital;
        config.margin_long = config.margin_short = 0;
        config.pyramiding = 2;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "sample");
        set_syminfo_mintick(run.tick);
        set_syminfo_pointvalue(run.point);
        set_syminfo_metadata("qty_step", run.step);
    }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0 && earlier_) strategy_entry("earlier", true);
        if (bar == 1) strategy_entry("listed", true);
        if (bar == 2 && earlier_) strategy_close("listed");
    }

private:
    bool earlier_;
};

bool check(const Run& run) {
    // An order trades at the next open.
    const double before = run.earlier != 0 ? run.earlier : run.entry;
    const Bar bars[] = {
        {before, before, before, before, 1, 60'000},
        {before, before, before, before, 1, 120'000},
        {run.entry, run.entry, run.entry, run.entry, 1, 180'000},
        {run.last, run.last, run.last, run.last, 1, 240'000},
    };
    Entries host(run);
    host.run(bars, 4, "1", "1");
    ReportC report{};
    host.fill_report(&report);
    const double money = report.metrics.equity.buy_hold_return;
    const double percent = report.metrics.equity.buy_hold_return_pct;
    const int trades = report.trades_len;
    host.free_report(&report);
    if (host.last_error().empty() && trades == (run.earlier != 0 ? 2 : 1)
        && money == run.money && percent == run.money / run.capital * 100) return true;
    std::printf("FAIL %s: %.17g and %.17g %%, expected %.17g and %.17g %%; trades %d, error \"%s\"\n",
                run.name, money, percent, run.money, run.money / run.capital * 100, trades, host.last_error().c_str());
    return false;
}
}  // namespace

int main() {
    int failures = 0;
    for (const auto& run : runs) failures += !check(run);
    return failures ? 1 : 0;
}
