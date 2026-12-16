/*
 * A margin check converts at its cursor's effective time on either
 * a declared curve or a staged series.
 *
 * Every term of the maintenance test is FX-bearing — the requirement
 * Q * P * pv * fx * m, the marked equity it is compared with, and the level
 * solved from the two — so they use the rate in force at that point.
 * A callback may present a later instant:
 * a fill at the open can be delivered at the next boundary. That does
 * not change the rate used to value the open position.
 *
 * A sized request uses the rate at its acceptance point's time.
 * Execution and subsequent checks use their own effective times.
 *
 * The opening gate uses the same rate as the inspection. Its
 * placement site, run when a Sized{SizeTime::AtAcceptance} is accepted, read
 * the presented clock while its freeze converted at the acceptance point. It
 * also folds the rate-explicit equity into the engine's own accessor, and
 * section 9 reads the kernel's sources to hold it to one implementation.
 *
 * No Pine twin lives here on purpose: the TU reaches no source header, so the
 * kernel-only build (PINEFORGE_BUILD_SOURCE_LAYER=OFF) runs every row.
 *
 * Hand arithmetic (point_value = 1, no fee, capital 1000, maintenance 0.5,
 * no initial requirement — the maintenance-only model):
 *   equity(P, fx)   = 1000 + dir * (P - entry) * Q * fx
 *   required(P, fx) = Q * P * fx * 0.5
 */
#include "native_current_fixture.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

constexpr int64_t kMinute = 60000;

Bar ohlc(int index, double open, double high, double low, double close) {
    return {open, high, low, close, 1.0, T + static_cast<int64_t>(index) * kMinute};
}

Bar calm(int index, double price = 100.0) { return ohlc(index, price, price, price, price); }

// The entry fills on the OPENING PRINT of the bar after the one it was
// submitted on (no AfterCalculation close execution), which is the geometry
// whose applied check is drained at that bar's calculation — the one place
// the presented clock stands ahead of the cursor.
NativeRunSpec clock_spec(const char* key, const char* script = "1") {
    NativeRunSpec s;
    // Reads its whole event record once the run has ended (V19-B).
    s.event_retention = NativeEventRetention::Full;
    s.identity = {key, 1};
    s.input_tf = "1";
    s.script_tf = script;
    s.tickerid = "TEST:FXCLOCK";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 1000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    return s;
}

// Maintenance-only: zero per-side initial keeps the opening admission out of
// the way, so every number this TU reads is a check point's own.
NativeMarginModel model(NativeLiquidationCheck check = NativeLiquidationCheck::PathAdverseExtreme) {
    NativeMarginModel m;
    m.initial_long = 0.0;
    m.initial_short = 0.0;
    m.maintenance_long = 0.5;
    m.maintenance_short = 0.5;
    m.sizing = NativeLiquidationSizing::RestoreMinimum;
    m.check = check;
    return m;
}

// One offered check point, with the engine clock that was standing while it
// was offered. The clock is the whole point of this TU, so it is recorded
// beside every point rather than inferred.
struct Offered {
    NativeMarginCheckPoint point;
    std::int64_t presented_ms = 0;
};

struct ClockHost final : Host {
    using BacktestEngine::equity_curve_;
    double open_units = 0.0;
    int bars = 0;
    std::vector<Offered> points;
    std::vector<NativeMarginRequirementView> views;
    // Beside each measured view: BacktestEngine::marked_equity() at the same
    // mark, read at the same moment — the engine's own accessor, converting at
    // its presented clock — and that clock itself.
    std::vector<double> accessor_equity;
    std::vector<std::int64_t> view_presented_ms;
    std::vector<no::MarginCallEvent> margin_calls;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        if (bars++ == 0 && open_units != 0.0) (void)put(*this, tx(open_units, "entry"));
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }
    bool margin_check_allowed(const NativeMarginCheckPoint& point) const override {
        const_cast<ClockHost&>(*this).points.push_back(Offered{point, current_bar_.timestamp});
        return true;
    }
    std::optional<NativeMarginDecision> resolve_margin_requirement(
            const NativeMarginRequirementView& view) const override {
        const_cast<ClockHost&>(*this).views.push_back(view);
        const_cast<ClockHost&>(*this).accessor_equity.push_back(marked_equity(view.mark));
        const_cast<ClockHost&>(*this).view_presented_ms.push_back(current_bar_.timestamp);
        return std::nullopt;
    }

    // The curve's own lookup, so a row states the rate it expects instead of
    // restating the curve by hand.
    double rate_at(std::int64_t at_ms) const { return account_currency_fx_at(at_ms); }

    std::vector<Offered> offered(NativeMarginCheckKind kind) const {
        std::vector<Offered> out;
        for (const auto& row : points) if (row.point.kind == kind) out.push_back(row);
        return out;
    }
    std::vector<NativeMarginRequirementView> measured(NativeMarginCheckKind kind) const {
        std::vector<NativeMarginRequirementView> out;
        for (const auto& view : views) if (view.kind == kind) out.push_back(view);
        return out;
    }
};

void begin(Host& host, const NativeRunSpec& spec, const std::optional<NativeFxCurve>& curve) {
    REQUIRE(host.configure_native(spec).status == NativeSetupStatus::Applied);
    if (curve) {
        REQUIRE(host.configure_native_fx_curve(*curve).status == NativeSetupStatus::Applied);
    }
}

void run_bars(Host& host, const NativeRunSpec& spec,
              const std::optional<NativeFxCurve>& curve, const std::vector<Bar>& bars) {
    begin(host, spec, curve);
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
}

void stream_bars(Host& host, const NativeRunSpec& spec, const NativeFxCurve& curve,
                 const std::vector<Bar>& bars, int n_warmup) {
    begin(host, spec, curve);
    REQUIRE(host.stream_begin(bars.data(), n_warmup, "1", "1"));
    CHECK(host.last_error().empty());
    for (std::size_t index = static_cast<std::size_t>(n_warmup); index < bars.size(); ++index) {
        REQUIRE(host.stream_push_bar(bars[index]));
    }
    REQUIRE(host.stream_end(false));
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
}

// ── 1. P4's geometry: the step AT the entry bar's presented clock ────────
// Four flat bars at 100, LONG 15 filling on bar 1's OPENING print (T+1m).
// The curve steps to 2.5 at T+2m — bar 1's close coordinate, which is the
// clock the engine is presenting when that fill's applied check is drained.
//   at the cursor T+1m : required = 15 * 100 * 1.0 * 0.5 =  750 <= 1000, quiet
//   at the clock T+2m  : required = 15 * 100 * 2.5 * 0.5 = 1875 >  1000, a call
// The rate in force at T+1m is 1.0, so the fill is quiet and the FIRST point
// that may see the step is the roll at T+2m, which is where the breach is
// measured and the liquidation rested. (15 rather than 10 units on purpose: a
// book exactly at the money solves level 0, which withdraws before the model
// measures anything at all — see tests/test_native_margin_fx_roll.cpp §1.)
void applied_check_converts_at_its_own_fill() {
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), calm(3)};
    const NativeFxCurve curve{{T + 2 * kMinute}, {2.5}};
    auto spec = clock_spec("fx-clock-applied");
    spec.margin = model();

    ClockHost host;
    host.open_units = 15.0;
    run_bars(host, spec, curve, bars);

    // The asymmetry itself: the entry's applied check stands one script bar
    // behind the clock the engine is presenting.
    const auto applied = host.offered(NativeMarginCheckKind::AfterApplied);
    REQUIRE(!applied.empty());
    CHECK(applied[0].point.cursor.point.effective_time_ms == T + kMinute);
    CHECK(applied[0].presented_ms == T + 2 * kMinute);
    CHECK(applied[0].point.position.signed_units == 15.0);
    CHECK(applied[0].point.mark == 100.0);
    // ... and the rate it converts at is the cursor's, not the clock's.
    near(host.rate_at(applied[0].point.cursor.point.effective_time_ms), 1.0);
    near(host.rate_at(applied[0].presented_ms), 2.5);

    const auto applied_views = host.measured(NativeMarginCheckKind::AfterApplied);
    REQUIRE(!applied_views.empty());
    near(applied_views[0].equity, 1000.0);
    near(applied_views[0].required, 750.0);          // 15 * 100 * 1.0 * 0.5

    // Nothing was called at the entry: the step is still ahead of it.
    for (const auto& call : host.margin_calls) CHECK(call.cursor.point.effective_time_ms >= T + 2 * kMinute);

    // The roll is where the step is measured, with the new rate.
    const auto rolls = host.offered(NativeMarginCheckKind::FxRoll);
    REQUIRE(rolls.size() == 1);
    CHECK(rolls[0].point.cursor.point.effective_time_ms == T + 2 * kMinute);
    CHECK(rolls[0].point.cursor.point.path_phase == NativePathPhase::Close);
    const auto roll_views = host.measured(NativeMarginCheckKind::FxRoll);
    REQUIRE(roll_views.size() == 1);
    near(roll_views[0].equity, 1000.0);
    near(roll_views[0].required, 1875.0);            // 15 * 100 * 2.5 * 0.5

    // One call, at the roll's own instant, restoring the minimum:
    // (1875 - 1000) / (100 * 2.5 * 0.5) = 7 units.
    REQUIRE(host.margin_calls.size() == 1);
    const auto& call = host.margin_calls[0];
    CHECK(call.cursor.point.effective_time_ms == T + 2 * kMinute);
    CHECK(call.side == no::Side::Long);
    near(call.units, 7.0);
    near(call.mark, 100.0);
    near(call.equity, 1000.0);
    near(call.required, 1000.0);                     // 8 * 100 * 2.5 * 0.5
    near(call.position_before, 15.0);
    near(call.position_after, 8.0);
    near(host.physical_position().signed_units, 8.0);
    REQUIRE(host.rows().size() == 1);
    near(host.rows()[0].qty, 7.0);
    near(host.rows()[0].exit_price, 100.0);
    near(host.rows()[0].pnl, 0.0);
}

