/*
 * test_affordability_fx.cpp — account-currency FX on the broker affordability
 * gate.
 *
 * The market-entry affordability gate admits an order only when
 *   required_margin = qty * close * pointvalue * fx * (margin_pct/100) <= equity.
 * When a script declares currency=currency.XXX differing from the symbol's
 * quote currency (e.g. currency.INR on a USDT-quoted perp), TradingView keeps
 * equity in the account currency but converts the quote-currency notional via
 * the account-currency FX rate before this comparison. The engine exposes that
 * rate through the syminfo-metadata channel ("account_currency_fx"); it
 * defaults to 1.0 (no-op) so the validation corpus is byte-identical.
 *
 * This pins:
 *   A. FX 1.0 (default): a qty-1 long whose notional (600) fits inside equity
 *      (1000) is ACCEPTED -> 1 closed trade.
 *   B. FX 2.0: the same notional scales to 1200 > 1000 and the entry is
 *      REJECTED -> 0 trades. Proves the FX factor reaches required_margin.
 *   C. A non-positive / non-finite FX resets to the 1.0 default (accepted).
 */

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"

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

static constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

static Bar mk_bar(int64_t ts, double c) {
    Bar b;
    b.open = c; b.high = c; b.low = c; b.close = c; b.volume = 1.0; b.timestamp = ts;
    return b;
}

namespace {

// Enters one fixed-size long market order on bar 0 (fills at the bar close
// because process_orders_on_close is on), then closes it on bar 1. Whether the
// entry survives the affordability gate is observable as trade_count() == 1 (or
// 0 if rejected).
class FxProbe : public pineforge::source::PineStrategyHost {
public:
    explicit FxProbe(double fx_or_nan, double commission_percent = 0.0) {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = commission_percent;
        margin_long_ = 100.0;             // 1x -> required_margin == notional
        process_orders_on_close_ = true;  // market entry fills at bar close
        if (!std::isnan(fx_or_nan))
            set_syminfo_metadata("account_currency_fx", fx_or_nan);
    }
    void on_source_bar(const Bar& /*bar*/) override {
        if (bar_index_ == 0)
            strategy_entry("L", true, kNaN, kNaN, 1.0);  // qty=1 market long
        else if (bar_index_ == 1)
            strategy_close("L");
    }
    int trades() const { return trade_count(); }
    double first_pnl() const { return trades() ? get_trade(0).pnl : kNaN; }
    Trade trade(int index) const { return get_trade(index); }
};

// An order for the whole equity in an account of another currency, at a price
// that never moves. TradingView asks for its money in the account's currency
// and holds the rate the other way round: r(r(equity / margin) / units) has to
// reach price / (1 / rate), r cutting to ten digits (recorded; the numbers here
// are our own). At a billion the tenth digit is a whole unit of money.
class WholeEquityProbe : public pineforge::source::PineStrategyHost {
public:
    WholeEquityProbe(double rate, bool is_long) : is_long_(is_long) {
        initial_capital_ = 1e9;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        commission_value_ = 0.0;
        margin_long_ = 100.0;
        margin_short_ = 100.0;
        qty_step_ = 0.0001;
        process_orders_on_close_ = false;
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("account_currency_fx", rate);
    }
    void on_source_bar(const Bar& /*bar*/) override {
        if (bar_index_ == 0) strategy_entry("W", is_long_);
    }
    int trades() const { return trade_count(); }
    double held() const {
        return position_side_ == PositionSide::FLAT ? 0.0 : position_qty_;
    }

private:
    bool is_long_;
};

// A default 100%-of-equity order is placed under FX=1.0 and fills on the
// next bar after FX rolls to 1.001. TV admits the frozen signal snapshot, then
// revalues the live fill and emits a broker margin trim at the new rate.
class FrozenFxRolloverProbe : public pineforge::source::PineStrategyHost {
public:
    FrozenFxRolloverProbe() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.04;
        margin_long_ = 100.0;
        qty_step_ = 0.0001;
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar& /*bar*/) override {
        if (bar_index_ == 0) strategy_entry("L", true);
    }
    int trades() const { return trade_count(); }
    double open_qty() const {
        return position_side_ == PositionSide::LONG ? position_qty_ : 0.0;
    }
    Trade trade(int i) const { return get_trade(i); }
};

// A live 1x long crosses a timestamped FX epoch on bar 2.  The broker must
// consume that epoch and emit any required trim at bar OPEN, before on_bar can
// observe the position or place another order.
class CarriedFxRolloverOrderingProbe : public pineforge::source::PineStrategyHost {
public:
    CarriedFxRolloverOrderingProbe() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 100.0;
        commission_value_ = 0.0;
        margin_long_ = 100.0;
        qty_step_ = 0.0001;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar& /*bar*/) override {
        ++on_bar_calls_;
        if (bar_index_ == 0) {
            strategy_entry("L", true, kNaN, kNaN, 100.0);
        } else if (bar_index_ == 2) {
            observed_qty_ = position_side_ == PositionSide::LONG
                ? position_qty_ : 0.0;
            observed_trades_ = trade_count();
        }
    }
    void enable_coof() { calc_on_order_fills_ = true; }
    int on_bar_calls() const { return on_bar_calls_; }
    int observed_trades() const { return observed_trades_; }
    double observed_qty() const { return observed_qty_; }
    double open_qty() const {
        return position_side_ == PositionSide::LONG ? position_qty_ : 0.0;
    }
    int trades() const { return trade_count(); }
    Trade trade(int i) const { return get_trade(i); }

private:
    int on_bar_calls_ = 0;
    int observed_trades_ = -1;
    double observed_qty_ = kNaN;
};

// A one-unit carried position under either margin (cells G6). Until R5 lane
// F7 a leveraged carried shape failed closed before on_bar; it now takes the
// broker-open checkpoint like the 1x cells (the F7 rows below).
class UnsupportedCarriedFxRolloverProbe : public pineforge::source::PineStrategyHost {
public:
    UnsupportedCarriedFxRolloverProbe(bool is_long, double margin_pct)
        : is_long_(is_long) {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        margin_long_ = is_long ? margin_pct : 100.0;
        margin_short_ = is_long ? 100.0 : margin_pct;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar& /*bar*/) override {
        ++on_bar_calls_;
        if (bar_index_ == 0) {
            strategy_entry(is_long_ ? "L" : "S", is_long_,
                           kNaN, kNaN, 1.0);
        }
    }
    int on_bar_calls() const { return on_bar_calls_; }

private:
    bool is_long_;
    int on_bar_calls_ = 0;
};

