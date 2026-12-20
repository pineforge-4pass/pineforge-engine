#pragma once

// The report's trade statistics as src/engine_metrics.cpp
// computed them at 3fc010a8b (the lane's base commit), before lane L7a moved
// the loop body into TradeStatsAccumulator::fold() and the tail into
// finish(). Net now uses the two independent totals in this reference.
//
// tests/test_trade_stats_accumulator.cpp compares every field of the engine's
// accumulator against this reference on fixed edge rows and on random rows,
// for all three TradeFilters, with a byte comparison of pf_trade_stats_t.
//
// Source-free: it includes only public engine/metrics declarations.

#include <pineforge/engine.hpp>
#include <pineforge/metrics.hpp>

#include <limits>

namespace trade_stats_reference {

using pineforge::TradeC;
using pineforge::metrics::TradeFilter;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

inline bool match(const TradeC& t, TradeFilter f) {
    return f == TradeFilter::ALL || (f == TradeFilter::LONG) == (t.is_long != 0);
}

}  // namespace

// Independent array reference, including the report's positive loss sign.
inline pf_trade_stats_t compute_trade_stats(const TradeC* trades, int n,
                                            TradeFilter filter, double initial_capital) {
    pf_trade_stats_t s{};
    double entry_fees = 0.0;
    double pct_sum = 0.0, win_pct_sum = 0.0, loss_pct_sum = 0.0;
    double bars_sum = 0.0, win_bars_sum = 0.0, loss_bars_sum = 0.0;
    int streak_w = 0, streak_l = 0;
    double largest_win = 0.0, largest_win_pct = 0.0;
    double largest_loss = 0.0, largest_loss_pct = 0.0;  // magnitudes

    for (int i = 0; i < n; ++i) {
        const TradeC& t = trades[i];
        if (!match(t, filter)) continue;
        if (t.open_at_end) {
            entry_fees += t.entry_commission;
            continue;
        }
        ++s.num_trades;
        s.commission_paid += t.commission;
        pct_sum += t.pnl_pct;
        // TV counts bars-in-trade inclusively of the entry bar (TV=9 vs the
        // exclusive diff 8, all blocks; validated 2026-06-12 vs TV export).
        const double bars = (double)(t.exit_bar_index - t.entry_bar_index) + 1.0;
        bars_sum += bars;
        if (t.pnl > 0.0) {
            ++s.num_wins;
            s.gross_profit += t.pnl;
            win_pct_sum += t.pnl_pct;
            win_bars_sum += bars;
            streak_l = 0;
            if (++streak_w > s.max_consecutive_wins) s.max_consecutive_wins = streak_w;
            // TV "Largest profit %" is the independent max of per-trade %,
            // NOT the % of the largest-USD win (validated 2026-06-12 vs TV
            // export). Track the two maxima separately.
            if (t.pnl > largest_win) largest_win = t.pnl;
            if (t.pnl_pct > largest_win_pct) largest_win_pct = t.pnl_pct;
        } else if (t.pnl < 0.0) {
            ++s.num_losses;
            s.gross_loss += -t.pnl;            // positive magnitude
            loss_pct_sum += -t.pnl_pct;
            loss_bars_sum += bars;
            streak_w = 0;
            if (++streak_l > s.max_consecutive_losses) s.max_consecutive_losses = streak_l;
            // Independent maxima, mirroring the win side. pnl_pct is net
            // return-on-cost (sign == pnl sign), so -pnl_pct is a true
            // positive magnitude for losses.
            if (-t.pnl > largest_loss) largest_loss = -t.pnl;
            if (-t.pnl_pct > largest_loss_pct) largest_loss_pct = -t.pnl_pct;
        } else {
            ++s.num_even;                      // even trades break both streaks
            streak_w = 0;
            streak_l = 0;
        }
    }

    const double closed_loss = s.gross_loss;
    s.net_profit = s.gross_profit - closed_loss - entry_fees;
    s.gross_loss += entry_fees;
    s.commission_paid += entry_fees;
    const bool cap_ok = initial_capital > 0.0;
    s.net_profit_pct   = cap_ok ? s.net_profit   / initial_capital * 100.0 : kNaN;
    s.gross_profit_pct = cap_ok ? s.gross_profit / initial_capital * 100.0 : kNaN;
    s.gross_loss_pct   = cap_ok ? s.gross_loss   / initial_capital * 100.0 : kNaN;
    s.percent_profitable = s.num_trades > 0
        ? (double)s.num_wins / (double)s.num_trades * 100.0 : kNaN;
    s.profit_factor = s.gross_loss > 0.0 ? s.gross_profit / s.gross_loss : kNaN;
    s.avg_trade     = s.num_trades > 0 ? s.net_profit / s.num_trades : kNaN;
    s.avg_trade_pct = s.num_trades > 0 ? pct_sum / s.num_trades : kNaN;
    s.avg_win       = s.num_wins   > 0 ? s.gross_profit / s.num_wins : kNaN;
    s.avg_win_pct   = s.num_wins   > 0 ? win_pct_sum / s.num_wins : kNaN;
    s.avg_loss      = s.num_losses > 0 ? closed_loss / s.num_losses : kNaN;
    s.avg_loss_pct  = s.num_losses > 0 ? loss_pct_sum / s.num_losses : kNaN;
    // expectation corrected: NaN -> 0, because losses alone give a zero numerator.
    s.ratio_avg_win_avg_loss = s.avg_loss > 0.0
        ? (s.num_wins ? s.avg_win : 0.0) / s.avg_loss : kNaN;
    s.largest_win      = s.num_wins   > 0 ? largest_win      : kNaN;
    s.largest_win_pct  = s.num_wins   > 0 ? largest_win_pct  : kNaN;
    s.largest_loss     = s.num_losses > 0 ? largest_loss     : kNaN;
    s.largest_loss_pct = s.num_losses > 0 ? largest_loss_pct : kNaN;
    s.expectancy = s.num_trades > 0
        ? ((double)s.num_wins / s.num_trades) * (s.num_wins > 0 ? s.avg_win : 0.0)
          - ((double)s.num_losses / s.num_trades) * (s.num_losses > 0 ? s.avg_loss : 0.0)
        : kNaN;
    // expectation corrected: NaN -> 0, because an empty group has zero average bars.
    s.avg_bars_in_trade  = s.num_trades > 0 ? bars_sum / s.num_trades : 0.0;
    s.avg_bars_in_wins   = s.num_wins   > 0 ? win_bars_sum / s.num_wins : 0.0;
    s.avg_bars_in_losses = s.num_losses > 0 ? loss_bars_sum / s.num_losses : 0.0;
    return s;
}

}  // namespace trade_stats_reference