// ── 2. Both terms, not just the requirement ─────────────────────────────
// The same geometry with a price that moves, so the marked equity is
// FX-bearing too. LONG 15 fills at bar 1's open (100); bar 1 walks down to 90,
// so the applied check's adverse mark is 90:
//   at the cursor T+1m (1.0): equity = 1000 - 150 =  850, required =  675, quiet
//   at the clock  T+2m (2.5): equity = 1000 - 375 =  625, required = 1687.5, call
// Reading the clock would call a margin the account never owed.
void both_terms_convert_at_the_cursor() {
    const std::vector<Bar> bars = {calm(0), ohlc(1, 100.0, 100.0, 90.0, 90.0),
                                   calm(2, 90.0), calm(3, 90.0)};
    const NativeFxCurve curve{{T + 2 * kMinute}, {2.5}};
    auto spec = clock_spec("fx-clock-both-terms");
    spec.path_order = NativePathOrder::LowFirst;
    spec.margin = model();

    ClockHost host;
    host.open_units = 15.0;
    run_bars(host, spec, curve, bars);

    const auto applied = host.offered(NativeMarginCheckKind::AfterApplied);
    REQUIRE(!applied.empty());
    CHECK(applied[0].point.cursor.point.effective_time_ms == T + kMinute);
    CHECK(applied[0].presented_ms == T + 2 * kMinute);
    CHECK(applied[0].point.mark == 90.0);            // the adverse price still ahead

    const auto applied_views = host.measured(NativeMarginCheckKind::AfterApplied);
    REQUIRE(!applied_views.empty());
    near(applied_views[0].mark, 90.0);
    near(applied_views[0].equity, 850.0);            // 1000 + (90 - 100) * 15 * 1.0
    near(applied_views[0].required, 675.0);          // 15 * 90 * 1.0 * 0.5
    REQUIRE(!host.accessor_equity.empty());
    CHECK(host.accessor_equity.front() == 625.0);   // 1000 + (90 - 100) * 15 * 2.5
    // No call was made at the entry's own bar.
    for (const auto& call : host.margin_calls) CHECK(call.cursor.point.effective_time_ms >= T + 2 * kMinute);
}

// The second two-minute bar opens at 100. A quote arriving in its
// second minute must not change the loss on its close at 90.
void the_close_uses_one_rate_for_the_account() {
    ClockHost host;
    host.open_units = 15.0;
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), ohlc(3, 100, 100, 90, 90)};
    auto spec = clock_spec("fx-clock-account", "2");
    spec.margin = model();
    spec.risk.emplace().max_drawdown = NativeLossLimit{200.0, false};
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.report_open_position_at_end = true;
    std::vector<NativeOpenLot> lots;
    double equity = 0.0;
    std::optional<double> level;
    host.calculation = [&](Host& h) {
        lots = h.native_open_lots(90.0);
        equity = h.native_marked_equity(90.0);
        level = h.native_liquidation_price();
    };
    begin(host, spec, NativeFxCurve{{T + 3 * kMinute}, {2.5}});
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "2", false);
    completed(host);
    REQUIRE(host.calculations == 2);
    REQUIRE(lots.size() == 1);
    CHECK(lots.front().unrealized_pnl == -150.0);
    CHECK(equity == 850.0);
    REQUIRE(level.has_value());
    near(*level, (1500.0 - 1000.0) / (15.0 * 0.5));
    // A loss of 150 stays below 200. Converting at 2.5 would lose 375.
    CHECK(!host.native_risk_state().blocked);
    REQUIRE(!host.equity_curve_.empty());
    const auto& point = host.equity_curve_.back();
    CHECK(point.time_ms == T + 2 * kMinute);
    CHECK(point.open_profit == -150.0);
    CHECK(point.equity == 850.0);
    REQUIRE(host.report_trade_count() == 1);
    const auto row = host.get_report_trade(0);
    CHECK(row.open_at_end && row.exit_time == point.time_ms);
    CHECK(row.exit_price == 90.0);
    CHECK(row.pnl == point.open_profit);
}

void the_terminal_quote_belongs_to_the_price_bar() {
    // The row takes its time from the last equity point at +2.
    // The quote doubles at +3, so the unfinished bar supplies
    // the closing price of 120 and the opening rate of 2.
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2),
                                   ohlc(3, 100, 110, 100, 110), calm(4, 120)};
    auto spec = clock_spec("fx-terminal-quote", "2");
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.report_open_position_at_end = true;
    ClockHost host;
    host.open_units = 10.0;
    begin(host, spec, NativeFxCurve{{T + 3 * kMinute}, {2.0}});
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "2", false);
    completed(host);
    REQUIRE(host.calculations == 2);
    REQUIRE(!host.equity_curve_.empty());
    const auto& point = host.equity_curve_.back();
    CHECK(point.time_ms == T + 2 * kMinute);
    CHECK(point.open_profit == 100.0);
    REQUIRE(host.report_trade_count() == 1);
    const auto row = host.get_report_trade(0);
    CHECK(row.open_at_end && row.exit_time == point.time_ms);
    CHECK(row.exit_bar_index == 2);
    CHECK(row.entry_price == 100.0 && row.qty == 10.0);
    CHECK(row.exit_price == 120.0);
    // Ten units at 100, point value 1, no fees. At the +4 opening
    // rate the row earns (120 - 100) * 10 * 2 = 400.
    CHECK(row.pnl / ((row.exit_price - row.entry_price) * row.qty) == 2.0);
    CHECK(row.pnl == 400.0);
}

// ── 3. Every kind, on its own cursor ────────────────────────────────────
// Whatever the kind, the requirement a view carries is the held book at the
// view's own mark and the rate the curve has in force at the view's cursor.
// A CalculationOnly model contributes the Calculation kind; the path model
// contributes BarOpen, AfterApplied and FxRoll.
void every_kind_converts_at_its_own_cursor() {
    struct Row {
        const char* key;
        double units;
        NativeLiquidationCheck check;
        std::vector<Bar> bars;
        NativeFxCurve curve;
    };
    const std::vector<Row> rows = {
        {"fx-clock-kinds-long", 10.0, NativeLiquidationCheck::PathAdverseExtreme,
         {calm(0), calm(1), calm(2), calm(3), calm(4)},
         NativeFxCurve{{T + 2 * kMinute, T + 4 * kMinute}, {1.4, 1.0}}},
        {"fx-clock-kinds-short", -10.0, NativeLiquidationCheck::PathAdverseExtreme,
         {calm(0), ohlc(1, 100.0, 104.0, 100.0, 103.0), calm(2, 103.0), calm(3, 103.0)},
         NativeFxCurve{{T + kMinute, T + 3 * kMinute}, {1.2, 1.5}}},
        {"fx-clock-kinds-calc", 10.0, NativeLiquidationCheck::CalculationOnly,
         {calm(0), calm(1), calm(2), calm(3)},
         NativeFxCurve{{T + 2 * kMinute}, {1.6}}},
    };
    for (const auto& row : rows) {
        auto spec = clock_spec(row.key);
        spec.margin = model(row.check);
        ClockHost host;
        host.open_units = row.units;
        run_bars(host, spec, row.curve, row.bars);
        REQUIRE(!host.views.empty());
        REQUIRE(host.accessor_equity.size() == host.views.size());
        for (std::size_t i = 0; i < host.views.size(); ++i) {
            const auto& view = host.views[i];
            const double held = std::abs(view.position.signed_units);
            const double fx = host.rate_at(view.cursor.point.effective_time_ms);
            near(view.required, held * view.mark * fx * 0.5);
            // Wherever the presented clock's rate IS the cursor's, the
            // rate-explicit equity is BacktestEngine::marked_equity()'s own
            // number, bit for bit: the rule only ever moves a point whose two
            // clocks disagree. Since E21 both sides are the one
            // implementation, BacktestEngine::marked_equity_at, so this holds
            // by construction; section 9 fails if a second spelling returns.
            if (host.rate_at(host.view_presented_ms[i]) == fx) {
                CHECK(view.equity == host.accessor_equity[i]);
            }
        }
    }
}

