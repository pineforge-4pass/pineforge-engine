/*
 * test_range_end_close_port.cpp — TradingView's range-end accounting, read
 * through the public report: a position still open after the final bar
 * has a range-end row marked at that bar's close. The mark does not
 * settle the position.
 *
 * The report's rows are the script's closed trades followed by the range-end
 * rows: report_trade_count() counts both, get_report_trade(i) reads either
 * and trade_count() counts the closed trades alone, so the range-end rows
 * are the report rows behind them. The equity curve is read from
 * fill_report() (equity_curve, equity_curve_len) and the entry incarnation
 * of a report row from strategy_closed_trade_entry_incarnation().
 *
 * Four pins of tests/test_range_end_close.cpp, each with the legacy bars,
 * script, settings and expected values (invented prices and timestamps):
 *
 *   C. Open SHORT at end: mirror of the long row with the short sign; entry
 *      252.00, last close 258.50 gives -6.50 on qty 1, and the row's pnl_pct.
 *   F. Equity curve: a long at 252 is marked at each bar's close,
 *      including bars without fills. The entry fee reduces equity once.
 *      The ending account marks the open lot at 256 in the shorter run
 *      and 262 in the full run.
 *   I. Identity: the range-end row carries the open lot's entry_incarnation
 *      like any other close, and the C ABI accessor reads it at the row's
 *      REPORT index (behind the script's closed trades); the real run's
 *      incarnations increase in entry order.
 *   I. (re-run) A second run() on the same handle starts from nothing: the
 *      rows of the first run do not leak into a run that ends flat.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

// Include order is load-bearing: pineforge.h BEFORE engine.hpp keeps the
// per-strategy declarations visible (engine.hpp defines PINEFORGE_NO_STRATEGY_DECLS).
#include <pineforge/pineforge.h>   // strategy_closed_trade_entry_incarnation (pin I)
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                  \
    do {                                                                       \
        double _a = (a), _b = (b);                                             \
        if (!(std::fabs(_a - _b) <= (tol))) {                                  \
            std::printf("  FAIL  %s:%d  %s == %.10f, expected %.10f\n",        \
                        __FILE__, __LINE__, #a, _a, _b);                       \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

static Bar mk_bar(int64_t ts, double o, double h, double l, double c) {
    Bar b;
    b.open = o; b.high = h; b.low = l; b.close = c;
    b.volume = 1.0; b.timestamp = ts;
    return b;
}

namespace {

constexpr int64_t kDay = 86'400'000;

// Scripted probe: fixed qty 1, commission and slippage per constructor,
// margin rates 0 (no margin call). 'L' / 'S' place a market entry that
// fills on the next bar's open; 'C' closes everything; '.' does nothing.
class Probe : public pineforge::source::PineStrategyHost {
public:
    Probe(double commission_pct = 0.0, int slippage_ticks = 0,
          int pyramiding = 1) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = commission_pct;
        config.margin_long = 0.0;
        config.margin_short = 0.0;
        config.pyramiding = pyramiding;
        config.process_orders_on_close = false;
        config.slippage = slippage_ticks;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }
    std::string script;
    void on_source_bar(const Bar& /*bar*/) override {
        const int bar = pine_bar_index();
        if (bar < 0 || bar >= (int)script.size()) return;
        switch (script[bar]) {
            case 'L': strategy_entry("L", true); break;
            case 'S': strategy_entry("S", false); break;
            case 'C': strategy_close_all(); break;
            default: break;
        }
    }
};

// The report rows behind the script's closed trades are the range-end rows
// (report_trade_count() counts the closed trades first, then those rows).
int range_end_rows(const Probe& eng) {
    return eng.report_trade_count() - eng.trade_count();
}

std::vector<Bar> daily_bars(int n, double last_close) {
    // Invented plateau: signal 250.00, entry 252.00 on bar 1, daily labels
    // at (i + 1) * kDay. Each caller designs its final mark or interior path.
    std::vector<Bar> bars;
    for (int i = 0; i < n; ++i) {
        double px = (i == 0) ? 250.00 : 252.00;
        bars.push_back(mk_bar((int64_t)(i + 1) * kDay, px, px + 10.00, px - 10.00, px));
    }
    bars.back().close = last_close;
    bars.back().high = std::max(bars.back().high, last_close);
    bars.back().low = std::min(bars.back().low, last_close);
    return bars;
}

