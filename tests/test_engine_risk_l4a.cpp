#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

// Native-route risk twin.  The legacy test primed protected risk and broker
// fields directly.  This replacement drives each policy through the generated
// source commands and reads only public trades, native position, and receipts.

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <variant>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

namespace {

constexpr std::int64_t kDay = 86'400'000;
constexpr std::int64_t kStart = 1'743'379'200'000LL;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int passed = 0;
int failed = 0;

#define CHECK(expr) do {                                                       \
    if (expr) ++passed; else {                                                 \
        ++failed; std::printf("FAIL %d %s\n", __LINE__, #expr);               \
    }                                                                          \
} while (0)

bool near(double actual, double expected, double tolerance = 1e-8) {
    return std::abs(actual - expected) <= tolerance;
}

Bar bar(std::int64_t timestamp, double open, double high, double low, double close) {
    return {open, high, low, close, 1.0, timestamp};
}

class RiskHost : public source::PineStrategyHost {
public:
    Trade row(int index) const { return get_trade(index); }
    double position() const { return physical_position().signed_units; }
    double average() const { return physical_position().average_price; }
    std::size_t lots() const { return physical_position().lot_count; }
};

class DirectionHost final : public RiskHost {
public:
    explicit DirectionHost(int direction) {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        process_orders_on_close_ = true;
        pyramiding_ = 4;
        set_pine_risk_direction(direction);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) {
            strategy_entry("Long", true, kNaN, kNaN, 1.0);
            strategy_entry("Short", false, kNaN, kNaN, 1.0);
        }
        if (index == 1) strategy_close_all();
    }
};

void test_direction_locks_are_source_command_gates() {
    const Bar tape[] = {
        bar(kStart, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + 60'000, 100.0, 100.0, 100.0, 100.0),
    };
    DirectionHost long_only(+1);
    long_only.run(tape, 2);
    CHECK(long_only.last_error().empty());
    CHECK(long_only.trade_count() == 1);
    CHECK(long_only.row(0).entry_id == "Long");
    CHECK(long_only.row(0).is_long);
    CHECK(near(long_only.row(0).qty, 1.0));
    CHECK(near(long_only.position(), 0.0));

    DirectionHost short_only(-1);
    short_only.run(tape, 2);
    CHECK(short_only.last_error().empty());
    CHECK(short_only.trade_count() == 1);
    CHECK(short_only.row(0).entry_id == "Short");
    CHECK(!short_only.row(0).is_long);
    CHECK(near(short_only.row(0).qty, 1.0));
    CHECK(near(short_only.position(), 0.0));
}

class DrawdownHost final : public RiskHost {
public:
    DrawdownHost() {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        process_orders_on_close_ = true;
        pyramiding_ = 8;
        set_pine_risk_max_drawdown(5.0, false);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index <= 3) strategy_entry("D" + std::to_string(index), true, kNaN, kNaN, 1.0);
        if (index == 4) strategy_close_all();
        if (index == 5) strategy_entry("D4", true, kNaN, kNaN, 1.0);
    }
};