// ── 4. The receipt is the check's own money ─────────────────────────────
// A margin call's receipt states the requirement of the book it left behind;
// that number is measured at the fill's cursor too, not at whatever bar the
// engine went on to present.
void the_receipt_converts_at_the_fill_it_booked() {
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), calm(3)};
    const NativeFxCurve curve{{T + 2 * kMinute}, {2.5}};
    auto spec = clock_spec("fx-clock-receipt");
    spec.margin = model();

    ClockHost host;
    host.open_units = 10.0;
    run_bars(host, spec, curve, bars);
    REQUIRE(host.margin_calls.size() == 1);
    const auto& call = host.margin_calls[0];
    const double fx = host.rate_at(call.cursor.point.open_ms);
    near(fx, 2.5);
    near(call.required, std::abs(call.position_after) * call.mark * fx * 0.5);
    near(call.equity, 1000.0);
}

// ── 5. A run with no curve is untouched ─────────────────────────────────
// account_currency_fx_at answers the run's scalar rate at every instant when
// no curve is declared, so cursor and clock are the same number and every
// check point measures exactly what it always did.
void a_run_without_a_curve_is_untouched() {
    // LONG 15: a book whose maintenance line is a price the run can reach, so
    // every check point solves a level and measures a requirement.
    const std::vector<Bar> bars = {calm(0), ohlc(1, 100.0, 100.0, 90.0, 90.0),
                                   calm(2, 90.0), calm(3, 90.0)};
    for (const double account_fx : {1.0, 3.0}) {
        auto spec = clock_spec(account_fx == 1.0 ? "fx-clock-bare-1" : "fx-clock-bare-3");
        spec.account_fx = account_fx;
        spec.path_order = NativePathOrder::LowFirst;
        spec.margin = model();
        ClockHost host;
        host.open_units = 15.0;
        run_bars(host, spec, std::nullopt, bars);
        REQUIRE(!host.views.empty());
        for (const auto& row : host.points) {
            near(host.rate_at(row.point.cursor.point.effective_time_ms), account_fx);
            near(host.rate_at(row.presented_ms), account_fx);
        }
        for (const auto& view : host.views) {
            const double held = std::abs(view.position.signed_units);
            near(view.required, held * view.mark * account_fx * 0.5);
        }
        // The rate-explicit equity the kernel now computes IS
        // BacktestEngine::marked_equity(), bit for bit, wherever the cursor's
        // rate and the presented clock's agree — which is every instant of a
        // run that declares no curve. (The model's basis is the default
        // MarkedEquity, so margin_equity() adds nothing on top.) Since E21
        // both are BacktestEngine::marked_equity_at, so the identity holds by
        // construction; section 9 is the row that bites on a second spelling.
        REQUIRE(host.accessor_equity.size() == host.views.size());
        for (std::size_t i = 0; i < host.views.size(); ++i) {
            CHECK(host.views[i].equity == host.accessor_equity[i]);
        }
        CHECK(host.offered(NativeMarginCheckKind::FxRoll).empty());
    }
}

// ── 6. Batch and stream take the same instants ──────────────────────────
// A confirmed-bar stream walks the same points as the batch of the same bars,
// so the clock rule cannot be a batch-only rule. Every offered point, the
// clock standing at it, every requirement, every receipt and every closed row
// match, whether the step lands in the warmup replay or in realtime.
void stream_twin() {
    struct Row {
        const char* key;
        double units;
        std::vector<Bar> bars;
        NativeFxCurve curve;
        NativePathOrder order;
    };
    const std::vector<Row> rows = {
        {"fx-clock-twin-applied", 10.0, {calm(0), calm(1), calm(2), calm(3)},
         NativeFxCurve{{T + 2 * kMinute}, {2.5}}, NativePathOrder::Auto},
        {"fx-clock-twin-both-terms", 10.0,
         {calm(0), ohlc(1, 100.0, 100.0, 90.0, 90.0), calm(2, 90.0), calm(3, 90.0)},
         NativeFxCurve{{T + 2 * kMinute}, {2.5}}, NativePathOrder::LowFirst},
        {"fx-clock-twin-two-steps", -10.0,
         {calm(0), calm(1), calm(2), calm(3), calm(4)},
         NativeFxCurve{{T + 2 * kMinute, T + 4 * kMinute}, {2.5, 1.0}}, NativePathOrder::Auto},
    };
    for (const auto& row : rows) {
        auto spec = clock_spec(row.key);
        spec.path_order = row.order;
        spec.margin = model();
        ClockHost batch;
        batch.open_units = row.units;
        run_bars(batch, spec, row.curve, row.bars);
        REQUIRE(!batch.points.empty());
        for (const int n_warmup : {1, 3}) {
            ClockHost stream;
            stream.open_units = row.units;
            stream_bars(stream, spec, row.curve, row.bars, n_warmup);
            REQUIRE(stream.points.size() == batch.points.size());
            for (std::size_t i = 0; i < batch.points.size(); ++i) {
                CHECK(stream.points[i].point.kind == batch.points[i].point.kind);
                CHECK(stream.points[i].point.cursor.point.effective_time_ms
                      == batch.points[i].point.cursor.point.effective_time_ms);
                CHECK(stream.points[i].presented_ms == batch.points[i].presented_ms);
                CHECK(stream.points[i].point.mark == batch.points[i].point.mark);
                CHECK(stream.points[i].point.position.signed_units
                      == batch.points[i].point.position.signed_units);
            }
            REQUIRE(stream.views.size() == batch.views.size());
            for (std::size_t i = 0; i < batch.views.size(); ++i) {
                CHECK(stream.views[i].kind == batch.views[i].kind);
                CHECK(stream.views[i].equity == batch.views[i].equity);
                CHECK(stream.views[i].required == batch.views[i].required);
            }
            REQUIRE(stream.margin_calls.size() == batch.margin_calls.size());
            for (std::size_t i = 0; i < batch.margin_calls.size(); ++i) {
                CHECK(stream.margin_calls[i].cursor.point.effective_time_ms
                      == batch.margin_calls[i].cursor.point.effective_time_ms);
                CHECK(stream.margin_calls[i].units == batch.margin_calls[i].units);
                CHECK(stream.margin_calls[i].required == batch.margin_calls[i].required);
                CHECK(stream.margin_calls[i].equity == batch.margin_calls[i].equity);
            }
            REQUIRE(stream.rows().size() == batch.rows().size());
            for (std::size_t i = 0; i < batch.rows().size(); ++i) {
                CHECK(stream.rows()[i].exit_price == batch.rows()[i].exit_price);
                CHECK(stream.rows()[i].qty == batch.rows()[i].qty);
                CHECK(stream.rows()[i].pnl == batch.rows()[i].pnl);
            }
            CHECK(stream.physical_position().signed_units
                  == batch.physical_position().signed_units);
        }
    }
}

// ── 7. The tick route keeps its refusal ─────────────────────────────────
// E3 moves the margin model onto the cursor's rate; it does not move
// active_account_currency_fx(), which is what every SCRIPT-VISIBLE conversion
// reads — open_trade_profit(), marked_equity(), the equity curve. On the tick
// route the observation hook runs before its print has moved that clock, so
// those readers would answer on a rate the print has already left behind.
// That is what N6's refusal guards, and it is unrelated to the check point's
// own conversion, so the refusal stays.
void the_tick_route_keeps_its_refusal() {
    auto spec = clock_spec("fx-clock-tick-refusal");
    spec.margin = model();
    const NativeFxCurve curve{{T + kMinute + 30000}, {2.0}};
    const std::vector<Bar> warmup = {calm(0)};

    ClockHost host;
    begin(host, spec, curve);
    REQUIRE(host.stream_begin(warmup.data(), 1, "1", "1"));
    TradeTick tick{};
    tick.timestamp = T + kMinute + 40000;
    tick.price = 110.0;
    tick.quantity = 1.0;
    CHECK(!host.stream_push_tick(tick));
    CHECK(host.last_error() == "a declared native FX curve requires confirmed-bar stream input");
    CHECK(!host.stream_advance_time(T + 2 * kMinute));
    CHECK(host.last_error() == "a declared native FX curve requires confirmed-bar stream input");
}

// ── 8. The opening gate converts at its own point too (R5 lane E21) ─────
// The opening gate is the margin model's other half, and it has two sites.
// The CANDIDATE gate converts at its cursor: consume_matched_request presents
// the cursor's instant before it inspects and admits. The PLACEMENT gate runs
// when a Sized{SizeTime::AtAcceptance} is accepted, against the quantity the
// freeze computed at the acceptance point's rate — and it read the PRESENTED
// clock. In an applied callback drained at its script bar's calculation that
// is the bar's close coordinate, while the acceptance point is the opening
// print the fill landed on. These rows hold both sites to one rule: a gate
// converts at the instant its own point names, for the requirement, the
// marked equity it is compared with and the ticket netted from that equity,
// and the freeze takes its equity basis at the same instant as its rate.
//
// Hand arithmetic (point_value = 1, capital 1000, fraction f):
//   required(fx) = resulting_units * price * fx * f
//   equity(fx)   = 1000 + (price - average) * q * fx - open entry fees - ticket(fx)

