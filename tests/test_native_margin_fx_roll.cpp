/*
 * test_native_margin_fx_roll.cpp — audit gap lane N6, design row MG9: a step
 * of the run's declared NativeFxCurve can put the account into a margin call
 * of its own.
 *
 * The maintenance requirement Q * P * pv * fx * m is FX-bearing, so an account
 * can cross its maintenance line with every price exactly where it was. Each
 * price takes the rate of its own moment, declared or staged, and a bar's
 * close has the moment of the next opening. The machine decides at the new rate and
 * the host is told by on_native_margin_call after the liquidation fill. The check
 * points of the old host hooks (FxRoll, BarOpen, AfterApplied,
 * IntrabarSample) are gone, so the call is read from the notice, from the
 * fill whose origin is KernelLiquidation (its cursor is the call's cursor)
 * and from native_liquidation_price().
 *
 * Design row FP6 rides on the same clock: a curve declared through
 * configure_native_fx_curve is the run's immutable FX epoch, so a stream of
 * confirmed bars converts — and rolls — exactly as a batch of the same bars
 * does. The stream twin at the end runs every roll scenario both ways.
 *
 * No Pine twin lives here on purpose: the TU reaches no source header, so the
 * kernel-only build (PINEFORGE_BUILD_SOURCE_LAYER=OFF) runs every row.
 *
 * Hand arithmetic (point_value = 1, no fee, capital 1000, LONG 10 @ 100,
 * maintenance 0.5):
 *   equity(P, fx)   = 1000 + (P - 100) * 10 * fx
 *   required(P, fx) = 10 * P * fx * 0.5
 *   at P = 100      : equity = 1000 at every rate, required = 500 * fx
 *   fx = 1.0        : 500 <= 1000, no call
 *   fx = 2.5        : 1250 > 1000, a call with no price move
 *   restore         = (1250 - 1000) / (100 * 2.5 * 0.5) = 2 units
 *                     -> 8 left, required 1000 == equity 1000, restored
 *   level(fx)       = 200 * (fx - 1) / fx : 0 at fx = 1 (nothing rests),
 *                     100 at fx = 2, 120 at fx = 2.5
 */
#include "native_current_fixture.hpp"

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

constexpr int64_t kMinute = 60000;

Bar ohlc(int index, double open, double high, double low, double close) {
    return {open, high, low, close, 1.0, T + static_cast<int64_t>(index) * kMinute};
}

Bar calm(int index, double price = 100.0) { return ohlc(index, price, price, price, price); }

NativeRunSpec roll_spec(const char* key, const char* script = "1") {
    NativeRunSpec s;
    s.identity = {key, 1};
    s.input_tf = "1";
    s.script_tf = script;
    s.tickerid = "TEST:FXROLL";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 1000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    s.close_execution = NativeCloseExecution::AfterCalculation;
    return s;
}

NativeMarginModel model() {
    NativeMarginModel m;
    m.initial_long = 0.5;
    m.initial_short = 0.5;
    m.maintenance_long = 0.5;
    m.maintenance_short = 0.5;
    return m;
}

// Opens a literal position at the first calculation and records every fill and
// every margin call notice the machine reports.
struct RollHost final : Host {
    double open_units = 0.0;
    std::vector<no::MarginCallEvent> margin_calls;
    std::vector<no::ExecutionAppliedEvent> fills;
    int bars = 0;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        if (bars++ == 0 && open_units != 0.0) (void)put(*this, tx(open_units, "entry"));
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(event, context);
        fills.push_back(event);
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }

    // The machine's own call is the fill whose definition carries the
    // liquidation origin; that fill's cursor is the call's cursor.
    std::vector<no::ExecutionAppliedEvent> liquidations() const {
        std::vector<no::ExecutionAppliedEvent> out;
        for (const auto& fill : fills) {
            if (fill.definition != nullptr
                && fill.definition->origin == no::RequestOrigin::KernelLiquidation) {
                out.push_back(fill);
            }
        }
        return out;
    }
};

void begin(RollHost& host, const NativeRunSpec& spec, const std::optional<NativeFxCurve>& curve) {
    REQUIRE(host.configure_native(spec).status == NativeSetupStatus::Applied);
    if (curve) {
        REQUIRE(host.configure_native_fx_curve(*curve).status == NativeSetupStatus::Applied);
    }
}

void run_bars(RollHost& host, const NativeRunSpec& spec,
              const std::optional<NativeFxCurve>& curve, const std::vector<Bar>& bars) {
    begin(host, spec, curve);
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
}

