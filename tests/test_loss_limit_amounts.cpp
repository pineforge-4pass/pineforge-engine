// SPDX-License-Identifier: Apache-2.0
#include "order_reading.hpp"
#include <orders/risk.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>

namespace {
using namespace pineforge;

struct Pair final : source::PineStrategyHost {
    double bad;
    bool percent, first;
    bool sent = false;

    Pair(double amount, bool relative, bool before)
        : bad(amount), percent(relative), first(before) {
        source::PineStrategyConfig config{};
        config.initial_capital = 200;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (first) set_pine_risk_max_intraday_loss(bad, percent);
        set_pine_risk_max_intraday_loss(percent ? 7 : 3, !percent);
        if (!first) set_pine_risk_max_intraday_loss(bad, percent);
        strategy_entry("A", true);
        sent = true;
    }
};

bool refused(double amount, bool percent, bool first) {
    Pair host(amount, percent, first);
    const Bar bars[] = {{40, 40, 40, 40, 1, 86400000}, {40, 40, 40, 40, 1, 86460000}};
    host.run(bars, 2, "1", "1");
    // Recorded on TradingView (MIL reading).
    // Neither unit reaches trading with a zero or negative companion.
    // The stage of a compiler rejection is not observable in this host.
    if (!host.sent && host.last_run_status() != 0 && host.live_position_size() == 0) return true;
    std::cerr << "FAIL " << (percent ? "percent " : "cash ") << amount
              << (first ? " first" : " second") << ": expected refusal before orders, got status "
              << host.last_run_status() << ", order sent " << host.sent
              << ", position " << host.live_position_size() << '\n';
    return false;
}

int daily_boundary(bool percent) {
    using pine::orders::Risk;
    Risk risk(210);
    risk.limits.loss_per_day.amounts[percent] = percent ? 3 : 7;
    // The opening fills cost 10. The marks below are distinct halts
    // while a lot is held. A later high does not raise the day's base.
    risk.mark_day(200);
    risk.mark_day(205);
    pineforge::order_machine::Due margin;
    const auto close = [&](double equity) {
        risk.look_loss(equity);
        return risk.passed(equity, false, true, margin) == Risk::Reason::LossPerDay;
    };
    // A drop of 6 reaches 3 percent of 200; cash 7 needs one more.
    const bool before = close(percent ? 195 : 194);
    const bool at = close(percent ? 194 : 193);
    // expectation corrected: blocked true -> false before the fill,
    // because the rule is reached by its own closing order.
    const bool before_fill = risk.refuses();
    risk.count_fill(1, 0, Risk::Reason::LossPerDay);
    const bool after_fill = risk.refuses();
    const bool again = close(190);
    risk.day();
    risk.mark_day(190);
    constexpr std::array expected{false, true, false, true, false, false};
    return order_reading::compare(percent ? "daily percent" : "daily cash", expected,
        std::array{before, at, before_fill, after_fill, again, risk.refuses()});
}

int daily_loss_block_ends_with_the_day() {
    using pine::orders::Risk;
    Risk risk(200);
    risk.limits.loss_per_day.amounts[1] = 3;
    risk.mark_day(200);
    risk.count_fill(1, 0, Risk::Reason::LossPerDay);
    const bool blocked = risk.refuses();

    risk.day();
    risk.mark_day(pine::orders::infinity);
    return order_reading::compare("a new day lifts the loss block even with nonfinite opening equity",
        std::array{true, false}, std::array{blocked, risk.refuses()});
}
} // namespace

int main() {
    bool ok = true;
    ok &= daily_loss_block_ends_with_the_day() == 0;
    // Drawdown shares the threshold calculation, not the daily admission.
    // Kept at the earlier value: no TradingView reading yet.
    constexpr std::array drawdown{7.0, 7.0, 6.0, 6.0};
    using pine::orders::LossLimit;
    ok &= order_reading::compare("drawdown with nonpositive percent then cash", drawdown,
        std::array{LossLimit{{7, 0}}.threshold(200), LossLimit{{7, -1}}.threshold(200),
                   LossLimit{{0, 3}}.threshold(200), LossLimit{{-1, 3}}.threshold(200)}) == 0;
    for (bool percent : {false, true}) {
        ok &= daily_boundary(percent) == 0;
        for (bool first : {false, true})
            for (double amount : {0.0, -1.0}) ok &= refused(amount, percent, first);
    }
    return ok ? 0 : 1;
}