// Transact openings at chosen script bars' calculations, and one kernel-sized
// opening submitted from the applied callback of a chosen fill: the frame whose
// coordinate stands behind the clock the engine presents.
struct AdmitHost final : Host {
    std::vector<std::pair<int, double>> entries;  // (script bar, units)
    std::optional<no::Sized> sized;
    std::size_t sized_after = 0;                  // which applied fill, 0-based
    int bars = 0;
    std::size_t applied = 0;
    std::optional<no::SubmitResult> placed;
    std::int64_t acceptance_ms = 0;
    std::int64_t presented_ms = 0;
    std::int64_t presented_after_ms = 0;          // the clock once submit returned

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        for (const auto& entry : entries) {
            if (entry.first == bars) (void)put(*this, tx(entry.second, "entry"));
        }
        ++bars;
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(event, context);
        if (!sized || placed || applied++ != sized_after) return;
        acceptance_ms = context.coordinate.effective_time_ms;
        presented_ms = current_bar_.timestamp;
        no::Request request;
        request.intent = *sized;
        request.label = "sized";
        placed = submit(request);
        presented_after_ms = current_bar_.timestamp;
    }

    double rate_at(std::int64_t at_ms) const { return account_currency_fx_at(at_ms); }
    std::vector<no::MatchRejectedEvent> sized_rejections() const {
        std::vector<no::MatchRejectedEvent> out;
        for (const auto& event : events<no::MatchRejectedEvent>(*this)) {
            if (event.request().label == "sized") out.push_back(event);
        }
        return out;
    }
    std::optional<no::ExecutionAppliedEvent> sized_fill() const {
        for (const auto& event : events<no::ExecutionAppliedEvent>(*this)) {
            if (event.request().label == "sized") return event;
        }
        return std::nullopt;
    }
};

// Priced at the acceptance point's own print (SizePrice::Resolved).
no::Sized at_acceptance(no::SizeBasis basis) {
    no::Sized sized;
    sized.side = no::Side::Long;
    sized.basis = basis;
    sized.time = no::SizeTime::AtAcceptance;
    return sized;
}

void staged_series_prices_each_calculation_at_its_close() {
    ClockHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        no::Request order;
        order.intent = at_acceptance(no::CashValue{400.0});
        order.label = "cash";
        (void)put(h, order);
    };
    auto spec = clock_spec("staged-calculation-rate");
    spec.margin = model(NativeLiquidationCheck::CalculationOnly);
    const std::int64_t times[] = {T + kMinute, T + 2 * kMinute};
    const double rates[] = {2.0, 3.0};
    REQUIRE(host.set_account_currency_fx_series(times, rates, 2));
    run_bars(host, spec, std::nullopt, {calm(0), calm(1), calm(2)});

    // At +1, 400 cash buys two units at 100 and rate two.
    // Both later calculations require half of 2 * 100 * 3.
    CHECK(host.physical_position().signed_units == 2.0);
    const auto views = host.measured(NativeMarginCheckKind::Calculation);
    REQUIRE(views.size() == 2);
    CHECK(views[0].required == 300.0);
    CHECK(views[1].required == 300.0);
}

// A model whose per-side initial is positive, so it gates openings itself;
// its maintenance line stays far from every book below.
NativeMarginModel gated_model(double initial) {
    auto m = model();
    m.initial_long = initial;
    m.initial_short = initial;
    m.maintenance_long = 0.1;
    m.maintenance_short = 0.1;
    return m;
}

// P4's geometry again: LONG 15 fills on bar 1's opening print (T+1m), and the
// curve steps to 2.5 at T+2m — the clock presented while that fill's applied
// callback runs. The callback places Sized{CashValue 500}: 500 / (100 * 1.0)
// = 5 frozen units on 15 held.
//   at the point T+1m : 20 * 100 * 1.0 * 0.4 =  800 <= 1000, placed
//   at the clock T+2m : 20 * 100 * 2.5 * 0.4 = 2000 >  1000, PlacementAdmission
// The candidate then matches at T+2m, after the step, and ITS gate refuses the
// same book there with its own reason: each site on its own point's rate.
void placement_gate_step_up(const char* key, bool model_spelling) {
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), calm(3)};
    const NativeFxCurve curve{{T + 2 * kMinute}, {2.5}};
    auto spec = clock_spec(key);
    if (model_spelling) {
        spec.margin = gated_model(0.4);
    } else {
        spec.initial_margin_fraction = 0.4;
    }

    AdmitHost host;
    host.entries = {{0, 15.0}};
    host.sized = at_acceptance(no::CashValue{500.0});
    run_bars(host, spec, curve, bars);

    REQUIRE(host.placed.has_value());
    CHECK(host.acceptance_ms == T + kMinute);
    CHECK(host.presented_ms == T + 2 * kMinute);
    near(host.rate_at(host.acceptance_ms), 1.0);
    near(host.rate_at(host.presented_ms), 2.5);
    CHECK(host.placed->status == no::SubmitStatus::Accepted);
    CHECK(!host.placed->reason.has_value());
    // The callback still stands on the clock it was presented once submit
    // has returned. With the rate threaded, nothing on the submit path writes
    // that clock at all, so this now holds trivially; section 11 is the row
    // that fails if a write comes back, even one restored before submit
    // returns.
    CHECK(host.presented_after_ms == host.presented_ms);

    const auto rejected = host.sized_rejections();
    REQUIRE(rejected.size() == 1);
    CHECK(rejected[0].reason == no::MatchRejectReason::InitialMargin);
    CHECK(rejected[0].cursor.point.effective_time_ms == T + 2 * kMinute);
    CHECK(!host.sized_fill().has_value());
    near(host.physical_position().signed_units, 15.0);
    CHECK(events<no::MarginCallEvent>(host).empty());
}

void placement_gate_converts_at_its_acceptance_point() {
    placement_gate_step_up("fx-admit-step-up", false);
}

void the_model_spelling_takes_the_same_gate() {
    placement_gate_step_up("fx-admit-step-up-model", true);
}

// The other direction: the clock's rate is LOWER than the point's, so reading
// it admits a book the account cannot fund where the command was accepted.
// LONG 5 fills at T+1m, where the curve already stands at 2.5
// (5 * 100 * 2.5 * 0.4 = 500 <= 1000); it steps back to 1.0 at T+2m.
// Sized{CashValue 1500} freezes 1500 / (100 * 2.5) = 6 units:
//   at the point T+1m : 11 * 100 * 2.5 * 0.4 = 1100 > 1000, PlacementAdmission
//   at the clock T+2m : 11 * 100 * 1.0 * 0.4 =  440, placed and filled
void placement_gate_refuses_what_its_point_cannot_fund() {
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), calm(3)};
    const NativeFxCurve curve{{T + kMinute, T + 2 * kMinute}, {2.5, 1.0}};
    auto spec = clock_spec("fx-admit-step-down");
    spec.initial_margin_fraction = 0.4;

    AdmitHost host;
    host.entries = {{0, 5.0}};
    host.sized = at_acceptance(no::CashValue{1500.0});
    run_bars(host, spec, curve, bars);

    REQUIRE(host.placed.has_value());
    near(host.rate_at(host.acceptance_ms), 2.5);
    near(host.rate_at(host.presented_ms), 1.0);
    CHECK(host.placed->status == no::SubmitStatus::Rejected);
    REQUIRE(host.placed->reason.has_value());
    CHECK(*host.placed->reason == no::RequestRejectReason::PlacementAdmission);
    CHECK(!host.placed->handle.has_value());
    CHECK(!host.sized_fill().has_value());
    near(host.physical_position().signed_units, 5.0);
}

// Both terms, not just the requirement. LONG 10 at 100 (T+1m), bar 1 closes
// at 120, LONG 1 at 120 on bar 2's opening print (T+2m) — the acceptance
// point, while the clock presents T+3m. The curve is 2.0 at T+2m and 1.0 from
// T+3m. Sized{CashValue 120} freezes 120 / (120 * 2.0) = 0.5 units:
//   required 11.5 * 120 * 2.0 * 0.5 = 1380
//   equity at the point  1000 + (120 - 100) * 10 * 2.0 = 1400: placed
//   equity at the clock  1000 + (120 - 100) * 10 * 1.0 = 1200 would refuse it
// (This row alone does not move with the defect: the clock read BOTH terms at
// 1.0, 690 against 1200. It fails a fix that moves the requirement only.)
void placement_gate_takes_its_equity_at_its_point() {
    const std::vector<Bar> bars = {calm(0), ohlc(1, 100.0, 120.0, 100.0, 120.0),
                                   calm(2, 120.0), calm(3, 120.0), calm(4, 120.0)};
    const NativeFxCurve curve{{T + 2 * kMinute, T + 3 * kMinute}, {2.0, 1.0}};
    auto spec = clock_spec("fx-admit-equity");
    spec.initial_margin_fraction = 0.5;

    AdmitHost host;
    host.entries = {{0, 10.0}, {1, 1.0}};
    host.sized = at_acceptance(no::CashValue{120.0});
    host.sized_after = 1;
    run_bars(host, spec, curve, bars);

    REQUIRE(host.placed.has_value());
    CHECK(host.acceptance_ms == T + 2 * kMinute);
    CHECK(host.presented_ms == T + 3 * kMinute);
    near(host.rate_at(host.acceptance_ms), 2.0);
    near(host.rate_at(host.presented_ms), 1.0);
    CHECK(host.placed->status == no::SubmitStatus::Accepted);
    const auto fill = host.sized_fill();
    REQUIRE(fill.has_value());
    near(fill->opened_units, 0.5);
    near(host.physical_position().signed_units, 11.5);
}

