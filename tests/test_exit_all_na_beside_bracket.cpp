// SPDX-License-Identifier: Apache-2.0
#include <pineforge/execution.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

enum class ExpectedFill { Limit, Close };

struct Strategy final : source::PineStrategyHost {
    const char* name;

    explicit Strategy(const char* scenario) : name(scenario) {
        syminfo_.tickerid = "XEX:ABC1!";
        syminfo_.mintick = syminfo_mintick_ = 1;
        syminfo_.qty_step = qty_step_ = 1;
        initial_capital_ = config_.initial_capital = 10'000;
        commission_value_ = config_.commission_value = 0;
        slippage_ = config_.slippage = 0;
        reset_run_state();
        link_.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }

    template<class Script>
    void play(int index, double open, double high, double low, Script script) {
        const source::OrderLink::ChartBar bar{
            open, high, low, open, 86'400'000LL + index * 60'000LL, index, 0};
        current_bar_.timestamp = bar.time_ms;
        link_.bar(bar, [&](const source::OrderLink::Piece&, bool) { script(); });
    }

    void enter() {
        play(0, 40, 40, 40, [&] { strategy_entry("L", true, none, none, 1); });
    }

    void bracket() {
        strategy_exit_with_leg_comments("x", "L", 45, 35, none, none, none, 100, {},
                                        none, {}, none, none, "limit", "stop");
    }

    void unpriced() {
        strategy_exit("z", "L", none, none);
    }

    template<class Expected, class Actual>
    void check(const char* field, const Expected& expected, const Actual& actual) const {
        if (expected == actual) return;
        ++failures;
        std::cerr << name << ' ' << field << ": expected " << expected
                  << ", got " << actual << '\n';
    }

    void expect_only_fill(ExpectedFill expected, int bar) {
        link_.end();
        check("closed trades", 1u, closed_trade_count());
        if (closed_trade_count() != 1) return;
        const auto trade = closed_trade(0);
        if (expected == ExpectedFill::Limit) {
            check("exit id", "x", trade.exit_id);
            check("leg", "limit", trade.exit_comment);
        } else {
            check("close cause", static_cast<int>(execution::CloseCause::Script),
                  closed_trade_close_cause(0));
        }
        check("units", 1, trade.qty);
        check("bar", bar, trade.exit_bar_index);
    }
};

// Recorded on TradingView 12-14: an exit with no prices claims a lot's units in call order.
void bracket_first() {
    Strategy s("bracket first");
    s.enter();
    s.play(1, 40, 40, 40, [&] { s.bracket(); });
    s.play(2, 40, 40, 40, [&] { s.unpriced(); });
    s.play(3, 40, 48, 40, [] {});
    s.expect_only_fill(ExpectedFill::Limit, 3);
}

void unpriced_first() {
    Strategy s("unpriced first");
    s.enter();
    s.play(1, 40, 40, 40, [&] { s.unpriced(); });
    s.play(2, 40, 40, 40, [&] { s.bracket(); });
    s.play(3, 40, 48, 40, [] {});
    s.check("closed trades after limit crossing", 0u, s.closed_trade_count());
    s.play(4, 40, 40, 33, [&] { s.strategy_close("L", "clear"); });
    s.check("closed trades after stop crossing", 0u, s.closed_trade_count());
    s.play(5, 40, 40, 40, [] {});
    s.expect_only_fill(ExpectedFill::Close, 5);
}

void bracket_alone() {
    Strategy s("bracket alone");
    s.enter();
    s.play(1, 40, 40, 40, [&] { s.bracket(); });
    s.play(2, 40, 40, 40, [] {});
    s.play(3, 40, 48, 40, [] {});
    s.expect_only_fill(ExpectedFill::Limit, 3);
}

} // namespace

int main() {
    bracket_first();
    unpriced_first();
    bracket_alone();
    return failures ? 1 : 0;
}
