// SPDX-License-Identifier: Apache-2.0
// A close that meets a smaller position than it was sized for opens a lot on
// the other side. That lot has the close's name: in the open trade, in the
// closed trade list and in the report. strategy.close finds the lot by the
// name of the open trade. The names a close shows are those of
// docs/pages/live-surface.md, "String lifetimes and id conventions". Made-up
// prices.
#include <pineforge/bar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace pineforge;

constexpr std::int64_t start = 1'736'121'600'000; // 2025-01-06 00:00 UTC

enum class Close { Drawdown, DailyLoss, FillCap, LosingDays, Named, All };

struct Script final : source::PineStrategyHost {
    Script(Close close, double units, bool by_name = false)
        : close(close), units(units), by_name(by_name) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.margin_long = 0;
        config.margin_short = 0;
        if (!by_script()) {
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            config.commission_value = 10;
        }
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("qty_step", 1);
        if (close == Close::Drawdown) set_pine_risk_max_drawdown(25, false);
        if (close == Close::DailyLoss) set_pine_risk_max_intraday_loss(15, false);
        if (close == Close::FillCap) set_pine_risk_max_intraday_filled_orders(3);
        if (close == Close::LosingDays) set_pine_risk_max_cons_loss_days(1);
    }

    bool by_script() const { return close == Close::Named || close == Close::All; }

    void on_source_bar(const Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        const int i = pine_bar_index();
        if (i == 0) {
            // Buys the opened lot back on the last bar. It must already wait
            // when a limit starts to block new orders.
            if (!by_name) strategy_order("out", true, units, 90);
            if (by_script()) {
                strategy_entry("lot", true, none, none, 2);
            } else {
                strategy_order("first", true, 1);
                strategy_order("lot", true, 2);
            }
        }
        if (i == 1 && by_script()) {
            // The cancel gives the close its two units back, but the older sale
            // still sells one first. One unit of the close opens a short.
            strategy_order("trim", false, 1);
            strategy_order("rest", true, 1, 50);
            strategy_cancel("rest");
            if (close == Close::All) strategy_close_all();
            else strategy_close("lot", "", none, none, false, 1);
        }
        if (i == 1 && !by_script()) {
            // The close of "lot" waits for the next open. The sale of "first"
            // trades now and reaches the limit, so the forced close is sized
            // while "lot" is still held.
            strategy_close("lot", "", none, none, false, 1);
            strategy_close("first", "", none, none, true, 2);
        }
        if (i == 2) {
            held = signed_position_size();
            if (held != 0) open_name = open_trade_entry_id(0);
        }
        if (i == 3 && by_name) strategy_close(open_trade_entry_id(0), "", none, none, false, 3);
        if (i == 3 && trade_count() == 3) closed_name = closed_trade_entry_id(2);
        if (i == 4) left = signed_position_size();
    }

    Close close;
    double units; // of the lot the close opens
    bool by_name; // the script closes that lot by its name, not "out"
    double held = 0, left = std::numeric_limits<double>::quiet_NaN();
    std::string open_name, closed_name;
};

bool check(const char* label, Close close, double units, const char* open, const char* closed) {
    // The losing days close is sized when the next day starts.
    const std::int64_t next = start + (close == Close::LosingDays ? 86'400'000 : 120'000);
    const Bar bars[] = {
        {100, 100, 100, 100, 1, start},
        {100, 100, 100, 100, 1, start + 60'000},
        {100, 100, 100, 100, 1, next},
        {90, 90, 90, 90, 1, next + 60'000},
    };
    Script host(close, units);
    host.run(bars, 4, "1", "1");
    // Two older closes come first; the third closed trade is the opened lot.
    if (!host.last_error().empty() || host.held != -units || host.trade_count() != 3
        || host.report_trade_count() != 3 || host.get_report_trade(2).is_long
        || host.get_report_trade(2).qty != units) {
        std::cerr << "NOT COMPARED " << label << ": held " << host.held << '/' << -units
                  << ", closed trades " << host.trade_count() << "/3, report rows "
                  << host.report_trade_count() << "/3, error '" << host.last_error() << "'/''\n";
        return false;
    }
    bool ok = true;
    const auto expect = [&](const char* where, const std::string& got, const char* want) {
        if (got == want) return;
        std::cerr << "FAIL " << label << ", " << where << ": '" << got << "'/'" << want << "'\n";
        ok = false;
    };
    const char* c_name = strategy_closed_trade_entry_id(static_cast<BacktestEngine*>(&host), 2);
    expect("open trade", host.open_name, open);
    expect("closed trade list", host.closed_name, closed);
    expect("report", host.get_report_trade(2).entry_id, closed);
    expect("C closed trade list", c_name ? c_name : "<null>", closed);
    return ok;
}

// A forced close shows one name everywhere.
bool forced(const char* label, Close close, double units, const char* name) {
    return check(label, close, units, name, name);
}

// The daily loss close opens a short of 2. On the next day the script reads
// its name and passes that to strategy.close.
bool closed_by_name(const char* name) {
    constexpr std::int64_t next_day = start + 86'400'000;
    const Bar bars[] = {
        {100, 100, 100, 100, 1, start},
        {100, 100, 100, 100, 1, start + 60'000},
        {100, 100, 100, 100, 1, start + 120'000},
        {100, 100, 100, 100, 1, next_day},
        {100, 100, 100, 100, 1, next_day + 60'000},
    };
    Script host(Close::DailyLoss, 2, true);
    host.run(bars, 5, "1", "1");
    // The two older closes and this one make three closed trades.
    if (host.last_error().empty() && host.held == -2 && host.open_name == name && host.left == 0
        && host.trade_count() == 3) return true;
    std::cerr << "FAIL close by name: opened " << host.held << "/-2, name '" << host.open_name
              << "'/'" << name << "', left " << host.left << "/0, closed trades "
              << host.trade_count() << "/3, error '" << host.last_error() << "'/''\n";
    return false;
}
} // namespace

int main() {
    // A risk limit's close shows its reason (the page above). After the sale of
    // "first" the loss is three fees of 10, over the drawdown limit of 25.
    bool ok = forced("drawdown", Close::Drawdown, 2, "Close Position (Max Drawdown)");
    // The sale's own fee counts from the next look, so this look sees 20, over 15.
    ok &= forced("daily loss", Close::DailyLoss, 2, "Close Position (Max intraday Loss)");
    // Two buys and the sale of "first" are three filled orders.
    ok &= forced("filled orders", Close::FillCap, 2,
                 "Close Position (Max number of filled orders in one day)");
    // The first day ends below the initial capital, so it is a losing day.
    ok &= forced("losing days", Close::LosingDays, 2, "Close Position (Max consecutive loss days)");
    // strategy.close closes the entry it names, and a daily block ends with the
    // next day's first bar (docs/order-machine.md).
    ok &= closed_by_name("Close Position (Max intraday Loss)");
    // A script's close: the open trade has the order's own id
    // (docs/order-machine.md), the trade list the name of what the call closes
    // (the page above).
    ok &= check("close", Close::Named, 1, "Close entry(s) order strategy.close_0",
                "Close entry(s) order lot");
    ok &= check("close all", Close::All, 1, "Close position order", "Close position order");
    return ok ? 0 : 1;
}