// The paid ticket keeps the rate at the opening.
// LONG 5 at 100 (T+1m, rate 1.0) paid 100 * 5 * 1.0 * 1 % = 5, so the equity is
// 995; the curve steps to 3.0 at T+2m. Sized{CashValue 1450} freezes 14.5 units:
//   required 19.5 * 100 * 1.0 * 0.5 = 975
// The inspected fee is 14.5 at acceptance. At the next event the
// requirement of 2925 exceeds the 951.5 left after the new ticket.
void placement_gate_nets_its_ticket_at_its_point() {
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), calm(3)};
    const NativeFxCurve curve{{T + 2 * kMinute}, {3.0}};
    auto spec = clock_spec("fx-admit-ticket");
    spec.fee_kind = NativeFeeKind::Percent;
    spec.fee_value = 1.0;
    spec.initial_margin_fraction = 0.5;

    AdmitHost host;
    host.entries = {{0, 5.0}};
    host.sized = at_acceptance(no::CashValue{1450.0});
    run_bars(host, spec, curve, bars);

    REQUIRE(host.placed.has_value());
    near(host.rate_at(host.acceptance_ms), 1.0);
    near(host.rate_at(host.presented_ms), 3.0);
    CHECK(host.placed->status == no::SubmitStatus::Accepted);
    const auto rejected = host.sized_rejections();
    REQUIRE(rejected.size() == 1);
    CHECK(rejected[0].reason == no::MatchRejectReason::InitialMargin);
    near(host.physical_position().signed_units, 5.0);
}

void crossed_limits_use_the_execution_price() {
    auto s = clock_spec("limit-funds");
    s.initial_capital = 100;
    s.initial_margin_fraction = 1;
    for (bool activate : {false, true}) {
        Host host;
        host.calculation = [activate](Host& book) {
            if (book.calculations != 1) return;
            auto buy = tx(2);
            if (activate) buy.trigger = no::StopLimit{101, 40};
            else buy.trigger = no::Limit{40};
            const auto placed = book.submit(buy);
            // An explicit quantity reaches the candidate gate at its own price.
            CHECK(placed.status == no::SubmitStatus::Accepted);
        };
        run_bars(host, s, std::nullopt, {calm(0), ohlc(1, 100, 102, 39, 40)});
        // Two at 40 fit the broker's 100 at execution.
        CHECK(host.physical_position().signed_units == 2);
        CHECK(events<no::MatchRejectedEvent>(host).empty());
    }
}

void frozen_units_are_checked_at_acceptance() {
    Host host;
    auto s = clock_spec("call-funds");
    s.initial_capital = 100;
    s.initial_margin_fraction = 1;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        // Only a size frozen at acceptance is checked at placement.
        const auto placed = book.submit(no::Request{at_acceptance(no::CashValue{200}), "buy", ""});
        CHECK(placed.reason == no::RequestRejectReason::PlacementAdmission);
        CHECK(book.native_working_requests().empty());
    };
    run_bars(host, s, std::nullopt, {calm(0), calm(1)});
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void a_sub_unit_addition_is_refused() {
    Host host;
    auto s = clock_spec("small-addition");
    s.initial_capital = 200;
    s.fee_value = 100;
    s.initial_margin_fraction = 1;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(1)));
        // derived from rule 18 and the 1e-8 unit
        const auto result = book.submit(tx(0x1p-55));
        CHECK(result.status == no::SubmitStatus::Rejected && !result.handle);
        CHECK(result.reason == no::RequestRejectReason::InvalidQuantity);
        CHECK(book.native_working_requests().empty());
    };
    run_bars(host, s, std::nullopt, {calm(0)});
    CHECK(host.physical_position().signed_units == 1);
}

void an_activated_limit_already_inside_its_price() {
    Host host;
    auto s = clock_spec("limit-activation");
    s.initial_capital = 106;
    s.initial_margin_fraction = 0.5;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(1)));
        auto buy = tx(1);
        buy.trigger = no::StopLimit{110, 112};
        put(book, buy);
    };
    // Repricing both units at 1.10 would require 121 against 117.
    run_bars(host, s, NativeFxCurve{{T + kMinute}, {1.10}},
             {calm(0), ohlc(1, 100, 111, 100, 110)});
    // The broker checks the resulting notional at the activation event.
    CHECK(host.physical_position().signed_units == 1);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 1);
    CHECK(rejected.front().reason == no::MatchRejectReason::InitialMargin);
}

void a_payment_uses_the_opening_rate() {
    Host host;
    auto s = clock_spec("payment-clock", "3");
    s.input_tf = "3";
    s.fee_kind = NativeFeeKind::Percent;
    s.fee_value = 1;
    IntrabarPath::lower_tf path;
    path.tf = "1";
    path.bars = {calm(0), calm(1), calm(2), calm(3), calm(4), ohlc(5, 99, 101, 99, 100)};
    s.intrabar.value = path;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        auto order = tx(1);
        order.trigger = no::Stop{101};
        put(book, order);
    };
    run_bars(host, s, NativeFxCurve{{T + 4 * kMinute}, {1.05}},
             {calm(0), ohlc(3, 100, 101, 99, 100)});
    REQUIRE(host.lots().size() == 1);
    // A rate change inside the interval takes effect at the next open.
    near(host.lots().front().entry_commission_account, 101 * 0.01);
}

void a_small_remainder_uses_the_book_quantity() {
    for (const auto step : {0.01, 0.0}) {
        Host host;
        auto s = clock_spec("cut-or-turn");
        // The resulting cent of exposure costs one, plus the current ticket.
        s.initial_capital = 20000000001.50;
        s.fee_value = 0.25;
        s.initial_margin_fraction = 0.5;
        if (step) s.quantity_grid = step;
        host.calculation = [step](Host& book) {
            if (book.calculations == 1) apply(book, put(book, tx(100000000)));
            if (book.calculations == 2) {
                const auto amount = step ? no::Transact{-99999999.99}
                                         : no::Transact::sum(-100000000, -0.01);
                put(book, no::Request{amount, "sell", ""});
            }
        };
        run_bars(host, s, std::nullopt, {calm(0, 400), calm(1, 200), calm(2, 200)});
        // The reduction and the turn preserve a cent on opposite sides.
        CHECK(host.physical_position().signed_units == (step ? 0.01 : -0.01));
    }
}

void resolved_terms_set_the_whole_opening() {
    struct Turn final : Host {
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            if (std::holds_alternative<no::Sized>(facts.definition->request.intent))
                terms.shape = no::OpeningShape::ReverseTo;
            return terms;
        }
    } host;
    auto s = clock_spec("resolved-target");
    s.initial_capital = 150;
    s.initial_margin_fraction = 1;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(1)));
        auto sell = at_acceptance(no::CashValue{200});
        sell.side = no::Side::Short;
        put(book, no::Request{sell, "turn", ""});
    };
    // The target costs 100 against 100 when it is resolved at the fill.
    run_bars(host, s, std::nullopt, {calm(0), calm(1, 50)});
    CHECK(host.physical_position().signed_units == -2);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void each_partial_fill_uses_the_bound_total() {
    Host host;
    auto s = clock_spec("partial-size");
    // At the second fill 325 carries both units at 150.
    s.initial_capital = 275;
    s.initial_margin_fraction = 1;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        no::Sized buy;
        buy.price = no::SizePrice::Signal;
        buy.basis = no::CashValue{200};
        no::Request request{buy, "two", ""};
        request.capacity = no::PointBudget{1};
        put(book, request);
    };
    run_bars(host, s, std::nullopt, {calm(0), ohlc(1, 100, 150, 100, 150), calm(2, 150)});
    CHECK(host.physical_position().signed_units == 2);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void placement_uses_executable_levels() {
    Host host;
    auto s = clock_spec("placement-levels");
    s.initial_capital = 100.005;
    s.initial_margin_fraction = 1;
    s.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        auto sell = tx(-1);
        sell.trigger = no::Limit{100.001};
        auto pair = sell;
        pair.trigger = no::StopLimit{99, 100.001};
        auto buy = tx(1);
        buy.trigger = no::Stop{100.001};
        // All three explicit orders wait for an actual execution price.
        for (const auto& request : {sell, pair, buy})
            CHECK(book.submit(request).status == no::SubmitStatus::Accepted);
        CHECK(book.native_working_requests().size() == 3);
    };
    run_bars(host, s, std::nullopt, {calm(0)});
}

void admission_prices_each_side_on_the_declared_tick() {
    auto s = clock_spec("first-price");
    s.initial_capital = 100.005;
    s.initial_margin_fraction = 1;
    for (auto mode : {NativePriceGrid::None, NativePriceGrid::QuantizeFillsAndTriggers}) {
        s.price_grid = mode;
        Host host;
        host.set_syminfo_metadata("pricescale", 100);
        host.calculation = [](Host& book) {
            if (book.calculations != 1) return;
            auto buy = tx(1);
            buy.trigger = no::Stop{100.001};
            CHECK(book.submit(buy).status == no::SubmitStatus::Accepted);
            auto sell = tx(-1);
            sell.trigger = no::Limit{100.0000005};
            CHECK(book.submit(sell).status == no::SubmitStatus::Accepted);
        };
        run_bars(host, s, std::nullopt, {calm(0)});
    }

    // A native request uses the run's tick. Metadata alone cannot
    // turn placement into an opening-margin inspection.
    s.price_tick = .125;
    for (int scale : {1000, 8}) {
        Host host;
        host.set_syminfo_metadata("pricescale", scale);
        host.calculation = [](Host& book) {
            if (book.calculations != 1) return;
            auto buy = tx(1);
            buy.trigger = no::Stop{100.00001};
            const auto placed = book.submit(buy);
            CHECK(placed.status == no::SubmitStatus::Accepted);
        };
        run_bars(host, s, std::nullopt, {calm(0)});
    }
}

