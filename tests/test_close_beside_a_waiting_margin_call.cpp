// A close keeps the units of its call when a margin call trades before it.
//
// Orders do not fill on the close here. The script sees a short of 10 and closes
// 5 of it. The margin call that was found at the same close sells first, behind
// the calculation, and takes 4. The close trades at the next opening with its 5,
// so 1 unit is left. Derived from docs/order-machine.md, rules 3a and 21; with
// orders on the close test_close_after_margin_follow_up_at_close holds it.
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr char comment[] = "Half of it";

Bar bar(int index, double open, double high, double low, double close) {
    return {open, high, low, close, 1.0, (index + 1) * std::int64_t{86'400'000}};
}

struct Script final : source::PineStrategyHost {
    double at_the_call = none, behind_the_close = none;

    Script() {
        attach_pine_execution_adapter();
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        source::PineStrategyConfig config;
        config.initial_capital = 1200.0;
        config.margin_long = config.margin_short = 100.0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) strategy_entry("S", false, none, 99.0, 10.0);
        if (index == 1) {
            at_the_call = signed_position_size();
            strategy_close("S", comment, 5.0);
        }
        if (index == 3) behind_the_close = signed_position_size();
    }
};

bool closed(const Script& script, int number, const char* why, double units, int on_bar) {
    const Trade trade = script.get_trade(number);
    if (trade.exit_comment == why && std::fabs(trade.qty) == units && trade.exit_price == 118.0
        && trade.exit_bar_index == on_bar) return true;
    std::printf("FAIL: trade %d: '%s' %.17g at %.17g on bar %d, expected '%s' %.17g at 118 on bar %d\n",
                number, trade.exit_comment.c_str(), std::fabs(trade.qty), trade.exit_price,
                trade.exit_bar_index, why, units, on_bar);
    return false;
}
}  // namespace

int main() {
    // Bar 1 goes 100, 120, 78, 118. The stop sells 10 at 99 on the way down, where
    // 1200 covers 990. At the close the short needs 10 * 118 = 1180, and the account
    // has 1200 - 10 * 19 = 1010. The 170 that are missing pay for one whole unit at
    // 118, and a call sells four times that. 6 units then need 708.
    const Bar bars[]{bar(0, 100, 100, 100, 100), bar(1, 100, 120, 78, 118),
                     bar(2, 118, 118, 118, 118), bar(3, 118, 118, 118, 118)};
    Script script;
    script.run(bars, 4);
    if (!script.last_error().empty() || script.at_the_call != -10.0 || script.trade_count() != 2) {
        std::printf("NOT COMPARED: error '%s', the script saw %.17g instead of -10, %d trades instead of 2\n",
                    script.last_error().c_str(), script.at_the_call, script.trade_count());
        return 1;
    }
    bool ok = closed(script, 0, "Margin call", 4.0, 1);
    ok &= closed(script, 1, comment, 5.0, 2);
    if (script.behind_the_close != -1.0) {
        std::printf("FAIL: %.17g units are left, expected -1\n", script.behind_the_close);
        ok = false;
    }
    return ok ? 0 : 1;
}
