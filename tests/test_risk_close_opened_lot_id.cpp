// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr auto order = "Close entry(s) order strategy.close_0";
constexpr auto target = "Close entry(s) order seed";

enum class Limit { Loss, Margin, Drawdown, Fills };

struct Script final : source::PineStrategyHost {
    explicit Script(Limit limit) {
        source::PineStrategyConfig config;
        config.initial_capital = 200;
        config.margin_long = 0;
        config.margin_short = limit == Limit::Margin ? 100 : 0;
        configure_pine_strategy(config);
        attach_pine_execution_adapter();
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        switch (limit) {
        case Limit::Loss: set_pine_risk_max_intraday_loss(5, false); break;
        case Limit::Margin: break;
        case Limit::Drawdown: set_pine_risk_max_drawdown(15, false); break;
        case Limit::Fills: set_pine_risk_max_intraday_filled_orders(3); break;
        }
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("seed", true, missing, missing, 2);
        if (pine_bar_index() == 1) {
            // As in test_close_opened_lot_id, the cancel restores the sizing
            // book. The trim sells first, so the two-unit close opens one short.
            strategy_order("trim", false, 1);
            strategy_order("rest", true, 1, 50);
            strategy_cancel("rest");
            strategy_close("seed", "turn", missing, missing, false, 1);
        }
        if (trade_count() == 3) closed_id = closed_trade_entry_id(2);
    }

    // Capture the first presentation for the closing action. A later
    // calculation alone would miss a name corrected after publication.
    Trade presented_closed_trade(std::size_t index) const override {
        auto row = PineStrategyHost::presented_closed_trade(index);
        if (index == 2 && !row.open_at_end && !presented) {
            first_row = closed_trade(index).entry_id;
            first_id = closed_trade_entry_id(2);
            first_report = row.entry_id;
            presented = true;
        }
        return row;
    }

    mutable bool presented = false;
    mutable std::string first_row, first_id, first_report;
    std::string closed_id;
};

Bar point(double price, int minute) {
    return {price, price, price, price, 1, minute * 60000};
}

bool check(Limit limit, const char* reason, double turn, double next) {
    Script host(limit);
    const Bar bars[] = {point(100, 1), point(100, 2), point(turn, 3), point(next, 4), point(next, 5)};
    const bool fed = host.stream_begin(bars, 2, "1", "1") && host.stream_push_bar(bars[2]);
    const int actions = host.stream_order_actions_len();
    if (!fed || actions < 3) {
        std::cerr << "NOT COMPARED " << reason << ": fed " << fed << "/1, actions "
                  << actions << "/at least 3, error '" << host.last_error() << "'/''\n";
        return false;
    }
    // The fill cap can close the new lot before the next calculation.
    const auto opening = host.stream_order_action_at(2);
    if (!opening.is_entry || opening.order_id != order || !opening.entry_incarnation) {
        std::cerr << "NOT COMPARED " << reason << ": opening " << opening.is_entry
                  << "/1, order '" << opening.order_id << "'/'" << order << "', lot "
                  << opening.entry_incarnation << "/nonzero\n";
        return false;
    }
    const bool ended = host.stream_push_bar(bars[3]) && host.stream_push_bar(bars[4])
        && host.stream_end(false);
    if (!ended || host.live_position_size() != 0 || host.closed_trade_count() != 3 || !host.presented) {
        std::cerr << "NOT COMPARED " << reason << ": ended " << ended << "/1, position "
                  << host.live_position_size() << "/0, closed " << host.closed_trade_count()
                  << "/3, presented " << host.presented << "/1, error '" << host.last_error() << "'/''\n";
        return false;
    }
    const auto row = host.closed_trade(2);
    if (row.entry_incarnation != opening.entry_incarnation || row.exit_comment != reason) {
        std::cerr << "NOT COMPARED closed/open lot " << row.entry_incarnation << '/'
                  << opening.entry_incarnation << ", reason '" << row.exit_comment << "'/'"
                  << reason << "'\n";
        return false;
    }
    bool ok = true;
    const auto expect = [&](const char* field, const std::string& actual) {
        if (actual == target) return;
        std::cerr << "FAIL " << reason << ' ' << field << ": '" << actual << "'/'" << target << "'\n";
        ok = false;
    };
    expect("first closed row", host.first_row);
    expect("first closedtrades.entry_id", host.first_id);
    expect("first trade list", host.first_report);
    expect("closed row", row.entry_id);
    expect("closedtrades.entry_id", host.closed_id);
    expect("trade list", host.get_report_trade(2).entry_id);
    return ok;
}
} // namespace

int main() {
    // The short loses ten on the next open.
    bool ok = check(Limit::Loss, "Close Position (Max intraday Loss)", 100, 110);
    // follows the rule; no measured case. Required margin 175 exceeds equity 125.
    ok &= check(Limit::Margin, "Margin call", 100, 175);
    // follows the rule; no measured case. Closing both seed units realizes a loss of twenty.
    ok &= check(Limit::Drawdown, "Close Position (Max Drawdown)", 90, 90);
    // follows the rule; no measured case. Seed, trim and the turn are three fills.
    ok &= check(Limit::Fills, "Close Position (Max number of filled orders in one day)", 100, 100);
    return ok ? 0 : 1;
}