// ── 1. The acceptance row: the rate moves into a breach, no price moves ──
// Four flat bars at 100. The entry fills at bar 0's close under rate 1.0. The
// curve steps to 2.5 at T+2m, the moment of bar 1's close.
void rate_step_breaches_with_prices_unchanged() {
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), calm(3)};
    const NativeFxCurve curve{{T + 2 * kMinute}, {2.5}};
    auto spec = roll_spec("fx-roll-flat");
    spec.margin = model();

    RollHost host;
    host.open_units = 10.0;
    run_bars(host, spec, curve, bars);

    // Bar 1's close is the first price at 2.5: the account is called there,
    // at the unchanged price, on the numbers of the new rate.
    // Source: docs/pages/native-engine.md: "The close and the closing calculation
    // have the time of the next open, so a step at that time already counts at the close."
    REQUIRE(host.margin_calls.size() == 1);
    const auto& call = host.margin_calls[0];
    const auto taken = host.liquidations();
    REQUIRE(taken.size() == 1);
    // expectation corrected: bar 2 -> bar 1, because the close has the moment of the step.
    CHECK(call.bar_time_ms == T + kMinute);
    CHECK(taken[0].cursor.point.effective_time_ms == T + 2 * kMinute);
    // expectation corrected: Open -> Close, because the look at that close finds the shortage.
    CHECK(taken[0].cursor.point.path_phase == NativePathPhase::Close);
    CHECK(call.side == no::Side::Long);
    near(call.units, 2.0);
    near(call.mark, 100.0);                                          // no price moved
    near(call.fill_price, 100.0);
    near(call.equity, 1000.0);
    // expectation corrected: 1250 -> 1000 as in 1.16.0, because the event tells what the sale
    // leaves (native_order.hpp, MarginCallEvent).
    near(call.required, 1000.0);                                     // 8 * 100 * 2.5 * 0.5
    near(call.position_before, 10.0);
    near(call.position_after, 8.0);
    // The level of the book it left behind: 8 units at 2.5 solve
    // 1000 + 20 * (L - 100) == 10 * L, i.e. L == 100 — restored exactly onto
    // its maintenance line, the smallest cut that restores it.
    near(call.liquidation_price, 100.0);
    const auto level = host.native_liquidation_price();
    REQUIRE(level.has_value());
    near(*level, 100.0);
    near(host.physical_position().signed_units, 8.0);
    REQUIRE(host.rows().size() == 1);
    CHECK(host.rows()[0].is_long);
    near(host.rows()[0].exit_price, 100.0);
    near(host.rows()[0].qty, 2.0);
    near(host.rows()[0].pnl, 0.0);
}

// ── 2. A staged step inside a bar counts at that bar's close ────────────
void staged_rate_rolls_at_the_bars_close() {
    RollHost host;
    host.open_units = 10.0;
    auto spec = roll_spec("staged-rate-roll");
    spec.margin = model();
    const std::int64_t step = T + kMinute + kMinute / 2;
    const double rate = 1.5;
    REQUIRE(host.set_account_currency_fx_series(&step, &rate, 1));
    run_bars(host, spec, std::nullopt,
             {calm(0), ohlc(1, 100, 102, 99, 101), calm(2, 104), calm(3, 104)});

    // The +1.5 step first counts at bar 1's close: 1000 + 10 * 1 * 1.5 = 1015
    // against 10 * 101 * 1.5 / 2 = 757.5. At the low of 99 the rate would be 1.
    // The later bars stay at 104, so no call is made.
    CHECK(host.margin_calls.empty());
}