void deferred_quantity_uses_the_candidate_mark() {
    Host host;
    auto s = clock_spec("deferred-funds");
    s.initial_capital = 100;
    s.initial_margin_fraction = 0.5;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(1)));
        no::Sized add;
        add.price = no::SizePrice::Signal;
        add.basis = no::CashValue{100};
        put(book, no::Request{add, "add", ""});
    };
    run_bars(host, s, std::nullopt, {calm(0), calm(1, 110)});
    // The first unit's gain leaves 110 to carry two at half margin.
    CHECK(host.physical_position().signed_units == 2);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void opening_depends_on_the_position_at_execution() {
    auto s = clock_spec("opposite-funds");
    s.initial_capital = 150;
    s.initial_margin_fraction = 1;
    Host turn;
    turn.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(1)));
        no::Sized sell;
        sell.side = no::Side::Short;
        sell.price = no::SizePrice::Signal;
        sell.basis = no::CashValue{200};
        put(book, no::Request{sell, "turn", ""});
        apply(book, put(book, flat()));
    };
    run_bars(turn, s, std::nullopt, {calm(0), calm(1, 80)});
    // Flat at the fill: both units would open, and 160 exceeds 150.
    CHECK(turn.physical_position().signed_units == 0);
    const auto refused = events<no::MatchRejectedEvent>(turn);
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
    Host cut;
    cut.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(3)));
        put(book, tx(-1));
        apply(book, put(book, flat()));
    };
    run_bars(cut, s, std::nullopt, {calm(0, 50), calm(1, 149)});
    // From flat the one-unit sale needs only 149.
    CHECK(cut.physical_position().signed_units == -1);
    CHECK(events<no::MatchRejectedEvent>(cut).empty());

    // A reduction opens nothing. No initial requirement applies.
    auto side = clock_spec("held-side");
    side.initial_capital = 100;
    side.margin = gated_model(0.5);
    side.margin->initial_short = 0;
    Host held;
    held.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(3)));
        put(book, tx(-1));
    };
    run_bars(held, side, std::nullopt, {calm(0, 50), calm(1, 101)});
    CHECK(held.physical_position().signed_units == 2);
    CHECK(events<no::MatchRejectedEvent>(held).empty());
}

void call_uses_the_printed_tick_and_acceptance_rate() {
    auto s = clock_spec("call-basis");
    s.initial_margin_fraction = 1;
    AdmitHost tick;
    tick.entries = {{0, 1}};
    s.initial_capital = 100;
    s.fee_value = 1;
    run_bars(tick, s, std::nullopt, {calm(0, 100.004), calm(1)});
    // The execution ticket leaves 99, short of the required 100.
    CHECK(tick.physical_position().signed_units == 0);
    Host rate;
    rate.calculation = [](Host& book) {
        if (book.calculations == 1)
            put(book, no::Request{at_acceptance(no::CashValue{100}), "freeze", ""});
    };
    s.fee_value = 0;
    s.initial_capital = 250;
    const NativeFxCurve curve{{T + 30000}, {2}};
    run_bars(rate, s, curve, {calm(0), calm(1)});
    // The step precedes acceptance: 100 cash buys half a unit at rate two.
    CHECK(rate.physical_position().signed_units == 0.5);
}

void stop_uses_the_opening_rate() {
    Host host;
    auto s = clock_spec("stop-rate", "3");
    s.input_tf = "3";
    s.initial_capital = 107;
    s.initial_margin_fraction = 0.5;
    s.fee_value = 2;
    IntrabarPath::lower_tf path;
    path.tf = "1";
    path.bars = {calm(0), calm(1), calm(2), calm(3), calm(4), ohlc(5, 100, 111, 100, 110)};
    s.intrabar.value = path;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(1)));
        auto add = tx(1);
        add.trigger = no::Stop{110};
        put(book, add);
    };
    const NativeFxCurve curve{{T + 4 * kMinute}, {1.05}};
    run_bars(host, s, curve, {calm(0), ohlc(3, 100, 111, 100, 110)});
    // At the opening rate, 107 + 10 - 2 - 2 covers 2 * 110 * 0.5.
    CHECK(host.physical_position().signed_units == 2);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void reversal_preserves_the_exact_target() {
    Host host;
    auto s = clock_spec("turn-funds");
    // Fund both tickets and exactly one unit of margin on the new side.
    s.initial_capital = 20000000001.50;
    s.fee_value = 0.25;
    s.initial_margin_fraction = 0.5;
    host.calculation = [](Host& book) {
        if (book.calculations == 1) apply(book, put(book, tx(100000000)));
        if (book.calculations == 2)
            put(book, no::Request{no::ReverseTo{-0.01}, "turn", ""});
    };
    run_bars(host, s, std::nullopt, {calm(0, 400), calm(1, 200), calm(2, 200)});
    CHECK(host.physical_position().signed_units == -0.01);
}

void signal_units_keep_the_calls_equity_and_rate() {
    auto s = clock_spec("signal-units");
    s.initial_capital = 1100;
    s.quantity_grid = 1;
    for (auto price : {no::SizePrice::Signal, no::SizePrice::SignalOnTick}) {
        Host host;
        host.calculation = [price](Host& h) {
            if (h.calculations == 1) apply(h, put(h, tx(10)));
            if (h.calculations != 2) return;
            no::Sized add{no::Side::Long, no::EquityFraction{0.5}, no::SizeTime::AtMatch, price};
            put(h, no::Request{add, "add", ""});
        };
        run_bars(host, s, NativeFxCurve{{T + 2 * kMinute}, {2}},
                 {calm(0, 80), calm(1), calm(2)});
        // At +2 the gain is 10 * (100 - 80) * 2. Half of 1500 buys
        // three whole units at 100 and rate two.
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 2);
        CHECK(fills.back().opened_units == 3);
    }
}

// The freeze's own equity basis. The same two lots with no margin at all, and
// the curve stepping to 3.0 at T+3m, the clock of the second fill's callback.
// Sized{EquityFraction 0.5}:
//   at the point  (1000 + 20 * 10 * 1.0) * 0.5 = 600 -> 600 / (120 * 1.0) = 5
//   at the clock  (1000 + 20 * 10 * 3.0) * 0.5 = 800 -> 6.67 units, frozen
//                 against the point's rate: an equity of one instant divided
//                 by the rate of another
void the_freeze_takes_its_equity_at_the_same_point() {
    const std::vector<Bar> bars = {calm(0), ohlc(1, 100.0, 120.0, 100.0, 120.0),
                                   calm(2, 120.0), calm(3, 120.0), calm(4, 120.0)};
    const NativeFxCurve curve{{T + 3 * kMinute}, {3.0}};
    auto spec = clock_spec("fx-freeze-equity");

    AdmitHost host;
    host.entries = {{0, 10.0}, {1, 1.0}};
    host.sized = at_acceptance(no::EquityFraction{0.5});
    host.sized_after = 1;
    run_bars(host, spec, curve, bars);

    REQUIRE(host.placed.has_value());
    near(host.rate_at(host.acceptance_ms), 1.0);
    near(host.rate_at(host.presented_ms), 3.0);
    CHECK(host.placed->status == no::SubmitStatus::Accepted);
    const auto fill = host.sized_fill();
    REQUIRE(fill.has_value());
    near(fill->opened_units, 5.0);
    near(host.physical_position().signed_units, 16.0);
}

// With no curve the point and the clock are one rate, so the gate and the
// freeze decide exactly what they always did: 500 / (100 * fx) units on 5
// held owe (5 * 100 * fx + 500) * 0.4 = 200 * fx + 200 <= 1000, placed and filled.
void a_gate_without_a_curve_is_untouched() {
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), calm(3)};
    for (const double account_fx : {1.0, 2.5}) {
        auto spec = clock_spec(account_fx == 1.0 ? "fx-admit-bare-1" : "fx-admit-bare-25");
        spec.account_fx = account_fx;
        spec.initial_margin_fraction = 0.4;
        AdmitHost host;
        host.entries = {{0, 5.0}};
        host.sized = at_acceptance(no::CashValue{500.0});
        run_bars(host, spec, std::nullopt, bars);
        REQUIRE(host.placed.has_value());
        CHECK(host.acceptance_ms < host.presented_ms);
        near(host.rate_at(host.acceptance_ms), account_fx);
        near(host.rate_at(host.presented_ms), account_fx);
        CHECK(host.placed->status == no::SubmitStatus::Accepted);
        const auto fill = host.sized_fill();
        REQUIRE(fill.has_value());
        near(fill->opened_units, 500.0 / (100.0 * account_fx));
    }
}

