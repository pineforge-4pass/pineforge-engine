#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>

using namespace pineforge;

namespace {
struct RoundTrip final : source::PineStrategyHost {
    int until_order;

    explicit RoundTrip(bool history) : until_order(history ? 4 : 1) {
        source::PineStrategyConfig config{};
        config.initial_capital = 10000;
        config.calc_on_order_fills = !history;
        config.calc_on_every_history_tick = history;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar&) override {
        if (--until_order != 0) return;
        strategy_entry("buy", true, na<double>(), na<double>(), 1);
        strategy_exit("take", "buy", 103, na<double>());
    }
};

bool closing_book(bool history) {
    // Open -> low -> limit -> high -> close. Only the first three prices
    // belong to the trade; the report point belongs to the flat book.
    const Bar bars[]{{99, 101, 98, 100, 1, 0}, {100, 104, 98, 101, 1, 60'000}};
    RoundTrip host(history);
    host.run(bars, 2, "1", "1", false);
    if (!host.last_error().empty() || host.closed_trade_count() != 1) {
        std::cerr << "NOT COMPARED history=" << history << ": expected one closed trade, got "
                  << host.closed_trade_count() << " " << host.last_error() << '\n';
        return false;
    }
    ReportC report{};
    host.fill_report(&report);
    bool ok = false;
    if (report.trades_len != 1 || report.equity_curve_len != 2) {
        std::cerr << "NOT COMPARED history=" << history << ": expected 1 trade and 2 marks, got "
                  << report.trades_len << " and " << report.equity_curve_len << '\n';
    } else {
        const auto& trade = report.trades[0];
        const auto& point = report.equity_curve[1];
        if (trade.qty != 1 || trade.entry_price != 100 || trade.exit_price != 103
            || trade.entry_time != bars[1].timestamp || trade.exit_time != bars[1].timestamp) {
            std::cerr << "NOT COMPARED history=" << history << ": expected 1 @ 100 -> 103 on 60000, got "
                      << trade.qty << " @ " << trade.entry_price << " -> " << trade.exit_price
                      << " on " << trade.entry_time << " -> " << trade.exit_time << '\n';
        } else {
            ok = point.time_ms == bars[1].timestamp && point.equity == 10003 && point.open_profit == 0
                && trade.max_runup == 3 && trade.max_drawdown == 2;
            if (!ok)
                std::cerr << "FAIL history=" << history << ": expected time/equity/open/up/down "
                          << "60000/10003/0/3/2, got " << point.time_ms << "/" << point.equity
                          << "/" << point.open_profit << "/" << trade.max_runup
                          << "/" << trade.max_drawdown << '\n';
        }
    }
    host.free_report(&report);
    return ok;
}
} // namespace

int main() {
    const bool fills = closing_book(false);
    const bool ticks = closing_book(true);
    return fills && ticks ? 0 : 1;
}