// ── 3. The step counts at the end of the bar's last leg ─────────────────
// Bar 1 walks 100 -> 98 -> 104 -> 99. Up to the high the rate is 1, so
// level = 0. Its close has the moment of the step and takes rate 2:
// equity = 1000 - 10 * 2 = 980, required = 10 * 99 * 2 * 0.5 = 990.
// The account looks at the end of the leg, so it is called at 99.
void a_step_calls_at_the_close_of_the_bar_before_it() {
    const std::vector<Bar> bars = {calm(0), ohlc(1, 100.0, 104.0, 98.0, 99.0),
                                   calm(2, 99.0), calm(3, 99.0)};
    const NativeFxCurve curve{{T + 2 * kMinute}, {2.0}};
    auto spec = roll_spec("fx-roll-inside-segment");
    spec.path_order = NativePathOrder::LowFirst;
    spec.margin = model();
    // expectation corrected: multiple 1 -> 4, because under rule 21 the call's size at multiple 1 is not
    // derivable; at multiple 4 the call takes four times the missing units and exactly one call trades.
    spec.margin->margin_call_multiple = 4;

    RollHost host;
    host.open_units = 10.0;
    run_bars(host, spec, curve, bars);

    // Source of the bar: docs/pages/native-engine.md: "The close and the closing calculation
    // have the time of the next open, so a step at that time already counts at the close."
    // Source of the price: "A margin call trades at once, at the price at which the
    // account's look finds the shortage: an open, a corner of the way, a close, a tick,
    // the price of a fill."
    REQUIRE(host.margin_calls.size() == 1);
    near(host.margin_calls[0].fill_price, 99.0);
    // expectation corrected: bar 2 -> bar 1, because the close has the moment of the step.
    CHECK(host.margin_calls[0].bar_time_ms == T + kMinute);
    REQUIRE(host.rows().size() == 1);
    near(host.rows()[0].exit_price, 99.0);
    // 990 - 980 = 10 is missing at 99 * 2 * 0.5 = 99 a unit: 10 / 99 units. Four times that, cut to
    // whole 1e-8 units, is 0.4040404, and 9.5959596 stay.
    near(host.margin_calls[0].units, 0.4040404);
    near(host.physical_position().signed_units, 9.5959596);

    // At the same close, only the size changes. Counted in whole units, 10 / 99 of a
    // unit is below one step. Four times it has no whole step, so no call is made.
    // Source: docs/pages/native-engine.md: "A margin call sells the shortage times
    // `margin_call_multiple`, cut to whole steps and at most what is held. If that
    // leaves none, there is no call."
    // expectation corrected: one unit called and nine left -> no call and ten left,
    // because one whole unit below a step is the script's rule.
    auto counted = spec;
    counted.identity = {"shortage-at-close", 1};
    counted.quantity_grid = 1;
    RollHost below;
    below.open_units = 10;
    run_bars(below, counted, curve, bars);
    CHECK(below.margin_calls.empty());
    CHECK(below.physical_position().signed_units == 10);

    // Ten times it has one: 100 / 99.
    counted.margin->margin_call_multiple = 10;
    RollHost by_step;
    by_step.open_units = 10;
    run_bars(by_step, counted, curve, bars);
    REQUIRE(by_step.margin_calls.size() == 1);
    // expectation corrected: bar 2 -> bar 1, because the close has the moment of the step.
    CHECK(by_step.margin_calls[0].bar_time_ms == T + kMinute);
    CHECK(by_step.physical_position().signed_units == 9);
    REQUIRE(by_step.rows().size() == 1);
    CHECK(by_step.rows()[0].qty == 1);
    CHECK(by_step.rows()[0].exit_price == 99.0);
    CHECK(by_step.rows()[0].pnl == -2.0);         // (99 - 100) * 1 * 2
}

