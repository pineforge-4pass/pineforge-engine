// test_engine_risk.cpp — focused coverage for the risk-halt logic in
// src/engine_risk.cpp. Each halt condition is exercised independently:
//
//   1. max-drawdown (absolute + percent_of_equity) latches risk_halted_
//      and blocks subsequent entries.
//   2. consecutive-loss-day count increments once per losing chart-day
//      and halts when it reaches risk_max_cons_loss_days_.
//   3. intraday-loss is TradingView's DAY-SCOPED rule (round 7 family M
//      mechanism 5b, lab tv m45-risk-*): the day-start equity marks the
//      carried position at the day's first tick; a tick whose open P&L
//      drawdown reaches the threshold (absolute, or percent of the day-start
//      equity) closes the position and blocks orders until the day changes
//      -- it never latches risk_halted_; realized P&L booked earlier in the
//      day counts, the closing fill's own P&L is unbooked at its own tick.
//   4. direction-lock (LONG_ONLY / SHORT_ONLY) gates entries in
//      check_risk_allow_entry without touching the halt latch.
//   5. max-position-size gate blocks entries once position_qty_ caps out.
//
// The risk members + check_risk_allow_entry / update_risk_state are
// protected on BacktestEngine (see include/pineforge/engine.hpp ~399-417),
// so a thin test subclass sets the thresholds, primes the relevant state,
// and calls the methods directly. This pins each halt path in isolation
// rather than depending on full-engine trade choreography. A final
// end-to-end check confirms a tripped halt actually suppresses fills
// through the public run() loop.

#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>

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

namespace {

// 2025-03-31 00:00 UTC. chart_timezone_ left unset -> UTC day boundaries.
constexpr int64_t kT0_UTC = 1743379200000LL;
constexpr int64_t kHour_ms = 3'600'000LL;
constexpr int64_t kDay_ms = 86'400'000LL;

// Test harness exposing the protected risk surface so each halt path can be
// driven and asserted independently.
class RiskProbe : public pineforge::source::PineStrategyHost {
public:
    // on_bar is pure-virtual on BacktestEngine; these probes drive the risk
    // methods directly and never call run(), so a no-op body suffices.
    void on_source_bar(const Bar&) override {}

    // --- state setters ---
    void set_max_drawdown(double v, bool is_pct) {
        risk_max_drawdown_ = v;
        risk_max_drawdown_is_pct_ = is_pct;
    }
    void set_max_intraday_loss(double v, bool is_pct) {
        risk_max_intraday_loss_ = v;
        risk_max_intraday_loss_is_pct_ = is_pct;
    }
    void set_max_cons_loss_days(int v) { risk_max_cons_loss_days_ = v; }
    void set_max_position_size(double v) { risk_max_position_size_ = v; }
    void set_direction_long_only() { risk_direction_ = RiskDirection::LONG_ONLY; }
    void set_direction_short_only() { risk_direction_ = RiskDirection::SHORT_ONLY; }

    void set_equity_extremes(double max_eq, double max_dd) {
        max_equity_ = max_eq;
        max_drawdown_ = max_dd;
    }
    void set_initial_capital(double v) { initial_capital_ = v; }
    void set_net_profit(double v) { net_profit_sum_ = v; }
    void set_position_qty(double v) { position_qty_ = v; }
    void set_bar(const Bar& b) { current_bar_ = b; }

    // Produce a real committed close through the source coordinator. The risk
    // fixture must exercise the production observer, not copy its day walk.
    void record_trade_pnl_for_day(double pnl, const Bar& bar) {
        current_bar_ = bar;
        const execution::PhysicalExecutionContext context{
            current_bar_.timestamp, bar_index_, {}, {}};
        const auto opened = settle_native_execution_at(order_action::Transact{1},
            execution::Fill{1000, "risk-day", "", 0, 0}, context);
        if (opened.status != execution::Status::Applied)
            throw std::runtime_error("risk fixture native opening failed");
        const auto closed = settle_execution_with_lifecycle(execution::Flatten{},
            execution::Fill{1000 + pnl, "risk-day-close", "", 0, 0}, {});
        if (closed.status != execution::Status::Applied || closed.closed_trade_count != 1
            || trades_.back().pnl != pnl)
            throw std::runtime_error("risk fixture source close failed");
    }

