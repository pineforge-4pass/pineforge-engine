// An exit without a parent issues no order and leaves the later trade alone.
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <tuple>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr int exit_bars = 12;
constexpr int total_bars = exit_bars + 5;

struct AbsentExitHost final : source::PineStrategyHost {
    int fanout;
    bool varying;
    int callbacks = 0, calls = 0;
    std::uint64_t entry_place = 0;

    AbsentExitHost(int count, bool vary) : fanout(count), varying(vary) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.commission_value = 0;
        config.slippage = 0;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        ++callbacks;
        if (i <= exit_bars && (live_position_size() != 0 || trade_count() != 0))
            throw std::runtime_error("an absent exit traded before the entry");
        if (i <= exit_bars && link_.standing_orders({}) != 0)
            throw std::runtime_error("an absent exit stood after the next open");
        if (i < exit_bars) {
            for (int slot = 0; slot < fanout; ++slot) {
                const auto suffix = std::to_string(slot) + "-" + std::to_string(varying ? i % 3 : 0);
                const auto comment = varying ? "call-" + std::to_string(i) + "-" + suffix : "";
                strategy_exit("guard-" + suffix, "parent-" + suffix,
                              150 + 8 * slot + (varying ? 3 * i : 0),
                              50 + 4 * slot + (varying ? 2 * i : 0),
                              missing, missing, missing, 100, comment);
                ++calls;
                if (link_.standing_orders({}) != 0)
                    throw std::runtime_error("an absent exit left a standing order");
            }
        } else if (i == exit_bars) {
            strategy_entry("parent-0-0", true, missing, missing, 1, "tail-entry");
            link_.standing_orders([&](const source::OrderLink::StandingOrder& row) {
                if (row.id == "parent-0-0") entry_place = row.place;
                return true;
            });
        } else if (i == exit_bars + 2) {
            if (live_position_size() != 1 || trade_count() != 0)
                throw std::runtime_error("an earlier exit attached to the later entry");
            strategy_close("parent-0-0", "tail-close");
        }
    }
};

struct Outcome {
    std::uint64_t issued_before_entry;
    Trade trade;
};

Outcome play(int fanout, bool varying) {
    std::array<Bar, total_bars> bars{};
    for (int i = 0; i < total_bars; ++i) {
        const bool cross = i == exit_bars + 2;
        bars[i] = {100, cross ? 300.0 : 100.0, cross ? 1.0 : 100.0, 100, 1,
                   1736121600000LL + i * 60000LL};
    }
    AbsentExitHost host(fanout, varying);
    host.run(bars.data(), total_bars, "1", "1");
    if (host.last_run_status() || !host.last_error().empty() || host.callbacks != total_bars
        || host.calls != fanout * exit_bars || !host.entry_place || host.trade_count() != 1) {
        std::cerr << "NOT COMPARED: bars " << host.callbacks << '/' << total_bars
                  << ", calls " << host.calls << '/' << fanout * exit_bars
                  << ", entry place " << host.entry_place << "/positive"
                  << ", trades " << host.trade_count() << "/1, status " << host.last_run_status()
                  << "/0 " << host.last_error() << '\n';
        throw std::runtime_error("incomplete exit workload");
    }
    const auto trade = host.get_trade(0);
    if (host.live_position_size() != 0 || trade.open_at_end || !trade.is_long || trade.qty != 1
        || trade.entry_price != 100 || trade.exit_price != 100 || trade.pnl != 0 || trade.commission != 0
        || trade.entry_bar_index != exit_bars + 1 || trade.exit_bar_index != exit_bars + 3
        || trade.entry_comment != "tail-entry" || trade.exit_comment != "tail-close"
        || trade.entry_id != "parent-0-0")
        throw std::runtime_error("expected one explicit close at the next open");
    // Places start at one. Before this entry only the exit calls could
    // have taken a place, even if their orders have since left the book.
    return {host.entry_place - 1, trade};
}

auto details(const Trade& trade) {
    return std::tie(trade.entry_time, trade.exit_time, trade.entry_incarnation,
                    trade.max_runup, trade.max_drawdown, trade.pnl_pct);
}
} // namespace

int main() {
    try {
        const auto control = play(0, false);
        if (control.issued_before_entry != 0)
            throw std::runtime_error("the control issued an order before the entry");
        // Under rule 9 an exit with neither an open lot nor a waiting opener
        // of that name issues no order, so the entry keeps the same number.
        for (const auto& observed : {play(1, false), play(2, false), play(2, true)}) {
            if (observed.issued_before_entry != control.issued_before_entry)
                throw std::runtime_error("an absent exit issued an order before the entry");
            if (details(observed.trade) != details(control.trade))
                throw std::runtime_error("absent exits changed the later trade or its opening");
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