// ── 5. The short side ─────────────────────────────────────────────────────
// A SHORT 10 @ 100: equity(100, fx) = 1000, required = 500 * fx, the same
// breach at 2.5. The account is called at the unchanged price, at the close
// that has the moment of the step.
void short_side_and_mark_check() {
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), calm(3)};
    const NativeFxCurve curve{{T + 2 * kMinute}, {2.5}};
    {
        auto spec = roll_spec("fx-roll-short-level");
        spec.margin = model();
        RollHost host;
        host.open_units = -10.0;
        run_bars(host, spec, curve, bars);
        REQUIRE(host.margin_calls.size() == 1);
        const auto taken = host.liquidations();
        REQUIRE(taken.size() == 1);
        CHECK(taken[0].cursor.point.effective_time_ms == T + 2 * kMinute);
        // expectation corrected: Open -> Close, because the look at bar 1's close finds the
        // shortage. Source: docs/pages/native-engine.md: "a step at that time already counts
        // at the close."
        CHECK(taken[0].cursor.point.path_phase == NativePathPhase::Close);
        CHECK(host.margin_calls[0].side == no::Side::Short);
        near(host.margin_calls[0].position_before, -10.0);
        near(host.margin_calls[0].position_after, -8.0);
        REQUIRE(!host.fills.empty());
        // expectation corrected: +10 -> -10, opened units are signed (include/pineforge/execution.hpp:71); the +10
        // pin written in the 2.0.0 join is corrected.
        near(host.fills.front().opened_units, -10.0);                // the short before the call
        // expectation corrected: 0 -> -8, because the call cuts the restore, (1250 - 1000) / 125 = 2 of 10.
        near(host.physical_position().signed_units, -8.0);
        REQUIRE(host.rows().size() == 1);
        CHECK(!host.rows()[0].is_long);
        near(host.rows()[0].exit_price, 100.0);
    }

    // A bar that keeps the rate of its opening takes the step only at the next
    // opening, 110: the short's equity 1000 - 10 * 10 * 2.5 = 750 is already
    // below 10 * 110 * 2.5 / 2 = 1375.
    const std::vector<Bar> gap = {calm(0), calm(1), ohlc(2, 110, 120, 90, 100)};
    auto spec = roll_spec("fx-roll-short-risk");
    spec.account_fx_at_bar_open = true;
    spec.margin = model();
    {
        // expectation corrected: multiple 1 -> 4, because rule 21 does not settle one call at multiple 1
        // here; at multiple 4 exactly one call closes all ten units.
        auto at_four = spec;
        at_four.margin->margin_call_multiple = 4;
        RollHost uncapped;
        uncapped.open_units = -10.0;
        run_bars(uncapped, at_four, curve, gap);
        REQUIRE(uncapped.margin_calls.size() == 1);
        const auto taken = uncapped.liquidations();
        REQUIRE(taken.size() == 1);
        // expectation corrected: High at 120 -> Open at 110, because the call found at the opening's look
        // trades in its second round.
        CHECK(taken[0].cursor.point.path_phase == NativePathPhase::Open);
        near(uncapped.margin_calls[0].fill_price, 110.0);
        near(uncapped.physical_position().signed_units, 0.0);
        REQUIRE(uncapped.rows().size() == 1);
        near(uncapped.rows()[0].qty, 10.0);
    }

    // At 110 the short loses 250, above the cap of 200. Risk covers
    // the short before the account can be called.
    spec.risk.emplace().max_drawdown = NativeLossLimit{200.0, false};
    spec.risk->action = NativeRiskAction::FlattenAndBlock;
    RollHost host;
    host.open_units = -10.0;
    run_bars(host, spec, curve, gap);
    REQUIRE(host.native_risk_state().reason == no::RiskLimitKind::MaxDrawdown);
    REQUIRE(host.fills.size() == 2);
    const auto& cover = host.fills.back();
    REQUIRE(cover.definition != nullptr);
    CHECK(cover.definition->origin == no::RequestOrigin::KernelRisk);
    near(cover.closed_units, 10.0);
    near(cover.resolved_price, 110.0);
    CHECK(cover.interval_open_ms() < T + 3 * kMinute);
    CHECK(host.physical_position().signed_units == 0.0);
    CHECK(host.margin_calls.empty());
}

// ── 7. A step between the smaller bars counts at the next of them ───────
// Chart bars open at +0, +3 and +6. A step at +4 first prices the smaller bar
// that opens then, where (10 * 100 * 2.5 * 0.5 - 1000) / 125 = 2 units must go.
void roll_inside_a_lower_timeframe_walk() {
    std::vector<Bar> lower;
    for (int index = 0; index < 9; ++index) lower.push_back(calm(index));
    const NativeFxCurve curve{{T + 4 * kMinute}, {2.5}};
    auto spec = roll_spec("fx-roll-lower", "3");
    spec.margin = model();
    IntrabarPath::lower_tf path;
    path.bars = lower;
    path.tf = "1";
    path.samples = 4;
    spec.intrabar.value = path;

    RollHost host;
    host.open_units = 10.0;
    begin(host, spec, curve);
    host.run(lower.data(), static_cast<int>(lower.size()), "1", "3", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);

    REQUIRE(host.margin_calls.size() == 1);
    const auto taken = host.liquidations();
    REQUIRE(taken.size() == 1);
    near(host.margin_calls[0].fill_price, 100.0);                    // no price moved
    // expectation corrected: +6 / +6 -> +3 / +4, as in 1.16.0's copy of this test, because
    // "Every price of a smaller bar has the opening time of that bar"
    // (docs/pages/native-engine.md).
    CHECK(host.margin_calls[0].bar_time_ms == T + 3 * kMinute);
    CHECK(taken[0].cursor.point.effective_time_ms == T + 4 * kMinute);
    near(host.margin_calls[0].units, 2.0);
    near(host.physical_position().signed_units, 8.0);
}