// A confirmed-bar stream accepts the command at the same point with the same
// clock standing, so it decides exactly what the batch decides.
void the_stream_gate_decides_what_the_batch_decides() {
    struct Row {
        const char* key;
        double held;
        double cash;
        NativeFxCurve curve;
    };
    const std::vector<Row> rows = {
        {"fx-admit-twin-up", 15.0, 500.0, NativeFxCurve{{T + 2 * kMinute}, {2.5}}},
        {"fx-admit-twin-down", 5.0, 1500.0,
         NativeFxCurve{{T + kMinute, T + 2 * kMinute}, {2.5, 1.0}}},
    };
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), calm(3)};
    for (const auto& row : rows) {
        auto spec = clock_spec(row.key);
        spec.initial_margin_fraction = 0.4;
        AdmitHost batch;
        batch.entries = {{0, row.held}};
        batch.sized = at_acceptance(no::CashValue{row.cash});
        run_bars(batch, spec, row.curve, bars);
        REQUIRE(batch.placed.has_value());
        for (const int n_warmup : {1, 3}) {
            AdmitHost stream;
            stream.entries = {{0, row.held}};
            stream.sized = at_acceptance(no::CashValue{row.cash});
            stream_bars(stream, spec, row.curve, bars, n_warmup);
            REQUIRE(stream.placed.has_value());
            CHECK(stream.acceptance_ms == batch.acceptance_ms);
            CHECK(stream.presented_ms == batch.presented_ms);
            CHECK(stream.placed->status == batch.placed->status);
            CHECK(stream.placed->reason == batch.placed->reason);
            CHECK(stream.sized_rejections().size() == batch.sized_rejections().size());
            CHECK(stream.sized_fill().has_value() == batch.sized_fill().has_value());
            CHECK(stream.physical_position().signed_units
                  == batch.physical_position().signed_units);
        }
    }
}

// ── 9. One marked equity, one implementation (R5 lane E21) ──────────────
// BacktestEngine::marked_equity_at(price, fx) is the kernel's only spelling
// of the account's marked equity: marked_equity(price) is that function at
// the chart's opening rate, and the margin model's equity is that function
// at its check point's rate. With one implementation, the bit-for-bit pins in
// sections 3 and 5 compare a function with itself wherever the two rates
// agree, so they can no longer see a second implementation drifting. This
// row can: it reads the kernel's own sources (comments stripped) and fails
// if the arithmetic is spelled anywhere else again.
std::string read_text(const std::string& path) {
    std::ifstream input(path);
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

// Code only: comments blanked, string and character literals kept, so a
// sentence naming a function is never read as the function.
std::string code_of(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const char next = i + 1 < text.size() ? text[i + 1] : '\0';
        if (c == '/' && next == '/') {
            while (i < text.size() && text[i] != '\n') ++i;
            out.push_back('\n');
        } else if (c == '/' && next == '*') {
            i += 2;
            while (i + 1 < text.size() && !(text[i] == '*' && text[i + 1] == '/')) ++i;
            ++i;
            out.push_back(' ');
        } else if (c == '"' || c == '\'') {
            out.push_back(c);
            for (++i; i < text.size() && text[i] != c; ++i) {
                out.push_back(text[i]);
                if (text[i] == '\\' && i + 1 < text.size()) out.push_back(text[++i]);
            }
            if (i < text.size()) out.push_back(c);
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string squeezed(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') out.push_back(c);
    }
    return out;
}

std::size_t occurrences(const std::string& text, const std::string& needle) {
    std::size_t count = 0;
    for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
        ++count;
    }
    return count;
}

// The body of the one definition whose head starts with `head`, braces
// matched; nullopt when there is no such definition or more than one.
std::optional<std::string> body_of(const std::string& code, const std::string& head) {
    const auto at = code.find(head);
    if (at == std::string::npos || code.find(head, at + 1) != std::string::npos) {
        return std::nullopt;
    }
    const auto open = code.find('{', at);
    if (open == std::string::npos || code.find(';', at) < open) return std::nullopt;
    int depth = 0;
    for (auto i = open; i < code.size(); ++i) {
        if (code[i] == '{') ++depth;
        if (code[i] == '}' && --depth == 0) return code.substr(open + 1, i - open - 1);
    }
    return std::nullopt;
}

bool ends_with(const std::string& text, const std::string& tail) {
    return text.size() >= tail.size()
        && text.compare(text.size() - tail.size(), tail.size(), tail) == 0;
}

void one_marked_equity_implementation() {
#ifdef PINEFORGE_E21_KERNEL_FILES
    std::vector<std::string> paths;
    const std::string joined = PINEFORGE_E21_KERNEL_FILES;
    for (std::size_t start = 0; start <= joined.size();) {
        const auto bar = joined.find('|', start);
        const auto piece = joined.substr(start, bar == std::string::npos ? std::string::npos
                                                                         : bar - start);
        if (!piece.empty()) paths.push_back(piece);
        if (bar == std::string::npos) break;
        start = bar + 1;
    }
    // A vacuous pass would be worse than a failure.
    REQUIRE(paths.size() >= 40);
    std::size_t definitions = 0;       // out-of-line `X::marked_equity_at(` heads
    std::size_t twins = 0;             // any rate-explicit spelling on a non-engine owner
    std::size_t declarations = 0;      // engine.hpp's one member declaration
    std::string engine_execution, consumer;
    for (const auto& path : paths) {
        const std::string code = code_of(read_text(path));
        REQUIRE(!code.empty());
        const std::string flat = squeezed(code);
        definitions += occurrences(code, "::marked_equity_at(");
        twins += occurrences(flat, "marked_equity_at(constBacktestEngine&");
        twins += occurrences(flat, "NativeExecutionConsumer::marked_equity_at");
        if (ends_with(path, "/include/pineforge/engine.hpp")) {
            declarations += occurrences(flat, "doublemarked_equity_at(doubleprice,doublefx)const;");
        }
        if (ends_with(path, "/src/engine_execution.cpp")) engine_execution = code;
        if (ends_with(path, "/src/native_execution_consumer.cpp")) consumer = code;
    }
    REQUIRE(!engine_execution.empty());
    REQUIRE(!consumer.empty());
    CHECK(definitions == 1);
    CHECK(occurrences(engine_execution, "BacktestEngine::marked_equity_at(") == 1);
    CHECK(twins == 0);
    CHECK(declarations == 1);

    // The accessor is the one implementation at the chart's opening rate,
    // and nothing else.
    const auto accessor = body_of(engine_execution,
                                  "double BacktestEngine::marked_equity(double price) const");
    REQUIRE(accessor.has_value());
    CHECK(squeezed(*accessor) == "returnmarked_equity_at(price,active_account_currency_fx());");

    // The margin model's equity is the same function at its check point's rate.
    const auto margin = body_of(consumer, "double NativeExecutionConsumer::margin_equity(");
    REQUIRE(margin.has_value());
    CHECK(occurrences(squeezed(*margin), "engine.marked_equity_at(mark,fx)") == 1);
#else
    std::printf("  PINEFORGE_E21_KERNEL_FILES is undefined\n");
    CHECK(false);
#endif
}

// ── 10. The settlement inspection takes its rate (R5 lane E21) ──────────
// Two of the placement gate's three FX-bearing terms are the engine's pure
// settlement inspection: the resulting notional and the quoted charges. So
// the inspection takes the rate from its caller
// (BacktestEngine::inspect_native_settlement_scoped_at) and reads no clock;
// inspect_native_settlement_scoped() uses the opening rate of the fill's
// bar. Percent fee 1 %, LONG 5 at 100 held, a
// 14.5-unit opening inspected from the entry's applied callback, whose clock
// (T+2m) stands on the curve's 3.0 while its point (T+1m) stood on 1.0:
//   at 1.0 : notional 19.5 * 100 * 1.0 = 1950, ticket 100 * 14.5 * 1.0 * 1 % = 14.5
//   at 3.0 : notional 5850, ticket 43.5 -- the clock's own inspection
struct InspectHost final : Host {
    int bars = 0;
    bool inspected = false;
    std::int64_t presented_ms = 0;
    std::int64_t presented_after_ms = 0;
    ex::SettlementInspection at_point{};
    ex::SettlementInspection at_clock_rate{};
    ex::SettlementInspection at_clock{};

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        if (bars++ == 0) (void)put(*this, tx(5.0, "entry"));
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(event, context);
        if (inspected) return;
        inspected = true;
        presented_ms = current_bar_.timestamp;
        ex::Fill fill{};
        fill.price = 100.0;
        const order_action::Transact opening{14.5};
        at_point = inspect_native_settlement_scoped_at(
            opening, fill, ex::Book{}, account_currency_fx_at(context.coordinate.open_ms));
        at_clock_rate = inspect_native_settlement_scoped_at(
            opening, fill, ex::Book{}, account_currency_fx_at(presented_ms));
        at_clock = inspect_native_settlement_scoped(opening, fill, ex::Book{});
        presented_after_ms = current_bar_.timestamp;
    }
};