// R5 lane F7 (M9): a carried position of any positive margin crossing a
// timestamped FX step. `margin` is the position side's own ratio, the other
// side is given `other_margin`; bars are chosen per case.
class CarriedRollProbe : public pineforge::source::PineStrategyHost {
public:
    CarriedRollProbe(bool is_long, double margin, double other_margin, double capital,
                     double qty, double qty_step)
        : is_long_(is_long), qty_(qty) {
        initial_capital_ = capital;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = qty;
        commission_value_ = 0.0;
        margin_long_ = is_long ? margin : other_margin;
        margin_short_ = is_long ? other_margin : margin;
        qty_step_ = qty_step;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar& /*bar*/) override {
        ++on_bar_calls_;
        if (bar_index_ == 0) strategy_entry(is_long_ ? "L" : "S", is_long_, kNaN, kNaN, qty_);
        if (bar_index_ == 2) {
            trades_at_step_script_ = trade_count();
            position_at_step_script_ = signed_position_size();
        }
    }
    int on_bar_calls() const { return on_bar_calls_; }
    int trades_at_step_script() const { return trades_at_step_script_; }
    double position_at_step_script() const { return position_at_step_script_; }
    double position() const { return signed_position_size(); }
    int trades() const { return trade_count(); }
    Trade trade(int i) const { return get_trade(i); }

private:
    bool is_long_;
    double qty_;
    int on_bar_calls_ = 0;
    int trades_at_step_script_ = -1;
    double position_at_step_script_ = kNaN;
};

// Cell A1 dual of CarriedFxRolloverOrderingProbe: carried 1x short under a
// timestamped FX epoch change.  Mirrors long sizing (qty=100, capital=10000).
class CarriedShortFxRolloverProbe : public pineforge::source::PineStrategyHost {
public:
    CarriedShortFxRolloverProbe() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 100.0;
        commission_value_ = 0.0;
        margin_long_ = 100.0;
        margin_short_ = 100.0;
        qty_step_ = 0.0001;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar& /*bar*/) override {
        ++on_bar_calls_;
        if (bar_index_ == 0) {
            strategy_entry("S", /*is_long=*/false, kNaN, kNaN, 100.0);
        } else if (bar_index_ == 2) {
            observed_qty_ = position_side_ == PositionSide::SHORT
                ? position_qty_ : 0.0;
            observed_trades_ = trade_count();
            observed_side_short_ = position_side_ == PositionSide::SHORT;
        }
    }
    int on_bar_calls() const { return on_bar_calls_; }
    int observed_trades() const { return observed_trades_; }
    double observed_qty() const { return observed_qty_; }
    bool observed_side_short() const { return observed_side_short_; }
    int trades() const { return trade_count(); }
    double open_qty() const {
        return position_side_ == PositionSide::SHORT ? position_qty_ : 0.0;
    }
    Trade trade(int i) const { return get_trade(i); }

private:
    int on_bar_calls_ = 0;
    int observed_trades_ = -1;
    double observed_qty_ = kNaN;
    bool observed_side_short_ = false;
};

// A pending entry is born before an FX epoch, then fills after the broker has
// crossed that epoch while still flat.  The flat crossing must consume the
// rollover permanently: the bar after the fill must not replay the old
// epoch against the newly opened position.
class FlatEpochConsumptionProbe : public pineforge::source::PineStrategyHost {
public:
    FlatEpochConsumptionProbe() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        margin_long_ = 100.0;
        qty_step_ = 0.1;
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar& /*bar*/) override {
        if (bar_index_ == 0) {
            // Signal under FX=1.0; the frozen admission tuple lets this fill at
            // the next open after FX=1.001 becomes effective.
            strategy_entry("L", true);
        } else if (bar_index_ == 1) {
            qty_after_fill_ = position_side_ == PositionSide::LONG
                ? position_qty_ : 0.0;
            trades_after_fill_ = trade_count();
        } else if (bar_index_ == 2) {
            observed_qty_ = position_side_ == PositionSide::LONG
                ? position_qty_ : 0.0;
            observed_trades_ = trade_count();
        }
    }
    double qty_after_fill() const { return qty_after_fill_; }
    int trades_after_fill() const { return trades_after_fill_; }
    double observed_qty() const { return observed_qty_; }
    int observed_trades() const { return observed_trades_; }

private:
    double qty_after_fill_ = kNaN;
    int trades_after_fill_ = -1;
    double observed_qty_ = kNaN;
    int observed_trades_ = -1;
};

// Entry fees are paid in account currency at the entry fill. A later FX epoch
// changes open gross PnL and exit-time trade reporting, but must not reprice the
// already-paid fee exposed by strategy.opentrades.* while the slice is live.
class EntryFeeAccessorLifecycleProbe : public pineforge::source::PineStrategyHost {
public:
    EntryFeeAccessorLifecycleProbe(CommissionType type, double value,
                                   double qty)
        : qty_(qty) {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::FIXED;
        commission_type_ = type;
        commission_value_ = value;
        margin_long_ = 0.0;  // isolate accounting from broker liquidation
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar& /*bar*/) override {
        if (bar_index_ == 0) {
            strategy_entry("L", true, kNaN, kNaN, qty_);
        } else if (bar_index_ == 1) {
            observed_open_commission_ = open_trade_commission(0);
            observed_open_profit_ = open_trade_profit(0);
            strategy_close("L");
        }
    }
    double observed_open_commission() const {
        return observed_open_commission_;
    }
    double observed_open_profit() const { return observed_open_profit_; }
    int trades() const { return trade_count(); }
    Trade trade(int i) const { return get_trade(i); }

private:
    double qty_;
    double observed_open_commission_ = kNaN;
    double observed_open_profit_ = kNaN;
};