// ── 8. FP6 stream twin ───────────────────────────────────────────────────
// The same bars, the same declared curve, once as a batch and once through
// stream_begin / stream_push_bar / stream_end. Every margin call, every
// closed row and the book that is left are the batch's, whether the roll lands
// in the warmup or in realtime.
void stream_bars(RollHost& host, const NativeRunSpec& spec, const NativeFxCurve& curve,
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

void check_twin(const RollHost& stream, const RollHost& batch) {
    REQUIRE(stream.margin_calls.size() == batch.margin_calls.size());
    for (std::size_t i = 0; i < batch.margin_calls.size(); ++i) {
        const auto& got = stream.margin_calls[i];
        const auto& want = batch.margin_calls[i];
        CHECK(got.id == want.id);
        CHECK(got.bar_time_ms == want.bar_time_ms);
        CHECK(got.units == want.units);
        CHECK(got.fill_price == want.fill_price);
        CHECK(got.equity == want.equity);
        CHECK(got.required == want.required);
        CHECK(got.liquidation_price == want.liquidation_price);
        CHECK(got.position_before == want.position_before);
        CHECK(got.position_after == want.position_after);
        CHECK(got.ticket == want.ticket);
    }
    const auto got_fills = stream.liquidations();
    const auto want_fills = batch.liquidations();
    REQUIRE(got_fills.size() == want_fills.size());
    for (std::size_t i = 0; i < want_fills.size(); ++i) {
        CHECK(got_fills[i].cursor.point.ordinal == want_fills[i].cursor.point.ordinal);
        CHECK(got_fills[i].cursor.point.effective_time_ms == want_fills[i].cursor.point.effective_time_ms);
        CHECK(got_fills[i].cursor.point.path_phase == want_fills[i].cursor.point.path_phase);
    }
    CHECK(stream.native_liquidation_price() == batch.native_liquidation_price());
    REQUIRE(stream.rows().size() == batch.rows().size());
    for (std::size_t i = 0; i < batch.rows().size(); ++i) {
        CHECK(stream.rows()[i].exit_time == batch.rows()[i].exit_time);
        CHECK(stream.rows()[i].exit_price == batch.rows()[i].exit_price);
        CHECK(stream.rows()[i].qty == batch.rows()[i].qty);
        CHECK(stream.rows()[i].pnl == batch.rows()[i].pnl);
    }
    CHECK(stream.fills.size() == batch.fills.size());
    CHECK(stream.physical_position().signed_units == batch.physical_position().signed_units);
    CHECK(stream.native_marked_equity(100.0) == batch.native_marked_equity(100.0));
}

void stream_twin() {
    struct Row {
        const char* key;
        std::vector<Bar> bars;
        NativeFxCurve curve;
        NativePathOrder order;
        std::size_t calls;
        double multiple;
    };
    // expectation corrected: the segment row runs at multiple 4, as its batch case does (rule 21): one call.
    const std::vector<Row> rows = {
        {"fx-roll-twin-flat", {calm(0), calm(1), calm(2), calm(3)},
         NativeFxCurve{{T + 2 * kMinute}, {2.5}}, NativePathOrder::Auto, 1, 1.0},
        {"fx-roll-twin-segment",
         {calm(0), ohlc(1, 100.0, 104.0, 98.0, 99.0), calm(2, 99.0), calm(3, 99.0)},
         NativeFxCurve{{T + 2 * kMinute}, {2.0}}, NativePathOrder::LowFirst, 1, 4.0},
        // Two steps: up into the call, then back down. The second step
        // withdraws nothing it should keep.
        {"fx-roll-twin-two-steps", {calm(0), calm(1), calm(2), calm(3), calm(4)},
         NativeFxCurve{{T + 2 * kMinute, T + 4 * kMinute}, {2.5, 1.0}}, NativePathOrder::Auto, 1, 1.0},
    };
    for (const auto& row : rows) {
        auto spec = roll_spec(row.key);
        spec.path_order = row.order;
        spec.margin = model();
        spec.margin->margin_call_multiple = row.multiple;
        RollHost batch;
        batch.open_units = 10.0;
        run_bars(batch, spec, row.curve, row.bars);
        REQUIRE(batch.margin_calls.size() == row.calls);
        // n_warmup = 1: the entry and every roll are realtime. n_warmup = 3:
        // the first roll (and its call) happen inside the warmup replay.
        for (const int n_warmup : {1, 3}) {
            RollHost stream;
            stream.open_units = 10.0;
            stream_bars(stream, spec, row.curve, row.bars, n_warmup);
            check_twin(stream, batch);
        }
    }
}

}  // namespace

int main() {
    test("rate step breaches with prices unchanged", rate_step_breaches_with_prices_unchanged);
    test("a staged rate rolls at the bar's close", staged_rate_rolls_at_the_bars_close);
    test("a step calls at the close of the bar before it",
         a_step_calls_at_the_close_of_the_bar_before_it);
    test("short side and mark check", short_side_and_mark_check);
    test("roll inside a lower-timeframe walk", roll_inside_a_lower_timeframe_walk);
    test("FP6 stream twin", stream_twin);
    std::printf("N6 FX roll: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
