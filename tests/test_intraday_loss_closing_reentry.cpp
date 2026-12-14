#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>

namespace {
using namespace pineforge;

constexpr std::int64_t day = 24 * 60 * 60'000LL;
constexpr std::int64_t first = 18'267 * day + 10 * 60 * 60'000LL;
constexpr std::int64_t interval = 15 * 60'000LL;
constexpr double units = 4.0;
constexpr char session_close[] = "session close";
constexpr char loss_close[] = "Close Position (Max intraday Loss)";

class SessionLong final : public source::PineStrategyHost {
public:
    SessionLong(double cap, double capital, double margin) {
        source::PineStrategyConfig config{};
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = units;
        config.process_orders_on_close = true;
        config.calc_on_order_fills = false;
        config.margin_long = config.margin_short = margin;
        configure_pine_strategy(config);
        set_syminfo_session("1000-1030");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        if (cap > 0.0) set_pine_risk_max_intraday_loss(cap, false);
    }

    void on_source_bar(const Bar&) override {
        if (!session_islastbar_regular_) return;
        ++closing_bars;
        // Generated close_all uses the full-position (empty entry ID) close.
        strategy_close("", session_close);
        if (closing_bars < 4) strategy_entry("L", true);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext& point) override {
        if (point.script_bar_open_ms == first + day + interval) {
            if (fill.request().comment == session_close) {
                carried_close_units += fill.closed_units;
                carried_close_price = fill.resolved_price;
            }
            if (fill.opened_units > 0 && point.coordinate.path_phase == NativePathPhase::Close)
                reentry_units += fill.opened_units;
        }
        // A live print has no place on a bar's path; its price, different
        // from every later one of the bar, then shows that it was the first.
        if (point.script_bar_open_ms == first + 2 * day && fill.request().comment == loss_close)
            loss_at_open = point.coordinate.path_phase == NativePathPhase::Open
                || point.coordinate.provenance == NativePriceProvenance::ObservedPrint;
    }

