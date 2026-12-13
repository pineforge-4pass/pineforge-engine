// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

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
        link_.bar(bar, [&](bool) { script(); });
    }

    template<class Script>
    void play(int index, double open, double high, Script script) {
        play(index, open, high, open, script);
    }

    void enter(double units) {
        play(0, 40, 40, [&] { strategy_entry("lot", true, none, none, units); });
    }

    void half() {
        strategy_exit("A", "lot", 45, none, none, none, none, 50, "A");
    }

    void stop(double price) {
        strategy_exit("B", "lot", none, price);
    }

    void finish() {
        play(4, 42, 42, [] {});
        link_.end();
    }

    template<class Expected, class Actual>
    void check(const char* field, const Expected& expected, const Actual& actual) const {
        if (expected == actual) return;
        ++failures;
        std::cerr << name << ' ' << field << ": expected " << expected
                  << ", got " << actual << '\n';
    }

    void fill(std::size_t index, const char* comment, double units, double price, int bar) const {
        if (index >= closed_trade_count()) return; // The count is checked in each case.
        const auto trade = closed_trade(index);
        check("exit", comment, trade.exit_comment);
        check("units", units, trade.qty);
        check("price", price, trade.exit_price);
        check("bar", bar, trade.exit_bar_index);
    }
};

void stop_first() {
    Strategy s("stop first");
    s.enter(4);
    s.play(1, 40, 40, [&] { s.stop(35); });
    s.play(2, 40, 40, [&] {
        s.half();
        s.stop(none);
    });
    s.play(3, 40, 48, [&] {
        s.stop(35);
        s.strategy_close("lot", "close");
    });

    // Prices made up; the rule is recorded.
    s.check("held past limit", 4, s.live_position_size());
    s.finish();
    s.check("closed trades", 1u, s.closed_trade_count());
    s.fill(0, "close", 4, 42, 4);
    s.check("after close", 0, s.live_position_size());
}

void limit_first() {
    Strategy s("limit first");
    s.enter(4);
    s.play(1, 40, 40, [&] {
        s.half();
        s.stop(none);
    });
    s.play(2, 40, 40, [&] { s.stop(35); });
    s.play(3, 40, 48, [&] {
        s.stop(35);
        s.strategy_close("lot", "close");
    });

    // Prices made up; the rule is recorded.
    s.check("held past limit", 2, s.live_position_size());
    s.finish();
    s.check("closed trades", 2u, s.closed_trade_count());
    s.fill(0, "A", 2, 45, 3);
    s.fill(1, "close", 2, 42, 4);
    s.check("after close", 0, s.live_position_size());
}

void below_one_step() {
    Strategy s("half of one step");
    s.enter(1);
    s.play(1, 40, 40, [&] { s.half(); });
    s.play(2, 40, 40, [] {});
    s.play(3, 40, 48, [&] { s.strategy_close("lot", "close"); });

    // Prices made up; the rule is recorded.
    s.check("held past limit", 1, s.live_position_size());
    s.finish();
    s.check("closed trades", 1u, s.closed_trade_count());
    s.fill(0, "close", 1, 42, 4);
    s.check("after close", 0, s.live_position_size());
}

void first_call_without_price() {
    Strategy s("first call without price");
    s.play(0, 40, 40, [&] {
        s.strategy_entry("lot", true, none, none, 4);
        s.stop(none);
    });
    s.play(1, 40, 40, [&] { s.half(); });
    s.play(2, 40, 48, [&] {
        s.strategy_exit("B", "lot", none, 35, none, none, none, 100, "B");
    });

    // Prices made up; the rule is recorded.
    s.check("held past limit", 4, s.live_position_size());
    s.play(3, 40, 40, 33, [] {});
    s.finish();
    s.check("closed trades", 1u, s.closed_trade_count());
    s.fill(0, "B", 4, 35, 3);
    s.check("after stop", 0, s.live_position_size());
}

void half_without_price() {
    Strategy s("half without price");
    s.enter(4);
    s.play(1, 40, 40, [&] {
        s.strategy_exit("B", "lot", none, none, none, none, none, 50);
        s.strategy_exit("A", "lot", 45, none, none, none, none, 100, "A");
    });
    s.play(2, 40, 48, [] {});
    s.play(3, 40, 40, [&] { s.strategy_close("lot", "close"); });

    // Prices made up; the rule is recorded.
    s.check("held past limit", 2, s.live_position_size());
    s.finish();
    s.check("closed trades", 2u, s.closed_trade_count());
    s.fill(0, "A", 2, 45, 2);
    s.fill(1, "close", 2, 42, 4);
    s.check("after close", 0, s.live_position_size());
}

void keep_only_limit() {
    Strategy s("keep only limit");
    s.enter(4);
    s.play(1, 40, 40, [&] {
        s.strategy_exit("B", "lot", 45, 35, none, none, none, 100, "B");
    });
    s.play(2, 40, 40, [&] {
        s.strategy_exit("B", "lot", 45, none, none, none, none, 100, "B");
    });
    // The low is closer to the open, so the old stop is crossed first.
    s.play(3, 40, 48, 33, [] {});
    s.finish();

    // Prices made up; the rule is recorded.
    s.check("closed trades", 1u, s.closed_trade_count());
    s.fill(0, "B", 4, 45, 3);
    s.check("after limit", 0, s.live_position_size());
}

} // namespace

int main() {
    stop_first();
    limit_first();
    below_one_step();
    first_call_without_price();
    half_without_price();
    keep_only_limit();
    return failures ? 1 : 0;
}
