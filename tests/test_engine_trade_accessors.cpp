/*
 * Pine trade reads before entry, while adding lots and after closing.
 * A missing lot and a lot with no entry cost have different returns.
 */

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>

#include "exit_comment_tape.hpp"

#ifndef PINEFORGE_DAILY_BREAK_CLOSE_FIXTURE_DIR
#error "PINEFORGE_DAILY_BREAK_CLOSE_FIXTURE_DIR must name tests/fixtures/daily_break_close"
#endif

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                        \
        if (!(expr)) {                                                          \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                     \
        } else {                                                                \
            ++tests_passed;                                                     \
        }                                                                       \
    } while (0)

static bool near(double a, double b, double tol = 1e-6) {
    if (is_na(a) && is_na(b)) return true;
    if (is_na(a) || is_na(b)) return false;
    return std::fabs(a - b) <= tol;
}

namespace {

struct TradeIndices final : source::PineStrategyHost {
    TradeIndices() {
        source::PineStrategyConfig config;
        config.pyramiding = 3;
        configure_pine_strategy(config);
    }

    int snapshots = 0;

    void check_open(int i, bool first) const {
        // TradingView reads an na index as zero, even when the list is empty.
        CHECK(open_trade_size(i) == (first ? 2.0 : 0.0));
        CHECK(open_trade_commission(i) == (first ? open_trade_commission(0) : 0.0));
        CHECK(open_trade_profit_percent(i) == (first ? open_trade_profit_percent(0) : 0.0));
        CHECK(open_trade_max_runup(i) == (first ? open_trade_max_runup(0) : 0.0));
        CHECK(open_trade_max_runup_percent(i) == (first ? open_trade_max_runup_percent(0) : 0.0));
        CHECK(open_trade_max_drawdown(i) == (first ? open_trade_max_drawdown(0) : 0.0));
        CHECK(open_trade_max_drawdown_percent(i) == (first ? open_trade_max_drawdown_percent(0) : 0.0));
        CHECK(open_trade_entry_id(i) == (first ? "A" : ""));
        CHECK(open_trade_entry_comment(i) == (first ? "first" : ""));
        CHECK(open_trade_entry_time(i) == (first ? 120'000 : na<std::int64_t>()));
        CHECK(open_trade_entry_bar_index(i) == (first ? 1 : na<int>()));
    }

    void check_closed(int i, bool first) const {
        CHECK(closed_trade_size(i) == (first ? 2.0 : 0.0));
        CHECK(closed_trade_profit_percent(i) == (first ? closed_trade_profit_percent(0) : 0.0));
        CHECK(closed_trade_max_runup(i) == (first ? closed_trade_max_runup(0) : 0.0));
        CHECK(closed_trade_max_runup_percent(i) == (first ? closed_trade_max_runup_percent(0) : 0.0));
        CHECK(closed_trade_max_drawdown(i) == (first ? closed_trade_max_drawdown(0) : 0.0));
        CHECK(closed_trade_max_drawdown_percent(i) == (first ? closed_trade_max_drawdown_percent(0) : 0.0));
        CHECK(closed_trade_entry_id(i) == (first ? "A" : ""));
        CHECK(closed_trade_entry_comment(i) == (first ? "first" : ""));
        CHECK(closed_trade_entry_time(i) == (first ? 120'000 : na<std::int64_t>()));
        CHECK(closed_trade_entry_bar_index(i) == (first ? 1 : na<int>()));
        CHECK(closed_trade_exit_time(i) == (first ? 300'000 : na<std::int64_t>()));
    }

    void snapshot(int open, int closed) {
        if (position_entry_count_ != open || trade_count() != closed) {
            std::fprintf(stderr, "NOT COMPARED bar %d: open %d/%d, closed %d/%d\n",
                         pine_bar_index(), position_entry_count_, open, trade_count(), closed);
            ++tests_failed;
            return;
        }
        ++snapshots;
        for (int i : {-1, open, na<int>()}) check_open(i, is_na(i) && open != 0);
        for (int i : {-1, closed, na<int>()}) check_closed(i, is_na(i) && closed != 0);
        // A buys two at 100, marks at 104 and exits at 105, with no fees.
        if (open) CHECK(near(open_trade_profit_percent(0), 4.0));
        if (closed) CHECK(near(closed_trade_profit_percent(0), 5.0));
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            snapshot(0, 0);
            strategy_entry("A", true, na<double>(), na<double>(), 2, "first");
            break;
        case 1: strategy_entry("B", true); break;
        case 2: strategy_entry("C", true); break;
        case 3:
            snapshot(3, 0);
            strategy_close_all();
            break;
        case 4: snapshot(0, 3); break;
        }
    }
};

void test_trade_indices_across_fills() {
    TradeIndices host;
    const Bar bars[] = {
        {100, 100, 100, 100, 1,  60'000},
        {100, 102,  98, 101, 1, 120'000},
        {101, 103, 100, 102, 1, 180'000},
        {102, 106, 101, 104, 1, 240'000},
        {105, 105, 105, 105, 1, 300'000},
    };
    host.run(bars, 5, "1", "1");
    CHECK(host.last_error().empty());
    CHECK(host.snapshots == 3);
}

// Pyramid two long entries, capture every accessor at each bar so we can
// inspect the FLAT pre-entry, partially-open, and fully-open snapshots.
class PyramidProbe : public pineforge::source::PineStrategyHost {
public:
    static constexpr int N_BARS = 6;

    // Per-bar snapshots of every open_trade_* accessor for idx 0 + 1 +
    // out-of-range idx 99. NA is encoded as quiet_NaN for doubles, INT_MIN
    // for ints (mirrors the engine's na<T>() mapping).
    struct Snap {
        double profit_0, profit_99;
        double profit_pct_0;
        double commission_0;
        int    entry_bar_idx_0;
        std::string entry_comment_0, entry_id_0;
        double entry_price_0, entry_price_99;
        int64_t entry_time_0, entry_time_99;
        double size_0, size_99;
        double max_dd_0, max_dd_99;
        double max_dd_pct_0;
        double max_runup_0, max_runup_pct_0;
        double profit_pct_99;
        double commission_99;
        int    entry_bar_idx_99;
        std::string entry_comment_99, entry_id_99;
    };
    Snap snaps[N_BARS] = {};
    int  open_count_at[N_BARS] = {};

    PyramidProbe() {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.1;
        config.slippage = 0;
        config.pyramiding = 5;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar& bar) override {
        // Bar 1: enter "L1" with comment "first"
        if (bar_index_ == 1) {
            strategy_entry("L1", true,
                           std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::quiet_NaN(),
                           1.0, "first");
        }
        // Bar 3: pyramid in second long entry "L2" with comment "second"
        if (bar_index_ == 3) {
            strategy_entry("L2", true,
                           std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::quiet_NaN(),
                           1.0, "second");
        }

        Snap& s = snaps[bar_index_];
        open_count_at[bar_index_] = (int)pyramid_entries_.size();

        s.profit_0   = open_trade_profit(0);
        s.profit_99  = open_trade_profit(99);
        s.profit_pct_0  = open_trade_profit_percent(0);
        s.profit_pct_99 = open_trade_profit_percent(99);
        s.commission_0  = open_trade_commission(0);
        s.commission_99 = open_trade_commission(99);
        s.entry_bar_idx_0  = open_trade_entry_bar_index(0);
        s.entry_bar_idx_99 = open_trade_entry_bar_index(99);
        s.entry_comment_0  = open_trade_entry_comment(0);
        s.entry_comment_99 = open_trade_entry_comment(99);
        s.entry_id_0   = open_trade_entry_id(0);
        s.entry_id_99  = open_trade_entry_id(99);
        s.entry_price_0  = open_trade_entry_price(0);
        s.entry_price_99 = open_trade_entry_price(99);
        s.entry_time_0   = open_trade_entry_time(0);
        s.entry_time_99  = open_trade_entry_time(99);
        s.size_0      = open_trade_size(0);
        s.size_99     = open_trade_size(99);
        s.max_dd_0    = open_trade_max_drawdown(0);
        s.max_dd_99   = open_trade_max_drawdown(99);
        s.max_dd_pct_0 = open_trade_max_drawdown_percent(0);
        s.max_runup_0  = open_trade_max_runup(0);
        s.max_runup_pct_0 = open_trade_max_runup_percent(0);
    }
};

}  // namespace

static void test_open_trade_accessors_flat_then_pyramid() {
    std::printf("test_open_trade_accessors_flat_then_pyramid\n");
    PyramidProbe strat;

    // 6 bars, fairly tame OHLC. Entries fill at the next bar's open.
    Bar bars[6] = {
        // open, high, low, close, volume, timestamp(ms)
        {100, 105,  95, 100, 1000,  60'000},
        {100, 108, 100, 105, 1000, 120'000},  // bar 1: entry "L1" placed → fills here at open=100
        {105, 112, 103, 108, 1000, 180'000},  // bar 2: position open
        {108, 110, 105, 109, 1000, 240'000},  // bar 3: pyramid "L2" placed → fills next bar
        {109, 115, 107, 113, 1000, 300'000},  // bar 4: L2 fills at open=109
        {113, 118, 110, 116, 1000, 360'000},
    };
    strat.run(bars, 6);

    // ---- Bar 0: FLAT — no entry has filled yet ----
    {
        const auto& s = strat.snaps[0];
        CHECK(strat.open_count_at[0] == 0);
        CHECK(is_na(s.profit_0));
        // expectation corrected: na -> 0, because TradingView gives zero before the first fill.
        CHECK(s.profit_pct_0 == 0.0);
        // expectation corrected: na -> 0, because TradingView gives zero while no trade is open.
        CHECK(s.commission_0 == 0.0);
        CHECK(is_na(s.entry_bar_idx_0));
        // With no open trades, the entry id and comment are empty.
        CHECK(s.entry_comment_0.empty());
        CHECK(s.entry_id_0.empty());
        CHECK(is_na(s.entry_price_0));
        // The entry time at index zero with no open trades is na.
        CHECK(is_na(s.entry_time_0));
        // expectation corrected: na -> 0, because TradingView gives zero while no trade is open.
        CHECK(s.size_0 == 0.0);
        // Cumulative metrics return 0.0 (not na) when FLAT — the documented
        // semantics; verifies the early-out branches in
        // open_trade_max_drawdown / _runup / their _percent siblings.
        CHECK(near(s.max_dd_0, 0.0));
        CHECK(near(s.max_dd_pct_0, 0.0));
        CHECK(near(s.max_runup_0, 0.0));
        CHECK(near(s.max_runup_pct_0, 0.0));
    }

    // ---- Bar 2: one open entry (L1 placed on bar 1, filled on bar 2's open=105).
    // entry_bar_index / time are set at fill, not placement, so they record bar 2.
    {
        const auto& s = strat.snaps[2];
        CHECK(strat.open_count_at[2] == 1);
        CHECK(near(s.entry_price_0, 105.0));   // bar 2 open
        CHECK(near(s.size_0, 1.0));
        CHECK(s.entry_bar_idx_0 == 2);          // fill bar, not placement bar
        CHECK(s.entry_id_0 == "L1");
        CHECK(s.entry_comment_0 == "first");
        CHECK(s.entry_time_0 == 180'000);       // bar 2 timestamp

        // open profit: (close - entry_price) * qty, less the fee paid at the entry and the fee of
        // closing at this price, as recorded on TradingView.
        // close=108, entry=105, qty=1, fees 105 * 0.1 / 100 = 0.105 and 108 * 0.1 / 100 = 0.108
        // expectation corrected: 2.895 -> 2.787, because the closing fee is taken off too.
        CHECK(near(s.profit_0, (108.0 - 105.0) * 1.0 - 0.105 - 0.108));
        // The return uses the share price plus its opening commission as the cost.
        // Here the gain is 2.787 on 105.105.
        CHECK(near(s.profit_pct_0, (3.0 - 0.105 - 0.108) / (105.0 + 0.105) * 100.0));
        CHECK(near(s.commission_0, 0.105));
    }

    // ---- Bar 4: two open pyramid entries (L1 from bar 2 fill, L2 just filled on bar 4) ----
    {
        const auto& s = strat.snaps[4];
        CHECK(strat.open_count_at[4] == 2);
        // Index 99 is past the last open trade.
        CHECK(is_na(s.profit_99));
        // expectation corrected: na -> 0, because TradingView gives zero past the last lot.
        CHECK(s.profit_pct_99 == 0.0);
        // expectation corrected: na -> 0, derived from the reading without an open trade.
        CHECK(s.commission_99 == 0.0);
        CHECK(is_na(s.entry_bar_idx_99));
        // The entry id and comment are empty past the last open trade.
        CHECK(s.entry_comment_99.empty());
        CHECK(s.entry_id_99.empty());
        CHECK(is_na(s.entry_price_99));
        // The entry time one past the last open trade is na.
        CHECK(is_na(s.entry_time_99));
        // expectation corrected: na -> 0, derived from the reading without an open trade.
        CHECK(s.size_99 == 0.0);
        CHECK(near(s.max_dd_99, 0.0));   // cumulative metric → 0, not na
    }

    // ---- Bar 5: drawdown / runup metrics should be ≥ 0 ----
    {
        const auto& s = strat.snaps[5];
        CHECK(s.max_runup_0 >= 0.0);
        CHECK(s.max_runup_pct_0 >= 0.0);
        CHECK(s.max_dd_0 >= 0.0);
        CHECK(s.max_dd_pct_0 >= 0.0);
        // The L1 entry (price 100) saw close 116 by bar 5 → runup ≥ 0
        CHECK(s.max_runup_0 > 0.0);
    }
}

// Short-side variant: confirms the !is_long branch in
// open_trade_profit / open_trade_profit_percent.
namespace {
class ShortProbe : public pineforge::source::PineStrategyHost {
public:
    double profit_at_close = 0;
    double pct_at_close = 0;
    double open_size_at_close = 0;
    double closed_size_after = 0;
    ShortProbe() {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 2.0;
        config.commission_value = 0.0;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar& bar) override {
        (void)bar;
        if (bar_index_ == 1) {
            strategy_entry("S1", false);
        }
        if (bar_index_ == 3) {
            // Read the snapshots BEFORE we close
            profit_at_close = open_trade_profit(0);
            pct_at_close = open_trade_profit_percent(0);
            open_size_at_close = open_trade_size(0);
            strategy_close("S1");
        }
        if (bar_index_ == 4) {
            closed_size_after = closed_trade_size(0);
        }
    }
};
}  // namespace

static void test_open_trade_short_path() {
    std::printf("test_open_trade_short_path\n");
    ShortProbe strat;
    Bar bars[5] = {
        {100, 102,  98, 100, 1000,  60'000},
        {100, 102,  98, 100, 1000, 120'000},  // entry "S1" placed → fills next bar at open
        { 99, 100,  94,  95,  500, 180'000},  // S1 short fills at open=99
        { 95,  96,  90,  92,  500, 240'000},  // snapshot at close=92, then request close
        { 92,  95,  90,  93,  500, 300'000},  // close fills at open=92; read closed size
    };
    strat.run(bars, 5);

    // Snapshot is taken on bar 3 inside on_bar(), where current_bar_.close = 92.
    // Entry filled at open=99 short, qty=2, commission=0.
    // profit (short) = (entry - close) * qty - commission = (99 - 92) * 2 = 14
    CHECK(near(strat.profit_at_close, 14.0));
    // profit_percent: net return-on-cost (TV convention, 2026-06-12) =
    // profit / entry_cost * 100 = 14 / (99*2) * 100 ≈ 7.0707%
    // (was the gross short price-ratio (99/92-1)*100 ≈ 7.6087%).
    CHECK(near(strat.pct_at_close, 14.0 / (99.0 * 2.0) * 100.0, 1e-6));
    CHECK(near(strat.open_size_at_close, -2.0));
    CHECK(near(strat.closed_size_after, -2.0));
}

// Zero-price guard branches in open_trade_profit_percent /
// open_trade_max_*_percent. Hard to hit with a normal feed (entry prices
// > 0), so we drive a pyramid_entries_ entry directly via a friend-style
// derived-class accessor. The cleanest way: subclass and add a setter
// that injects a synthetic PyramidEntry with price = 0. PyramidEntry is
// declared in engine.hpp so we have its layout.
// open_trade_* accessors are protected on BacktestEngine, so we expose
// them via thin public wrappers on the probe to call from outside the
// class hierarchy.
namespace {
class ZeroPriceProbe : public pineforge::source::PineStrategyHost {
public:
    void inject_zero_priced_pyramid_entry() {
        position_side_ = PositionSide::LONG;
        PyramidEntry pe{};
        pe.price = 0.0;
        pe.qty = 1.0;
        pe.entry_id = "Z";
        pe.entry_comment = "zero";
        pe.entry_bar_index = 0;
        pe.time = 0;
        pe.max_drawdown = 0.0;
        pe.max_runup = 0.0;
        pyramid_entries_.push_back(pe);
        current_bar_ = Bar{1, 1, 1, 1, 1, 0};
    }
    double pub_profit_pct(int i)  const { return open_trade_profit_percent(i); }
    double pub_max_dd_pct(int i)  const { return open_trade_max_drawdown_percent(i); }
    double pub_max_run_pct(int i) const { return open_trade_max_runup_percent(i); }
    std::string pub_position_entry_name() const { return position_entry_name(); }
    double pub_max_drawdown_percent() const { return max_drawdown_percent(); }
    int64_t pub_time_close() const { return time_close(); }
    void set_initial_capital(double val) { initial_capital_ = val; }
    void drop_from(double peak, double drop) {
        keep_extremes(equity_extremes(), initial_capital_, initial_capital_);
        observe_lot(peak, 0, 0);
        observe_equity(peak, 0, -drop);
    }
    void set_current_bar_timestamp(int64_t ts) { current_bar_.timestamp = ts; }
    void set_script_tf(const std::string& tf) { script_tf_ = tf; }
    void set_syminfo_session(const std::string& sess) { syminfo_.session = sess; }
    void set_syminfo_timezone(const std::string& tz) { syminfo_.timezone = tz; }
    void on_source_bar(const Bar& bar) override { (void)bar; }
};
}  // namespace

static void test_open_trade_zero_price_guard() {
    std::printf("test_open_trade_zero_price_guard\n");
    ZeroPriceProbe p;
    p.inject_zero_priced_pyramid_entry();
    // Without a fee the total cost is zero, so there is no profit ratio.
    CHECK(is_na(p.pub_profit_pct(0)));
    // TradingView reports zero for both excursions at zero cost.
    CHECK(near(p.pub_max_dd_pct(0), 0.0));
    CHECK(near(p.pub_max_run_pct(0), 0.0));
}

static void test_engine_core_helpers() {
    std::printf("test_engine_core_helpers\n");
    ZeroPriceProbe p;
    // Test flat position / initial states
    CHECK(p.pub_position_entry_name() == "");
    p.set_initial_capital(100000.0);
    p.drop_from(125000.0, 5000.0);
    // expectation corrected: 5 -> 4, because 5000 falls from 125000, not 100000.
    CHECK(near(p.pub_max_drawdown_percent(), 4.0));

    // Test time_close
    p.set_current_bar_timestamp(1716595200000LL); // some epoch ms
    p.set_script_tf("60");
    p.set_syminfo_session("24x7");
    p.set_syminfo_timezone("UTC");
    // Verify it doesn't throw or crash and returns a non-zero timestamp
    int64_t tc = p.pub_time_close();
    CHECK(tc > 0);

    // Now populate/test active states
    p.inject_zero_priced_pyramid_entry();
    CHECK(p.pub_position_entry_name() == "Z");
}


// The chart's time_close on a D / W / M chart, as TradingView reads it: the
// chart bar's period closes at its last traded close, to the millisecond,
// whatever time of day the bar's stamp reads (lane W11-ENG-TIME-COLOR,
// tests/fixtures/daily_break_close/README.md). Each w11-tclose3 tape spells
// "time_close - time" in milliseconds first; every reading is replayed on the
// lane's symbol facts. Exchange holidays and early closes are not modelled:
// US_EQ_A's 2025-07-03 (13:00 ET) and the XAUUSD week and month that ended on
// 2024-11-29 (14:45 ET; the daily bars keep 17:00) are pinned as the
// readings TradingView closes early.
static void test_chart_time_close_tapes() {
    std::printf("test_chart_time_close_tapes\n");
    struct Chart {
        const char* slug;
        const char* tf;
        const char* session;
        const char* timezone;
        int early_closes;  // readings TradingView closes before the session's close
    };
    static const Chart charts[] = {
        {"w11-tclose3-xau1d", "1D", "1700-1700", "America/New_York", 0},
        {"w11-tclose3-btc1d", "1D", "24x7", "UTC", 0},
        {"w11-tclose3-eur1d", "1D", "1700-1700", "America/New_York", 0},
        {"w11-tclose3-us_eq_a1d", "1D", "0930-1600", "America/New_York", 1},
        {"w11-tclose3-xauw", "1W", "1700-1700", "America/New_York", 1},
        {"w11-tclose3-xaum", "1M", "1700-1700", "America/New_York", 1},
    };
    for (const Chart& chart : charts) {
        bool ok = true;
        const auto readings =
            exit_comment_tape::read(PINEFORGE_DAILY_BREAK_CLOSE_FIXTURE_DIR, chart.slug, ok);
        CHECK(ok);
        ZeroPriceProbe p;
        p.set_script_tf(chart.tf);
        p.set_syminfo_session(chart.session);
        p.set_syminfo_timezone(chart.timezone);
        int wrong = 0;
        int early = 0;
        for (const auto& reading : readings) {
            const auto spelled = exit_comment_tape::split(reading.signal, ',');
            if (spelled.empty() || spelled[0] == "n") { ++wrong; continue; }
            const long long tv = std::atoll(spelled[0].c_str());
            p.set_current_bar_timestamp(reading.bar_ms);
            const int64_t tc = p.pub_time_close();
            const long long engine = is_na(tc) ? -1 : static_cast<long long>(tc - reading.bar_ms);
            if (engine == tv) continue;
            if (!is_na(tc) && engine > tv) { ++early; continue; }
            if (++wrong <= 5) {
                std::printf("  %s bar %lld: tv %lld engine %lld\n", chart.slug,
                            static_cast<long long>(reading.bar_ms), tv, engine);
            }
        }
        std::printf("  %s: %zu bars, %d early closes, %d differ\n", chart.slug, readings.size(),
                    early, wrong);
        CHECK(!readings.empty());
        CHECK(early == chart.early_closes);
        CHECK(wrong == 0);
    }
}

// A D / W chart bar stamped outside its session -- before the open or after
// the close, as some feeds stamp a daily bar at midnight -- is the bar of the
// session it opens, as a stamp in OANDA's 17:00 ET break is: its time_close
// is that session's close, never an instant before the bar. TradingView
// stamps its own equity bars at the 09:30 ET open, so no tape reaches this;
// session_covered_instant_ms is the engine's rule for such a stamp.
static void test_chart_time_close_gap_stamps() {
    std::printf("test_chart_time_close_gap_stamps\n");
    struct Case {
        const char* tf;
        int64_t bar;
        int64_t close;
    };
    // New York on standard time: 09:30 ET is 14:30Z, 16:00 ET 21:00Z.
    const Case cases[] = {
        {"1D", 1741064400000LL, 1741122000000LL},  // Tue 03-04 00:00 ET -> Tue 16:00 ET
        {"1D", 1741046400000LL, 1741122000000LL},  // Tue 03-04 00:00Z (Mon 19:00 ET) -> Tue 16:00 ET
        {"1D", 1741039200000LL, 1741122000000LL},  // Mon 03-03 22:00Z (17:00 ET, after the close)
        {"1D", 1741098600000LL, 1741122000000LL},  // Tue 09:30 ET, in session: unchanged
        {"1W", 1740978000000LL, 1741381200000LL},  // Mon 03-03 00:00 ET -> Fri 03-07 16:00 ET
        // A week or month dated on a weekend the session does not trade is the
        // next period's (Sunday-dated): its close is that period's last one.
        {"1W", 1740891600000LL, 1741381200000LL},  // Sun 03-02 00:00 ET -> Fri 03-07 16:00 ET
        {"1M", 1756612800000LL, 1759262400000LL},  // Sun 08-31 00:00 ET -> Tue 09-30 16:00 ET
    };
    ZeroPriceProbe p;
    p.set_syminfo_session("0930-1600");
    p.set_syminfo_timezone("America/New_York");
    for (const Case& c : cases) {
        p.set_script_tf(c.tf);
        p.set_current_bar_timestamp(c.bar);
        const int64_t tc = p.pub_time_close();
        if (tc != c.close) {
            std::printf("  %s bar %lld: time_close %lld, want %lld\n", c.tf,
                        static_cast<long long>(c.bar), static_cast<long long>(tc),
                        static_cast<long long>(c.close));
        }
        CHECK(tc == c.close);
        CHECK(tc > c.bar);
    }
}

// The chart's time_close on an intraday chart whose session opens off the
// hour: TradingView builds the chart's bars on the session's own grid, so a
// bar closes one timeframe after its open, the last one at the session's
// close (lab tv w12-ctclose-*, tests/fixtures/session_period): NASDAQ:US_EQ_A 60
// opens 09:30 .. 15:30 ET and its 15:30 bar closes at 16:00; US_EQ_A 45 the
// same from 09:30 in 45-minute steps; NSE:NIFTY 60 from 09:15 IST, its 15:15
// bar closing at 15:30. The accessor reads time_close(timeframe.period,
// syminfo.session), whose intraday bars are the session's (lane
// W12-ENG-TIME item 2); the epoch grid it read before closed US_EQ_A's 09:30
// bar at 10:00.
#ifndef PINEFORGE_SESSION_PERIOD_FIXTURE_DIR
#error "PINEFORGE_SESSION_PERIOD_FIXTURE_DIR must name tests/fixtures/session_period"
#endif

static void test_chart_time_close_intraday_session_grid() {
    std::printf("test_chart_time_close_intraday_session_grid\n");
    struct Chart {
        const char* slug;
        const char* tf;
        const char* session;
        const char* timezone;
    };
    static const Chart charts[] = {
        {"w12-ctclose-us_eq_a60", "60", "0930-1600", "America/New_York"},
        {"w12-ctclose-us_eq_a45", "45", "0930-1600", "America/New_York"},
        {"w12-ctclose-nifty60", "60", "0915-1530", "Asia/Kolkata"},
    };
    for (const Chart& chart : charts) {
        bool ok = true;
        const auto readings =
            exit_comment_tape::read(PINEFORGE_SESSION_PERIOD_FIXTURE_DIR, chart.slug, ok);
        CHECK(ok);
        ZeroPriceProbe p;
        p.set_script_tf(chart.tf);
        p.set_syminfo_session(chart.session);
        p.set_syminfo_timezone(chart.timezone);
        int wrong = 0;
        for (const auto& reading : readings) {
            const auto spelled = exit_comment_tape::split(reading.signal, ',');
            if (spelled.empty()) { ++wrong; continue; }
            const long long tv = std::atoll(spelled[0].c_str()) * 60000LL;
            p.set_current_bar_timestamp(reading.bar_ms);
            const int64_t tc = p.pub_time_close();
            const long long engine = is_na(tc) ? -1 : static_cast<long long>(tc - reading.bar_ms);
            if (engine == tv) continue;
            if (++wrong <= 5) {
                std::printf("  %s bar %lld: tv %lld engine %lld\n", chart.slug,
                            static_cast<long long>(reading.bar_ms), tv, engine);
            }
        }
        std::printf("  %s: %zu bars, %d differ\n", chart.slug, readings.size(), wrong);
        CHECK(!readings.empty());
        CHECK(wrong == 0);
    }
}

// A D / W bar a feed stamps at its session's close, 16:00 ET on an equity, is
// the bar of the session that closes there: its time_close is its
// own stamp, as the kernel reads a raw label (the calendar interval that
// holds it), not the next session's close. Where hours in one stretch open again
// on the same date, it is the bar of the session that opens next. A stamp that
// is also where a session day opens (17:00 ET on 1700-1700, or
// 17:00 CT) opens that session, and one past the close, in the break, is the
// next session's (test_chart_time_close_gap_stamps). TradingView stamps its
// own bars at the open, so no tape reaches this.
static void test_chart_time_close_close_stamps() {
    std::printf("test_chart_time_close_close_stamps\n");
    struct Case {
        const char* tf;
        const char* session;
        const char* timezone;
        int64_t bar;
        int64_t close;
    };
    const Case cases[] = {
        // Mon 2025-03-03 16:00 ET: Monday's session.
        {"1D", "0930-1600", "America/New_York", 1741035600000LL, 1741035600000LL},
        // Fri 2025-03-07 16:00 ET: the week that closes there.
        {"1W", "0930-1600", "America/New_York", 1741381200000LL, 1741381200000LL},
        // Mon 17:00 ET under 1800-1700: the hours open again on that date, so it is
        // Tuesday's bar, as in 1.16.0 and as recorded on TradingView for daily bars
        // of a metal (tests/test_foreign_break_stamp_tapes.cpp).
        {"1D", "1800-1700", "America/New_York", 1741039200000LL, 1741125600000LL},
        // Mon 16:00 CT under 1700-1600 is the same instant of the same hours.
        // expectation corrected: the stamp itself -> Tue 16:00 CT, because these
        // hours open again on that date, too (docs/pages/mtf.md).
        {"1D", "1700-1600", "America/Chicago", 1741039200000LL, 1741125600000LL},
        // Controls: Mon 17:00 CT opens Tuesday's CME session.
        {"1D", "1700-1600", "America/Chicago", 1741042800000LL, 1741125600000LL},
        // Sun 2025-03-02 17:00 ET: Sunday doesn't trade, so no session ends
        // there. The bar is Monday's.
        {"1D", "1800-1700", "America/New_York", 1740952800000LL, 1741039200000LL},
        // The day of 1700-1700 starts at 17:00 ET: the stamp opens it.
        {"1D", "1700-1700", "America/New_York", 1741039200000LL, 1741125600000LL},
        // 17:00 ET on an equity, past the close: the next session's.
        {"1D", "0930-1600", "America/New_York", 1741039200000LL, 1741122000000LL},
        // The same for a week, stamped Friday 17:00 ET: the next week's, as in 1.16.0.
        {"1W", "1800-1700", "America/New_York", 1741384800000LL, 1741986000000LL},
        {"1W", "1700-1700", "America/New_York", 1741384800000LL, 1741986000000LL},
        // Stamped at 18:00, where the hours 1800-1700 begin, a day and a week
        // end as they always did: Tue 17:00 ET and Fri 17:00 ET.
        {"1D", "1800-1700", "America/New_York", 1741042800000LL, 1741125600000LL},
        {"1W", "1800-1700", "America/New_York", 1740956400000LL, 1741384800000LL},
    };
    ZeroPriceProbe p;
    int wrong = 0;
    for (const Case& c : cases) {
        p.set_script_tf(c.tf);
        p.set_syminfo_session(c.session);
        p.set_syminfo_timezone(c.timezone);
        p.set_current_bar_timestamp(c.bar);
        const int64_t tc = p.pub_time_close();
        if (tc != c.close && ++wrong <= 8) {
            std::printf("  %s %s bar %lld: time_close %lld, want %lld\n", c.tf, c.session,
                        static_cast<long long>(c.bar), static_cast<long long>(tc),
                        static_cast<long long>(c.close));
        }
        CHECK(tc == c.close);
        CHECK(tc >= c.bar);
    }
}

// A 24-hour session that trades through a daylight-saving switch closes its
// D bar at the next day's same wall-clock time, 23 or 25 hours on, not at
// its open plus 24 hours (lane W12-ENG-TIME, tests/fixtures/dst_day_close):
// CAPITALCOM:BTCUSD (1700-1700 America/New_York, every day) closes its
// Saturday 2025-03-08 17:00 EST bar at Sunday 17:00 EDT, and
// ACTIVTRADES:BTCUSD (Europe/Amsterdam) its Sunday 2025-03-30 00:00 CET bar
// at Monday 00:00 CEST. ACTIVTRADES closes Friday at 23:00 and opens
// Saturday at 09:00, a venue schedule no session string here spells, so its
// Friday and Saturday bars are not read.
#ifndef PINEFORGE_DST_DAY_CLOSE_FIXTURE_DIR
#error "PINEFORGE_DST_DAY_CLOSE_FIXTURE_DIR must name tests/fixtures/dst_day_close"
#endif

static void test_chart_time_close_dst_tapes() {
    std::printf("test_chart_time_close_dst_tapes\n");
    struct Chart {
        const char* slug;
        const char* session;
        const char* timezone;
        std::size_t field;     // the comma field holding time_close - time
        bool skip_fri_sat;     // the venue's own Friday / Saturday schedule
        int dst_days;          // readings 23 or 25 hours long
    };
    static const Chart charts[] = {
        {"w12-tclose-cap1d", "1700-1700", "America/New_York", 0, false, 1},
        {"w12-tzscan-capitalcom-btcusd", "1700-1700", "America/New_York", 1, false, 1},
        {"w12-tzscan-activtrades-btcusd", "24x7", "Europe/Amsterdam", 1, true, 1},
    };
    for (const Chart& chart : charts) {
        bool ok = true;
        const auto readings =
            exit_comment_tape::read(PINEFORGE_DST_DAY_CLOSE_FIXTURE_DIR, chart.slug, ok);
        CHECK(ok);
        ZeroPriceProbe p;
        p.set_script_tf("1D");
        p.set_syminfo_session(chart.session);
        p.set_syminfo_timezone(chart.timezone);
        int compared = 0;
        int wrong = 0;
        int dst = 0;
        for (const auto& reading : readings) {
            const auto spelled = exit_comment_tape::split(reading.signal, ',');
            if (spelled.size() <= chart.field) { ++wrong; continue; }
            if (chart.skip_fri_sat && spelled.size() > 2
                && (spelled[2] == "6" || spelled[2] == "7")) {
                continue;
            }
            const long long tv = std::atoll(spelled[chart.field].c_str());
            p.set_current_bar_timestamp(reading.bar_ms);
            const int64_t tc = p.pub_time_close();
            const long long engine = is_na(tc) ? -1 : static_cast<long long>(tc - reading.bar_ms);
            ++compared;
            if (tv != 86400000LL) ++dst;
            if (engine == tv) continue;
            if (++wrong <= 5) {
                std::printf("  %s bar %lld: tv %lld engine %lld\n", chart.slug,
                            static_cast<long long>(reading.bar_ms), tv, engine);
            }
        }
        std::printf("  %s: %d bars, %d across a switch, %d differ\n", chart.slug, compared, dst,
                    wrong);
        CHECK(compared > 0);
        CHECK(dst == chart.dst_days);
        CHECK(wrong == 0);
    }
    // 24x7 in New York, the rule where no TradingView symbol reaches (lane
    // W11-ENG-TIME-COLOR's reviewer): the 2025-03-09 day opens at its 00:00
    // EST (05:00Z) and closes at Monday's 00:00 EDT (04:00Z), 23 hours on;
    // the day before keeps 24.
    ZeroPriceProbe ny;
    ny.set_script_tf("1D");
    ny.set_syminfo_session("24x7");
    ny.set_syminfo_timezone("America/New_York");
    ny.set_current_bar_timestamp(1741496400000LL);   // 2025-03-09 05:00Z
    CHECK(ny.pub_time_close() == 1741579200000LL);    // 2025-03-10 04:00Z
    ny.set_current_bar_timestamp(1741410000000LL);   // 2025-03-08 05:00Z
    CHECK(ny.pub_time_close() == 1741496400000LL);    // 2025-03-09 05:00Z
}

int main() {
    test_trade_indices_across_fills();
    test_open_trade_accessors_flat_then_pyramid();
    test_open_trade_short_path();
    test_open_trade_zero_price_guard();
    test_engine_core_helpers();
    test_chart_time_close_tapes();
    test_chart_time_close_gap_stamps();
    test_chart_time_close_dst_tapes();
    test_chart_time_close_close_stamps();
    test_chart_time_close_intraday_session_grid();

    std::printf("\nengine_trade_accessors: %d passed, %d failed\n",
                tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
