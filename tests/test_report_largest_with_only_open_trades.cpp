// With an open trade and no finished one, the largest win, the largest loss
// and their percents are empty in the report.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Host final : source::PineStrategyHost {
    Host() {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("low", true, none, none, 1);
        if (pine_bar_index() == 1) strategy_entry("high", true, none, none, 1);
    }
};

bool no_largest_trade(const pf_trade_stats_t& stats) {
    return std::isnan(stats.largest_win) && std::isnan(stats.largest_win_pct)
        && std::isnan(stats.largest_loss) && std::isnan(stats.largest_loss_pct);
}
} // namespace

int main() {
    Host host;
    // Buys at 100 and at 120; the last close is 110. One open trade is 10 up,
    // the other 10 down, and neither has finished.
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000},
                        {100, 100, 100, 100, 1, 120000},
                        {120, 120, 120, 120, 1, 180000},
                        {120, 120, 110, 110, 1, 240000}};
    host.run(bars, 4, "1", "1");

    ReportC report{};
    host.fill_report(&report);
    bool ok = host.last_error().empty() && host.trade_count() == 0
        && host.live_position_size() == 2 && report.trades_len == 2;
    if (ok)
        ok = report.trades[0].open_at_end == 1 && report.trades[0].pnl == 10
            && report.trades[1].open_at_end == 1 && report.trades[1].pnl == -10;
    if (!ok)
        std::printf("expected two open trades, 10 up and 10 down; got %d rows, %d finished, "
                    "%g held (%s)\n", report.trades_len, host.trade_count(),
                    host.live_position_size(), host.last_error().c_str());
    else {
        const auto& all = report.metrics.all;
        ok = all.num_trades == 0 && no_largest_trade(all) && no_largest_trade(report.metrics.longs);
        if (!ok)
            std::printf("expected empty largest win and loss; got %d trades, win %g (%g%%), "
                        "loss %g (%g%%)\n", all.num_trades, all.largest_win, all.largest_win_pct,
                        all.largest_loss, all.largest_loss_pct);
    }
    BacktestEngine::free_report(&report);
    return ok ? 0 : 1;
}
