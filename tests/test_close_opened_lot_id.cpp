// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

struct Script final : source::PineStrategyHost {
    explicit Script(bool all) : all(all) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("seed", true, missing, missing, 2);
        if (pine_bar_index() == 1) {
            // Cancelling the limit restores both units for sizing, but the trim
            // still sells first. The close sells one to flatten and one to open.
            strategy_order("trim", false, 1);
            strategy_order("rest", true, 1, 50);
            strategy_cancel("rest");
            if (all) strategy_close_all("turn");
            else strategy_close("seed", "turn", missing, missing, false, 1);
        }
        if (pine_bar_index() == 2) {
            open_id = open_trade_entry_id(0);
            strategy_order("finish", true, 1);
        }
        if (pine_bar_index() == 3) closed_id = closed_trade_entry_id(trade_count() - 1);
    }

    bool all;
    std::string open_id, closed_id;
};

bool check(bool all, const char* order, const char* closed) {
    Script host(all);
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000}, {100, 100, 100, 100, 1, 120000},
                        {100, 100, 100, 100, 1, 180000}, {100, 100, 100, 100, 1, 240000}};
    const bool fed = host.stream_begin(bars, 2, "1", "1") && host.stream_push_bar(bars[2]);
    const int count = host.stream_order_actions_len();
    // rules :552: one close names its fill and the new lot.
    // rules :310, :345, :463, :552: trim one, close one, open one short.
    if (!fed || host.live_position_size() != -1 || count != 3 || host.closed_trade_count() != 2) {
        std::cerr << "NOT COMPARED " << order << ": fed " << fed << "/1, position "
                  << host.live_position_size() << "/-1, actions " << count << "/3, closed "
                  << host.closed_trade_count() << "/2, error '" << host.last_error() << "'/''\n";
        return false;
    }
    // rules :552: each fill uses its order's own id.
    const auto& trim = host.stream_order_action_at(0);
    if (trim.is_entry || trim.order_id != "trim") {
        std::cerr << "NOT COMPARED " << order << ": first action '" << trim.order_id
                  << "'/'trim', is_entry " << trim.is_entry << "/0\n";
        return false;
    }
    const auto lot = host.stream_order_action_at(2).entry_incarnation;
    const auto open = host.native_open_lots(bars[2].close);
    if (!lot || open.size() != 1 || open.front().entry_incarnation != lot) {
        std::cerr << "NOT COMPARED " << order << ": lots " << open.size() << "/1, lot/action "
                  << (open.empty() ? 0 : open.front().entry_incarnation) << '/' << lot << '\n';
        return false;
    }
    bool ok = true;
    const auto expect = [&](const char* field, const std::string& actual, const char* expected) {
        if (actual == expected) return;
        std::cerr << "FAIL " << field << ": '" << actual << "'/'" << expected << "'\n";
        ok = false;
    };
    // The trim is a separate order. Both following actions belong to one fill.
    for (int i = 1; i < count; ++i) {
        const auto& action = host.stream_order_action_at(i);
        if (action.is_entry != (i == 2)) {
            std::cerr << "NOT COMPARED " << order << ": action " << i << " is_entry "
                      << action.is_entry << '/' << (i == 2) << '\n';
            return false;
        }
        expect(action.is_entry ? "opening action" : "closing action", action.order_id, order);
    }
    expect("open trade", host.open_id, order);
    expect("open lot", open.front().entry_label, order);
    const bool ended = host.stream_push_bar(bars[3]) && host.stream_end(false);
    // rules :382, :552: once closed the same lot has its own trade row.
    if (!ended || host.live_position_size() != 0 || host.closed_trade_count() != 3) {
        std::cerr << "NOT COMPARED " << order << ": ended " << ended << "/1, position "
                  << host.live_position_size() << "/0, closed " << host.closed_trade_count()
                  << "/3, error '" << host.last_error() << "'/''\n";
        return false;
    }
    const auto row = host.closed_trade(2);
    if (row.entry_incarnation != lot) {
        std::cerr << "NOT COMPARED " << order << ": closed/open lot " << row.entry_incarnation
                  << '/' << lot << " (both must identify the same nonzero lot)\n";
        return false;
    }
    expect("closed trade", row.entry_id, closed);
    expect("script closed trade", host.closed_id, closed);
    const auto report = host.get_report_trade(2);
    expect("trade list", report.entry_id, closed);
    // rules :97, :99: the list's entry row shows the close's comment.
    expect("trade list comment", report.entry_comment, "turn");
    return ok;
}
} // namespace

int main() {
    // rules :97, :99, :552: the first close has number zero and the open lot uses its order id.
    constexpr auto first = "Close entry(s) order strategy.close_0";
    // rules :97, :99: the closed lot shows the close's target entry.
    constexpr auto seed = "Close entry(s) order seed";
    // rules :98, :99, :552: every close_all uses the position order id, open and closed.
    constexpr auto position = "Close position order";
    const bool named = check(false, first, seed);
    const bool whole = check(true, position, position);
    return named && whole ? 0 : 1;
}