void test_drawdown_tests_at_closing_fills_and_blocks_later_entries() {
    const Bar tape[] = {
        bar(kStart, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + 60'000, 110.0, 110.0, 90.0, 90.0),
        bar(kStart + 120'000, 80.0, 80.0, 70.0, 75.0),
        bar(kStart + 180'000, 70.0, 70.0, 60.0, 65.0),
        bar(kStart + 240'000, 60.0, 60.0, 60.0, 60.0),
        bar(kStart + 300'000, 60.0, 60.0, 60.0, 60.0),
    };
    DrawdownHost host;
    host.run(tape, 6);
    CHECK(host.last_error().empty());
    // The drawdown is tested at the fills that close units, never between
    // fills, so the three later same-side openings D1--D3 all fill although the
    // marks fell past the limit (TradingView tape
    // sha256:0acb1158cea715b0e6cb5c6a838d997c6baf358c79df2433ad21a12fece399ac:
    // a same-side entry fills after an untested breach). The close_all then
    // closes the four lots, one trade each.
    // The entry of bar 5 is placed after that breaching closing fill and is
    // refused (TradingView tape sha256:ee278ee1d5069aae226c93ae9287f1b1129a9e6ddb1d8e528f378e9b98260009:
    // later entries do not happen after a breach at a closing fill).
    CHECK(host.trade_count() == 4);
    CHECK(near(host.position(), 0.0));
    CHECK(host.lots() == 0);
    CHECK(near(host.average(), 0.0));
}

class IntradayLossHost final : public RiskHost {
public:
    IntradayLossHost() {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        process_orders_on_close_ = true;
        pyramiding_ = 8;
        set_margin_call_enabled(false);
        set_pine_risk_max_intraday_loss(5.0, false);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) strategy_entry("first", true, kNaN, kNaN, 1.0);
        if (index == 2) strategy_entry("blocked", true, kNaN, kNaN, 1.0);
        if (index == 3) strategy_entry("tomorrow", true, kNaN, kNaN, 1.0);
        if (index == 4) strategy_close_all();
    }
};

void test_intraday_loss_closes_at_path_extreme_and_rolls_over() {
    const Bar tape[] = {
        bar(kStart, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + 60'000, 100.0, 101.0, 90.0, 92.0),
        bar(kStart + 120'000, 92.0, 94.0, 91.0, 93.0),
        bar(kStart + kDay, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + kDay + 60'000, 100.0, 100.0, 100.0, 100.0),
    };
    IntradayLossHost host;
    host.run(tape, 5);
    CHECK(host.last_error().empty());
    CHECK(host.trade_count() == 2);
    CHECK(host.row(0).entry_id == "first");
    CHECK(host.row(0).exit_comment == "Close Position (Max intraday Loss)");
    CHECK(near(host.row(0).entry_price, 100.0));
    CHECK(near(host.row(0).exit_price, 90.0));
    CHECK(host.row(0).exit_time == kStart + 60'000);
    CHECK(host.row(1).entry_id == "tomorrow");
    CHECK(host.row(1).exit_comment.empty());
    CHECK(near(host.row(1).qty, 1.0));
    CHECK(near(host.position(), 0.0));
}

class ConsecutiveLossHost final : public RiskHost {
public:
    ConsecutiveLossHost() {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        process_orders_on_close_ = true;
        pyramiding_ = 4;
        set_margin_call_enabled(false);
        set_pine_risk_max_cons_loss_days(2);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0 || index == 2 || index == 4)
            strategy_entry("loss" + std::to_string(index), true, kNaN, kNaN, 1.0);
        if (index == 1 || index == 3 || index == 5) strategy_close_all();
    }
};

void test_consecutive_loss_latch_counts_one_row_per_chart_day() {
    const Bar tape[] = {
        bar(kStart, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + 60'000, 90.0, 90.0, 90.0, 90.0),
        bar(kStart + kDay, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + kDay + 60'000, 90.0, 90.0, 90.0, 90.0),
        bar(kStart + 2 * kDay, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + 2 * kDay + 60'000, 90.0, 90.0, 90.0, 90.0),
    };
    ConsecutiveLossHost host;
    host.run(tape, 6);
    CHECK(host.last_error().empty());
    CHECK(host.trade_count() == 2);
    CHECK(host.row(0).entry_id == "loss0");
    CHECK(host.row(1).entry_id == "loss2");
    CHECK(host.row(0).pnl < 0.0);
    CHECK(host.row(1).pnl < 0.0);
    CHECK(near(host.position(), 0.0));
    CHECK(host.lots() == 0);
}

constexpr int64_t kT0_UTC = 1743379200000LL;
constexpr int64_t kHour_ms = 3'600'000LL;
constexpr int64_t kDay_ms = 86'400'000LL;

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
            // Both sides must exit at the low (2422) before the close (2424).
            make_ohlc(2426.0, 2426.0, 2422.0, 2424.0, kT0_UTC + 5 * kBar15m_ms),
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

// This pins current engine behavior; there is no TradingView reading for it.
void test_intraday_loss_resting_close_cancels_at_flat() {
    class Strat final : public RiskHost {
    public:
        Strat() {
            source::PineStrategyConfig cfg{};
            cfg.process_orders_on_close = false;
            configure_pine_strategy(cfg);
            set_margin_call_enabled(false);
        }
        void on_source_bar(const Bar&) override {
            set_pine_risk_max_intraday_loss(5.0, false);
            const int index = pine_bar_index();
            if (index == 0) strategy_entry("first", true, kNaN, kNaN, 1.0);
            if (index == 1) strategy_exit("script_exit", "first", 101.0, kNaN);
        }
    };

    const Bar bars[] = {
        bar(kStart, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + 60'000, 100.0, 100.0, 100.0, 100.0),
        // The limit at 101 is reached before the resting loss stop at 90.
        bar(kStart + 120'000, 100.0, 102.0, 90.0, 100.0),
    };
    Strat s;
    s.fixture_retain_all_events();
    s.run(bars, 3);

    constexpr const char* loss_comment = "Close Position (Max intraday Loss)";
    CHECK(s.last_error().empty());
    CHECK(near(s.position(), 0.0));
    const int count = s.trade_count();
    CHECK(count == 1);
    if (count == 1) {
        const Trade trade = s.row(0);
        CHECK(trade.entry_id == "first");
        CHECK(trade.exit_id == "script_exit");
        CHECK(trade.exit_time == bars[2].timestamp);
        CHECK(trade.exit_comment != loss_comment);
    } else {
        std::printf("NOT COMPARED: expected 1 closed trade, got %d\n", count);
    }

    int cancellations = 0;
    for (const auto& event : s.native_events(0)) {
        if (!event.command) continue;
        const auto* cancel = std::get_if<native_order::CancelledEvent>(&*event.command);
        if (!cancel || cancel->request().comment != loss_comment) continue;
        const auto* stop = std::get_if<native_order::Stop>(&cancel->request().trigger);
        CHECK(stop && near(stop->price, 90.0));
        // pinned from engine: OwnerGone, because the fill ends the stop's cycle
        CHECK(cancel->reason == native_order::CancelReason::OwnerGone);
        CHECK(cancel->decision_bar_index == 2);
        ++cancellations;
    }
    CHECK(cancellations == 1);
}

// ── 7.1. #1176/#1195 F3: a flat entry bar after the day loss is breached
//        closes at the next bar's open, as on main ───────────────────────
void test_intraday_loss_flat_entry_bar_closes_next_open() {
    std::printf("test_intraday_loss_flat_entry_bar_closes_next_open\n");

    constexpr int64_t kBar15m_ms = 900'000LL;

    class Strat : public pineforge::source::PineStrategyHost {
    public:
        Strat() {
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
                strategy_entry("IL_1", true, kNaN, kNaN, 100.0);
            } else if (bar_index_ == 1) {
                strategy_exit("X1", "IL_1", kNaN, 2374.0);
            } else if (bar_index_ == 4) {
                strategy_entry("IL_2", true, kNaN, kNaN, 1.0);
            }
        }
        std::size_t closed_count() const { return trades_.size(); }
        Trade closed_trade(std::size_t i) const { return trades_[i]; }
        bool is_flat() const { return position_side_ == PositionSide::FLAT; }
    };

    Strat s;
    Bar bars[] = {
        make_ohlc(2400.0, 2400.0, 2400.0, 2400.0, kT0_UTC + 0 * kBar15m_ms),
        make_ohlc(2400.0, 2400.0, 2376.0, 2376.0, kT0_UTC + 1 * kBar15m_ms),
        make_ohlc(2376.0, 2376.0, 2370.0, 2372.0, kT0_UTC + 2 * kBar15m_ms),
        make_ohlc(2426.0, 2426.0, 2426.0, 2426.0, kT0_UTC + 3 * kBar15m_ms),
        make_ohlc(2426.0, 2426.0, 2426.0, 2426.0, kT0_UTC + 4 * kBar15m_ms),
        // Bar 5 (01:15): IL_2 fills at open (2426) on a completely flat bar
        // (O == H == L == C). No intrabar close fires; IL_2 stays open.
        make_ohlc(2426.0, 2426.0, 2426.0, 2426.0, kT0_UTC + 5 * kBar15m_ms),
        // Bar 6 (01:30): opens at 2422; the open check closes IL_2 at 2422.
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
        CHECK(t1.is_long);
        CHECK(t1.exit_id.empty());
        CHECK(t1.exit_comment == "Close Position (Max intraday Loss)");
        CHECK(t1.close_cause == execution::CloseCause::RiskLimit);
        CHECK(t1.entry_time == kT0_UTC + 5 * kBar15m_ms);
        CHECK(t1.exit_time == kT0_UTC + 6 * kBar15m_ms);
        CHECK(std::abs(t1.entry_price - 2426.0) < 1e-6);
        CHECK(std::abs(t1.exit_price - 2422.0) < 1e-6);
    }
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

// This pins current engine behavior for a strategy family graded excellent.
void test_intraday_filled_orders_cap_counts_close_all_at_open() {
    class Strat final : public RiskHost {
    public:
        Strat() {
            source::PineStrategyConfig cfg{};
            cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
            cfg.default_qty_value = 1.0;
            cfg.process_orders_on_close = false;
            configure_pine_strategy(cfg);
            set_syminfo_session("24x7");
            set_chart_timezone("UTC");
        }
        void on_source_bar(const Bar&) override {
            set_pine_risk_max_intraday_filled_orders(2);
            const int index = pine_bar_index();
            if (index == 0) strategy_entry("first", true);
            if (index == 1) strategy_close_all();
            if (index == 2) strategy_entry("blocked", true);
            if (index == 4) strategy_entry("next_day", true);
            if (index == 5) strategy_close("next_day");
        }
    };

    const Bar bars[] = {
        bar(kStart, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + 60'000, 100.0, 100.0, 100.0, 100.0),
        // The first entry and close_all use both fills by this open.
        bar(kStart + 120'000, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + 180'000, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + kDay, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + kDay + 60'000, 100.0, 100.0, 100.0, 100.0),
        bar(kStart + kDay + 120'000, 100.0, 100.0, 100.0, 100.0),
    };
    Strat s;
    s.run(bars, 7);

    CHECK(s.last_error().empty());
    CHECK(near(s.position(), 0.0));
    const int count = s.trade_count();
    CHECK(count == 2);
    if (count == 2) {
        const Trade first = s.row(0);
        CHECK(first.entry_id == "first");
        CHECK(first.entry_time == bars[1].timestamp);
        CHECK(first.exit_time == bars[2].timestamp);
        CHECK(first.exit_comment.empty());
        const Trade next = s.row(1);
        CHECK(next.entry_id == "next_day");
        CHECK(next.entry_time == bars[5].timestamp);
        CHECK(next.exit_time == bars[6].timestamp);
    } else {
        std::printf("NOT COMPARED: expected 2 closed trades, got %d\n", count);
    }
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

// ── 7a.1. #1178 (R): positive-net day 1 ending in a loss admits day 3 ────
void test_pine_max_cons_loss_days_positive_net_day_admits_day3() {
    std::printf("test_pine_max_cons_loss_days_positive_net_day_admits_day3\n");

    const auto run_side = [](bool is_long) {
        class NetDayStrat : public pineforge::source::PineStrategyHost {
        public:
            explicit NetDayStrat(bool long_side) : is_long_(long_side) {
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
                if (bar_index_ == 0) strategy_entry("D1_L1", is_long_);
                if (bar_index_ == 1) strategy_close("D1_L1");
                if (bar_index_ == 2) strategy_entry("D1_W", is_long_);
                if (bar_index_ == 3) strategy_close("D1_W");
                if (bar_index_ == 4) strategy_entry("D1_L2", is_long_);
                if (bar_index_ == 5) strategy_close("D1_L2");
                if (bar_index_ == 7) strategy_entry("D2_L", is_long_);
                if (bar_index_ == 8) strategy_close("D2_L");
                if (bar_index_ == 10) strategy_entry("D3_E", is_long_);
                if (bar_index_ == 11) strategy_close("D3_E");
            }
            std::size_t closed_trade_count() const { return trades_.size(); }
            Trade trade_at(std::size_t i) const { return trades_[i]; }
        private:
            bool is_long_;
        };

        const double adverse = is_long ? 90.0 : 110.0;
        const double win_exit = is_long ? 130.0 : 70.0;
        const double d3_exit = is_long ? 105.0 : 95.0;
        Bar bars[] = {
            make_bar(100.0,    kT0_UTC + 0 * kDay_ms + 0 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 0 * kDay_ms + 1 * kHour_ms),
            make_bar(adverse,  kT0_UTC + 0 * kDay_ms + 2 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 0 * kDay_ms + 3 * kHour_ms),
            make_bar(win_exit, kT0_UTC + 0 * kDay_ms + 4 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 0 * kDay_ms + 5 * kHour_ms),
            make_bar(adverse,  kT0_UTC + 0 * kDay_ms + 6 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 1 * kDay_ms + 0 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 1 * kDay_ms + 1 * kHour_ms),
            make_bar(adverse,  kT0_UTC + 1 * kDay_ms + 2 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 2 * kDay_ms + 0 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 2 * kDay_ms + 1 * kHour_ms),
            make_bar(d3_exit,  kT0_UTC + 2 * kDay_ms + 2 * kHour_ms),
        };
        NetDayStrat s(is_long);
        s.run(bars, 13);

        CHECK(s.last_error().empty());
        CHECK(s.closed_trade_count() == 5U);
        if (s.closed_trade_count() == 5U) {
            CHECK(s.trade_at(0).entry_id == "D1_L1");
            CHECK(s.trade_at(0).is_long == is_long);
            CHECK(near(s.trade_at(0).pnl, -10.0));
            CHECK(s.trade_at(1).entry_id == "D1_W");
            CHECK(s.trade_at(1).is_long == is_long);
            CHECK(near(s.trade_at(1).pnl, 30.0));
            CHECK(s.trade_at(2).entry_id == "D1_L2");
            CHECK(s.trade_at(2).is_long == is_long);
            CHECK(near(s.trade_at(2).pnl, -10.0));
            CHECK(s.trade_at(3).entry_id == "D2_L");
            CHECK(s.trade_at(3).is_long == is_long);
            CHECK(near(s.trade_at(3).pnl, -10.0));
            CHECK(s.trade_at(4).entry_id == "D3_E");
            CHECK(s.trade_at(4).is_long == is_long);
            CHECK(near(s.trade_at(4).pnl, 5.0));
        }
        CHECK(std::abs(s.live_position_size()) < 1e-9);
    };

    run_side(true);
    run_side(false);
}

// ── 7a.2. #1178 (P): negative-net day 1 ending in a loss refuses day 3 ───
void test_pine_max_cons_loss_days_negative_net_day_refuses_day3() {
    std::printf("test_pine_max_cons_loss_days_negative_net_day_refuses_day3\n");

    const auto run_side = [](bool is_long) {
        class NetDayStrat : public pineforge::source::PineStrategyHost {
        public:
            explicit NetDayStrat(bool long_side) : is_long_(long_side) {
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
                if (bar_index_ == 0) strategy_entry("D1_L1", is_long_);
                if (bar_index_ == 1) strategy_close("D1_L1");
                if (bar_index_ == 2) strategy_entry("D1_W", is_long_);
                if (bar_index_ == 3) strategy_close("D1_W");
                if (bar_index_ == 4) strategy_entry("D1_L2", is_long_);
                if (bar_index_ == 5) strategy_close("D1_L2");
                if (bar_index_ == 7) strategy_entry("D2_L", is_long_);
                if (bar_index_ == 8) strategy_close("D2_L");
                if (bar_index_ == 10) strategy_entry("D3_E", is_long_);
                if (bar_index_ == 11) strategy_close("D3_E");
            }
            std::size_t closed_trade_count() const { return trades_.size(); }
            Trade trade_at(std::size_t i) const { return trades_[i]; }
        private:
            bool is_long_;
        };

        const double adverse = is_long ? 90.0 : 110.0;
        const double win_exit = is_long ? 105.0 : 95.0;
        const double d3_exit = is_long ? 105.0 : 95.0;
        Bar bars[] = {
            make_bar(100.0,    kT0_UTC + 0 * kDay_ms + 0 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 0 * kDay_ms + 1 * kHour_ms),
            make_bar(adverse,  kT0_UTC + 0 * kDay_ms + 2 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 0 * kDay_ms + 3 * kHour_ms),
            make_bar(win_exit, kT0_UTC + 0 * kDay_ms + 4 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 0 * kDay_ms + 5 * kHour_ms),
            make_bar(adverse,  kT0_UTC + 0 * kDay_ms + 6 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 1 * kDay_ms + 0 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 1 * kDay_ms + 1 * kHour_ms),
            make_bar(adverse,  kT0_UTC + 1 * kDay_ms + 2 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 2 * kDay_ms + 0 * kHour_ms),
            make_bar(100.0,    kT0_UTC + 2 * kDay_ms + 1 * kHour_ms),
            make_bar(d3_exit,  kT0_UTC + 2 * kDay_ms + 2 * kHour_ms),
        };
        NetDayStrat s(is_long);
        s.run(bars, 13);

        CHECK(s.last_error().empty());
        CHECK(s.closed_trade_count() == 4U);
        if (s.closed_trade_count() == 4U) {
            CHECK(s.trade_at(0).entry_id == "D1_L1");
            CHECK(s.trade_at(0).is_long == is_long);
            CHECK(near(s.trade_at(0).pnl, -10.0));
            CHECK(s.trade_at(1).entry_id == "D1_W");
            CHECK(s.trade_at(1).is_long == is_long);
            CHECK(near(s.trade_at(1).pnl, 5.0));
            CHECK(s.trade_at(2).entry_id == "D1_L2");
            CHECK(s.trade_at(2).is_long == is_long);
            CHECK(near(s.trade_at(2).pnl, -10.0));
            CHECK(s.trade_at(3).entry_id == "D2_L");
            CHECK(s.trade_at(3).is_long == is_long);
            CHECK(near(s.trade_at(3).pnl, -10.0));
        }
        CHECK(std::abs(s.live_position_size()) < 1e-9);
    };

    run_side(true);
    run_side(false);
}

class LossSessionStrat final : public RiskHost {
public:
    explicit LossSessionStrat(bool is_long) : is_long_(is_long) {
        set_chart_timezone("UTC");
        source::PineStrategyConfig cfg{};
        cfg.initial_capital = 1000000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 4;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        configure_pine_strategy(cfg);
    }

    void add_session(int day, const char* entry_id = nullptr) {
        const auto timestamp = kT0_UTC + (day - 1) * kDay_ms;
        const int index = static_cast<int>(bars_.size());
        bars_.push_back(make_bar(100.0, timestamp));
        if (!entry_id) return;
        entries_.push_back({index, entry_id});
        bars_.push_back(make_bar(100.0, timestamp + kHour_ms));
        bars_.push_back(make_bar(is_long_ ? 90.0 : 110.0, timestamp + 2 * kHour_ms));
    }

    void run_sessions() { run(bars_.data(), static_cast<int>(bars_.size())); }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_cons_loss_days(2);
        const int index = pine_bar_index();
        for (const auto& entry : entries_) {
            if (index == entry.index) strategy_entry(entry.id, is_long_);
            if (index == entry.index + 1) strategy_close(entry.id);
        }
    }

private:
    struct Entry {
        int index;
        const char* id;
    };

    bool is_long_;
    std::vector<Bar> bars_;
    std::vector<Entry> entries_;
};

void test_pine_max_cons_loss_days_empty_sessions_reset_streak() {
    for (bool is_long : {true, false}) {
        LossSessionStrat s(is_long);
        s.add_session(1, "D1");
        s.add_session(2);
        s.add_session(3, "D3");
        s.add_session(4);
        s.add_session(5, "D5");
        s.add_session(6);
        s.add_session(7, "D7");
        s.add_session(8, "D8");
        s.add_session(9, "D9");
        s.run_sessions();

        CHECK(s.last_error().empty());
        CHECK(s.trade_count() == 5);
        if (s.trade_count() == 5) {
            const char* const ids[] = {"D1", "D3", "D5", "D7", "D8"};
            for (int i = 0; i < 5; ++i) {
                const Trade trade = s.row(i);
                CHECK(trade.entry_id == ids[i]);
                CHECK(trade.is_long == is_long);
                CHECK(trade.pnl < 0.0);
            }
        }
        CHECK(near(s.position(), 0.0));
    }
}

// Control: this row also passes on main.
void test_pine_max_cons_loss_days_missing_days_keep_streak() {
    for (bool is_long : {true, false}) {
        LossSessionStrat s(is_long);
        s.add_session(1, "D1");
        s.add_session(4, "D4");
        s.add_session(5, "D5");
        s.run_sessions();

        CHECK(s.last_error().empty());
        CHECK(s.trade_count() == 2);
        if (s.trade_count() == 2) {
            const char* const ids[] = {"D1", "D4"};
            for (int i = 0; i < 2; ++i) {
                const Trade trade = s.row(i);
                CHECK(trade.entry_id == ids[i]);
                CHECK(trade.is_long == is_long);
                CHECK(trade.pnl < 0.0);
            }
        }
        CHECK(near(s.position(), 0.0));
    }
}

class RiskBoundaryStrat final : public RiskHost {
public:
    RiskBoundaryStrat(bool is_long, const char* session, const char* chart_timezone,
                      bool process_orders_on_close = true,
                      double commission_per_order = 0.0,
                      const char* exchange_timezone = "America/New_York")
        : is_long_(is_long) {
        source::PineStrategyConfig cfg{};
        cfg.process_orders_on_close = process_orders_on_close;
        if (commission_per_order != 0.0) {
            cfg.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            cfg.commission_value = commission_per_order;
        }
        configure_pine_strategy(cfg);
        set_margin_call_enabled(false);
        set_syminfo_session(session);
        set_syminfo_timezone(exchange_timezone);
        set_chart_timezone(chart_timezone);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == observe_at) position_after_attempt = position();
        for (const auto& entry : entries) {
            if (index == entry.open_at) {
                const bool side = entry.opposite ? !is_long_ : is_long_;
                if (std::isnan(entry.qty)) strategy_entry(entry.id, side);
                else strategy_entry(entry.id, side, kNaN, kNaN, entry.qty, {}, {}, 0, entry.qty_type);
            }
            if (index == entry.close_at) strategy_close(entry.id);
        }
    }

    struct Entry {
        int open_at;
        int close_at;
        const char* id;
        double qty = kNaN;
        int qty_type = -1;
        bool opposite = false;
    };
    std::vector<Entry> entries;
    int observe_at = -1;
    double position_after_attempt = kNaN;

private:
    bool is_long_;
};

Bar flat_risk_bar(std::int64_t hour, double price) {
    return bar(kT0_UTC + hour * kHour_ms, price, price, price, price);
}

bool has_two_boundary_trades(const RiskBoundaryStrat& s) {
    const int count = s.trade_count();
    CHECK(count == 2);
    if (count == 2) return true;
    std::printf("NOT COMPARED: expected 2 closed trades, got %d\n", count);
    return false;
}

void check_intraday_loss_boundary(const char* session, const char* chart_timezone,
                                  int start_hour, int blocked_hour, int next_hour) {
    for (bool is_long : {true, false}) {
        const Bar bars[] = {
            flat_risk_bar(start_hour, 100.0),
            flat_risk_bar(start_hour + 1, is_long ? 90.0 : 110.0),
            flat_risk_bar(blocked_hour, 100.0),
            flat_risk_bar(blocked_hour + 1, 100.0),
            flat_risk_bar(next_hour, 100.0),
            flat_risk_bar(next_hour + 1, is_long ? 102.0 : 98.0),
        };
        RiskBoundaryStrat s(is_long, session, chart_timezone);
        s.set_pine_risk_max_intraday_loss(5.0, false);
        s.entries = {{0, -1, "first"}, {2, 3, "blocked"}, {4, 5, "next"}};
        s.observe_at = 3;
        s.run(bars, 6, "60", "60");

        CHECK(s.last_error().empty());
        CHECK(near(s.position_after_attempt, 0.0));
        if (has_two_boundary_trades(s)) {
            const Trade first = s.row(0);
            CHECK(first.entry_id == "first");
            CHECK(first.is_long == is_long);
            CHECK(first.pnl < 0.0);
            CHECK(first.exit_comment == "Close Position (Max intraday Loss)");
            CHECK(first.exit_time == bars[1].timestamp);
            const Trade next = s.row(1);
            CHECK(next.entry_id == "next");
            CHECK(next.is_long == is_long);
            CHECK(next.pnl > 0.0);
            CHECK(next.entry_time == bars[4].timestamp);
        }
        CHECK(near(s.position(), 0.0));
    }
}

void test_intraday_loss_block_follows_timed_session() {
    std::printf("test_intraday_loss_block_follows_timed_session\n");
    // Hours from March 31 UTC. The loss at 23:00 and the April 1 01:00
    // attempt share a session; April 1 22:00 is after the 17:00 New York roll.
    check_intraday_loss_boundary("1700-1700", "UTC", 22, 25, 46);
}

void test_intraday_loss_block_follows_session_across_exchange_midnight() {
    std::printf("test_intraday_loss_block_follows_session_across_exchange_midnight\n");
    // After the cap itself closes the position, an entry after midnight in the exchange's time zone, inside the
    // same session, is refused, and the next session's first entry trades; measured on TradingView with owned
    // scripts (2026-12-01).
    // Hours from March 31 UTC; New York is UTC-4. The loss at 23:00 and the April 1 05:00 attempt (01:00 New
    // York, after its midnight) share the 1700-1700 New York session; April 1 22:00 is after the 17:00 roll.
    check_intraday_loss_boundary("1700-1700", "UTC", 22, 29, 46);
    check_intraday_loss_boundary("1700-1700", "America/New_York", 22, 29, 46);
}

void test_intraday_loss_capped_entry_follows_timed_session() {
    std::printf("test_intraday_loss_capped_entry_follows_timed_session\n");
    // setup corrected (the first version let the cap close first, scenario B);
    // now the script's own exit crosses the cap, as measured
    constexpr const char* loss_comment = "Close Position (Max intraday Loss)";
    for (bool is_long : {true, false}) {
        const Bar bars[] = {
            flat_risk_bar(21, 100.0),
            flat_risk_bar(22, 100.0),
            flat_risk_bar(23, 100.0),
            flat_risk_bar(25, 100.0),  // Past UTC midnight, still in the same session.
            bar(kT0_UTC + 26 * kHour_ms, 100.0, 101.0, 99.0, 100.0),  // a range after the fill
            flat_risk_bar(46, 100.0),  // After the 17:00 New York session roll.
            flat_risk_bar(47, 100.0),
            flat_risk_bar(48, is_long ? 110.0 : 90.0),
        };
        RiskBoundaryStrat s(is_long, "1700-1700", "UTC", false, 3.0);
        s.set_pine_risk_max_intraday_loss(5.0, false);
        s.entries = {{0, 1, "first"}, {3, 4, "capped"}, {5, 6, "next"}};
        s.run(bars, 8, "60", "60");

        CHECK(s.last_error().empty());
        CHECK(near(s.position(), 0.0));
        const int count = s.trade_count();
        CHECK(count == 3);
        if (count != 3) {
            std::printf("NOT COMPARED: expected 3 closed trades, got %d\n", count);
            continue;
        }

        const Trade first = s.row(0);
        CHECK(first.entry_id == "first");
        CHECK(first.pnl < 0.0);
        CHECK(first.exit_comment.empty());  // the script's own close
        CHECK(first.exit_time == bars[2].timestamp);
        const Trade capped = s.row(1);
        CHECK(capped.entry_id == "capped");
        CHECK(capped.entry_time == bars[4].timestamp);
        CHECK(capped.exit_time == bars[4].timestamp);
        CHECK(capped.exit_comment == loss_comment);
        const Trade next = s.row(2);
        CHECK(next.entry_id == "next");
        CHECK(next.pnl > 0.0);
        CHECK(next.entry_time == bars[6].timestamp);
    }
}

void test_pine_max_cons_loss_days_counts_adjacent_timed_sessions() {
    std::printf("test_pine_max_cons_loss_days_counts_adjacent_timed_sessions\n");
    for (bool is_long : {true, false}) {
        const double adverse = is_long ? 90.0 : 110.0;
        const Bar bars[] = {
            flat_risk_bar(22, 100.0),  // March 31: enter in session A.
            flat_risk_bar(23, adverse),
            flat_risk_bar(24, 100.0),  // April 1: no trade closes on this date.
            flat_risk_bar(45, 100.0),  // Session B starts at 21:00 UTC.
            flat_risk_bar(48, 100.0),  // April 2: still session B.
            flat_risk_bar(49, 100.0),
            flat_risk_bar(50, adverse),
            flat_risk_bar(73, 100.0),  // Session C, after the April 3 UTC rollover.
            flat_risk_bar(74, adverse),
        };
        RiskBoundaryStrat s(is_long, "1700-1700", "UTC");
        s.set_pine_risk_max_cons_loss_days(2);
        s.entries = {{0, 1, "A"}, {5, 6, "B"}, {7, 8, "C"}};
        s.observe_at = 8;
        s.run(bars, 9, "60", "60");

        CHECK(s.last_error().empty());
        CHECK(near(s.position_after_attempt, 0.0));
        if (has_two_boundary_trades(s)) {
            const char* const ids[] = {"A", "B"};
            for (int i = 0; i < 2; ++i) {
                const Trade trade = s.row(i);
                CHECK(trade.entry_id == ids[i]);
                CHECK(trade.is_long == is_long);
                CHECK(trade.pnl < 0.0);
            }
            CHECK(s.row(0).exit_time == bars[1].timestamp);
            CHECK(s.row(1).exit_time == bars[6].timestamp);
        }
        CHECK(near(s.position(), 0.0));
    }
}

// The tape of the session-leg rows (#1382): TAIFEX's "1500-0500,0845-1345" in Asia/Taipei (UTC+8), hours from
// March 31 UTC. Trading day 1 is the night leg that opens March 31 15:00 (hour 7) and the day leg that opens
// April 1 08:45 (hour 24:45); the night leg of trading day 2 opens April 1 15:00 (hour 31). Each leg of
// trading day 1 closes one losing trade, N1 and D1; a consecutive-loss cap of 2 decides the entry N2.
void run_session_leg_tape(RiskBoundaryStrat& s, bool is_long) {
    const double adverse = is_long ? 90.0 : 110.0;
    const Bar bars[] = {
        flat_risk_bar(7, 100.0),  // March 31 15:00 Asia/Taipei: night leg of trading day 1.
        flat_risk_bar(8, adverse),
        bar(kT0_UTC + 24 * kHour_ms + 45 * 60'000, 100.0, 100.0, 100.0, 100.0),  // April 1 08:45: day leg.
        bar(kT0_UTC + 25 * kHour_ms + 45 * 60'000, adverse, adverse, adverse, adverse),
        flat_risk_bar(31, 100.0),  // April 1 15:00 Asia/Taipei: night leg of trading day 2.
        flat_risk_bar(32, 100.0),
    };
    s.set_pine_risk_max_cons_loss_days(2);
    s.entries = {{0, 1, "N1"}, {2, 3, "D1"}, {4, 5, "N2"}};
    s.observe_at = 5;
    s.run(bars, 6, "60", "60");
}

// The tape's first two trades: N1 and D1, each closed with a loss in its own leg.
void check_session_leg_losses(RiskBoundaryStrat& s, bool is_long) {
    const char* const ids[] = {"N1", "D1"};
    for (int i = 0; i < 2; ++i) {
        const Trade trade = s.row(i);
        CHECK(trade.entry_id == ids[i]);
        CHECK(trade.is_long == is_long);
        CHECK(trade.pnl < 0.0);
    }
    CHECK(s.row(0).exit_time == kT0_UTC + 8 * kHour_ms);
    CHECK(s.row(1).exit_time == kT0_UTC + 25 * kHour_ms + 45 * 60'000);
}

// The tape counted per trading day: N1 and D1 make one losing day, so N2 fills.
void check_session_leg_tape_counts_the_trading_day(RiskBoundaryStrat& s, bool is_long) {
    CHECK(s.last_error().empty());
    const int count = s.trade_count();
    CHECK(count == 3);
    if (count != 3) {
        std::printf("NOT COMPARED trading day: expected 3 closed trades, got %d\n", count);
        return;
    }
    CHECK(near(s.position_after_attempt, is_long ? 1.0 : -1.0));
    check_session_leg_losses(s, is_long);
    CHECK(s.row(2).entry_id == "N2");
    CHECK(near(s.position(), 0.0));
}

// #1382: TradingView counts max_cons_loss_days per session leg (measured on a TradingView export of an owned
// diagnostic script, tests/fixtures/cons_loss_days_session_leg_tv/); the run says the ranges are separate
// sessions with syminfo "session_legs" = "leg".
void test_pine_max_cons_loss_days_counts_each_session_leg() {
    std::printf("test_pine_max_cons_loss_days_counts_each_session_leg\n");
    for (bool is_long : {true, false}) {
        RiskBoundaryStrat s(is_long, "1500-0500,0845-1345", "Asia/Taipei", true, 0.0, "Asia/Taipei");
        CHECK(s.set_syminfo_string("session_legs", "leg"));
        run_session_leg_tape(s, is_long);

        CHECK(s.last_error().empty());
        CHECK(near(s.position_after_attempt, 0.0));
        if (has_two_boundary_trades(s)) check_session_leg_losses(s, is_long);
        CHECK(near(s.position(), 0.0));
    }
}

// Counted per session leg: N1 and D1 are two losing days, so N2 is blocked.
void check_session_leg_tape_counts_each_leg(RiskBoundaryStrat& s, bool is_long) {
    CHECK(s.last_error().empty());
    CHECK(near(s.position_after_attempt, 0.0));
    if (has_two_boundary_trades(s)) check_session_leg_losses(s, is_long);
    CHECK(near(s.position(), 0.0));
}

// expectation corrected: 3 -> 2, because TradingView counts the two losing legs separately.
// tests/fixtures/cons_loss_days_session_leg_tv/ records the default; TradingView has no setting.
void test_cons_loss_default() {
    std::printf("test_cons_loss_default\n");
    for (bool is_long : {true, false}) {
        RiskBoundaryStrat s(is_long, "1500-0500,0845-1345", "Asia/Taipei", true, 0.0, "Asia/Taipei");
        run_session_leg_tape(s, is_long);
        check_session_leg_tape_counts_each_leg(s, is_long);
    }
}

// An explicit day overrides both the recorded default and an earlier leg setting. An unknown
// value is refused and leaves the recorded default.
void test_cons_loss_explicit_day_and_unknown() {
    std::printf("test_cons_loss_explicit_day_and_unknown\n");
    for (bool is_long : {true, false}) {
        RiskBoundaryStrat day(is_long, "1500-0500,0845-1345", "Asia/Taipei", true, 0.0, "Asia/Taipei");
        CHECK(day.set_syminfo_string("session_legs", "leg"));
        CHECK(day.set_syminfo_string("session_legs", "day"));
        run_session_leg_tape(day, is_long);
        check_session_leg_tape_counts_the_trading_day(day, is_long);

        RiskBoundaryStrat unknown(is_long, "1500-0500,0845-1345", "Asia/Taipei", true, 0.0, "Asia/Taipei");
        CHECK(!unknown.set_syminfo_string("session_legs", "legs"));
        run_session_leg_tape(unknown, is_long);
        check_session_leg_tape_counts_each_leg(unknown, is_long);
    }
}

// expectation corrected (was the chart's midnight, now the exchange's UTC day),
// because TradingView measured a 24x7 market's cap day in UTC
void test_intraday_loss_capped_entry_follows_utc_day_for_continuous_session() {
    std::printf("test_intraday_loss_capped_entry_follows_utc_day_for_continuous_session\n");
    constexpr const char* loss_comment = "Close Position (Max intraday Loss)";
    for (bool is_long : {true, false}) {
        const Bar bars[] = {
            flat_risk_bar(0, 100.0),
            flat_risk_bar(1, 100.0),
            flat_risk_bar(2, 100.0),
            flat_risk_bar(16, 100.0),  // Midnight on the UTC+8 chart.
            bar(kT0_UTC + 17 * kHour_ms, 100.0, 101.0, 99.0, 100.0),  // A range after the fill.
            flat_risk_bar(24, 100.0),  // The next UTC day starts here.
            flat_risk_bar(25, 100.0),
            flat_risk_bar(26, is_long ? 110.0 : 90.0),
        };
        RiskBoundaryStrat s(is_long, "24x7", "UTC+8", false, 3.0, "UTC");
        s.set_pine_risk_max_intraday_loss(5.0, false);
        s.entries = {{0, 1, "first"}, {3, 4, "capped"}, {5, 6, "next"}};
        s.run(bars, 8, "60", "60");

        CHECK(s.last_error().empty());
        CHECK(near(s.position(), 0.0));
        const int count = s.trade_count();
        CHECK(count == 3);
        if (count != 3) {
            std::printf("NOT COMPARED: expected 3 closed trades, got %d\n", count);
            continue;
        }

        const Trade first = s.row(0);
        CHECK(first.entry_id == "first");
        CHECK(first.pnl < 0.0);
        CHECK(first.exit_comment.empty());  // the script's own close
        CHECK(first.exit_time == bars[2].timestamp);
        const Trade capped = s.row(1);
        CHECK(capped.entry_id == "capped");
        CHECK(capped.entry_time == bars[4].timestamp);
        CHECK(capped.exit_time == bars[4].timestamp);
        CHECK(capped.exit_comment == loss_comment);
        const Trade next = s.row(2);
        CHECK(next.entry_id == "next");
        CHECK(next.pnl > 0.0);
        CHECK(next.entry_time == bars[6].timestamp);
    }
}
// The non-UTC exchange's midnight roll is derived from measured rules; it is unmeasured.
void test_continuous_risk_day_rolls_at_new_york_midnight() {
    constexpr const char* exchange = "America/New_York";
    constexpr const char* chart = "Asia/Tokyo";
    for (bool is_long : {true, false}) {
        // Hours since March 31 00:00 UTC: April 1 starts at 15 in Tokyo,
        // 24 in UTC and 28 in New York. The first round trip ends before all three.
        const Bar bars[] = {
            flat_risk_bar(12, 100.0),
            flat_risk_bar(13, 100.0),
            flat_risk_bar(14, 100.0),
            flat_risk_bar(26, 100.0),
            bar(kT0_UTC + 27 * kHour_ms, 100.0, 101.0, 99.0, 100.0),
            flat_risk_bar(28, 100.0),
            flat_risk_bar(29, 100.0),
            flat_risk_bar(30, is_long ? 110.0 : 90.0),
        };
        const auto run = [&](RiskBoundaryStrat& s) {
            s.entries = {{0, 1, "first"}, {3, 4, "before"}, {5, 6, "after"}};
            s.run(bars, 8, "60", "60");
            CHECK(s.last_error().empty());
            CHECK(near(s.position(), 0.0));
        };

        // Two fees of 3 on the first round trip put the day past the cap of 5.
        RiskBoundaryStrat loss(is_long, "24x7", chart, false, 3.0, exchange);
        loss.set_pine_risk_max_intraday_loss(5.0, false);
        run(loss);
        const int count = loss.trade_count();
        CHECK(count == 3);
        if (count == 3) {
            CHECK(loss.row(0).entry_id == "first");
            CHECK(loss.row(0).pnl < -5.0);
            CHECK(loss.row(0).exit_comment.empty());
            CHECK(loss.row(0).exit_time == bars[2].timestamp);
            const Trade capped = loss.row(1);
            CHECK(capped.entry_id == "before");
            CHECK(capped.entry_time == bars[4].timestamp);
            CHECK(capped.exit_time == bars[4].timestamp);
            CHECK(capped.exit_comment == "Close Position (Max intraday Loss)");
            CHECK(loss.row(2).entry_id == "after");
            CHECK(loss.row(2).entry_time == bars[6].timestamp);
            CHECK(loss.row(2).exit_time == bars[7].timestamp);
            CHECK(loss.row(2).pnl > 0.0);
        } else {
            std::printf("NOT COMPARED: expected 3 closed trades, got %d\n", count);
        }

        // The losing day settles at New York midnight: only the last entry is refused.
        RiskBoundaryStrat streak(is_long, "24x7", chart, true, 3.0, exchange);
        streak.set_pine_risk_max_cons_loss_days(1);
        run(streak);
        if (has_two_boundary_trades(streak)) {
            CHECK(streak.row(0).entry_id == "first");
            CHECK(streak.row(0).pnl < 0.0);
            CHECK(streak.row(1).entry_id == "before");
            CHECK(streak.row(1).exit_time == bars[4].timestamp);
        }

        // The first entry and its close spend both fills. Only midnight renews them.
        RiskBoundaryStrat fills(is_long, "24x7", chart, true, 0.0, exchange);
        fills.set_pine_risk_max_intraday_filled_orders(2);
        run(fills);
        if (has_two_boundary_trades(fills)) {
            CHECK(fills.row(0).entry_id == "first");
            CHECK(fills.row(0).exit_time == bars[1].timestamp);
            CHECK(fills.row(1).entry_id == "after");
            CHECK(fills.row(1).entry_time == bars[5].timestamp);
            CHECK(fills.row(1).exit_time == bars[6].timestamp);
        }
    }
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

// ── 7d. #1179: non-binding max_position_size keeps a fixed-qty pair ──────
void test_pine_max_position_size_nonbinding_same_bar_pair() {
    std::printf("test_pine_max_position_size_nonbinding_same_bar_pair\n");

    class NonBindingPairStrat : public pineforge::source::PineStrategyHost {
    public:
        NonBindingPairStrat() {
            pineforge::source::PineStrategyConfig cfg{};
            cfg.initial_capital = 1000000.0;
            cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
            cfg.default_qty_value = 1.0;
            cfg.process_orders_on_close = true;
            cfg.pyramiding = 0;
            cfg.commission_value = 0.0;
            cfg.slippage = 0;
            configure_pine_strategy(cfg);
        }
        void on_source_bar(const Bar&) override {
            constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
            set_pine_risk_max_position_size(10.0);
            if (bar_index_ == 0) {
                strategy_entry("S", false, kNaN, kNaN, 1.0);
                strategy_entry("L", true, kNaN, kNaN, 2.0);
            }
            if (bar_index_ == 1) {
                pos_after_pair = live_position_size();
                strategy_close_all();
            }
        }
        std::size_t closed_trade_count() const { return trades_.size(); }
        Trade trade_at(std::size_t i) const { return trades_[i]; }
        double pos_after_pair = 0.0;
    };

    Bar bars[] = {
        make_bar(100.0, kT0_UTC + 0 * kHour_ms),
        make_bar(100.0, kT0_UTC + 1 * kHour_ms),
    };
    NonBindingPairStrat s;
    s.run(bars, 2);

    CHECK(std::abs(s.pos_after_pair - 2.0) < 1e-9);
    CHECK(s.closed_trade_count() == 2);
    if (s.closed_trade_count() == 2) {
        CHECK(s.trade_at(0).entry_id == "L");
        CHECK(s.trade_at(0).exit_id == "S");
        CHECK(s.trade_at(0).is_long);
        CHECK(std::abs(s.trade_at(0).qty - 1.0) < 1e-9);
        CHECK(s.trade_at(1).entry_id == "L");
        CHECK(s.trade_at(1).is_long);
        CHECK(std::abs(s.trade_at(1).qty - 2.0) < 1e-9);
    }
    CHECK(std::abs(s.live_position_size()) < 1e-9);
}

void test_intraday_loss_capped_entry_on_close_follows_timed_session() {
    std::printf("test_intraday_loss_capped_entry_on_close_follows_timed_session\n");
    constexpr const char* loss_comment = "Close Position (Max intraday Loss)";
    for (bool is_long : {true, false}) {
        const Bar bars[] = {
            flat_risk_bar(22, 100.0),
            flat_risk_bar(23, 100.0),
            flat_risk_bar(25, 100.0),  // After UTC midnight, still in the same session.
            bar(kT0_UTC + 26 * kHour_ms, 100.0, 101.0, 99.0, 100.0),
            flat_risk_bar(27, 100.0),  // Script close if the cap did not close the trade.
            flat_risk_bar(46, 100.0),  // After the 17:00 New York session roll.
            flat_risk_bar(47, is_long ? 110.0 : 90.0),
        };
        RiskBoundaryStrat s(is_long, "1700-1700", "UTC", true, 3.0);
        s.set_pine_risk_max_intraday_loss(5.0, false);
        s.entries = {{0, 1, "first"}, {2, 4, "capped"}, {5, 6, "next"}};
        s.run(bars, 7, "15", "15");

        CHECK(s.last_error().empty());
        CHECK(near(s.position(), 0.0));
        const int count = s.trade_count();
        CHECK(count == 3);
        if (count != 3) {
            std::printf("NOT COMPARED: expected 3 closed trades, got %d\n", count);
            continue;
        }

        const Trade first = s.row(0);
        CHECK(first.entry_id == "first");
        CHECK(near(first.pnl, -6.0));
        CHECK(first.exit_comment.empty());
        CHECK(first.exit_time == bars[1].timestamp);
        const Trade capped = s.row(1);
        CHECK(capped.entry_id == "capped");
        CHECK(capped.entry_time == bars[2].timestamp);
        CHECK(capped.exit_time == bars[3].timestamp);
        CHECK(capped.exit_comment == loss_comment);
        const Trade next = s.row(2);
        CHECK(next.entry_id == "next");
        CHECK(next.pnl > 0.0);
        CHECK(next.entry_time == bars[5].timestamp);
    }
}

bool compare_risk_trade_count(const RiskHost& s, int expected) {
    const auto& error = s.last_error();
    CHECK(error.empty());
    if (!error.empty()) {
        std::printf("NOT COMPARED: expected no run error, got %.*s\n",
                    static_cast<int>(error.size()), error.data());
        return false;
    }
    const int count = s.trade_count();
    CHECK(count == expected);
    if (count == expected) return true;
    std::printf("NOT COMPARED: expected %d closed trades, got %d\n", expected, count);
    return false;
}

void test_position_cap_at_fill() {
    enum class Order { Fixed, Reversal, Default };
    struct Case { const char* name; int add_bar; Order order = Order::Fixed; };
    const Case cases[] = {
        // Two entries from flat share the cap: measured on TradingView with owned scripts (2026-12-02)
        {"same bar", 0},
        // The next bar's typed add has one unit of room: measured on TradingView with owned scripts (2026-12-02)
        {"consecutive bars", 1},
        // A single entry fits whole: measured on TradingView with owned scripts (2026-12-02)
        {"single entry", -1},
        // Only the new side of a reversal is capped: measured on TradingView with owned scripts (2026-12-05)
        {"reversal", 1, Order::Reversal},
        // An oversized default entry from flat is cut: measured on TradingView with owned scripts (2026-12-05)
        {"default fixed", -1, Order::Default},
    };
    const Bar bars[] = {flat_risk_bar(0, 1.0), flat_risk_bar(1, 1.0), flat_risk_bar(2, 1.0)};
    for (const auto& row : cases) for (bool is_long : {true, false}) {
        std::printf("position cap: %s, %s\n", row.name, is_long ? "long" : "short");
        RiskBoundaryStrat s(is_long, "24x7", "UTC", false);
        source::StrategyOverrides settings;
        settings.pyramiding = 2;
        settings.default_qty_type = static_cast<int>(QtyType::FIXED);
        settings.default_qty_value = 5.0;
        s.set_strategy_override(settings);
        s.set_pine_risk_max_position_size(3.0);
        const bool use_default = row.order == Order::Default;
        const bool reverse = row.order == Order::Reversal;
        s.entries = {{0, -1, "first", use_default ? kNaN : 2.0}};
        if (reverse) s.entries.push_back({row.add_bar, -1, "reverse", 5.0, -1, true});
        else if (row.add_bar >= 0) s.entries.push_back({row.add_bar, -1, "add", 2.0});
        s.observe_at = row.add_bar == 1 ? 1 : 0;
        s.run(bars, 3, "60", "60");

        if (!compare_risk_trade_count(s, reverse ? 1 : 0)) continue;
        const double sign = is_long ? 1.0 : -1.0;
        CHECK(near(s.position_after_attempt, row.add_bar == 1 ? sign * 2.0 : 0.0));
        if (reverse) {
            const Trade closed = s.row(0);
            CHECK(closed.entry_id == "first");
            CHECK(closed.is_long == is_long);
            CHECK(near(closed.qty, 2.0));
            CHECK(closed.exit_time == bars[2].timestamp);
        }
        const bool add = row.add_bar >= 0 && !reverse;
        const double first_units = reverse ? -3.0 : (use_default ? 3.0 : 2.0);
        CHECK(near(s.position(), sign * (add ? 3.0 : first_units)));
        const auto lots = s.native_open_lots(kNaN);
        const std::size_t expected = add ? 2 : 1;
        CHECK(lots.size() == expected);
        if (lots.size() != expected) {
            std::printf("NOT COMPARED: expected %zu open lots, got %zu\n", expected, lots.size());
            continue;
        }
        CHECK(lots[0].entry_label == (reverse ? "reverse" : "first"));
        CHECK(lots[0].entry_time_ms == bars[reverse ? 2 : 1].timestamp);
        CHECK(near(lots[0].signed_units, sign * first_units));
        if (add) {
            CHECK(lots[1].entry_label == "add");
            CHECK(lots[1].entry_time_ms == bars[row.add_bar + 1].timestamp);
            CHECK(near(lots[1].signed_units, sign));
        }
    }
}

// A losing day ending in a win blocks later entries: measured on TradingView with owned scripts (2026-12-05)
void test_losing_day_ending_in_a_win_blocks_later_entries() {
    for (bool is_long : {true, false}) {
        std::printf("losing day ending in a win: %s\n", is_long ? "long" : "short");
        const Bar bars[] = {
            flat_risk_bar(8, 100.0), flat_risk_bar(9, is_long ? 90.0 : 110.0),
            flat_risk_bar(10, 100.0), flat_risk_bar(11, is_long ? 104.0 : 96.0),
            flat_risk_bar(32, 100.0), flat_risk_bar(33, 100.0),
            flat_risk_bar(56, 100.0), flat_risk_bar(57, 100.0),
        };
        RiskBoundaryStrat s(is_long, "24x7", "UTC", true, 0.0, "UTC");
        s.set_pine_risk_max_cons_loss_days(1);
        s.entries = {{0, 1, "loss"}, {2, 3, "win"}, {4, 5, "day_two"}, {6, 7, "day_three"}};
        s.observe_at = 5;
        s.run(bars, 8, "60", "60");

        if (!compare_risk_trade_count(s, 2)) continue;
        const Trade loss = s.row(0), win = s.row(1);
        CHECK(loss.entry_id == "loss" && loss.is_long == is_long);
        CHECK(win.entry_id == "win" && win.is_long == is_long);
        CHECK(loss.exit_time == bars[1].timestamp && loss.pnl < 0.0);
        CHECK(win.exit_time == bars[3].timestamp && win.pnl > 0.0);
        CHECK(loss.pnl + win.pnl < 0.0);
        CHECK(near(s.position_after_attempt, 0.0));
        CHECK(near(s.position(), 0.0));
    }
}

void test_intraday_loss_first_breached_extreme() {
    struct Case { const char* name; bool percent; bool adverse_first; };
    const Case cases[] = {
        // Cash, favourable extreme first: measured on TradingView with owned scripts (2026-12-03)
        {"cash favourable first", false, false},
        // Cash, adverse extreme first: measured on TradingView with owned scripts (2026-12-03)
        {"cash adverse first", false, true},
        // Percent, favourable extreme first: measured on TradingView with owned scripts (2026-12-03)
        {"percent favourable first", true, false},
        // Percent, adverse extreme first: measured on TradingView with owned scripts (2026-12-03)
        {"percent adverse first", true, true},
    };
    for (const auto& row : cases) for (bool is_long : {true, false}) {
        std::printf("intraday loss: %s, %s\n", row.name, is_long ? "long" : "short");
        const double sign = is_long ? 1.0 : -1.0;
        const double adverse = 100.0 - sign * 10.0;
        const double favourable = 100.0 + sign * (row.adverse_first ? 12.0 : 2.0);
        const Bar bars[] = {
            flat_risk_bar(0, 100.0),
            bar(kT0_UTC + kHour_ms, 100.0, 101.0, 99.0, 100.0),
            bar(kT0_UTC + 2 * kHour_ms, 100.0, is_long ? favourable : adverse,
                is_long ? adverse : favourable, 100.0),
            flat_risk_bar(3, 100.0),
            flat_risk_bar(4, 100.0),
        };
        RiskBoundaryStrat s(is_long, "24x7", "UTC", true, 0.0, "UTC");
        source::StrategyOverrides settings;
        settings.initial_capital = 1000.0;
        s.set_strategy_override(settings);
        s.set_pine_risk_max_intraday_loss(row.percent ? 0.5 : 5.0, row.percent);
        s.entries = {{0, -1, "held"}, {3, -1, "later"}};
        s.observe_at = 1;
        s.run(bars, 5, "60", "60");

        if (!compare_risk_trade_count(s, 1)) continue;
        CHECK(near(s.position_after_attempt, sign));
        const Trade trade = s.row(0);
        CHECK(trade.entry_id == "held");
        CHECK(trade.is_long == is_long);
        CHECK(trade.close_cause == execution::CloseCause::RiskLimit);
        CHECK(trade.exit_time == bars[2].timestamp);
        CHECK(near(trade.exit_price, adverse));
        CHECK(near(s.position(), 0.0));
    }
}

void test_intraday_loss_block_expires_across_years() {
    // Both dates are May 10 on each exchange clock, with no bars between them.
    constexpr int later = 40 * 24 + 12;
    constexpr int first = later - 365 * 24;
    for (const char* timezone : {"UTC", "Etc/GMT+4"}) {
        for (bool is_long : {true, false}) {
            std::printf("intraday loss expiry: %s, %s\n", timezone, is_long ? "long" : "short");
            const Bar bars[] = {
                flat_risk_bar(first, 100.0),
                flat_risk_bar(first + 1, is_long ? 90.0 : 110.0),
                flat_risk_bar(first + 2, 100.0),
                flat_risk_bar(first + 3, 100.0),
                flat_risk_bar(later, 100.0),
                flat_risk_bar(later + 1, is_long ? 102.0 : 98.0),
            };
            RiskBoundaryStrat s(is_long, "24x7", "UTC", true, 0.0, timezone);
            s.set_pine_risk_max_intraday_loss(5.0, false);
            s.entries = {{0, -1, "first"}, {2, 3, "blocked"}, {4, 5, "next_year"}};
            s.observe_at = 3;
            s.run(bars, 6, "60", "60");

            if (!compare_risk_trade_count(s, 2)) continue;
            CHECK(near(s.position_after_attempt, 0.0));
            CHECK(s.row(0).entry_id == "first");
            CHECK(s.row(0).is_long == is_long);
            CHECK(s.row(0).exit_time == bars[1].timestamp);
            CHECK(s.row(0).exit_comment == "Close Position (Max intraday Loss)");
            CHECK(s.row(1).entry_id == "next_year");
            CHECK(s.row(1).is_long == is_long);
            CHECK(s.row(1).entry_time == bars[4].timestamp);
            CHECK(s.row(1).exit_time == bars[5].timestamp);
            CHECK(near(s.position(), 0.0));
        }
    }
}

template <bool IsLong, int Sign>
void check_nonfinite_loss_day() {
    class Strategy final : public RiskHost {
    public:
        Strategy() {
            initial_capital_ = 1000.0;
            commission_value_ = 0.0;
            process_orders_on_close_ = true;
            set_syminfo_session("24x7");
            set_syminfo_timezone("UTC");
            set_margin_call_enabled(false);
            set_pine_risk_max_cons_loss_days(2);
            fixture_retain_all_events();
        }

        void on_source_bar(const Bar& current) override {
            const int index = pine_bar_index();
            if (index == 0) strategy_entry("first", IsLong, kNaN, kNaN, 1.0);
            if (index == 1) strategy_close("first");
            if (index == 2) observe_nonfinite_result(current);
            if (index == 3) strategy_entry("third", IsLong, kNaN, kNaN, 1.0);
            if (index == 4) strategy_close("third");
            if (index == 5) strategy_entry("fourth", IsLong, kNaN, kNaN, 1.0);
            if (index == 6) strategy_close("fourth");
        }

    private:
        void observe_nonfinite_result(const Bar& current) {
            const int count = trade_count();
            CHECK(count == 1);
            if (count != 1) {
                std::printf("NOT COMPARED: expected one settled loss, got %d trades\n", count);
                return;
            }
            for (const auto& record : native_events(0)) {
                if (!record.command) continue;
                const auto* applied = std::get_if<native_order::ExecutionAppliedEvent>(
                    &*record.command);
                if (!applied || applied->closed_trade_count != 1) continue;

                // Present a non-finite result only to the daily observer.
                // Restore the finite row before the next script calculation.
                auto observation = *applied;
                observation.ordinal = applied->ordinal + 1;
                observation.closed_units = 0.0;
                observation.terminal = false;
                NativeDecisionContext context{};
                context.script_bar_open_ms = current.timestamp;
                context.sub_bar_open_ms = current.timestamp;
                context.coordinate.interval_index = pine_bar_index();
                context.coordinate.path_phase = NativePathPhase::Close;

                const Trade original = trades_.back();
                Trade trade = original;
                trade.pnl = Sign == 0 ? kNaN : Sign * std::numeric_limits<double>::infinity();
                trades_.replace(applied->first_trade_index, trade);
                adapter_.on_applied(observation, context);
                trades_.replace(applied->first_trade_index, original);
                return;
            }
            CHECK(false);
            std::printf("NOT COMPARED: expected 1 observed close, got 0\n");
        }
    };

    std::printf("non-finite loss day: %s, %s\n", IsLong ? "long" : "short",
                Sign < 0 ? "-inf" : (Sign > 0 ? "+inf" : "NaN"));
    const double adverse = IsLong ? 90.0 : 110.0;
    const Bar bars[] = {
        flat_risk_bar(0, 100.0),
        flat_risk_bar(1, adverse),
        flat_risk_bar(24, 100.0),
        flat_risk_bar(48, 100.0),
        flat_risk_bar(49, adverse),
        flat_risk_bar(72, 100.0),
        flat_risk_bar(73, adverse),
    };
    Strategy s;
    s.run(bars, 7, "60", "60");

    if (!compare_risk_trade_count(s, 2)) return;
    CHECK(s.row(0).entry_id == "first");
    CHECK(s.row(0).is_long == IsLong);
    CHECK(near(s.row(0).pnl, -10.0));
    CHECK(s.row(1).entry_id == "third");
    CHECK(s.row(1).is_long == IsLong);
    CHECK(near(s.row(1).pnl, -10.0));
    CHECK(near(s.position(), 0.0));
}

void test_nonfinite_result_preserves_loss_streak() {
    check_nonfinite_loss_day<true, -1>();
    check_nonfinite_loss_day<false, -1>();
    check_nonfinite_loss_day<true, 0>();
    check_nonfinite_loss_day<false, 0>();
    check_nonfinite_loss_day<true, 1>();
    check_nonfinite_loss_day<false, 1>();
}

void test_loss_streak_resets_in_empty_regular_sessions() {
    for (bool is_long : {true, false}) {
        std::printf("empty regular sessions: %s\n", is_long ? "long" : "short");
        const double adverse = is_long ? 90.0 : 110.0;
        const Bar bars[] = {
            flat_risk_bar(9, 100.0),
            flat_risk_bar(10, adverse),
            flat_risk_bar(33, 100.0),
            flat_risk_bar(57, 100.0),
            flat_risk_bar(81, 100.0),
            flat_risk_bar(82, adverse),
            flat_risk_bar(105, 100.0),
            flat_risk_bar(106, adverse),
        };
        RiskBoundaryStrat s(is_long, "0900-1600", "UTC", true, 0.0, "UTC");
        s.set_pine_risk_max_cons_loss_days(2);
        s.entries = {{0, 1, "first"}, {4, 5, "after_empty"}, {6, 7, "next"}};
        s.run(bars, 8, "60", "60");

        if (!compare_risk_trade_count(s, 3)) continue;
        const char* const ids[] = {"first", "after_empty", "next"};
        const int closes[] = {1, 5, 7};
        for (int i = 0; i < 3; ++i) {
            const Trade trade = s.row(i);
            CHECK(trade.entry_id == ids[i]);
            CHECK(trade.is_long == is_long);
            CHECK(near(trade.pnl, -10.0));
            CHECK(trade.exit_time == bars[closes[i]].timestamp);
        }
        CHECK(near(s.position(), 0.0));
    }
}

void test_intraday_loss_block_in_timed_session_with_next_open_orders() {
    for (bool is_long : {true, false}) {
        std::printf("timed session loss block at next open: %s\n", is_long ? "long" : "short");
        const double adverse = is_long ? 90.0 : 110.0;
        const Bar bars[] = {
            flat_risk_bar(21, 100.0),
            flat_risk_bar(22, 100.0),
            flat_risk_bar(23, adverse),
            flat_risk_bar(25, 100.0),
            flat_risk_bar(26, 100.0),
            flat_risk_bar(27, 100.0),
            flat_risk_bar(46, 100.0),
            flat_risk_bar(47, 100.0),
            flat_risk_bar(48, is_long ? 102.0 : 98.0),
        };
        RiskBoundaryStrat s(is_long, "1700-1700", "UTC", false);
        s.set_pine_risk_max_intraday_loss(5.0, false);
        s.entries = {{0, -1, "first"}, {3, 4, "blocked"}, {6, 7, "next"}};
        s.observe_at = 4;
        s.run(bars, 9, "60", "60");

        if (!compare_risk_trade_count(s, 2)) continue;
        CHECK(near(s.position_after_attempt, 0.0));
        CHECK(s.row(0).entry_id == "first");
        CHECK(s.row(0).is_long == is_long);
        CHECK(s.row(0).entry_time == bars[1].timestamp);
        CHECK(s.row(0).exit_time == bars[2].timestamp);
        CHECK(s.row(0).exit_comment == "Close Position (Max intraday Loss)");
        CHECK(s.row(1).entry_id == "next");
        CHECK(s.row(1).is_long == is_long);
        CHECK(s.row(1).entry_time == bars[7].timestamp);
        CHECK(s.row(1).exit_time == bars[8].timestamp);
        CHECK(near(s.position(), 0.0));
    }
}

constexpr double kRiskCloseTick = 0.01;

double intraday_loss_exit_price(bool is_long, double extreme) {
    constexpr double entry = 100.0;
    const Bar bars[] = {
        bar(kStart, entry, entry, entry, entry),
        bar(kStart + 60'000, entry, is_long ? entry : extreme,
            is_long ? extreme : entry, entry),
    };
    RiskBoundaryStrat strategy(is_long, "24x7", "UTC", true, 0.0, "UTC");
    strategy.set_syminfo_mintick(kRiskCloseTick);
    strategy.set_pine_risk_max_intraday_loss(5.0, false);
    strategy.entries = {{0, -1, "target"}};
    strategy.run(bars, 2);

    if (!compare_risk_trade_count(strategy, 1)) return kNaN;
    const Trade trade = strategy.row(0);
    if (trade.close_cause != execution::CloseCause::RiskLimit || trade.exit_time != bars[1].timestamp) {
        std::printf("NOT COMPARED: expected cause %d at %lld, got %d at %lld\n",
                    static_cast<int>(execution::CloseCause::RiskLimit),
                    static_cast<long long>(bars[1].timestamp),
                    static_cast<int>(trade.close_cause), static_cast<long long>(trade.exit_time));
        return kNaN;
    }
    return trade.exit_price;
}

// T1: measured on TradingView with owned scripts (2026-12-03), issue #1238.
void test_intraday_loss_short_high_rounds_down() {
    constexpr double lower_tick = 106.0;
    const double high = lower_tick + 0.3 * kRiskCloseTick;
    CHECK(intraday_loss_exit_price(false, high) == lower_tick);
}

// T2: measured on TradingView with owned scripts (2026-12-03), issue #1238.
void test_intraday_loss_short_high_rounds_up() {
    constexpr double lower_tick = 106.0;
    const double high = lower_tick + 0.7 * kRiskCloseTick;
    CHECK(intraday_loss_exit_price(false, high) == lower_tick + kRiskCloseTick);
}

// T3: measured on TradingView with owned scripts (2026-12-03), issue #1238.
void test_intraday_loss_short_keeps_on_grid_high() {
    const double high = 10'607 * kRiskCloseTick;
    CHECK(intraday_loss_exit_price(false, high) == high);
}

// T4: the long side follows the same rule; this off-grid case is not compared
// with TradingView.
void test_intraday_loss_long_low_rounds_up() {
    constexpr double upper_tick = 94.0;
    const double low = upper_tick - 0.3 * kRiskCloseTick;
    CHECK(intraday_loss_exit_price(true, low) == upper_tick);
}

}  // namespace

int main() {
    test_direction_locks_are_source_command_gates();
    test_drawdown_tests_at_closing_fills_and_blocks_later_entries();
    test_intraday_loss_closes_at_path_extreme_and_rolls_over();
    test_consecutive_loss_latch_counts_one_row_per_chart_day();
    test_intraday_loss_short_close_bar();
    test_intraday_loss_resting_close_cancels_at_flat();
    test_intraday_loss_flat_entry_bar_closes_next_open();
    test_intraday_filled_orders_cap_close_bar_and_block();
    test_intraday_filled_orders_cap_counts_close_all_at_open();
    test_pine_max_cons_loss_days_counts_at_day_end();
    test_pine_max_cons_loss_days_positive_net_day_admits_day3();
    test_pine_max_cons_loss_days_negative_net_day_refuses_day3();
    test_pine_max_cons_loss_days_empty_sessions_reset_streak();
    test_pine_max_cons_loss_days_missing_days_keep_streak();
    test_intraday_loss_block_follows_timed_session();
    test_intraday_loss_block_follows_session_across_exchange_midnight();
    test_intraday_loss_capped_entry_follows_timed_session();
    test_pine_max_cons_loss_days_counts_adjacent_timed_sessions();
    test_pine_max_cons_loss_days_counts_each_session_leg();
    test_cons_loss_default();
    test_cons_loss_explicit_day_and_unknown();
    test_intraday_loss_capped_entry_follows_utc_day_for_continuous_session();
    test_continuous_risk_day_rolls_at_new_york_midnight();
    test_intraday_loss_capped_entry_on_close_follows_timed_session();
    test_pine_max_position_size_cuts_to_room_left();
    test_pine_max_position_size_no_room_left_refused();
    test_pine_max_position_size_nonbinding_same_bar_pair();
    test_position_cap_at_fill();
    test_losing_day_ending_in_a_win_blocks_later_entries();
    test_intraday_loss_first_breached_extreme();
    test_intraday_loss_block_expires_across_years();
    test_nonfinite_result_preserves_loss_streak();
    test_loss_streak_resets_in_empty_regular_sessions();
    test_intraday_loss_block_in_timed_session_with_next_open_orders();
    test_intraday_loss_short_high_rounds_down();
    test_intraday_loss_short_high_rounds_up();
    test_intraday_loss_short_keeps_on_grid_high();
    test_intraday_loss_long_low_rounds_up();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