// Exercises lifecycle transitions that retain or replace PyramidEntry slices:
// a rate-1 entry, a rate-2 pyramid add, a FIFO partial exit, then a reversal.
class PyramidEntryFeeLifecycleProbe : public pineforge::source::PineStrategyHost {
public:
    PyramidEntryFeeLifecycleProbe() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::FIXED;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 10.0;
        margin_long_ = 0.0;
        margin_short_ = 0.0;
        process_orders_on_close_ = true;
        pyramiding_ = 3;
    }
    void on_source_bar(const Bar& /*bar*/) override {
        if (bar_index_ == 0) {
            strategy_entry("L1", true, kNaN, kNaN, 2.0);
        } else if (bar_index_ == 1) {
            strategy_entry("L2", true, kNaN, kNaN, 1.0);
        } else if (bar_index_ == 2) {
            before_partial_first_ = open_trade_commission(0);
            before_partial_second_ = open_trade_commission(1);
            strategy_close("L1", "partial", /*qty=*/1.0,
                           /*qty_percent=*/kNaN, /*immediately=*/true);
            // The immediate close trades after this calculation returns.
            CHECK(trade_count() == 0);
        } else if (bar_index_ == 3) {
            CHECK(closed_trade_exit_time(0) == 3000);
            after_partial_first_ = open_trade_commission(0);
            after_partial_second_ = open_trade_commission(1);
            partial_trade_commission_ = closed_trade_commission(0);
            strategy_entry("S", false, kNaN, kNaN, 1.0);
        } else if (bar_index_ == 4) {
            reversal_commission_ = open_trade_commission(0);
            reversal_is_short_ = position_side_ == PositionSide::SHORT;
        }
    }

    double before_partial_first() const { return before_partial_first_; }
    double before_partial_second() const { return before_partial_second_; }
    double after_partial_first() const { return after_partial_first_; }
    double after_partial_second() const { return after_partial_second_; }
    double partial_trade_commission() const {
        return partial_trade_commission_;
    }
    double reversal_commission() const { return reversal_commission_; }
    bool reversal_is_short() const { return reversal_is_short_; }

private:
    double before_partial_first_ = kNaN;
    double before_partial_second_ = kNaN;
    double after_partial_first_ = kNaN;
    double after_partial_second_ = kNaN;
    double partial_trade_commission_ = kNaN;
    double reversal_commission_ = kNaN;
    bool reversal_is_short_ = false;
};

// With a 2x FX rollover, repricing the old 10% entry fee would manufacture a
// broker-open deficit and an 0.08-contract margin row. The paid rate-1 fee
// leaves the carried 2.75-contract position affordable.
class CarriedEntryFeeSnapshotProbe : public pineforge::source::PineStrategyHost {
public:
    CarriedEntryFeeSnapshotProbe() {
        initial_capital_ = 600.0;
        default_qty_type_ = QtyType::FIXED;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 10.0;
        margin_long_ = 100.0;
        qty_step_ = 0.01;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar& /*bar*/) override {
        if (bar_index_ == 0) {
            strategy_entry("L", true, kNaN, kNaN, 2.75);
        } else if (bar_index_ == 1) {
            observed_trades_ = trade_count();
            observed_qty_ = position_qty_;
        }
    }
    int observed_trades() const { return observed_trades_; }
    double observed_qty() const { return observed_qty_; }

private:
    int observed_trades_ = -1;
    double observed_qty_ = kNaN;
};

// Post-fill affordability must sum each live slice's paid fee: rate-1 L1 costs
// 20 and rate-2 L2 costs 10. Repricing both at rate 2 would use 50 instead of
// 30 and manufacture a margin trim from an otherwise affordable position.
class PostFillEntryFeeSnapshotProbe : public pineforge::source::PineStrategyHost {
public:
    PostFillEntryFeeSnapshotProbe() {
        initial_capital_ = 540.0;
        default_qty_type_ = QtyType::FIXED;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 10.0;
        margin_long_ = 100.0;
        qty_step_ = 0.01;
        process_orders_on_close_ = true;
        pyramiding_ = 2;
    }
    void on_source_bar(const Bar& /*bar*/) override {
        if (bar_index_ == 0) {
            strategy_entry("L1", true, kNaN, kNaN, 2.0);
        } else if (bar_index_ == 1) {
            strategy_entry("L2", true, kNaN, kNaN, 0.5);
        } else if (bar_index_ == 2) {
            observed_trades_ = trade_count();
            observed_qty_ = position_qty_;
        }
    }
    int observed_trades() const { return observed_trades_; }
    double observed_qty() const { return observed_qty_; }

private:
    int observed_trades_ = -1;
    double observed_qty_ = kNaN;
};

void run_case(double fx, int expected_trades, const char* label) {
    std::vector<Bar> bars = {
        mk_bar(1000, 600.0),  // 0: long fills @600, notional = 1*600 = 600
        mk_bar(2000, 600.0),  // 1: close
    };
    FxProbe eng(fx);
    eng.run(bars.data(), (int)bars.size());
    CHECK(eng.trades() == expected_trades);
    std::printf("  %s: fx=%.2f trades=%d (expected %d)\n", label, fx,
                eng.trades(), expected_trades);
}

}  // namespace

