#pragma once

// Compare complete scale-out reports and trades across independent hosts.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace o1w_tail {
using namespace pineforge;
namespace ps = pineforge::source;

inline void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
} // namespace o1w_tail

#include "../src/source/pine_adapter.cpp"
#include "../src/source/pine_state_hash.cpp"

// Reuse exactly the original feed, commands and report owner. Its main is
// not called; no existing fixture, scale selector or assertion is changed.
#define main o1w_unused_scale_out_main
#include "test_position_tail_scale_out.cpp"
#undef main

namespace o1w_tail {
inline void equal_report(const ReportC& a, const ReportC& b) {
#define O1W_REPORT_FIELD(field) check(a.field == b.field, "report field differs: " #field)
    O1W_REPORT_FIELD(total_trades); O1W_REPORT_FIELD(trades_len); O1W_REPORT_FIELD(net_profit);
    O1W_REPORT_FIELD(input_bars_processed); O1W_REPORT_FIELD(script_bars_processed);
    O1W_REPORT_FIELD(security_feeds_total); O1W_REPORT_FIELD(security_eval_complete_total);
    O1W_REPORT_FIELD(security_eval_partial_total); O1W_REPORT_FIELD(magnifier_sub_bars_total);
    O1W_REPORT_FIELD(magnifier_sample_ticks_total); O1W_REPORT_FIELD(input_tf_seconds);
    O1W_REPORT_FIELD(script_tf_seconds); O1W_REPORT_FIELD(script_tf_ratio);
    O1W_REPORT_FIELD(needs_aggregation); O1W_REPORT_FIELD(bar_magnifier_enabled);
    O1W_REPORT_FIELD(security_diag_len); O1W_REPORT_FIELD(trace_len);
    O1W_REPORT_FIELD(trace_names_len); O1W_REPORT_FIELD(equity_curve_len);
    O1W_REPORT_FIELD(broker_state_hash_len);
#undef O1W_REPORT_FIELD
    check(std::memcmp(&a.metrics, &b.metrics, sizeof a.metrics) == 0, "report metrics differ");
    for (int i = 0; i < a.trades_len; ++i) {
        const auto& x = a.trades[i];
        const auto& y = b.trades[i];
#define O1W_TRADE_FIELD(field) check(x.field == y.field, "trade field differs: " #field)
        O1W_TRADE_FIELD(entry_time); O1W_TRADE_FIELD(exit_time);
        O1W_TRADE_FIELD(entry_price); O1W_TRADE_FIELD(exit_price);
        O1W_TRADE_FIELD(pnl); O1W_TRADE_FIELD(pnl_pct); O1W_TRADE_FIELD(is_long);
        O1W_TRADE_FIELD(max_runup); O1W_TRADE_FIELD(max_drawdown); O1W_TRADE_FIELD(qty);
        O1W_TRADE_FIELD(commission); O1W_TRADE_FIELD(entry_bar_index);
        O1W_TRADE_FIELD(exit_bar_index); O1W_TRADE_FIELD(open_at_end);
#undef O1W_TRADE_FIELD
    }
    for (int i = 0; i < a.security_diag_len; ++i) {
        const auto& x = a.security_diag[i]; const auto& y = b.security_diag[i];
        check(x.sec_id == y.sec_id && x.feed_count == y.feed_count
              && x.eval_complete_count == y.eval_complete_count
              && x.eval_partial_count == y.eval_partial_count, "security report differs");
    }
    for (int i = 0; i < a.trace_len; ++i) {
        const auto& x = a.trace[i]; const auto& y = b.trace[i];
        check(x.timestamp == y.timestamp && x.bar_index == y.bar_index
              && x.name_id == y.name_id && (x.value == y.value
                  || (std::isnan(x.value) && std::isnan(y.value))), "trace report differs");
    }
    for (int i = 0; i < a.trace_names_len; ++i)
        check(std::strcmp(a.trace_names[i], b.trace_names[i]) == 0, "trace name differs");
    for (std::int64_t i = 0; i < a.equity_curve_len; ++i) {
        const auto& x = a.equity_curve[i]; const auto& y = b.equity_curve[i];
        check(x.time_ms == y.time_ms && x.equity == y.equity
              && x.open_profit == y.open_profit, "equity report differs");
    }
}

inline std::uint64_t trade_identity(const Trade& t) {
    BrokerStateHashSink f;
    f.i(t.entry_time); f.i(t.exit_time); f.d(t.entry_price); f.d(t.exit_price);
    f.d(t.qty); f.d(t.pnl); f.d(t.pnl_pct); f.b(t.is_long);
    f.i(t.entry_bar_index); f.i(t.exit_bar_index);
    f.s(t.entry_id); f.s(t.entry_comment); f.s(t.exit_comment); f.s(t.exit_id);
    f.b(t.exit_from_bracket); f.d(t.max_runup); f.d(t.max_drawdown); f.d(t.commission);
    f.u(t.entry_incarnation); f.b(t.open_at_end); f.u(static_cast<std::uint64_t>(t.close_cause));
    return f.h;
}

template<class Host>
void equal_outcome(Host& a, Host& b) {
    check(a.last_error().empty() && b.last_error().empty(), "host run failed");
    Report ar, br;
    a.fill_report(&ar.value); b.fill_report(&br.value);
    equal_report(ar.value, br.value);
    check(a.trade_count() == b.trade_count(), "trade population differs");
    for (int i = 0; i < a.trade_count(); ++i)
        check(trade_identity(a.get_trade(i)) == trade_identity(b.get_trade(i)),
              "full trade identity differs");
}

inline void scale_run(int cycles, bool side) {
    const auto bars = feed(cycles);
    ScaleOut host(side);
    host.run(bars.data(), static_cast<int>(bars.size()));
    check(host.last_error().empty(), "scale-out run failed");
    check(host.scaled_while_open >= cycles && host.trade_count() >= cycles,
          "scale-out work fixture lost its original population");
}
} // namespace o1w_tail
