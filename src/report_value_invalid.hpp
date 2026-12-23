#pragma once

#include <pineforge/run_failure.hpp>

#include <cmath>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>

namespace pineforge::report {

// Keep the actual double through settlement and every fold. Only the
// published copy uses the report's absent value for a non-finite number.
inline double number(double value) noexcept {
    return std::isfinite(value) ? value : std::numeric_limits<double>::quiet_NaN();
}

// The same in place, for the long arrays: what is finite isn't written again.
inline void publish_number(double& value) noexcept {
    if (!std::isfinite(value)) value = number(value);
}

template<class Trade>
inline void publish_trade(Trade& t) noexcept {
    for (auto* v : {&t.entry_price, &t.exit_price, &t.qty, &t.pnl, &t.pnl_pct,
                    &t.max_runup, &t.max_drawdown, &t.commission, &t.entry_commission})
        publish_number(*v);
}

template<class Point>
inline void publish_point(Point& p) noexcept {
    publish_number(p.equity);
    publish_number(p.open_profit);
}

template<class Report>
inline void publish_scalars(Report& r) noexcept {
    r.net_profit = number(r.net_profit);
    auto& m = r.metrics;
    for (auto* s : {&m.all, &m.longs, &m.shorts}) {
        for (auto* v : {&s->percent_profitable, &s->net_profit, &s->net_profit_pct,
                        &s->gross_profit, &s->gross_profit_pct, &s->gross_loss,
                        &s->gross_loss_pct, &s->profit_factor, &s->avg_trade,
                        &s->avg_trade_pct, &s->avg_win, &s->avg_win_pct, &s->avg_loss,
                        &s->avg_loss_pct, &s->ratio_avg_win_avg_loss, &s->largest_win,
                        &s->largest_win_pct, &s->largest_loss, &s->largest_loss_pct,
                        &s->commission_paid, &s->expectancy, &s->avg_bars_in_trade,
                        &s->avg_bars_in_wins, &s->avg_bars_in_losses})
            *v = number(*v);
    }
    auto& e = m.equity;
    for (auto* v : {&e.max_equity_drawdown, &e.max_equity_drawdown_pct,
                    &e.max_equity_runup, &e.max_equity_runup_pct, &e.buy_hold_return,
                    &e.buy_hold_return_pct, &e.sharpe_monthly, &e.sortino_monthly,
                    &e.sharpe_bar, &e.sortino_bar, &e.cagr, &e.calmar,
                    &e.recovery_factor, &e.time_in_market_pct, &e.open_pl})
        *v = number(*v);
}

// An instant the platform's calendar cannot express (a failed local-time
// lookup) is an invalid report timestamp, never a key read from a zeroed value.
inline void throw_unrepresentable_time(const char* field) {
    throw coded<std::runtime_error>(
        RunFailureCode::report_result_invalid,
        RunFailureArgs{{"field", field}, {"reason", "type_schema"}},
        "The report timestamp cannot be represented in the chart timezone.");
}

}  // namespace pineforge::report