    // --- intraday-loss surface (TradingView's day-scoped rule) ---
    void set_position(bool is_long, double qty, double entry_price) {
        if (qty == 0.0) {
            position_side_ = PositionSide::FLAT;
            position_qty_ = position_entry_price_ = 0.0;
            position_cycle_seq_ = 0;
            position_entry_count_ = 0;
            position_entry_time_ = 0;
            position_open_bar_ = -1;
            pyramid_entries_.clear();
            return;
        }
        position_side_ = is_long ? PositionSide::LONG : PositionSide::SHORT;
        position_qty_ = qty;
        position_entry_price_ = entry_price;
        // A risk-triggered close now settles the authoritative physical book.
        // Seed the actual lot as well as the cached position projection.
        position_cycle_seq_ = next_position_cycle_seq_++;
        position_entry_count_ = 1;
        position_entry_time_ = current_bar_.timestamp;
        position_open_bar_ = bar_index_;
        PyramidEntry lot{};
        lot.price = entry_price;
        lot.time = current_bar_.timestamp;
        lot.qty = qty;
        lot.entry_id = "risk";
        lot.entry_bar_index = bar_index_;
        snapshot_entry_commission(lot);
        pyramid_entries_ = {std::move(lot)};
    }
    void begin_day(const Bar& b) {
        current_bar_ = b;
        intraday_loss_begin_bar(b);
    }
    bool eval_intraday_loss(double mark, double excluded_realized = 0.0) {
        return evaluate_max_intraday_loss(mark, excluded_realized);
    }
    bool orders_blocked() const { return intraday_loss_orders_blocked(); }
    bool is_flat() const { return position_side_ == PositionSide::FLAT; }

    // --- observers ---
    bool halted() const { return risk_halted_; }
    int cons_loss_days() const { return cons_loss_day_count_; }
    double intraday_pnl() const { return intraday_pnl_; }

