// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();

struct Case {
    const char* entry;
    bool buy;
    std::string comment;
    bool split;
    std::string name;
};

struct Script final : source::PineStrategyHost {
    explicit Script(const Case& input) : input(input) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry(input.entry, input.buy, missing, missing, 5);
        if (pine_bar_index() == 1) {
            // Cancelling the resting order restores five units for sizing.
            // The first order still takes three, leaving two for the close.
            strategy_order("trim", !input.buy, 3);
            strategy_order("rest", input.buy, 1, input.buy ? 50 : 150);
            strategy_cancel("rest");
            strategy_close(input.entry, input.comment, input.split ? 1 : missing, missing, false, 1);
            if (input.split) strategy_close(input.entry, input.comment, 4, missing, false, 2);
        }
        if (pine_bar_index() == 2) {
            open_id = open_trade_entry_id(0);
            open_text = open_trade_entry_comment(0);
            strategy_close_all();
        }
        if (pine_bar_index() == 3) {
            const int last = trade_count() - 1;
            closed_id = closed_trade_entry_id(last);
            closed_text = closed_trade_entry_comment(last);
        }
    }

    const Case& input;
    std::string open_id, open_text, closed_id, closed_text;
};

bool check(const Case& input) {
    Script host(input);
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 60'000},
        {100, 100, 100, 100, 1, 120'000},
        {100, 100, 100, 100, 1, 180'000},
        {100, 100, 100, 100, 1, 240'000},
    };
    const int opened = input.split ? 3 : 2; // Trim, one or two closes, then the opening.
    if (!host.stream_begin(bars, 2, "1", "1") || !host.stream_push_bar(bars[2])
        || host.live_position_size() != (input.buy ? -3 : 3)
        || host.stream_order_actions_len() != opened + 1) {
        std::cerr << "Expected three units on the other side: " << host.last_error() << '\n';
        return false;
    }
    const auto& name = input.name;
    const auto& text = input.comment.empty() ? name : input.comment;
    bool ok = true;
    const auto expect = [&](const char* field, const std::string& actual, const std::string& expected) {
        if (actual == expected) return;
        std::cerr << field << ": got '" << actual << "', expected '" << expected << "'\n";
        ok = false;
    };
    expect("open entry id", host.open_id, name);
    expect("open entry comment", host.open_text, text);
    expect("preceding order", host.stream_order_action_at(0).order_id, "trim");
    for (int i = 1; i <= opened; ++i) {
        const auto& action = host.stream_order_action_at(i);
        if (action.is_entry != (i == opened)) return false;
        expect(action.is_entry ? "opening action" : "closing action", action.order_id, name);
        expect("action comment", action.comment, text);
    }
    const auto lot = host.stream_order_action_at(opened).entry_incarnation;
    host.stream_order_actions_clear();
    if (!host.stream_push_bar(bars[3]) || host.live_position_size() != 0
        || host.trade_count() != opened + 1 || host.stream_order_actions_len() != 1) {
        std::cerr << "Expected the excess lot to close: " << host.last_error() << '\n';
        return false;
    }
    const auto& finish = host.stream_order_action_at(0);
    if (finish.is_entry || !lot || finish.entry_incarnation != lot) return false;
    expect("close all action", finish.order_id, "Close position order");
    if (!host.stream_end(false)) return false;
    expect("closed entry id", host.closed_id, name);
    expect("closed entry comment", host.closed_text, text);
    const auto& row = host.materialize_report_trade(opened);
    if (row.entry_incarnation != lot || row.is_long == input.buy) return false;
    expect("report entry id", row.entry_id, name);
    expect("report entry comment", row.entry_comment, text);
    auto* handle = static_cast<BacktestEngine*>(&host);
    const char* id = strategy_closed_trade_entry_id(handle, opened);
    const char* entry_comment = strategy_closed_trade_entry_comment(handle, opened);
    expect("C entry id", id ? id : "<null>", name);
    expect("C entry comment", entry_comment ? entry_comment : "<null>", text);
    return ok;
}
} // namespace

int main() {
    // docs/order-machine.md: "Reports, stream actions and the script show the same name and keep any supplied comment."
    const bool blank = check({"Up", true, "", false, "Close entry(s) order Up"});
    const bool commented = check({"Down", false, "turn around", false, "Close entry(s) order Down"});
    const bool two_sites = check({"Up", true, "", true, "Close entry(s) order Up"});
    return blank && commented && two_sites ? 0 : 1;
}