void the_inspection_converts_at_the_rate_it_is_given() {
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), calm(3)};
    const NativeFxCurve curve{{T + 2 * kMinute}, {3.0}};
    auto spec = clock_spec("fx-inspect-rate");
    spec.fee_kind = NativeFeeKind::Percent;
    spec.fee_value = 1.0;

    InspectHost host;
    run_bars(host, spec, curve, bars);
    REQUIRE(host.inspected);
    CHECK(host.presented_ms == T + 2 * kMinute);
    CHECK(host.at_point.status == ex::Status::Applied);
    CHECK(host.at_point.would_open);
    near(host.at_point.resulting_abs_units, 19.5);
    near(host.at_point.resulting_abs_notional, 1950.0);
    near(host.at_point.current_ticket, 14.5);
    near(host.at_clock_rate.resulting_abs_notional, 5850.0);
    near(host.at_clock_rate.current_ticket, 43.5);
    CHECK(host.at_clock.status == host.at_point.status);
    CHECK(host.at_clock.closed_units == host.at_point.closed_units);
    CHECK(host.at_clock.opened_units == host.at_point.opened_units);
    CHECK(host.at_clock.resulting_abs_units == host.at_point.resulting_abs_units);
    CHECK(host.at_clock.resulting_lot_count == host.at_point.resulting_lot_count);
    // The clock's own inspection IS the rate-explicit one at the clock's rate.
    CHECK(host.at_clock.resulting_abs_notional == host.at_clock_rate.resulting_abs_notional);
    CHECK(host.at_clock.current_ticket == host.at_clock_rate.current_ticket);
    CHECK(host.at_clock.would_open == host.at_point.would_open);
    CHECK(host.at_clock.incoming_short == host.at_point.incoming_short);
    // Asking for a rate moves no clock.
    CHECK(host.presented_after_ms == host.presented_ms);
}

// ── 11. Submitting a command touches no clock (R5 lane E21) ─────────────
// The placement gate's rate is threaded, never presented. E21's first design
// wrote the acceptance point's instant into the engine's bar clock around the
// acceptance block and restored it on exit, and every runtime row above stays
// green under that: nothing inside the block calls out, so no host ever sees
// the write. So this row reads the kernel's sources instead. The consumer's
// acceptance block takes the engine const and never names the bar clock or
// casts constness away; the submit and replace entries never name the bar
// clock; and every engine function the gate's inspection runs through is a
// const member that reads no clock at all -- it converts at the rate it is
// handed.
std::vector<std::pair<std::string, std::string>> definitions_of(const std::string& code,
                                                                 const std::string& head) {
    std::vector<std::pair<std::string, std::string>> out;  // (signature, body)
    for (auto at = code.find(head); at != std::string::npos; at = code.find(head, at + 1)) {
        const auto open = code.find('{', at);
        if (open == std::string::npos || code.find(';', at) < open) continue;
        int depth = 0;
        for (auto i = open; i < code.size(); ++i) {
            if (code[i] == '{') ++depth;
            if (code[i] == '}' && --depth == 0) {
                out.emplace_back(code.substr(at, open - at), code.substr(open + 1, i - open - 1));
                break;
            }
        }
    }
    return out;
}

void submitting_touches_no_clock() {
#ifdef PINEFORGE_E21_KERNEL_FILES
    std::string engine_execution, consumer;
    const std::string joined = PINEFORGE_E21_KERNEL_FILES;
    for (std::size_t start = 0; start <= joined.size();) {
        const auto bar = joined.find('|', start);
        const auto path = joined.substr(start, bar == std::string::npos ? std::string::npos
                                                                        : bar - start);
        if (ends_with(path, "/src/engine_execution.cpp")) engine_execution = code_of(read_text(path));
        if (ends_with(path, "/src/native_execution_consumer.cpp")) consumer = code_of(read_text(path));
        if (bar == std::string::npos) break;
        start = bar + 1;
    }
    REQUIRE(!engine_execution.empty());
    REQUIRE(!consumer.empty());

    for (const char* head : {"NativeExecutionConsumer::make_command_context(",
                             "NativeExecutionConsumer::admit_placement_units(",
                             "NativeExecutionConsumer::admit_opening_inspect("}) {
        const auto found = definitions_of(consumer, head);
        REQUIRE(found.size() == 1);
        const bool const_engine =
            squeezed(found[0].first).find("(constBacktestEngine&engine,") != std::string::npos;
        const bool names_clock = found[0].second.find("current_bar_") != std::string::npos;
        const bool casts = found[0].second.find("const_cast") != std::string::npos;
        if (!const_engine || names_clock || casts) {
            std::printf("  %s: const engine %d, names the bar clock %d, const_cast %d\n",
                        head, const_engine, names_clock, casts);
        }
        CHECK(const_engine);
        CHECK(!names_clock);
        CHECK(!casts);
    }
    for (const char* head : {"NativeExecutionConsumer::submit_with_surface(",
                             "NativeExecutionConsumer::replace_with_surface("}) {
        const auto found = definitions_of(consumer, head);
        REQUIRE(found.size() == 1);
        CHECK(found[0].second.find("current_bar_") == std::string::npos);
    }

    const std::pair<const char*, std::size_t> inspection[] = {
        {"BacktestEngine::inspect_native_settlement_scoped_at(", 1},
        {"BacktestEngine::inspect_with_membership(", 1},
        {"BacktestEngine::stage_native_settlement(", 2},
        {"BacktestEngine::finish_native_settlement_stage(", 1},
        {"BacktestEngine::quote_execution_commissions(", 1},
        {"BacktestEngine::inspect_native_settlement_stage(", 1},
        {"BacktestEngine::marked_equity_at(", 1},
    };
    for (const auto& row : inspection) {
        const auto found = definitions_of(engine_execution, row.first);
        REQUIRE(found.size() == row.second);
        for (const auto& definition : found) {
            CHECK(squeezed(definition.first).find(")const") != std::string::npos);
            CHECK(definition.second.find("current_bar_") == std::string::npos);
            CHECK(definition.second.find("active_account_currency_fx") == std::string::npos);
            CHECK(definition.second.find("const_cast") == std::string::npos);
        }
    }
#else
    std::printf("  PINEFORGE_E21_KERNEL_FILES is undefined\n");
    CHECK(false);
#endif
}

}  // namespace

int main() {
    test("applied check converts at its own fill", applied_check_converts_at_its_own_fill);
    test("both terms convert at the cursor", both_terms_convert_at_the_cursor);
    test("one opening quote for the account at close", the_close_uses_one_rate_for_the_account);
    test("terminal FX follows the price bar", the_terminal_quote_belongs_to_the_price_bar);
    test("every kind converts at its own cursor", every_kind_converts_at_its_own_cursor);
    test("the receipt converts at the fill it booked", the_receipt_converts_at_the_fill_it_booked);
    test("a run without a curve is untouched", a_run_without_a_curve_is_untouched);
    test("batch and stream take the same instants", stream_twin);
    test("the tick route keeps its refusal", the_tick_route_keeps_its_refusal);
    test("placement gate converts at its acceptance point",
         placement_gate_converts_at_its_acceptance_point);
    test("a staged series prices each calculation at its close",
         staged_series_prices_each_calculation_at_its_close);
    test("the model spelling takes the same gate", the_model_spelling_takes_the_same_gate);
    test("placement gate refuses what its point cannot fund",
         placement_gate_refuses_what_its_point_cannot_fund);
    test("placement gate takes its equity at its point",
         placement_gate_takes_its_equity_at_its_point);
    test("placement gate nets its ticket at its point",
         placement_gate_nets_its_ticket_at_its_point);
    test("a crossed limit uses its fill price", crossed_limits_use_the_execution_price);
    test("check frozen units before queuing", frozen_units_are_checked_at_acceptance);
    test("sub-unit addition is refused before placement", a_sub_unit_addition_is_refused);
    test("an activated limit needs margin", an_activated_limit_already_inside_its_price);
    test("fund the precise remainder", a_small_remainder_uses_the_book_quantity);
    test("fund the resolved target", resolved_terms_set_the_whole_opening);
    test("partial fills keep the bound size", each_partial_fill_uses_the_bound_total);
    test("placement checks the executable trigger", placement_uses_executable_levels);
    test("the first price uses directional ticks", admission_prices_each_side_on_the_declared_tick);
    test("deferred size uses the candidate mark", deferred_quantity_uses_the_candidate_mark);
    test("opening depends on the current position", opening_depends_on_the_position_at_execution);
    test("call tick and acceptance rate", call_uses_the_printed_tick_and_acceptance_rate);
    test("stop price uses the opening rate", stop_uses_the_opening_rate);
    test("paid fees use the opening rate", a_payment_uses_the_opening_rate);
    test("the turn keeps the target at equality", reversal_preserves_the_exact_target);
    test("signal units keep the equity and rate at the call", signal_units_keep_the_calls_equity_and_rate);
    test("the freeze takes its equity at the same point",
         the_freeze_takes_its_equity_at_the_same_point);
    test("a gate without a curve is untouched", a_gate_without_a_curve_is_untouched);
    test("the stream gate decides what the batch decides",
         the_stream_gate_decides_what_the_batch_decides);
    test("one marked equity, one implementation", one_marked_equity_implementation);
    test("the inspection converts at the rate it is given",
         the_inspection_converts_at_the_rate_it_is_given);
    test("submitting touches no clock", submitting_touches_no_clock);
    std::printf("E3 margin FX clock: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