// Ported from tests/test_range_end_close.cpp:233.
void test_open_short_at_end() {
    std::printf("-- C: open short at end (252.00 -> 258.50 = -6.50) --\n");
    Probe eng;
    eng.script = "S...";
    auto bars = daily_bars(4, 258.50);
    eng.run(bars.data(), (int)bars.size());
    CHECK(eng.trade_count() == 0);
    CHECK(range_end_rows(eng) == 1);
    if (range_end_rows(eng) == 1) {
        const Trade t = eng.get_report_trade(eng.trade_count());
        CHECK(t.open_at_end);
        CHECK(!t.is_long);
        CHECK_NEAR(t.entry_price, 252.00, 1e-9);
        CHECK_NEAR(t.exit_price, 258.50, 1e-9);
        CHECK_NEAR(t.pnl, -6.50, 1e-9); // short: (252.00 - 258.50) * 1
        CHECK_NEAR(t.pnl_pct, -6.50 / 252.00 * 100.0, 1e-9); // short PnL / entry notional
        CHECK(t.exit_bar_index == 3);
    }
}

// The entry bar samples the fill. Later bars without fills use the close.
void test_equity_curve_earlier_points_unchanged() {
    std::printf("-- F: mark the held lot at every close, including range end --\n");
    auto bars = daily_bars(6, 262.00);
    bars[3].close = 248.00; bars[3].low = 246.00;      // an interior drawdown bar
    bars[4].close = 256.00; bars[4].high = 266.00;
    Probe full(/*commission_pct=*/0.1);
    full.script = "L.....";
    full.run(bars.data(), (int)bars.size());
    Probe shorter(/*commission_pct=*/0.1);
    shorter.script = "L.....";
    shorter.run(bars.data(), (int)bars.size() - 1);   // stops one bar earlier
    ReportC rep{};
    full.fill_report(&rep);
    ReportC shorter_rep{};
    shorter.fill_report(&shorter_rep);
    const pf_equity_point_t* full_curve = rep.equity_curve;
    const pf_equity_point_t* shorter_curve = shorter_rep.equity_curve;
    CHECK(rep.equity_curve_len == 6);
    CHECK(shorter_rep.equity_curve_len == 5);
    // The point reads need both curves at the lengths checked above.
    if (rep.equity_curve_len == 6 && shorter_rep.equity_curve_len == 5) {
        // Points 0..3 (before the shorter run's own last bar) are identical.
        for (int64_t i = 0; i + 1 < shorter_rep.equity_curve_len
                            && i < rep.equity_curve_len; ++i) {
            CHECK(full_curve[i].time_ms == shorter_curve[i].time_ms);
            CHECK_NEAR(full_curve[i].equity, shorter_curve[i].equity, 1e-12);
            CHECK_NEAR(full_curve[i].open_profit, shorter_curve[i].open_profit, 1e-12);
        }
        // Source: derived: rules-o :253 (6e). Only the entry fee at 252 has been paid.
        const double balance = 100000.0 - 252.00 * 0.001;
        // Source: derived: rules-o :253 (6e). expectation corrected: 0 -> -4, because bar 3 closes at 248.
        CHECK_NEAR(full_curve[3].open_profit, 248.00 - 252.00, 1e-12);
        CHECK_NEAR(full_curve[3].equity, balance + (248.00 - 252.00), 1e-9);
        // Source: derived: rules-o :253 (6e). expectation corrected: 100004 -> 100003.748, because the entry fee is paid.
        CHECK_NEAR(full_curve[4].open_profit, 256.00 - 252.00, 1e-9);
        CHECK_NEAR(full_curve[4].equity, balance + (256.00 - 252.00), 1e-9);

        // Source: derived: rules-o :253 (6e). The same close at 256 ends the shorter run.
        CHECK(full_curve[4].time_ms == shorter_curve[4].time_ms);
        // Source: derived: rules-o :253 (6e). expectation corrected: 0/100003.492 -> 4/100003.748, because the mark pays no exit fee.
        CHECK_NEAR(shorter_curve[4].open_profit, 256.00 - 252.00, 1e-12);
        CHECK_NEAR(shorter_curve[4].equity, balance + (256.00 - 252.00), 1e-9);

        const pf_equity_point_t& last = full_curve[rep.equity_curve_len - 1];
        // Source: derived: rules-o :253 (6e). expectation corrected: 0 -> 10, because the full run closes at 262.
        CHECK_NEAR(last.open_profit, 262.00 - 252.00, 1e-12);
        CHECK_NEAR(last.equity, 100000.0 + rep.net_profit + last.open_profit, 1e-9);
        // Source: derived: rules :847, :848, the ending account marks the open lot at each run's final chart close.
        CHECK_NEAR(shorter_rep.metrics.equity.open_pl, 256.00 - 252.00, 1e-12);
        CHECK_NEAR(rep.metrics.equity.open_pl, 262.00 - 252.00, 1e-12);
    }
    // Source: derived: rules :847, :848, expectation corrected: 9.486 -> -0.252, because no trade closed and only the entry fee was paid.
    CHECK_NEAR(rep.net_profit, -252.00 * 0.001, 1e-9);
    // Source: derived: rules :847, :848, the end-of-list report contains the open lot's row.
    CHECK(rep.total_trades == 1);
    // Source: derived: rules :847, :848, expectation corrected: 1 -> 0, because the open lot is reported separately.
    CHECK(rep.metrics.all.num_trades == 0 && "closed-trade count is zero");
    CHECK(rep.trades_len == 1 && rep.trades != nullptr && rep.trades[0].open_at_end == 1
          && "one report trade row marked open at end");
    // Source: derived: rules :847, :848, expectation corrected: 0.514 -> 0.252, because the exit at 262 is only a quote.
    CHECK_NEAR(rep.metrics.all.commission_paid, 252.00 * 0.001, 1e-12);
    // time in market counts the last bar as in-market (position open at its
    // close, as before): 5 of 6 bars.
    CHECK_NEAR(rep.metrics.equity.time_in_market_pct, 5.0 / 6.0 * 100.0, 1e-9);
    BacktestEngine::free_report(&rep);
    BacktestEngine::free_report(&shorter_rep);
}