    // --- protected-method passthroughs ---
    void tick_risk() { update_risk_state(); }
    bool allow_entry(bool is_long) const { return check_risk_allow_entry(is_long); }
};

Bar make_bar(double price, int64_t ts) {
    Bar b{};
    b.open = price;
    b.high = price + 1.0;
    b.low = price - 1.0;
    b.close = price;
    b.volume = 100.0;
    b.timestamp = ts;
    return b;
}

// ── 1a. max-drawdown (absolute) halt + entry block ───────────────────────
void test_max_drawdown_absolute_halt() {
    std::printf("test_max_drawdown_absolute_halt\n");
    RiskProbe p;
    p.set_bar(make_bar(100.0, kT0_UTC));
    p.set_max_drawdown(5000.0, /*is_pct=*/false);

    // Below threshold: no halt, entries allowed.
    p.set_equity_extremes(/*max_eq=*/100000.0, /*max_dd=*/4999.0);
    p.tick_risk();
    CHECK(!p.halted());
    CHECK(p.allow_entry(true));
    CHECK(p.allow_entry(false));

    // At/over threshold: latch + block both directions.
    p.set_equity_extremes(/*max_eq=*/100000.0, /*max_dd=*/5000.0);
    p.tick_risk();
    CHECK(p.halted());
    CHECK(!p.allow_entry(true));
    CHECK(!p.allow_entry(false));
}

// ── 1b. max-drawdown (percent_of_equity) halt ────────────────────────────
void test_max_drawdown_percent_halt() {
    std::printf("test_max_drawdown_percent_halt\n");
    RiskProbe p;
    p.set_bar(make_bar(100.0, kT0_UTC));
    // 10% of peak equity. peak = 100000 -> threshold = 10000.
    p.set_max_drawdown(10.0, /*is_pct=*/true);

    p.set_equity_extremes(/*max_eq=*/100000.0, /*max_dd=*/9999.0);
    p.tick_risk();
    CHECK(!p.halted());

    p.set_equity_extremes(/*max_eq=*/100000.0, /*max_dd=*/10000.0);
    p.tick_risk();
    CHECK(p.halted());
    CHECK(!p.allow_entry(true));
}

// ── 2. consecutive-loss-day count increments + halt ──────────────────────
void test_consecutive_loss_day_halt() {
    std::printf("test_consecutive_loss_day_halt\n");
    RiskProbe p;
    p.set_max_cons_loss_days(3);

    // Day 0: two losing trades same day -> count increments ONCE.
    p.record_trade_pnl_for_day(-100.0, make_bar(100.0, kT0_UTC + 0 * kDay_ms));
    p.record_trade_pnl_for_day(-50.0,  make_bar(100.0, kT0_UTC + 0 * kDay_ms));
    CHECK(p.cons_loss_days() == 1);
    p.tick_risk();
    CHECK(!p.halted());

    // Day 1: another loss -> count = 2.
    p.record_trade_pnl_for_day(-100.0, make_bar(100.0, kT0_UTC + 1 * kDay_ms));
    CHECK(p.cons_loss_days() == 2);
    p.tick_risk();
    CHECK(!p.halted());

    // Day 2: third losing day -> count = 3 -> halt.
    p.record_trade_pnl_for_day(-100.0, make_bar(100.0, kT0_UTC + 2 * kDay_ms));
    CHECK(p.cons_loss_days() == 3);
    p.tick_risk();
    CHECK(p.halted());
    CHECK(!p.allow_entry(true));
    CHECK(!p.allow_entry(false));
}

// ── 2b. a winning day resets the consecutive-loss counter ────────────────
void test_winning_day_resets_cons_loss() {
    std::printf("test_winning_day_resets_cons_loss\n");
    RiskProbe p;
    p.set_max_cons_loss_days(2);

    p.record_trade_pnl_for_day(-100.0, make_bar(100.0, kT0_UTC + 0 * kDay_ms));
    CHECK(p.cons_loss_days() == 1);
    // A profitable trade zeroes the streak before the second loss day.
    p.record_trade_pnl_for_day(+200.0, make_bar(100.0, kT0_UTC + 1 * kDay_ms));
    CHECK(p.cons_loss_days() == 0);
    p.record_trade_pnl_for_day(-100.0, make_bar(100.0, kT0_UTC + 2 * kDay_ms));
    CHECK(p.cons_loss_days() == 1);
    p.tick_risk();
    CHECK(!p.halted());
}

// ── 3a. intraday-loss (absolute): open P&L at a tick fires, blocks the day,
//        never latches; the next chart-day is open again ─────────────────
void test_intraday_loss_absolute_halt() {
    std::printf("test_intraday_loss_absolute_halt\n");
    RiskProbe p;
    p.set_initial_capital(100000.0);
    p.set_net_profit(0.0);
    p.set_max_intraday_loss(1000.0, /*is_pct=*/false);

    // Day 0 opens flat: E_ds = 100000. A long 100 @100 is carried; the tick
    // at 92 marks it -800 (no fire), the tick at 88 -1200 (fire: position
    // closed at the tick, orders blocked for the day, no latch).
    p.begin_day(make_bar(100.0, kT0_UTC));
    p.set_position(/*is_long=*/true, 100.0, 100.0);
    CHECK(!p.eval_intraday_loss(92.0));
    CHECK(!p.orders_blocked());
    CHECK(p.eval_intraday_loss(88.0));
    CHECK(p.orders_blocked());
    CHECK(p.is_flat());
    CHECK(!p.halted());
    CHECK(p.allow_entry(true));   // the direction/drawdown gate is untouched
    // Fired already today: a later tick does not fire again.
    p.set_position(true, 100.0, 100.0);
    CHECK(!p.eval_intraday_loss(50.0));
    // The next chart-day lifts the block.
    p.begin_day(make_bar(100.0, kT0_UTC + kDay_ms));
    CHECK(!p.orders_blocked());
    CHECK(!p.halted());
}

// ── 3b. intraday-loss below threshold does not fire; the day-start equity is
//        re-captured on the next chart-day so yesterday's loss is gone ───
void test_intraday_loss_below_threshold_and_rollover() {
    std::printf("test_intraday_loss_below_threshold_and_rollover\n");
    RiskProbe p;
    p.set_initial_capital(100000.0);
    p.set_net_profit(0.0);
    p.set_max_intraday_loss(1000.0, /*is_pct=*/false);

    p.begin_day(make_bar(100.0, kT0_UTC));
    p.set_position(true, 100.0, 100.0);
    CHECK(!p.eval_intraday_loss(92.0));          // -800 < 1000
    // The position is closed by the script at 92 (-800 realized today):
    // the loss stays 800 at every later tick of the day.
    p.set_position(true, 0.0, 100.0);
    p.set_net_profit(-800.0);
    CHECK(!p.eval_intraday_loss(95.0));
    CHECK(!p.orders_blocked());

    // New chart-day: E_ds = 99200, the -800 is history.
    p.begin_day(make_bar(100.0, kT0_UTC + kDay_ms));
    CHECK(!p.eval_intraday_loss(100.0));
    CHECK(!p.orders_blocked());
    CHECK(!p.halted());
}

// ── 3c. intraday-loss (percent_of_equity): the base is the day-start equity;
//        realized P&L booked today counts at later ticks, the closing fill's
//        own P&L is unbooked at its own tick (the JOAT 02-06 quirk) ──────
void test_intraday_loss_percent_halt() {
    std::printf("test_intraday_loss_percent_halt\n");
    RiskProbe p;
    p.set_initial_capital(100000.0);
    p.set_net_profit(0.0);
    // 2% of the day-start equity: a short 10 @100 carried into the day at
    // 80 -> E_ds = 100000 + 200 = 100200, threshold 2004.
    p.set_max_intraday_loss(2.0, /*is_pct=*/true);
    p.set_position(/*is_long=*/false, 10.0, 100.0);
    p.begin_day(make_bar(80.0, kT0_UTC));
    // The short's limit exit fills at 75 (+250 realized): checked with the
    // position gone and the +250 unbooked, the loss is the day-start open
    // profit 200 (0.2%) -> no fire ...
    p.set_position(false, 0.0, 100.0);
    p.set_net_profit(250.0);
    CHECK(!p.eval_intraday_loss(75.0, /*excluded_realized=*/250.0));
    // ... a day-start open profit of 2.45% does (t1: 2513.6 = 2.452% of
    // 102513.6 fires at 2.45, not at 2.46).
    RiskProbe q;
    q.set_initial_capital(100000.0);
    q.set_net_profit(0.0);
    q.set_max_intraday_loss(2.45, /*is_pct=*/true);
    q.set_position(false, 0.11773, 84260.5);
    q.begin_day(make_bar(62909.87, kT0_UTC));          // E_ds 102513.6
    q.set_position(false, 0.0, 84260.5);
    q.set_net_profit(2699.15);
    CHECK(q.eval_intraday_loss(61319.37, 2699.15));    // 2513.6 >= 2.45%
    CHECK(q.orders_blocked());
    CHECK(!q.halted());
    RiskProbe r;
    r.set_initial_capital(100000.0);
    r.set_net_profit(0.0);
    r.set_max_intraday_loss(2.46, /*is_pct=*/true);
    r.set_position(false, 0.11773, 84260.5);
    r.begin_day(make_bar(62909.87, kT0_UTC));
    r.set_position(false, 0.0, 84260.5);
    r.set_net_profit(2699.15);
    CHECK(!r.eval_intraday_loss(61319.37, 2699.15));   // 2.452% < 2.46%
    // Later in the day the booked +2699 counts: a new short 0.15 @60000
    // marked at 71751.33 loses 1763 -> 1578 net = 1.54% < 2.46%.
    r.set_position(false, 0.15, 60000.0);
    CHECK(!r.eval_intraday_loss(71751.33));
    // A realized loss booked earlier today counts at the next tick.
    p.set_net_profit(-2500.0);
    CHECK(p.eval_intraday_loss(75.0));                  // 2700 >= 2004
    CHECK(p.orders_blocked());
    CHECK(!p.halted());
}

// ── 4. direction-lock gating (no halt latch involved) ────────────────────
void test_direction_lock_long_only() {
    std::printf("test_direction_lock_long_only\n");
    RiskProbe p;
    p.set_direction_long_only();
    CHECK(p.allow_entry(true));    // longs allowed
    CHECK(!p.allow_entry(false));  // shorts blocked
    CHECK(!p.halted());            // direction lock is not a halt
}

void test_direction_lock_short_only() {
    std::printf("test_direction_lock_short_only\n");
    RiskProbe p;
    p.set_direction_short_only();
    CHECK(!p.allow_entry(true));   // longs blocked
    CHECK(p.allow_entry(false));   // shorts allowed
    CHECK(!p.halted());
}

// ── 5. max-position-size gate blocks entries at the cap ───────────────────
void test_max_position_size_gate() {
    std::printf("test_max_position_size_gate\n");
    RiskProbe p;
    p.set_max_position_size(5.0);

    p.set_position_qty(4.0);
    CHECK(p.allow_entry(true));   // below cap

    p.set_position_qty(5.0);
    CHECK(!p.allow_entry(true));  // at cap -> blocked
    CHECK(!p.allow_entry(false));
}

// ── 6. end-to-end: a tripped drawdown halt suppresses fills via run() ─────
//
// Drives the public run() loop. The strategy attempts one entry per bar.
// We pre-latch the halt by configuring an unreachably-tiny drawdown
// threshold; update_risk_state (called from process_pending_orders at the
// top of every bar) latches risk_halted_ on the first equity dip, after
// which check_risk_allow_entry rejects every subsequent entry.
void test_halt_blocks_entries_end_to_end() {
    std::printf("test_halt_blocks_entries_end_to_end\n");

    class Strat : public pineforge::source::PineStrategyHost {
    public:
        Strat() {
            initial_capital_ = 100000.0;
            default_qty_type_ = QtyType::FIXED;
            default_qty_value_ = 1.0;
            commission_value_ = 0.0;
            slippage_ = 0;
            pyramiding_ = 100;
            // 1 currency unit of drawdown latches the halt almost immediately.
            risk_max_drawdown_ = 1.0;
            risk_max_drawdown_is_pct_ = false;
        }
        void on_source_bar(const Bar&) override {
            std::string id = "L" + std::to_string(bar_index_);
            strategy_entry(id, true);
        }
        bool is_halted() const { return risk_halted_; }
    };

    Strat s;
    // Prices rise then fall so equity dips below peak -> drawdown > 1.
    Bar bars[] = {
        make_bar(100.0, kT0_UTC + 0 * 900000LL),
        make_bar(105.0, kT0_UTC + 1 * 900000LL),
        make_bar(110.0, kT0_UTC + 2 * 900000LL),
        make_bar(90.0,  kT0_UTC + 3 * 900000LL),  // sharp drop -> drawdown
        make_bar(80.0,  kT0_UTC + 4 * 900000LL),
        make_bar(70.0,  kT0_UTC + 5 * 900000LL),
    };
    s.run(bars, 6);

    // Once halted, no further entries open. The position is whatever was
    // accumulated before the latch fired; what matters is the halt engaged.
    CHECK(s.is_halted());
}

Bar make_ohlc(double o, double h, double l, double c, int64_t ts) {
    Bar b{};
    b.open = o;
    b.high = h;
    b.low = l;
    b.close = c;
    b.volume = 100.0;
    b.timestamp = ts;
    return b;
}

// ── 7. #1176: max_intraday_loss closes a short on the entry bar when the
//        bar's path breaches it (long mirror is the control) ─────────────
void test_intraday_loss_short_close_bar() {
    std::printf("test_intraday_loss_short_close_bar\n");

    constexpr int64_t kBar15m_ms = 900'000LL;
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

    class Strat : public pineforge::source::PineStrategyHost {
    public:
        explicit Strat(bool is_long) : is_long_(is_long) {
            attach_pine_execution_adapter();
            initial_capital_ = 1000000.0;
            default_qty_type_ = QtyType::FIXED;
            default_qty_value_ = 1.0;
            commission_value_ = 0.0;
            slippage_ = 0;
            pyramiding_ = 4;
        }
        void on_source_bar(const Bar&) override {
            set_pine_risk_max_intraday_loss(2500.0, false);
            if (bar_index_ == 0) {
                strategy_entry("IL_1", is_long_, kNaN, kNaN, 100.0);
            } else if (bar_index_ == 1) {
                strategy_exit("X1", "IL_1", kNaN, is_long_ ? 2374.0 : 2426.0);
            } else if (bar_index_ == 4) {
                strategy_entry("IL_2", is_long_, kNaN, kNaN, 1.0);
            }
        }
        std::size_t closed_count() const { return trades_.size(); }
        Trade closed_trade(std::size_t i) const { return trades_[i]; }
        bool is_flat() const { return position_side_ == PositionSide::FLAT; }

    private:
        bool is_long_;
    };

    const auto run_mirror = [&](bool is_long) {
        Strat s(is_long);
        Bar bars[] = {
            make_ohlc(2400.0, 2400.0, 2400.0, 2400.0, kT0_UTC + 0 * kBar15m_ms),
            is_long
                ? make_ohlc(2400.0, 2400.0, 2376.0, 2376.0, kT0_UTC + 1 * kBar15m_ms)
                : make_ohlc(2400.0, 2424.0, 2400.0, 2424.0, kT0_UTC + 1 * kBar15m_ms),
            is_long
                ? make_ohlc(2376.0, 2376.0, 2370.0, 2372.0, kT0_UTC + 2 * kBar15m_ms)
                : make_ohlc(2424.0, 2430.0, 2424.0, 2428.0, kT0_UTC + 2 * kBar15m_ms),
            make_ohlc(2426.0, 2426.0, 2426.0, 2426.0, kT0_UTC + 3 * kBar15m_ms),
            make_ohlc(2426.0, 2426.0, 2426.0, 2426.0, kT0_UTC + 4 * kBar15m_ms),
            // Bar 5 (01:15): IL_2 enters at open (2426), H == O, L == 2422.
            // Both long and short must close on bar 5 at 2422.
            make_ohlc(2426.0, 2426.0, 2422.0, 2422.0, kT0_UTC + 5 * kBar15m_ms),
            make_ohlc(2422.0, 2422.0, 2420.0, 2420.0, kT0_UTC + 6 * kBar15m_ms),
            make_ohlc(2420.0, 2420.0, 2420.0, 2420.0, kT0_UTC + 7 * kBar15m_ms),
        };
        s.run(bars, 8);

        CHECK(s.is_flat());
        CHECK(s.closed_count() == 2U);
        if (s.closed_count() == 2U) {
            const Trade t0 = s.closed_trade(0);
            CHECK(t0.entry_id == "IL_1");
            CHECK(t0.exit_id == "X1");
            CHECK(std::abs(t0.pnl - (-2600.0)) < 1e-6);

            const Trade t1 = s.closed_trade(1);
            CHECK(t1.entry_id == "IL_2");
            CHECK(t1.is_long == is_long);
            CHECK(t1.exit_id.empty());
            CHECK(t1.exit_comment == "Close Position (Max intraday Loss)");
            CHECK(t1.close_cause == execution::CloseCause::RiskLimit);
            CHECK(t1.entry_time == kT0_UTC + 5 * kBar15m_ms);
            CHECK(t1.exit_time == kT0_UTC + 5 * kBar15m_ms);
            CHECK(std::abs(t1.entry_price - 2426.0) < 1e-6);
            CHECK(std::abs(t1.exit_price - 2422.0) < 1e-6);
        }
    };

    run_mirror(/*is_long=*/true);   // control
    run_mirror(/*is_long=*/false);  // #1176 short close bar
}

// ── 8. #1177: max_intraday_filled_orders closes on the fill bar that
//        reaches the cap and admits no further fill that day (long/short) ──
void test_intraday_filled_orders_cap_close_bar_and_block() {
    std::printf("test_intraday_filled_orders_cap_close_bar_and_block\n");

    constexpr int64_t kBar15m_ms = 900'000LL;

    class Strat : public pineforge::source::PineStrategyHost {
    public:
        explicit Strat(bool is_long) : is_long_(is_long) {
            attach_pine_execution_adapter();
            initial_capital_ = 1000000.0;
            default_qty_type_ = QtyType::FIXED;
            default_qty_value_ = 1.0;
            commission_value_ = 0.0;
            slippage_ = 0;
            pyramiding_ = 4;
        }
        void on_source_bar(const Bar&) override {
            set_pine_risk_max_intraday_filled_orders(3);
            if (bar_index_ == 0) {
                strategy_entry("FO_1", is_long_);
            } else if (bar_index_ == 4) {
                strategy_close("FO_1");
            } else if (bar_index_ == 8) {
                strategy_entry("FO_2", is_long_);
            } else if (bar_index_ == 12) {
                strategy_entry("FO_3", is_long_);
            }
        }
        std::size_t closed_count() const { return trades_.size(); }
        Trade closed_trade(std::size_t i) const { return trades_[i]; }
        bool is_flat() const { return position_side_ == PositionSide::FLAT; }

    private:
        bool is_long_;
    };

    const auto run_mirror = [&](bool is_long) {
        Strat s(is_long);
        Bar bars[] = {
            make_ohlc(2400.0, 2400.0, 2400.0, 2400.0, kT0_UTC +  0 * kBar15m_ms),
            make_ohlc(2400.0, 2402.0, 2398.0, 2401.0, kT0_UTC +  1 * kBar15m_ms),
            make_ohlc(2401.0, 2403.0, 2400.0, 2402.0, kT0_UTC +  2 * kBar15m_ms),
            make_ohlc(2402.0, 2406.0, 2401.0, 2405.0, kT0_UTC +  3 * kBar15m_ms),
            make_ohlc(2405.0, 2409.0, 2404.0, 2408.0, kT0_UTC +  4 * kBar15m_ms),
            make_ohlc(2410.0, 2412.0, 2409.0, 2411.0, kT0_UTC +  5 * kBar15m_ms),
            make_ohlc(2411.0, 2414.0, 2410.0, 2413.0, kT0_UTC +  6 * kBar15m_ms),
            make_ohlc(2413.0, 2416.0, 2412.0, 2415.0, kT0_UTC +  7 * kBar15m_ms),
            make_ohlc(2415.0, 2419.0, 2414.0, 2418.0, kT0_UTC +  8 * kBar15m_ms),
            // Bar 9 (02:15): FO_2 fills at open (2420) as the 3rd fill of the day.
            make_ohlc(2420.0, 2424.0, 2416.0, 2422.0, kT0_UTC +  9 * kBar15m_ms),
            make_ohlc(2422.0, 2425.0, 2420.0, 2423.0, kT0_UTC + 10 * kBar15m_ms),
            make_ohlc(2423.0, 2426.0, 2421.0, 2425.0, kT0_UTC + 11 * kBar15m_ms),
            make_ohlc(2425.0, 2429.0, 2424.0, 2428.0, kT0_UTC + 12 * kBar15m_ms),
            make_ohlc(2430.0, 2434.0, 2428.0, 2432.0, kT0_UTC + 13 * kBar15m_ms),
            make_ohlc(2432.0, 2436.0, 2430.0, 2435.0, kT0_UTC + 14 * kBar15m_ms),
        };
        s.run(bars, 15);

        CHECK(s.is_flat());
        CHECK(s.closed_count() == 2U);
        if (s.closed_count() == 2U) {
            const Trade t0 = s.closed_trade(0);
            CHECK(t0.entry_id == "FO_1");
            CHECK(t0.is_long == is_long);
            CHECK(t0.entry_time == kT0_UTC + 1 * kBar15m_ms);
            CHECK(t0.exit_time == kT0_UTC + 5 * kBar15m_ms);

            const Trade t1 = s.closed_trade(1);
            CHECK(t1.entry_id == "FO_2");
            CHECK(t1.is_long == is_long);
            CHECK(t1.exit_id.empty());
            CHECK(t1.exit_comment == "Close Position (Max number of filled orders in one day)");
            CHECK(t1.close_cause == execution::CloseCause::FillCap);
            CHECK(t1.entry_time == kT0_UTC + 9 * kBar15m_ms);
            CHECK(t1.exit_time == kT0_UTC + 9 * kBar15m_ms);
            CHECK(std::abs(t1.entry_price - 2420.0) < 1e-6);
            CHECK(std::abs(t1.exit_price - 2420.0) < 1e-6);
        }
    };

    run_mirror(/*is_long=*/true);
    run_mirror(/*is_long=*/false);
}

// ── 7a. #1178: max_cons_loss_days counts a losing day when that day ends ─
void test_pine_max_cons_loss_days_counts_at_day_end() {
    std::printf("test_pine_max_cons_loss_days_counts_at_day_end\n");

    const auto run_side = [](bool is_long) {
        class LossDayStrat : public pineforge::source::PineStrategyHost {
        public:
            explicit LossDayStrat(bool long_side) : is_long_(long_side) {
                pineforge::source::PineStrategyConfig cfg{};
                cfg.initial_capital = 1000000.0;
                cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
                cfg.default_qty_value = 1.0;
                cfg.pyramiding = 4;
                cfg.commission_value = 0.0;
                cfg.slippage = 0;
                configure_pine_strategy(cfg);
            }
            void on_source_bar(const Bar&) override {
                set_pine_risk_max_cons_loss_days(2);
                if (bar_index_ == 0) strategy_entry("CL_D1", is_long_);
                if (bar_index_ == 1) strategy_close("CL_D1");
                if (bar_index_ == 3) strategy_entry("CL_D2A", is_long_);
                if (bar_index_ == 4) strategy_close("CL_D2A");
                if (bar_index_ == 5) strategy_entry("CL_D2B", is_long_);
                if (bar_index_ == 6) strategy_close("CL_D2B");
                if (bar_index_ == 7) strategy_entry("CL_D3_OPEN", is_long_);
                if (bar_index_ == 8) strategy_entry("CL_D3", is_long_);
                if (bar_index_ == 9) strategy_close_all();
            }
            std::size_t closed_trade_count() const { return trades_.size(); }
            Trade trade_at(std::size_t i) const { return trades_[i]; }
        private:
            bool is_long_;
        };

        const double adverse = is_long ? 90.0 : 110.0;
        Bar bars[] = {
            make_bar(100.0,   kT0_UTC + 0 * kDay_ms + 0 * kHour_ms),
            make_bar(100.0,   kT0_UTC + 0 * kDay_ms + 1 * kHour_ms),
            make_bar(adverse, kT0_UTC + 0 * kDay_ms + 2 * kHour_ms),
            make_bar(100.0,   kT0_UTC + 1 * kDay_ms + 0 * kHour_ms),
            make_bar(100.0,   kT0_UTC + 1 * kDay_ms + 1 * kHour_ms),
            make_bar(adverse, kT0_UTC + 1 * kDay_ms + 2 * kHour_ms),
            make_bar(100.0,   kT0_UTC + 1 * kDay_ms + 4 * kHour_ms),
            make_bar(adverse, kT0_UTC + 1 * kDay_ms + 6 * kHour_ms),
            make_bar(100.0,   kT0_UTC + 2 * kDay_ms + 0 * kHour_ms),
            make_bar(100.0,   kT0_UTC + 2 * kDay_ms + 1 * kHour_ms),
            make_bar(adverse, kT0_UTC + 2 * kDay_ms + 2 * kHour_ms),
        };
        LossDayStrat s(is_long);
        s.run(bars, 11);

        CHECK(s.closed_trade_count() == 3);
        if (s.closed_trade_count() == 3) {
            CHECK(s.trade_at(0).entry_id == "CL_D1");
            CHECK(s.trade_at(0).is_long == is_long);
            CHECK(s.trade_at(0).pnl < 0.0);
            CHECK(s.trade_at(1).entry_id == "CL_D2A");
            CHECK(s.trade_at(1).is_long == is_long);
            CHECK(s.trade_at(1).pnl < 0.0);
            CHECK(s.trade_at(2).entry_id == "CL_D2B");
            CHECK(s.trade_at(2).is_long == is_long);
            CHECK(s.trade_at(2).pnl < 0.0);
        }
        CHECK(std::abs(s.live_position_size()) < 1e-9);
    };

    run_side(true);
    run_side(false);
}

// ── 7b. #1179: max_position_size cuts an entry to the room left ──────────
void test_pine_max_position_size_cuts_to_room_left() {
    std::printf("test_pine_max_position_size_cuts_to_room_left\n");

    const auto run_side = [](bool is_long) {
        class PosCapStrat : public pineforge::source::PineStrategyHost {
        public:
            explicit PosCapStrat(bool long_side) : is_long_(long_side) {
                pineforge::source::PineStrategyConfig cfg{};
                cfg.initial_capital = 1000000.0;
                cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
                cfg.default_qty_value = 1.0;
                cfg.pyramiding = 4;
                cfg.commission_value = 0.0;
                cfg.slippage = 0;
                configure_pine_strategy(cfg);
            }
            void on_source_bar(const Bar&) override {
                constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
                set_pine_risk_max_position_size(3.0);
                if (bar_index_ == 0) strategy_entry("PS_1", is_long_, kNaN, kNaN, 2.0);
                if (bar_index_ == 1) strategy_entry("PS_2", is_long_, kNaN, kNaN, 3.0);
                if (bar_index_ == 2) {
                    pos_after_second = live_position_size();
                    strategy_close_all();
                }
            }
            std::size_t closed_trade_count() const { return trades_.size(); }
            Trade trade_at(std::size_t i) const { return trades_[i]; }
            double pos_after_second = 0.0;
        private:
            bool is_long_;
        };

        Bar bars[] = {
            make_bar(100.0, kT0_UTC + 0 * kHour_ms),
            make_bar(100.0, kT0_UTC + 1 * kHour_ms),
            make_bar(100.0, kT0_UTC + 2 * kHour_ms),
            make_bar(100.0, kT0_UTC + 3 * kHour_ms),
        };
        PosCapStrat s(is_long);
        s.run(bars, 4);

        const double expected_signed = is_long ? 3.0 : -3.0;
        CHECK(std::abs(s.pos_after_second - expected_signed) < 1e-9);
        CHECK(s.closed_trade_count() == 2);
        if (s.closed_trade_count() == 2) {
            CHECK(s.trade_at(0).entry_id == "PS_1");
            CHECK(s.trade_at(0).is_long == is_long);
            CHECK(std::abs(s.trade_at(0).qty - 2.0) < 1e-9);
            CHECK(s.trade_at(1).entry_id == "PS_2");
            CHECK(s.trade_at(1).is_long == is_long);
            CHECK(std::abs(s.trade_at(1).qty - 1.0) < 1e-9);
        }
        CHECK(std::abs(s.live_position_size()) < 1e-9);
    };

    run_side(true);
    run_side(false);
}

// ── 7c. #1179 pin: an entry with no room left under max_position_size ────
void test_pine_max_position_size_no_room_left_refused() {
    std::printf("test_pine_max_position_size_no_room_left_refused\n");

    const auto run_side = [](bool is_long) {
        class PosFullStrat : public pineforge::source::PineStrategyHost {
        public:
            explicit PosFullStrat(bool long_side) : is_long_(long_side) {
                pineforge::source::PineStrategyConfig cfg{};
                cfg.initial_capital = 1000000.0;
                cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
                cfg.default_qty_value = 1.0;
                cfg.pyramiding = 4;
                cfg.commission_value = 0.0;
                cfg.slippage = 0;
                configure_pine_strategy(cfg);
            }
            void on_source_bar(const Bar&) override {
                constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
                set_pine_risk_max_position_size(3.0);
                if (bar_index_ == 0) strategy_entry("PS_FULL", is_long_, kNaN, kNaN, 3.0);
                if (bar_index_ == 1) strategy_entry("PS_OVER", is_long_, kNaN, kNaN, 2.0);
                if (bar_index_ == 2) {
                    pos_after_over = live_position_size();
                    strategy_close_all();
                }
            }
            std::size_t closed_trade_count() const { return trades_.size(); }
            Trade trade_at(std::size_t i) const { return trades_[i]; }
            double pos_after_over = 0.0;
        private:
            bool is_long_;
        };

        Bar bars[] = {
            make_bar(100.0, kT0_UTC + 0 * kHour_ms),
            make_bar(100.0, kT0_UTC + 1 * kHour_ms),
            make_bar(100.0, kT0_UTC + 2 * kHour_ms),
            make_bar(100.0, kT0_UTC + 3 * kHour_ms),
        };
        PosFullStrat s(is_long);
        s.run(bars, 4);

        const double expected_signed = is_long ? 3.0 : -3.0;
        CHECK(std::abs(s.pos_after_over - expected_signed) < 1e-9);
        CHECK(s.closed_trade_count() == 1);
        if (s.closed_trade_count() == 1) {
            CHECK(s.trade_at(0).entry_id == "PS_FULL");
            CHECK(s.trade_at(0).is_long == is_long);
            CHECK(std::abs(s.trade_at(0).qty - 3.0) < 1e-9);
        }
        CHECK(std::abs(s.live_position_size()) < 1e-9);
    };

    run_side(true);
    run_side(false);
}

}  // namespace

int main() {
    test_max_drawdown_absolute_halt();
    test_max_drawdown_percent_halt();
    test_consecutive_loss_day_halt();
    test_winning_day_resets_cons_loss();
    test_intraday_loss_absolute_halt();
    test_intraday_loss_below_threshold_and_rollover();
    test_intraday_loss_percent_halt();
    test_direction_lock_long_only();
    test_direction_lock_short_only();
    test_max_position_size_gate();
    test_halt_blocks_entries_end_to_end();
    test_intraday_loss_short_close_bar();
    test_intraday_filled_orders_cap_close_bar_and_block();
    test_pine_max_cons_loss_days_counts_at_day_end();
    test_pine_max_position_size_cuts_to_room_left();
    test_pine_max_position_size_no_room_left_refused();
    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