    int closing_bars = 0;
    double carried_close_units = 0.0;
    double carried_close_price = 0.0;
    double reentry_units = 0.0;
    bool loss_at_open = false;
};

// The first bar is history. The others arrive trade by trade.
bool run_ticks(SessionLong& host, const Bar* bars, int count) {
    if (!host.stream_begin(bars, 1, "15", "15")) return false;
    std::uint64_t sequence = 0;
    for (int i = 1; i < count; ++i) {
        const Bar& bar = bars[i];
        const double prices[] = {bar.open, bar.high, bar.low, bar.close};
        for (int print = 0; print < 4; ++print)
            if (!host.stream_push_tick({bar.timestamp + print * 60'000LL, ++sequence, prices[print], 1}))
                return false;
        if (!host.stream_advance_time(bar.timestamp + interval)) return false;
    }
    return host.stream_end(false);
}

// Version 5 rule 22: a closing fill can leave a close due across the gap.
bool check_row(const char* name, double cap, bool expect_loss_close, bool ticks = false,
               double capital = 100'000.0, double margin = 100.0) {
    // Four units bought at 42 are up 24 at D's open of 48. D closes at 50.
    // The replacement is profitable at the following open of 52; waiting for
    // that bar's low would reach the cap at a different price.
    const Bar bars[] = {
        {40, 41, 39, 40, 1, first},
        {40, 43, 40, 42, 1, first + interval},
        {48, 50, 48, 49, 1, first + day},
        {49, 51, 49, 50, 1, first + day + interval},
        {52, 54, 46, 53, 1, first + 2 * day},
        {53, 55, 52, 54, 1, first + 2 * day + interval},
        {54, 55, 54, 55, 1, first + 3 * day},
        {55, 57, 55, 56, 1, first + 3 * day + interval},
    };
    SessionLong host(cap, capital, margin);
    bool delivered = true;
    if (ticks) delivered = run_ticks(host, bars, 8);
    else host.run(bars, 8, "15", "15");
    if (!delivered || host.last_run_status() != 0 || !host.last_error().empty() || host.closing_bars != 4) {
        std::fprintf(stderr, "NOT COMPARED %s: expected status 0, no error and 4 session closes; "
                     "got %d, '%s' and %d\n", name, host.last_run_status(),
                     host.last_error().c_str(), host.closing_bars);
        return false;
    }
    if (host.carried_close_units != units || host.carried_close_price != bars[3].close) {
        std::fprintf(stderr, "NOT COMPARED %s: expected D close of %g at %g, got %g at %g\n",
                     name, units, bars[3].close, host.carried_close_units, host.carried_close_price);
        return false;
    }
    if (host.reentry_units != units) {
        std::fprintf(stderr, "FAIL %s: D closing print: expected %g units opened, got %g\n",
                     name, units, host.reentry_units);
        return false;
    }
    // Rule 22: test the recorded liquidation first. A missing re-entry
    // later that day must not hide the first wrong fill.
    if (host.loss_at_open != expect_loss_close) {
        std::fprintf(stderr, "FAIL %s: loss close at next session open: expected %d, got %d; "
                     "later trades NOT COMPARED: %d/3\n", name, expect_loss_close,
                     host.loss_at_open, host.trade_count());
        return false;
    }
    if (host.trade_count() != 3 || (!ticks && host.report_trade_count() != 3)) {
        std::fprintf(stderr, "NOT COMPARED %s: expected 3 closed trades and 3 report rows, got %d and %d\n",
                     name, host.trade_count(), host.report_trade_count());
        return false;
    }
    if (host.live_position_size() != 0) {
        std::fprintf(stderr, "FAIL %s: final position: expected 0, got %g\n",
                     name, host.live_position_size());
        return false;
    }
    // Both controls use exactly the same three expected round trips.
    for (int i = 0; i < 3; ++i) {
        const int entry = 2 * i + 1;
        const bool forced = i == 1 && expect_loss_close;
        const int exit = entry + (forced ? 1 : 2);
        const double exit_price = forced ? bars[exit].open : bars[exit].close;
        const auto cause = forced ? execution::CloseCause::RiskLimit : execution::CloseCause::Script;
        const Trade t = host.get_trade(i);
        if (!t.is_long || t.entry_id != "L" || !t.entry_comment.empty() || t.qty != units || t.open_at_end
            || t.entry_bar_index != entry || t.exit_bar_index != exit
            || t.entry_time != bars[entry].timestamp || t.entry_price != bars[entry].close
            || t.exit_time != bars[exit].timestamp || t.exit_price != exit_price
            || t.exit_id != (forced ? "" : "__pine_close_all")
            || t.exit_comment != (forced ? loss_close : session_close)
            || BacktestEngine::classify_report_close_cause(t) != static_cast<int>(cause)
            || t.pnl != units * (exit_price - bars[entry].close)) {
            std::fprintf(stderr, "FAIL %s: trade %d: expected long %g at %g -> %g (%s), "
                         "bars %d -> %d; got %s %g at %g -> %g (%s), bars %d -> %d\n",
                         name, i, units, bars[entry].close, exit_price, forced ? loss_close : session_close,
                         entry, exit, t.is_long ? "long" : "short", t.qty, t.entry_price,
                         t.exit_price, t.exit_comment.c_str(), t.entry_bar_index, t.exit_bar_index);
            return false;
        }
    }
    std::printf("PASS %s\n", name);
    return true;
}
} // namespace

int main() {
    int failed = 0;
    // Recorded on TradingView (2026-12-05): a long carried over a session
    // close, sold and bought again on the next closing print. Its open profit
    // at that day's first price was above the cash limit. The new long fills
    // there and is closed at the following session's first open, in profit
    // too. The entry at the close of that session fills as usual.
    if (!check_row("cap_below_overnight_gain", 9, true)) ++failed;
    // Derived from the closing round, not measured.
    // The buy fills first. Before the sale posts its gain of 32, the new lot
    // needs 20 against 18, down 24 from the day's base. Only the limit sells at 52.
    if (!check_row("closing loss with margin", 9, true, false, 18, 10)) ++failed;
    if (!check_row("no_cap", 0, false)) ++failed;
    if (!check_row("cap_above_overnight_gain", 27, false)) ++failed;
    // Derived, not measured: the same bars trade by trade.
    if (!check_row("cap_below_overnight_gain, ticks", 9, true, true)) ++failed;
    if (!check_row("no_cap, ticks", 0, false, true)) ++failed;
    if (!check_row("cap_above_overnight_gain, ticks", 27, false, true)) ++failed;
    return failed != 0;
}