// Ported from tests/test_range_end_close.cpp:410.
void test_range_end_row_incarnation_through_c_abi() {
    std::printf("-- I: range-end row exposes its entry incarnation via the C ABI --\n");
    Probe eng;
    eng.script = "L.C.L...";
    auto bars = daily_bars(8, 258.50);
    eng.run(bars.data(), (int)bars.size());
    CHECK(eng.trade_count() == 1);
    CHECK(range_end_rows(eng) == 1);
    CHECK(eng.report_trade_count() == 2);
    ReportC rep{};
    eng.fill_report(&rep);
    CHECK(rep.total_trades == 2);
    pf_strategy_t h = static_cast<pf_strategy_t>(&eng);
    const uint64_t closed_inc = strategy_closed_trade_entry_incarnation(h, 0);
    const uint64_t range_end_inc = strategy_closed_trade_entry_incarnation(h, 1);
    // Both rows come from a real broker entry, so both carry provenance.
    CHECK(closed_inc != 0);
    CHECK(range_end_inc != 0);                                   // pre-fix: 0
    if (eng.trade_count() == 1 && range_end_rows(eng) == 1) {
        CHECK(closed_inc == eng.get_report_trade(0).entry_incarnation);
        CHECK(range_end_inc == eng.get_report_trade(eng.trade_count()).entry_incarnation);
        // Distinct physical entries (the same entry id "L" re-used) get
        // distinct, increasing incarnations — the identity the grader keys on.
        CHECK(range_end_inc > closed_inc);
    }
    // One past the last report row is still out of range.
    CHECK(strategy_closed_trade_entry_incarnation(h, 2) == 0);
    CHECK(strategy_closed_trade_entry_incarnation(h, -1) == 0);
    BacktestEngine::free_report(&rep);
}

// Ported from tests/test_range_end_close.cpp:472.
void test_rerun_clears_rows() {
    std::printf("-- I: re-run clears the range-end rows --\n");
    Probe eng;
    eng.script = "L...";
    auto bars = daily_bars(4, 258.50);
    eng.run(bars.data(), (int)bars.size());
    CHECK(range_end_rows(eng) == 1);
    eng.script = "L.C.";
    eng.run(bars.data(), (int)bars.size());
    CHECK(range_end_rows(eng) == 0);
    CHECK(eng.trade_count() == 1);
}

}  // namespace

int main() {
    test_open_short_at_end();
    test_equity_curve_earlier_points_unchanged();
    test_range_end_row_incarnation_through_c_abi();
    test_rerun_clears_rows();
    std::printf("%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