int main() {
    std::printf("--- affordability_fx ---\n");
    // A. Default FX (1.0): notional 600 <= equity 1000 -> accepted.
    run_case(1.0, 1, "fx=1 accepts");
    // Same as default when no metadata is injected at all.
    {
        std::vector<Bar> bars = {mk_bar(1000, 600.0), mk_bar(2000, 600.0)};
        FxProbe eng(kNaN);
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.trades() == 1);
        std::printf("  no-fx (default 1.0): trades=%d (expected 1)\n", eng.trades());
    }
    // B. FX 2.0: required_margin = 600*2 = 1200 > 1000 -> rejected.
    run_case(2.0, 0, "fx=2 rejects");
    // C. Non-positive FX resets to 1.0 default -> accepted.
    run_case(-5.0, 1, "fx<=0 resets to 1.0");

    // D. A timestamped rate is selected as-of each broker event. The entry at
    // t=1000 uses the scalar fallback 1.0, while the close at t=2000 uses the
    // rate 2.0 that became effective at t=1500, doubling quote-currency PnL.
    {
        // Keep the carried position affordable after the rollover so this
        // case isolates PnL conversion rather than the broker-open margin path
        // pinned separately below.
        std::vector<Bar> bars = {mk_bar(1000, 400.0), mk_bar(2000, 450.0)};
        const int64_t timestamps[] = {1500};
        const double rates[] = {2.0};
        FxProbe eng(1.0);
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 1));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.trades() == 1);
        CHECK(std::abs(eng.first_pnl() - 100.0) < 1e-12);

        // Configuration survives a reused handle and the as-of lookup does not
        // leak an end-of-run cursor into the next run.
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.trades() == 1);
        CHECK(std::abs(eng.first_pnl() - 100.0) < 1e-12);

        // Invalid replacement is atomic: the installed valid curve remains.
        const int64_t unsorted[] = {1500, 1400};
        const double valid_rates[] = {2.0, 3.0};
        CHECK(!eng.set_account_currency_fx_series(unsorted, valid_rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(std::abs(eng.first_pnl() - 100.0) < 1e-12);

        // n=0 clears the provider and restores scalar fallback behavior.
        CHECK(eng.set_account_currency_fx_series(nullptr, nullptr, 0));
        eng.run(bars.data(), (int)bars.size());
        CHECK(std::abs(eng.first_pnl() - 50.0) < 1e-12);
    }

    // E. A series point effective on the entry bar participates in the same
    // affordability gate as a scalar FX value.
    {
        std::vector<Bar> bars = {mk_bar(1000, 600.0), mk_bar(2000, 600.0)};
        const int64_t timestamps[] = {1000};
        const double rates[] = {2.0};
        FxProbe eng(1.0);
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 1));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.trades() == 0);
    }

    // E2. The former exit-time reconstruction converted both commission legs
    // at the closing FX rate (archived TV investigation in docs/pages/metrics.md).
    // Native settlement instead preserves the actual entry payment.
    // With qty 1, gross account-currency PnL is 50*FX2 = 100. The entry fee
    // is paid at entry-time FX: 400*10%*FX1 = 40. The exit fee is paid at
    // exit-time FX: 450*10%*FX2 = 90. Net PnL is therefore 100 - 40 - 90 =
    // -30.
    {
        std::vector<Bar> bars = {mk_bar(1000, 400.0), mk_bar(2000, 450.0)};
        const int64_t timestamps[] = {1500};
        const double rates[] = {2.0};
        FxProbe eng(/*scalar_fx=*/1.0, /*commission_percent=*/10.0);
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 1));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.trades() == 1);
        CHECK(std::abs(eng.first_pnl() - (-30.0)) < 1e-12);
        CHECK(std::abs(eng.trade(0).commission - 130.0) < 1e-12);
    }

    // E3. The entry fee is paid at entry-time FX (10), while the exit fee is
    // paid at exit-time FX (20). The zero-gross trade therefore reports one
    // uniform account-currency commission total of 30 and net PnL -30.
    // Just before that close the open profit already shows the same net: as
    // recorded on TradingView, it takes off the entry fee and the fee of
    // closing now, at this bar's rate. Cash fees are not converted.
    // expectation corrected: -10 -> -30, -7 -> -14 and -6 -> -12, because the
    // closing fee is taken off too.
    {
        std::vector<Bar> bars = {mk_bar(1000, 100.0), mk_bar(2000, 100.0)};
        const int64_t timestamps[] = {1000, 2000};
        const double rates[] = {1.0, 2.0};

        EntryFeeAccessorLifecycleProbe percent(
            CommissionType::PERCENT, /*value=*/10.0, /*qty=*/1.0);
        CHECK(percent.set_account_currency_fx_series(timestamps, rates, 2));
        percent.run(bars.data(), (int)bars.size());
        CHECK(std::abs(percent.observed_open_commission() - 10.0) < 1e-12);
        CHECK(std::abs(percent.observed_open_profit() - (-30.0)) < 1e-12);
        CHECK(percent.trades() == 1);
        CHECK(std::abs(percent.trade(0).commission - 30.0) < 1e-12);
        CHECK(std::abs(percent.trade(0).pnl - (-30.0)) < 1e-12);

        EntryFeeAccessorLifecycleProbe cash_order(
            CommissionType::CASH_PER_ORDER, /*value=*/7.0, /*qty=*/1.0);
        CHECK(cash_order.set_account_currency_fx_series(timestamps, rates, 2));
        cash_order.run(bars.data(), (int)bars.size());
        CHECK(std::abs(cash_order.observed_open_commission() - 7.0) < 1e-12);
        CHECK(std::abs(cash_order.observed_open_profit() - (-14.0)) < 1e-12);
        CHECK(std::abs(cash_order.trade(0).commission - 14.0) < 1e-12);

        EntryFeeAccessorLifecycleProbe cash_contract(
            CommissionType::CASH_PER_CONTRACT, /*value=*/3.0, /*qty=*/2.0);
        CHECK(cash_contract.set_account_currency_fx_series(
            timestamps, rates, 2));
        cash_contract.run(bars.data(), (int)bars.size());
        CHECK(std::abs(cash_contract.observed_open_commission() - 6.0)
              < 1e-12);
        CHECK(std::abs(cash_contract.observed_open_profit() - (-12.0))
              < 1e-12);
        CHECK(std::abs(cash_contract.trade(0).commission - 12.0) < 1e-12);
    }

    // E4. Snapshots follow physical pyramid slices across partial exits and
    // are replaced on reversal. The partial L1 slice pays entry fee 10 at
    // entry-time FX plus exit fee 20 at rate-2 FX, so its commission is 30;
    // the surviving L1 fee remains 10 and L2 remains 20.
    {
        std::vector<Bar> bars = {
            mk_bar(1000, 100.0), mk_bar(2000, 100.0),
            mk_bar(3000, 100.0), mk_bar(4000, 100.0),
            mk_bar(5000, 100.0),
        };
        const int64_t timestamps[] = {1000, 2000};
        const double rates[] = {1.0, 2.0};
        PyramidEntryFeeLifecycleProbe eng;
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.last_error().empty());
        CHECK(std::abs(eng.before_partial_first() - 20.0) < 1e-12);
        CHECK(std::abs(eng.before_partial_second() - 20.0) < 1e-12);
        CHECK(std::abs(eng.after_partial_first() - 10.0) < 1e-12);
        CHECK(std::abs(eng.after_partial_second() - 20.0) < 1e-12);
        CHECK(std::abs(eng.partial_trade_commission() - 30.0) < 1e-12);
        CHECK(eng.reversal_is_short());
        CHECK(std::abs(eng.reversal_commission() - 20.0) < 1e-12);

        // A reused engine clears all position slices, then recreates the same
        // entry-time snapshots from the still-configured provider.
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.last_error().empty());
        CHECK(std::abs(eng.before_partial_first() - 20.0) < 1e-12);
        CHECK(std::abs(eng.after_partial_first() - 10.0) < 1e-12);
        CHECK(std::abs(eng.partial_trade_commission() - 30.0) < 1e-12);
        CHECK(std::abs(eng.reversal_commission() - 20.0) < 1e-12);
    }

    // F. A rate rollover between placement and fill does not retroactively
    // reject a frozen all-in order. Admission uses the complete signal-time
    // tuple (qty/equity/price/FX); post-fill affordability uses the new FX and
    // trims 4x the minimum restore quantity.
    {
        std::vector<Bar> bars = {mk_bar(1000, 100.0), mk_bar(2000, 100.0)};
        const int64_t timestamps[] = {1000, 2000};
        const double rates[] = {1.0, 1.001};
        FrozenFxRolloverProbe eng;
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.trades() == 1);
        CHECK(eng.trade(0).exit_comment == std::string("Margin call"));
        CHECK(std::abs(eng.trade(0).qty - 0.3992) < 1e-12);
        CHECK(std::abs(eng.open_qty() - 99.5608) < 1e-12);
    }

    // G. A carried-position rollover is a broker-open event.  The new rate
    // makes 100 units require 10010 of margin against 10000 equity; flooring
    // the minimum restore quantity to 0.0999 lots and applying TV's 4x rule
    // closes 0.3996 before the bar-2 script body runs.
    {
        std::vector<Bar> bars = {
            mk_bar(1000, 100.0),
            mk_bar(2000, 100.0),
            mk_bar(3000, 100.0),
        };
        const int64_t timestamps[] = {1000, 3000};
        const double rates[] = {1.0, 1.001};
        CarriedFxRolloverOrderingProbe eng;
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.last_error().empty());
        CHECK(eng.observed_trades() == 1);
        CHECK(std::abs(eng.observed_qty() - 99.6004) < 1e-12);
        CHECK(eng.trades() == 1);
        CHECK(eng.trade(0).exit_comment == std::string("Margin call"));
        CHECK(eng.trade(0).exit_id == std::string("Close position order"));
        CHECK(std::abs(eng.trade(0).qty - 0.3996) < 1e-12);
        CHECK(std::abs(eng.trade(0).exit_price - 100.0) < 1e-12);
        CHECK(eng.trade(0).exit_time == 3000);
        CHECK(std::abs(eng.open_qty() - 99.6004) < 1e-12);

        // The consumed-epoch cursor is per-run state: a reused engine must
        // reproduce the same broker-open row instead of retaining epoch 2.
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.last_error().empty());
        CHECK(eng.observed_trades() == 1);
        CHECK(std::abs(eng.observed_qty() - 99.6004) < 1e-12);
        CHECK(eng.trades() == 1);
    }

    // G2. A real carried-rollover deficit can be smaller than one 0.0001 lot.
    // TV's source-faithful crypt tape still emits a one-CONTRACT margin row at
    // this discontinuity (2025-07-06 08:00), rather than one qty_step or no
    // trade. The broker action must again be visible before on_bar.
    {
        std::vector<Bar> bars = {
            mk_bar(1000, 100.0),
            mk_bar(2000, 100.0),
            mk_bar(3000, 100.0),
        };
        const int64_t timestamps[] = {1000, 3000};
        const double rates[] = {1.0, 1.0000005};
        CarriedFxRolloverOrderingProbe eng;
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.last_error().empty());
        CHECK(eng.observed_trades() == 1);
        CHECK(std::abs(eng.observed_qty() - 99.0) < 1e-12);
        CHECK(eng.trades() == 1);
        CHECK(std::abs(eng.trade(0).qty - 1.0) < 1e-12);
        CHECK(eng.trade(0).exit_comment == std::string("Margin call"));
        CHECK(eng.trade(0).exit_time == 3000);
    }

    // G3. An FX point crossed while flat is still a consumed broker event. A
    // position filled later must not inherit and replay that historical event.
    // The order is sized at rate 1 and fills under 1.001, so the position
    // needs 10 more than the equity holds. That is less than one unit's
    // margin, and the margin call at the fill takes one unit. Derived, not
    // measured: the call is recorded on TradingView without a currency rate.
    // Nothing more may close on bar 2, where a replayed rate would show.
    {
        std::vector<Bar> bars = {
            mk_bar(1000, 100.0),
            mk_bar(2000, 100.0),
            mk_bar(3000, 100.0),
        };
        const int64_t timestamps[] = {1000, 2000};
        const double rates[] = {1.0, 1.001};
        FlatEpochConsumptionProbe eng;
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.last_error().empty());
        CHECK(eng.trades_after_fill() == 1);
        CHECK(std::abs(eng.qty_after_fill() - 99.0) < 1e-12);
        CHECK(eng.observed_trades() == 1);
        CHECK(std::abs(eng.observed_qty() - 99.0) < 1e-12);
    }

    // G4. Broker-open affordability uses the rate-1 paid entry fee after the
    // provider doubles. Repricing that fee at rate 2 would emit a false 0.08
    // margin row from this deliberately chosen boundary.
    {
        std::vector<Bar> bars = {
            mk_bar(1000, 100.0), mk_bar(2000, 100.0),
        };
        const int64_t timestamps[] = {1000, 2000};
        const double rates[] = {1.0, 2.0};
        CarriedEntryFeeSnapshotProbe eng;
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.observed_trades() == 0);
        CHECK(std::abs(eng.observed_qty() - 2.75) < 1e-12);
    }

    // G5. Post-fill affordability sums each pyramid lot's own entry-time fee.
    // L1 paid 20 at rate 1 and L2 pays 10 at rate 2, keeping the 2.5-contract
    // position affordable. Repricing L1 would manufacture a margin row.
    {
        std::vector<Bar> bars = {
            mk_bar(1000, 100.0), mk_bar(2000, 100.0),
            mk_bar(3000, 100.0),
        };
        const int64_t timestamps[] = {1000, 2000};
        const double rates[] = {1.0, 2.0};
        PostFillEntryFeeSnapshotProbe eng;
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.observed_trades() == 0);
        CHECK(std::abs(eng.observed_qty() - 2.5) < 1e-12);
    }

    // G6. A carried-position rate change at either margin runs the script
    // body (cells L/R on since R5 lane F7; 1x short since cell A1).  A
    // duplicate provider epoch with the same numeric rate is harmless and is
    // consumed without inventing a broker event.
    {
        std::vector<Bar> bars = {
            mk_bar(1000, 100.0), mk_bar(2000, 100.0),
            mk_bar(3000, 100.0),
        };
        const int64_t timestamps[] = {1000, 3000};
        const double changed_rates[] = {1.0, 1.001};
        const double unchanged_rates[] = {1.0, 1.0};

        // G6-short: carried 1x short + rate change — no throw (qty=1 stays
        // affordable against 10000 equity).
        UnsupportedCarriedFxRolloverProbe short_position(
            /*is_long=*/false, /*margin_pct=*/100.0);
        CHECK(short_position.set_account_currency_fx_series(
            timestamps, changed_rates, 2));
        short_position.run(bars.data(), (int)bars.size());
        CHECK(short_position.last_error().empty());
        CHECK(short_position.on_bar_calls() == 3);

        // G6-lev-long: a leveraged long now completes (R5 lane F7, M9).
        // expectation corrected: last_error() contains "1x full-margin" and
        // on_bar ran 2 times -> last_error() is empty and on_bar ran 3
        // times, because the broker-open revaluation is TradingView's open
        // checkpoint at any positive margin now; one unit at 50 % needs
        // 50.05 against 10000 and takes no slice.
        UnsupportedCarriedFxRolloverProbe leveraged_long(
            /*is_long=*/true, /*margin_pct=*/50.0);
        CHECK(leveraged_long.set_account_currency_fx_series(
            timestamps, changed_rates, 2));
        leveraged_long.run(bars.data(), (int)bars.size());
        CHECK(leveraged_long.last_error().empty());
        CHECK(leveraged_long.on_bar_calls() == 3);

        UnsupportedCarriedFxRolloverProbe same_rate_short(
            /*is_long=*/false, /*margin_pct=*/100.0);
        CHECK(same_rate_short.set_account_currency_fx_series(
            timestamps, unchanged_rates, 2));
        same_rate_short.run(bars.data(), (int)bars.size());
        CHECK(same_rate_short.last_error().empty());
        CHECK(same_rate_short.on_bar_calls() == 3);
    }

    // NEW-S1. Carried 1x short under a rate shock that forces a deficit:
    // dual of G — required 10010 vs equity 10000 → floor q_min=0.0999 →
    // 4x rule closes 0.3996 before on_bar on bar 2.
    {
        std::vector<Bar> bars = {
            mk_bar(1000, 100.0),
            mk_bar(2000, 100.0),
            mk_bar(3000, 100.0),
        };
        const int64_t timestamps[] = {1000, 3000};
        const double rates[] = {1.0, 1.001};
        CarriedShortFxRolloverProbe eng;
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.last_error().empty());
        CHECK(eng.observed_trades() == 1);
        CHECK(std::abs(eng.observed_qty() - 99.6004) < 1e-12);
        CHECK(eng.observed_side_short());
        CHECK(eng.trades() == 1);
        CHECK(eng.trade(0).exit_comment == std::string("Margin call"));
        CHECK(eng.trade(0).exit_id == std::string("Close position order"));
        CHECK(std::abs(eng.trade(0).qty - 0.3996) < 1e-12);
        CHECK(std::abs(eng.trade(0).exit_price - 100.0) < 1e-12);
        CHECK(eng.trade(0).exit_time == 3000);
        CHECK(std::abs(eng.open_qty() - 99.6004) < 1e-12);
    }

    // NEW-S2. Carried 1x short under a rate change that stays affordable
    // (rate falls → required margin shrinks at flat price): no broker trade.
    {
        std::vector<Bar> bars = {
            mk_bar(1000, 100.0),
            mk_bar(2000, 100.0),
            mk_bar(3000, 100.0),
        };
        const int64_t timestamps[] = {1000, 3000};
        const double rates[] = {1.0, 0.999};
        CarriedShortFxRolloverProbe eng;
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.last_error().empty());
        CHECK(eng.observed_trades() == 0);
        CHECK(std::abs(eng.observed_qty() - 100.0) < 1e-12);
        CHECK(eng.observed_side_short());
        CHECK(eng.trades() == 0);
        CHECK(std::abs(eng.open_qty() - 100.0) < 1e-12);
    }

    // NEW-S3. Flat-epoch consumption still holds for a subsequent short
    // open: an FX point crossed while flat must not replay against the new
    // short on a later bar.  Mirrors G3 (FlatEpochConsumptionProbe) on the
    // short side — signal bar0 under rate 1.0, fill next open after the
    // broker consumed rate 1.001 while still flat.
    {
        std::vector<Bar> bars = {
            mk_bar(1000, 100.0),
            mk_bar(2000, 100.0),
            mk_bar(3000, 100.0),
        };
        const int64_t timestamps[] = {1000, 2000};
        const double rates[] = {1.0, 1.001};
        class FlatEpochShortProbe : public pineforge::source::PineStrategyHost {
        public:
            FlatEpochShortProbe() {
                initial_capital_ = 10000.0;
                default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
                default_qty_value_ = 100.0;
                commission_type_ = CommissionType::PERCENT;
                commission_value_ = 0.0;
                margin_long_ = 100.0;
                margin_short_ = 100.0;
                qty_step_ = 0.1;
                process_orders_on_close_ = false;
            }
            void on_source_bar(const Bar& /*bar*/) override {
                if (bar_index_ == 0) {
                    strategy_entry("S", /*is_long=*/false);
                } else if (bar_index_ == 1) {
                    // Observed mid-bar after the open fill; end-of-bar
                    // post-fill affordability may still nibble once (long
                    // zero-fee frozen all-in is exempt; short is not).
                    qty_after_fill_ = position_side_ == PositionSide::SHORT
                        ? position_qty_ : 0.0;
                    trades_after_fill_ = trade_count();
                } else if (bar_index_ == 2) {
                    observed_qty_ = position_side_ == PositionSide::SHORT
                        ? position_qty_ : 0.0;
                    observed_trades_ = trade_count();
                    still_short_ = position_side_ == PositionSide::SHORT;
                }
            }
            double qty_after_fill() const { return qty_after_fill_; }
            int trades_after_fill() const { return trades_after_fill_; }
            double observed_qty() const { return observed_qty_; }
            int observed_trades() const { return observed_trades_; }
            bool still_short() const { return still_short_; }
            int trades() const { return trade_count(); }
            Trade trade(int i) const { return get_trade(i); }
        private:
            double qty_after_fill_ = kNaN;
            int trades_after_fill_ = -1;
            double observed_qty_ = kNaN;
            int observed_trades_ = -1;
            bool still_short_ = false;
        };
        FlatEpochShortProbe eng;
        CHECK(eng.set_account_currency_fx_series(timestamps, rates, 2));
        eng.run(bars.data(), (int)bars.size());
        CHECK(eng.last_error().empty());
        // As in G3: the order fills whole and the call at the fill takes one
        // unit. Derived, not measured.
        CHECK(eng.trades_after_fill() == 1);
        CHECK(std::abs(eng.qty_after_fill() - 99.0) < 1e-12);
        // No stale FX broker-open liquidation on bar 2 (ts=3000). Any
        // post-fill affordability nibble is on the fill bar (ts=2000).
        bool stale_epoch_trim = false;
        for (int i = 0; i < eng.trades(); ++i) {
            if (eng.trade(i).exit_time == 3000
                && eng.trade(i).exit_comment == std::string("Margin call")) {
                stale_epoch_trim = true;
            }
        }
        CHECK(!stale_epoch_trim);
        CHECK(eng.still_short());
        CHECK(eng.observed_qty() > 0.0);
    }

    // F7. The carried rollover at any positive margin (R5 lane F7, M9). The
    // revaluation is TradingView's broker-open checkpoint: its money at the
    // step bar's OPEN under the new rate and the side's own maintenance ratio
    // (the adapter declares initial 0 for both sides, so the opening
    // admission never enters), its lot-floored 4x restore, executed at the
    // open before the step bar's script. A survivor that is not a 1x long is
    // then checked over the rest of that bar by the kernel's own liquidation.
    // Batch == stream: a stream refuses a setter-staged series before its
    // first bar (FP6; the H rows), so the roll has no stream half through this
    // host -- the kernel's declared curve rolls alike in both modes
    // (tests/test_native_margin_fx_roll.cpp, stream twin).
    {
        const int64_t timestamps[] = {1000, 3000};
        const double stepped[] = {1.0, 1.5};
        const double constant[] = {1.0, 1.0};
        const std::vector<Bar> flat = {mk_bar(1000, 100.0), mk_bar(2000, 100.0),
                                       mk_bar(3000, 100.0), mk_bar(4000, 100.0)};
        // Hand arithmetic, 15 units at 100 on 1000, 50 %:
        //   unit margin = 100 * 1.5 * 0.5 = 75, required = 1125 > 1000,
        //   floor(125 / 75 / 0.0001) = 16666 steps. Four times that
        //   leaves 150000 - 66664 = 83336 steps on the original side.
        for (const bool is_long : {true, false}) {
            CarriedRollProbe eng(is_long, 50.0, 100.0, 1000.0, 15.0, 0.0001);
            CHECK(eng.set_account_currency_fx_series(timestamps, stepped, 2));
            eng.run(flat.data(), (int)flat.size());
            std::printf("  F7 2x %s 1->1.5: err='%s' trades=%d pos=%.17g\n",
                        is_long ? "long " : "short", eng.last_error().c_str(),
                        eng.trades(), eng.position());
            CHECK(eng.last_error().empty());
            CHECK(eng.on_bar_calls() == 4);
            CHECK(eng.trades_at_step_script() == 1);
            CHECK(eng.trades() == 1);
            if (eng.trades() == 1) {
                CHECK(eng.trade(0).exit_id == std::string("Close position order"));
                // derived from recorded rules 21b
                CHECK(eng.trade(0).qty == 66664 * 0.0001);
                CHECK(eng.trade(0).exit_price == 100.0);
                CHECK(eng.trade(0).exit_time == 3000);
            }
            // derived from recorded rules 21b
            CHECK(eng.position() == (is_long ? 83336 : -83336) * 0.0001);
        }
        // Per-side ratios: the side's own maintenance ratio decides. At 25 %
        // the same book needs 562.5 <= 1000 and takes nothing, whichever
        // side carries it and whatever the other side declares.
        for (const bool is_long : {true, false}) {
            CarriedRollProbe eng(is_long, 25.0, 50.0, 1000.0, 15.0, 0.0);
            CHECK(eng.set_account_currency_fx_series(timestamps, stepped, 2));
            eng.run(flat.data(), (int)flat.size());
            CHECK(eng.last_error().empty());
            CHECK(eng.on_bar_calls() == 4);
            CHECK(eng.trades() == 0);
            CHECK(eng.position() == (is_long ? 15.0 : -15.0));
        }
        // A constant curve never rolls: the 2x long keeps its whole book.
        {
            CarriedRollProbe eng(true, 50.0, 100.0, 1000.0, 15.0, 0.0);
            CHECK(eng.set_account_currency_fx_series(timestamps, constant, 2));
            eng.run(flat.data(), (int)flat.size());
            CHECK(eng.last_error().empty());
            CHECK(eng.trades() == 0);
            CHECK(eng.position() == 15.0);
        }
        // The broker-open rule on a step bar that does not stay at its open
        // (O 100 H 101 L 97 C 99): TradingView's pinned 1x row is taken AT
        // the open -- 0.3996 @ 100, as on the flat G tape. The kernel's FxRoll
        // point would measure at the path's adverse mark and book 0.4116 @ 97
        // (tests/test_native_margin_hooks_twin.cpp, MG-FX), which is why the
        // adapter keeps this checkpoint and refuses that point by kind.
        const double pinned[] = {1.0, 1.001};
        const std::vector<Bar> moving = {mk_bar(1000, 100.0), mk_bar(2000, 100.0),
                                         Bar{100.0, 101.0, 97.0, 99.0, 1.0, 3000},
                                         mk_bar(4000, 99.0)};
        {
            CarriedRollProbe eng(true, 100.0, 100.0, 10000.0, 100.0, 0.0001);
            CHECK(eng.set_account_currency_fx_series(timestamps, pinned, 2));
            eng.run(moving.data(), (int)moving.size());
            CHECK(eng.last_error().empty());
            CHECK(eng.trades() == 1);
            if (eng.trades() == 1) {
                CHECK(std::abs(eng.trade(0).qty - 0.3996) < 1e-12);
                CHECK(eng.trade(0).exit_price == 100.0);
                CHECK(eng.trade(0).exit_time == 3000);
            }
        }
        // The 1x short on the same bar: the open slice, then the survivor's
        // adverse-extreme check at the high -- the kernel's liquidation.
        {
            CarriedRollProbe eng(false, 100.0, 100.0, 10000.0, 100.0, 0.0001);
            CHECK(eng.set_account_currency_fx_series(timestamps, pinned, 2));
            eng.run(moving.data(), (int)moving.size());
            std::printf("  F7 1x short moving bar: trades=%d", eng.trades());
            for (int i = 0; i < eng.trades(); ++i) {
                std::printf(" [%.17g @ %.17g t=%lld]", eng.trade(i).qty,
                            eng.trade(i).exit_price, (long long)eng.trade(i).exit_time);
            }
            std::printf("\n");
            CHECK(eng.last_error().empty());
            CHECK(eng.trades() == 2);
            if (eng.trades() == 2) {
                CHECK(std::abs(eng.trade(0).qty - 0.3996) < 1e-12);
                CHECK(eng.trade(0).exit_price == 100.0);
                CHECK(std::abs(eng.trade(1).qty - 6.702) < 1e-12);
                CHECK(eng.trade(1).exit_price == 101.0);
                CHECK(eng.trade(1).exit_time == 3000);
            }
        }
        // Stream: the leveraged book with a series is refused before any bar.
        {
            CarriedRollProbe eng(true, 50.0, 100.0, 1000.0, 15.0, 0.0);
            CHECK(eng.set_account_currency_fx_series(timestamps, stepped, 2));
            CHECK(!eng.stream_begin(flat.data(), (int)flat.size(), "1", "1"));
            CHECK(eng.last_error().find("streaming") != std::string::npos);
            CHECK(eng.on_bar_calls() == 0);
        }
    }

    // H. Each historical bar uses its opening rate for all calculations.
    {
        std::vector<Bar> bars = {mk_bar(1000, 100.0), mk_bar(2000, 100.0)};
        const int64_t timestamps[] = {1000, 2000};
        const double rates[] = {1.0, 1.001};

        CarriedFxRolloverOrderingProbe coof;
        CHECK(coof.set_account_currency_fx_series(timestamps, rates, 2));
        coof.enable_coof();
        coof.run(bars.data(), (int)bars.size());
        // Derived from rule 3, rule 17 and rule 21 (machine play); no TradingView reading
        CHECK(coof.last_error().empty());
        CHECK(coof.on_bar_calls() == 3);
        CHECK(coof.trades() == 1);
        if (coof.trades() == 1) CHECK(coof.trade(0).exit_time == bars[1].timestamp);

        CarriedFxRolloverOrderingProbe magnifier;
        CHECK(magnifier.set_account_currency_fx_series(timestamps, rates, 2));
        magnifier.run(bars.data(), (int)bars.size(), "1", "1", true, 4,
                      MagnifierDistribution::ENDPOINTS);
        // expectation corrected: refusal/0 -> empty/2, because magnifier refusal was removed.
        CHECK(magnifier.last_error().empty());
        CHECK(magnifier.on_bar_calls() == 2);

        CarriedFxRolloverOrderingProbe stream;
        CHECK(stream.set_account_currency_fx_series(timestamps, rates, 2));
        CHECK(!stream.stream_begin(bars.data(), (int)bars.size(), "1", "1"));
        CHECK(stream.last_error().find("streaming") != std::string::npos);
        CHECK(stream.on_bar_calls() == 0);
    }

    // I. The tenth digit decides whether the money pays for the whole equity.
    {
        struct Row {
            const char* name;
            double price, rate, units;
        };
        const Row rows[] = {
            {"taken, though it would be refused in the chart's currency", 4000.0, 0.75, 333333.3333},
            {"refused, though it would be taken in the chart's currency", 2000.0, 1.3, 0.0},
            {"taken in either", 4000.0, 0.8, 312500.0},
            {"an account of the chart's currency", 4000.0, 1.0, 250000.0},
        };
        for (const bool is_long : {true, false}) {
            for (const auto& row : rows) {
                const std::vector<Bar> bars = {mk_bar(1000, row.price), mk_bar(2000, row.price)};
                WholeEquityProbe eng(row.rate, is_long);
                eng.run(bars.data(), (int)bars.size());
                CHECK(eng.last_error().empty());
                CHECK(eng.trades() == 0);
                const bool ok = std::abs(eng.held() - row.units) < 1e-9;
                if (!ok)
                    std::printf("  %s, %s: held %.10g, expected %.10g\n", row.name,
                                is_long ? "long" : "short", eng.held(), row.units);
                CHECK(ok);
            }
        }
    }

    std::printf("\n=== Results: %d passed, %d failed ===\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
