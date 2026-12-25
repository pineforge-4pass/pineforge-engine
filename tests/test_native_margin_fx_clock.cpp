/*
 * A margin check converts at its own cursor's instant, on either a
 * declared curve or a staged series.
 *
 * Every term of the maintenance test is FX-bearing — the requirement
 * Q * P * pv * fx * m, the marked equity it is compared with, and the level
 * solved from the two — so they use the rate in force at the price looked at.
 * A callback may present a later instant:
 * a fill at the open can be delivered at the next boundary. That does
 * not change the rate at which the look values the position.
 *
 * Acceptance and execution each take the rate of their own moment too. A few
 * rows set NativeRunSpec::account_fx_at_bar_open, with which a chart bar
 * keeps the rate of its opening to its end.
 *
 * The opening gate follows the same rule. Its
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
#include <pineforge/pineforge.h>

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
// whose applied callback is drained at that bar's calculation — the one place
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
// the way, so every number this TU reads is a margin call's own.
NativeMarginModel model() {
    NativeMarginModel m;
    m.initial_long = 0.0;
    m.initial_short = 0.0;
    m.maintenance_long = 0.5;
    m.maintenance_short = 0.5;
    return m;
}

// One applied callback, with the engine clock that was standing while it ran.
// The clock is the whole point of this TU, so it is recorded beside every
// callback rather than inferred.
struct Seen {
    std::int64_t at_ms = 0;         // the callback's own instant
    std::int64_t presented_ms = 0;
    double price = 0.0;             // the fill it reports
    double units = 0.0;             // the book that fill left
    double equity = 0.0;            // marked_equity() at the host's mark
};

struct ClockHost final : Host {
    using BacktestEngine::equity_curve_;
    using BacktestEngine::marked_equity_at;
    double open_units = 0.0;
    int bars = 0;
    double mark = 100.0;
    // Each applied callback reads BacktestEngine::marked_equity() at `mark`,
    // which converts at the presented clock.
    std::vector<Seen> seen;
    std::vector<no::MarginCallEvent> margin_calls;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        if (bars++ == 0 && open_units != 0.0) (void)put(*this, tx(open_units, "entry"));
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(event, context);
        seen.push_back(Seen{context.coordinate.effective_time_ms, current_bar_.timestamp,
                            event.resolved_price, physical_position().signed_units,
                            marked_equity(mark)});
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }

    // The curve's own lookup, so a row states the rate it expects instead of
    // restating the curve by hand.
    double rate_at(std::int64_t at_ms) const { return account_currency_fx_at(at_ms); }
    std::int64_t rate_until(std::int64_t at_ms) const { return account_currency_fx_until(at_ms); }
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
// clock the engine is presenting when that fill's applied callback is drained.
//   at the cursor T+1m : required = 15 * 100 * 1.0 * 0.5 =  750 <= 1000, quiet
//   at the clock T+2m  : required = 15 * 100 * 2.5 * 0.5 = 1875 >  1000, a call
// The rate in force at T+1m is 1.0. Bar 1's close has the moment of the step:
// the account finds the breach there and is called there. (Use 15 because a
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

    // The asymmetry itself: the entry's applied callback stands one script bar
    // behind the clock the engine is presenting.
    REQUIRE(!host.seen.empty());
    CHECK(host.seen[0].at_ms == T + kMinute);
    CHECK(host.seen[0].presented_ms == T + 2 * kMinute);
    CHECK(host.seen[0].units == 15.0);
    CHECK(host.seen[0].price == 100.0);
    // The two stand on different rates.
    near(host.rate_at(host.seen[0].at_ms), 1.0);
    near(host.rate_at(host.seen[0].presented_ms), 2.5);
    near(host.seen[0].equity, 1000.0);

    // The one call comes with the step, not at the entry: the step is still
    // ahead of that.
    const auto receipts = events<no::MarginCallEvent>(host);
    REQUIRE(receipts.size() == 1);
    CHECK(receipts[0].cursor.point.effective_time_ms == T + 2 * kMinute);
    // expectation corrected: Open -> Close, where 1.16.0 measured the step too, because
    // "The close and the closing calculation have the time of the next open, so a step at
    // that time already counts at the close" (docs/pages/native-engine.md).
    CHECK(receipts[0].cursor.point.path_phase == NativePathPhase::Close);

    // One call, at the step's own instant, restoring the minimum:
    // (1875 - 1000) / (100 * 2.5 * 0.5) = 7 units.
    REQUIRE(host.margin_calls.size() == 1);
    const auto& call = host.margin_calls[0];
    // expectation corrected: bar 2 -> bar 1, because the call stands at bar 1's close.
    CHECK(call.bar_time_ms == T + kMinute);
    CHECK(call.side == no::Side::Long);
    near(call.units, 7.0);
    near(call.mark, 100.0);
    near(call.fill_price, 100.0);
    near(call.equity, 1000.0);
    // expectation corrected: 1875 -> 1000 as in 1.16.0, because the event tells what the
    // sale leaves (native_order.hpp, MarginCallEvent).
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
// so the adverse price still ahead at the entry is 90:
//   at the cursor T+1m (1.0): equity = 1000 - 150 =  850, required =  675, quiet
//   at the clock  T+2m (2.5): equity = 1000 - 375 =  625, required = 1687.5, call
// Reading the clock at the entry would call the account before the step. Bar
// 1's close, at 90 as well, has the clock's own instant and is called.
void both_terms_convert_at_the_cursor() {
    const std::vector<Bar> bars = {calm(0), ohlc(1, 100.0, 100.0, 90.0, 90.0),
                                   calm(2, 90.0), calm(3, 90.0)};
    const NativeFxCurve curve{{T + 2 * kMinute}, {2.5}};
    auto spec = clock_spec("fx-clock-both-terms");
    spec.path_order = NativePathOrder::LowFirst;
    spec.margin = model();

    ClockHost host;
    host.open_units = 15.0;
    host.mark = 90.0;                                // the adverse price still ahead
    run_bars(host, spec, curve, bars);

    REQUIRE(!host.seen.empty());
    CHECK(host.seen[0].at_ms == T + kMinute);
    CHECK(host.seen[0].presented_ms == T + 2 * kMinute);
    // expectation corrected: 850 -> 625, because the program's own question has no
    // price's moment and answers "at the rate of the instant the run presents"
    // (docs/pages/native-engine.md): 1000 + (90 - 100) * 15 * 2.5.
    CHECK(host.seen[0].equity == 625.0);
    // The account's own look keeps the cursor's rate: at the low of 90 it still
    // has 850 against 675. It is called only at the close, behind the step.
    const auto receipts = events<no::MarginCallEvent>(host);
    REQUIRE(!receipts.empty());
    for (const auto& call : receipts) CHECK(call.cursor.point.effective_time_ms >= T + 2 * kMinute);
}

// The second two-minute bar opens at 100 and keeps the rate of its opening.
// A quote arriving in its second minute must not change the loss on its
// close at 90.
void the_close_uses_one_rate_for_the_account() {
    ClockHost host;
    host.open_units = 15.0;
    const std::vector<Bar> bars = {calm(0), calm(1), calm(2), ohlc(3, 100, 100, 90, 90)};
    auto spec = clock_spec("fx-clock-account", "2");
    spec.account_fx_at_bar_open = true;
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
    // expectation corrected: 0 and 1000 -> -150 and 850, because the point is
    // the account at the bar's close: 1000 + (90 - 100) * 15 * 1.
    CHECK(point.open_profit == -150.0);
    CHECK(point.equity == 850.0);
    REQUIRE(host.report_trade_count() == 1);
    const auto row = host.get_report_trade(0);
    CHECK(row.open_at_end && row.exit_time == point.time_ms);
    CHECK(row.exit_price == 90.0);
    // Source: derived: rules :202, expectation corrected: point.open_profit -> -150, because the row still marks (90 - 100) * 15 * 1.
    CHECK(row.pnl == -150.0);
}

void the_terminal_quote_belongs_to_the_price_bar() {
    // The row takes its time from the last equity point at +2.
    // The quote doubles at +3, inside that point's bar. The unfinished bar
    // supplies the closing price of 120 and its opening's rate of 2.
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
    // expectation corrected: 100 -> 200, because the point is the account at the bar's
    // close, which has "the time of the next open" (docs/pages/native-engine.md), +4:
    // (110 - 100) * 10 * 2.
    CHECK(point.open_profit == 200.0);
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
    // The call's bar opened before the step; its cursor stands at the close.
    const double fx = host.rate_at(call.cursor.point.effective_time_ms);
    near(fx, 2.5);
    // expectation corrected: 1250 -> 1000 as in 1.16.0, because the event tells what the
    // sale leaves (native_order.hpp, MarginCallEvent): 8 * 100 * 2.5 * 0.5.
    near(call.required, 1000.0);
    near(call.equity, 1000.0);
}

// ── 6. Batch and stream take the same instants ──────────────────────────
// A confirmed-bar stream walks the same points as the batch of the same bars,
// so the clock rule cannot be a batch-only rule. Every applied callback, the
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
        // Exercise a call on both clocks. Four times the shortage leaves
        // more money than the units still held require.
        spec.margin->margin_call_multiple = 4;
        ClockHost batch;
        batch.open_units = row.units;
        run_bars(batch, spec, row.curve, row.bars);
        REQUIRE(!batch.margin_calls.empty());
        for (const int n_warmup : {1, 3}) {
            ClockHost stream;
            stream.open_units = row.units;
            stream_bars(stream, spec, row.curve, row.bars, n_warmup);
            REQUIRE(stream.seen.size() == batch.seen.size());
            for (std::size_t i = 0; i < batch.seen.size(); ++i) {
                CHECK(stream.seen[i].at_ms == batch.seen[i].at_ms);
                CHECK(stream.seen[i].presented_ms == batch.seen[i].presented_ms);
                CHECK(stream.seen[i].price == batch.seen[i].price);
                CHECK(stream.seen[i].units == batch.seen[i].units);
                CHECK(stream.seen[i].equity == batch.seen[i].equity);
            }
            REQUIRE(stream.margin_calls.size() == batch.margin_calls.size());
            for (std::size_t i = 0; i < batch.margin_calls.size(); ++i) {
                CHECK(stream.margin_calls[i].bar_time_ms == batch.margin_calls[i].bar_time_ms);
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
// A declared curve is admitted for confirmed bars only. Which moment's
// rate counts does not change which stream inputs are supported.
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
    // Expectation corrected: refused -> taken, because a time without trades converts
    // nothing (docs/pages/native-engine.md, "Stream limitations").
    CHECK(host.stream_advance_time(T + 2 * kMinute));
    CHECK(host.last_error().empty());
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

void staged_series_prices_each_calculation_at_its_moment() {
    ClockHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        no::Request order;
        order.intent = at_acceptance(no::CashValue{400.0});
        order.label = "cash";
        (void)put(h, order);
    };
    auto spec = clock_spec("staged-calculation-rate");
    spec.margin = model();
    const std::int64_t times[] = {T + kMinute, T + 2 * kMinute};
    const double rates[] = {2.0, 3.0};
    REQUIRE(host.set_account_currency_fx_series(times, rates, 2));
    run_bars(host, spec, std::nullopt, {calm(0), calm(1), calm(2)});

    // The calculation at bar 0's close stands at +1, where the series says 2.
    // expectation corrected: 4 -> 2, because "The close and the closing calculation have
    // the time of the next open" (docs/pages/native-engine.md): 400 / (100 * 2).
    CHECK(host.physical_position().signed_units == 2.0);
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

// The call's question uses the call's rate: 20 * 100 * 1 * 0.4 = 800 fits 1000.
// The fill's question uses the fill's: 20 * 100 * 2.5 * 0.4 = 2000 does not.
// expectation corrected: 20 -> 15, because the money is asked at the price and
// the rate of the fill (docs/pages/native-engine.md, "Opening admission", and
// 1.16.0).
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

    const auto refused = host.sized_rejections();
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
    CHECK(refused.front().cursor.point.effective_time_ms == T + 2 * kMinute);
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

// The call's question uses the call's rate, for the ticket as well:
// 19.5 * 100 * 1 * 0.5 = 975 fits 995 - 14.5. At the fill's rate of 3 it is
// 2925 against 995 - 43.5.
// expectation corrected: 19.5 -> 5, because the money is asked at the price
// and the rate of the fill (docs/pages/native-engine.md, "Opening admission",
// and 1.16.0).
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
    const auto refused = host.sized_rejections();
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
    CHECK(!host.sized_fill().has_value());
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
            // expectation corrected: refused at the call -> accepted, because
            // a stated size is asked for its money at its fill
            // (docs/pages/native-engine.md, "Opening admission", and 1.16.0).
            expect_acceptance(book, buy);
        };
        run_bars(host, s, std::nullopt, {calm(0), ohlc(1, 100, 102, 39, 40)});
        // expectation corrected: 0 -> 2, because two at 40 cost 80 of the 100.
        CHECK(host.physical_position().signed_units == 2);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        CHECK(fills.front().resolved_price == 40);
        CHECK(events<no::MatchRejectedEvent>(host).empty());
    }
}

void market_buy_across_a_rate_change(double fill_rate) {
    auto setup = clock_spec("market buy across a rate change");
    // The bar of the call keeps its rate, so the fill's differs from it.
    setup.account_fx_at_bar_open = true;
    setup.initial_capital = 100;
    setup.initial_margin_fraction = 1;
    setup.fee_kind = NativeFeeKind::Percent;
    setup.fee_value = 1;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(1));
    };
    run_bars(host, setup, NativeFxCurve{{T + kMinute}, {fill_rate}}, {calm(0), calm(1)});

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto refused = events<no::MatchRejectedEvent>(host);
    if (fill_rate > 1) {
        // expectation corrected: filled -> refused, because the money is asked
        // at the rate of the fill (docs/pages/native-engine.md, "Opening
        // admission", and 1.16.0): 100 * 2.5 = 250 against 100 - 2.5.
        REQUIRE(refused.size() == 1);
        CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
        CHECK(refused.front().cursor.point.path_phase == NativePathPhase::Open);
        CHECK(fills.empty() && accounts(host) == 0);
        CHECK(host.physical_position().signed_units == 0);
        return;
    }
    CHECK(refused.empty());
    REQUIRE(fills.size() == 1);
    const auto& fill = fills.front();
    CHECK(fill.cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fill.interval_open_ms() == T + kMinute);
    CHECK(fill.resolved_price == 100);
    CHECK(host.physical_position().signed_units == 1);
    // The ticket is one percent of 100 converted on the fill bar.
    near(fill.current_ticket, fill_rate);
    REQUIRE(accounts(host) == 1);
    for (const auto& row : host.native_events(0)) {
        if (!row.account) continue;
        CHECK(row.account->ordinal == fill.ordinal);
        CHECK(row.account->signed_units == 1);
        near(row.account->marked_equity, 100 - fill_rate);
    }
}

void resumed_buy_is_asked_at_the_rate_of_its_fill() {
    auto setup = clock_spec("resumed market buy");
    // The bar of the call keeps its rate, so the fill's differs from it.
    setup.account_fx_at_bar_open = true;
    setup.initial_capital = 50;
    setup.initial_margin_fraction = 1;
    setup.fee_kind = NativeFeeKind::Percent;
    setup.fee_value = 1;
    Host host;
    no::RequestHandle buy;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        constexpr std::size_t resident_rows = 4096;
        auto waiting = tx(1, "waiting");
        waiting.trigger = no::Limit{50};
        for (std::size_t i = 1; i < resident_rows; ++i) put(h, waiting);
        buy = put(h, tx(1, "buy"));
        // Making room for one more bid archives the last resident order.
        put(h, waiting);
        const auto restored = h.native_working_request(buy);
        REQUIRE(restored && restored->definition);
        CHECK(restored->definition->handle == buy);
        CHECK(restored->definition->request.label == "buy");
    };
    const NativeFxCurve curve{{T, T + kMinute}, {0.5, 2.5}};
    stream_bars(host, setup, curve, {calm(0), calm(1)}, 1);
    // At the call 100 would cost 50, all there is.
    // expectation corrected: filled -> refused, because the money is asked at
    // the rate of the fill (docs/pages/native-engine.md, "Opening admission",
    // and 1.16.0): 100 * 2.5 = 250 against 50 - 2.5.
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().handle() == buy);
    CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
    CHECK(refused.front().cursor.point.path_phase == NativePathPhase::Open);
    CHECK(refused.front().cursor.point.effective_time_ms == T + kMinute);
    CHECK(host.physical_position().signed_units == 0);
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
    run_bars(host, s, NativeFxCurve{{T + kMinute}, {1.10}},
             {calm(0), ohlc(1, 100, 111, 100, 110)});
    // expectation corrected: 2 units -> 1, because a limit reached inside the
    // bar is asked for its money like any fill (docs/pages/native-engine.md,
    // "Opening admission", and 1.16.0): 2 * 110 * 1.1 / 2 = 121 does not fit
    // 106 + 10 * 1.1 = 117.
    CHECK(host.physical_position().signed_units == 1);
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 1);
}

void a_payment_uses_the_rate_of_its_fill() {
    for (const bool at_bar_open : {true, false}) {
        Host host;
        auto s = clock_spec("payment-clock", "3");
        s.account_fx_at_bar_open = at_bar_open;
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
        // The stop trades in the smaller bar at +5, behind the step. A chart
        // bar that keeps the rate of its opening pays at 1.
        near(host.lots().front().entry_commission_account, 101 * 0.01 * (at_bar_open ? 1 : 1.05));
    }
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
    // The host requests a target of two short. At 50 it costs 100.
    run_bars(host, s, std::nullopt, {calm(0), calm(1, 50)});
    CHECK(host.physical_position().signed_units == -2);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void each_partial_fill_uses_the_bound_total() {
    Host host;
    auto s = clock_spec("partial-size");
    // The call's 100 sizes both orders, whatever they wait for: one unit each. At the second fill 325
    // carries both at 150.
    s.initial_capital = 275;
    s.initial_margin_fraction = 1;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        no::Sized buy;
        buy.time = no::SizeTime::AtAcceptance;
        buy.price = no::SizePrice::Signal;
        buy.basis = no::CashValue{100};
        no::Request request{buy, "two", ""};
        put(book, request);
        request.trigger = no::Stop{150};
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
    // "a stop and a market fill to the adverse side" (docs/pages/native-engine.md,
    // "Price grid"). The nearest tick of the stop's 100.001 is 100, which fits.
    s.grid_rounding = NativeGridRounding::Directional;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        auto sell = tx(-1);
        sell.trigger = no::Limit{100.001};
        auto pair = sell;
        pair.trigger = no::StopLimit{99, 100.001};
        auto buy = tx(1);
        buy.trigger = no::Stop{100.001};
        // expectation corrected: 0 working -> 3, because stated sizes are
        // asked for their money at the fill (docs/pages/native-engine.md,
        // "Opening admission", and 1.16.0).
        for (const auto& request : {sell, pair, buy}) expect_acceptance(book, request);
        CHECK(book.native_working_requests().size() == 3);
    };
    // The next bar goes from 100 to 101 and back. The sell limit and the buy
    // stop both work at 100.01, which the 100.005 can't pay. A fill at 100.001
    // would fit. The sale at 99 never arms.
    run_bars(host, s, std::nullopt, {calm(0), ohlc(1, 100, 101, 100, 100)});
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(refused.size() == 2);
    for (const auto& event : refused) CHECK(event.reason == no::MatchRejectReason::InitialMargin);
}

void admission_prices_each_side_on_the_declared_tick() {
    auto s = clock_spec("first-price");
    s.initial_capital = 100.005;
    s.initial_margin_fraction = 1;
    // expectation corrected: refused at the call -> accepted, and refused at
    // the fill, because a stated size is asked for its money there
    // (docs/pages/native-engine.md, "Opening admission", and 1.16.0).
    const auto fills_at = [&s](int scale, const no::Request& request, bool paid) {
        Host host;
        host.set_syminfo_metadata("pricescale", scale);
        host.calculation = [&request](Host& book) {
            if (book.calculations == 1) expect_acceptance(book, request);
        };
        run_bars(host, s, std::nullopt, {calm(0), ohlc(1, 100, 101, 100, 100)});
        CHECK(events<no::ExecutionAppliedEvent>(host).size() == std::size_t(paid));
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(refused.size() == std::size_t(!paid));
        if (!paid) CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
    };
    auto buy = tx(1);
    auto sell = tx(-1);
    s.grid_rounding = NativeGridRounding::Directional;
    for (auto mode : {NativePriceGrid::None, NativePriceGrid::QuantizeFillsAndTriggers}) {
        s.price_grid = mode;
        // On the grid the stop books 100.01, which exceeds the budget.
        // expectation corrected: refused -> filled for the stop without a grid,
        // because it books its own 100.001 ("`None` (0) rounds nothing",
        // docs/pages/native-engine.md, "Price grid"), as in 1.16.0.
        buy.trigger = no::Stop{100.001};
        fills_at(100, buy, mode == NativePriceGrid::None);
        // The sell limit books 100.01 too, but for one that is 100 to within a
        // billionth of a tick.
        // expectation corrected: filled -> refused on the grid at 100.0000005,
        // because 0.00005 of a tick is more than that ("Levels on the tick" on the
        // same page), as in 1.16.0.
        sell.trigger = no::Limit{100.0000005};
        fills_at(100, sell, mode == NativePriceGrid::None);
        sell.trigger = no::Limit{100 + 5e-12};
        fills_at(100, sell, true);
    }

    // The stop lies 0.00008 of a tick past 100 and books the next tick, 100.125.
    // expectation corrected: filled -> refused with a declared scale of 8, because
    // "`price_tick` alone is the tick of a native program" (the same page), as in 1.16.0.
    s.price_tick = .125;
    buy.trigger = no::Stop{100.00001};
    for (const int scale : {1000, 8}) fills_at(scale, buy, false);
}

void unfunded_cash_is_refused_at_the_match() {
    auto s = clock_spec("unfunded-at-match");
    s.initial_capital = 100;
    s.initial_margin_fraction = 1;
    s.quantity_grid = 1;
    for (auto side : {no::Side::Long, no::Side::Short}) {
        Host host;
        host.calculation = [side](Host& book) {
            if (book.calculations != 1) return;
            const no::Sized size{side, no::CashValue{200}, no::SizeTime::AtMatch,
                                 no::SizePrice::Signal};
            expect_acceptance(book, no::Request{size, "cash", ""});
        };
        // The match sizes 200 / 100 = 2 units. The account can pay for one.
        run_bars(host, s, std::nullopt, {calm(0), calm(1)});
        const auto terms = events<no::TermsResolvedEvent>(host);
        REQUIRE(terms.size() == 1);
        CHECK(terms.front().input.terms.units == 2);
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(refused.size() == 1);
        CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
        CHECK(events<no::ExecutionAppliedEvent>(host).empty());
        CHECK(host.physical_position().signed_units == 0);
    }
}

void signal_quantity_uses_the_funds_of_its_fill(no::SizeTime time) {
    Host host;
    auto s = clock_spec("deferred-funds");
    s.initial_capital = 100;
    s.initial_margin_fraction = 0.5;
    host.calculation = [time](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(1)));
        no::Sized add;
        add.time = time;
        add.price = no::SizePrice::Signal;
        add.basis = no::CashValue{100};
        put(book, no::Request{add, "add", ""});
    };
    run_bars(host, s, std::nullopt, {calm(0), calm(1, 110)});
    // expectation corrected: 1 held, 1 refused -> 2 held, none refused, because
    // the fill is asked with the gain up to there (docs/pages/native-engine.md,
    // "Opening admission", and 1.16.0): 2 * 110 / 2 = 110 fits 100 + 10.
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
        sell.time = no::SizeTime::AtAcceptance;
        sell.price = no::SizePrice::Signal;
        sell.basis = no::CashValue{200};
        put(book, no::Request{sell, "turn", ""});
        apply(book, put(book, flat()));
    };
    run_bars(turn, s, std::nullopt, {calm(0), calm(1, 80)});
    // At the call one short unit would be left, and its 100 fits 150.
    // expectation corrected: -2 -> 0 and a refusal, because the fill is asked
    // for the position it leaves (docs/pages/native-engine.md, "Opening
    // admission", and 1.16.0): from flat both units open, 2 * 80 = 160.
    CHECK(turn.physical_position().signed_units == 0);
    const auto refused = events<no::MatchRejectedEvent>(turn);
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
}

void a_reduction_has_no_ceiling() {
    auto s = clock_spec("cut-funds");
    s.initial_capital = 150;
    s.initial_margin_fraction = 1;
    Host cut;
    cut.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(3)));
        put(book, tx(-1));
        apply(book, put(book, flat()));
    };
    run_bars(cut, s, std::nullopt, {calm(0, 50), calm(1, 149)});
    // expectation corrected: 0 -> -1, because the sale is asked at its fill for
    // the one unit it opens after the intervening flatten
    // (docs/pages/native-engine.md, "Opening admission", and 1.16.0): 149 fits 150.
    CHECK(cut.physical_position().signed_units == -1);
    CHECK(events<no::MatchRejectedEvent>(cut).empty());

    // A sale that only makes the position smaller is not asked.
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
    // expectation corrected: 3 -> 2, because no price is too high for it.
    CHECK(held.physical_position().signed_units == 2);
    CHECK(events<no::MatchRejectedEvent>(held).empty());
}

void addition_within_the_funds_fills_at_the_open() {
    Host host;
    auto s = clock_spec("addition-at-open");
    s.initial_capital = 120;
    s.initial_margin_fraction = 0.5;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(1)));
        put(book, tx(1, "add"));
    };
    // The first unit has gained 30 at the open: 2 * 130 / 2 = 130 fits 150.
    run_bars(host, s, std::nullopt, {calm(0), calm(1, 130)});
    CHECK(host.physical_position().signed_units == 2);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void call_uses_the_printed_tick_and_its_own_rate() {
    auto s = clock_spec("call-basis");
    s.initial_margin_fraction = 1;
    AdmitHost tick;
    tick.entries = {{0, 1}};
    s.initial_capital = 100;
    s.fee_value = 1;
    run_bars(tick, s, std::nullopt, {calm(0, 100.004), calm(1)});
    // expectation corrected: 1 -> 0, because the fill is asked for its ticket
    // as well (docs/pages/native-engine.md, "Opening admission", and 1.16.0):
    // 100 does not fit 100 - 1.
    CHECK(tick.physical_position().signed_units == 0);
    CHECK(tick.native_marked_equity(100) == 100);
    // A size frozen at a close of 100.004 is worked out and asked for at that
    // price as it stands: 100 / 100.004 = 0.99996, and its 100 fits 101 - 1.
    // expectation corrected: 1 -> 0.99996, because the price of the moment is not
    // set on a tick first (docs/pages/native-engine.md, "The sizing price", and 1.16.0).
    Host frozen;
    frozen.calculation = [](Host& book) {
        if (book.calculations == 1)
            put(book, no::Request{at_acceptance(no::CashValue{100}), "freeze", ""});
    };
    s.initial_capital = 101;
    run_bars(frozen, s, std::nullopt, {calm(0, 100.004), calm(1)});
    near(frozen.physical_position().signed_units, 0.99996);
    CHECK(frozen.native_marked_equity(100) == 100);
    Host rate;
    rate.calculation = [](Host& book) {
        if (book.calculations == 1)
            put(book, no::Request{at_acceptance(no::CashValue{100}), "freeze", ""});
    };
    s.fee_value = 0;
    s.initial_capital = 250;
    const NativeFxCurve curve{{T + 30000}, {2}};
    run_bars(rate, s, curve, {calm(0), calm(1)});
    // The step stands inside bar 0, whose closing calculation comes behind it.
    // expectation corrected: 1 -> 0.5, because "The close and the closing calculation have
    // the time of the next open" (docs/pages/native-engine.md): 100 / (100 * 2). Bar 1
    // needs 0.5 * 100 * 2 <= 250.
    CHECK(rate.physical_position().signed_units == 0.5);
}

void stop_asks_its_money_at_the_rate_of_its_fill() {
    for (const bool at_bar_open : {true, false}) {
        Host host;
        auto s = clock_spec("stop-rate", "3");
        s.account_fx_at_bar_open = at_bar_open;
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
        // The stop trades in the smaller bar at +5. At the rate of the chart bar's
        // opening, 107 + 10 - 2 - 2 covers 2 * 110 * 0.5. At the rate of its own
        // moment, 107 + 10 * 1.05 - 2 - 2 = 113.5 does not cover 2 * 110 * 1.05 * 0.5 = 115.5.
        CHECK(host.physical_position().signed_units == (at_bar_open ? 2 : 1));
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(refused.size() == (at_bar_open ? 0u : 1u));
        for (const auto& event : refused) CHECK(event.reason == no::MatchRejectReason::InitialMargin);
    }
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

void signal_price_uses_match_bar_equity_and_rate() {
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
        // AtMatch retains the signal price. Bar 2 opens at rate two:
        // floor((1100 + 10 * (100 - 80) * 2) * 0.5 / (100 * 2)) = 3.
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
// BacktestEngine::marked_equity_at(price, fx) is the engine's only spelling
// of the account's marked equity: marked_equity(price) is that function at
// the presented clock's rate. This row reads the kernel's own sources
// (comments stripped) and fails if the engine spells the arithmetic anywhere
// else again. The account of a run with orders of its own answers there itself,
// as it does for the margin look; row 9b holds the two equal by behaviour.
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
    std::size_t declarations = 0;      // native_host.hpp's one member declaration
    std::string engine_execution, consumer;
    for (const auto& path : paths) {
        const std::string code = code_of(read_text(path));
        REQUIRE(!code.empty());
        const std::string flat = squeezed(code);
        definitions += occurrences(code, "::marked_equity_at(");
        // Source: strategy_handle.hpp, BacktestEngine is another name of NativeStrategyHost.
        twins += occurrences(flat, "marked_equity_at(constBacktestEngine&");
        twins += occurrences(flat, "marked_equity_at(constNativeStrategyHost&");
        twins += occurrences(flat, "NativeExecutionConsumer::marked_equity_at");
        if (ends_with(path, "/include/pineforge/native_host.hpp")) {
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

    // The accessor is the one implementation at the presented clock's rate,
    // and nothing else.
    const auto accessor = body_of(engine_execution,
                                  "double BacktestEngine::marked_equity(double price) const");
    REQUIRE(accessor.has_value());
    CHECK(squeezed(*accessor) == "returnmarked_equity_at(price,active_account_currency_fx());");
#else
    std::printf("  PINEFORGE_E21_KERNEL_FILES is undefined\n");
    CHECK(false);
#endif
}

// ── 9b. The margin look's equity is the marked equity ───────────────────
// The margin look and BacktestEngine::marked_equity_at both take the equity
// from the order machine's account, each at a rate of its own. The two must
// agree at every price. The one of the look is not public, but its
// liquidation price is: the price at which that equity meets the maintenance
// requirement |Q| * P * point_value * fx * 0.5. That price can lie between
// two ticks, and the account sees it as it is. Each book holds an
// opening fee, long and short, at the account's own rate and at 2.5. No
// number is pinned: only the agreement of the two.
void the_margin_equity_is_the_marked_equity() {
    struct Book {
        const char* key;
        double units;
        double fx;
    };
    const Book books[] = {
        {"equity-agree-long", 15.0, 1.0},
        {"equity-agree-short", -15.0, 1.0},
        {"equity-agree-long-fx", 5.0, 2.5},
        {"equity-agree-short-fx", -5.0, 2.5},
    };
    for (const auto& book : books) {
        ClockHost host;
        host.open_units = book.units;
        auto spec = clock_spec(book.key);
        spec.margin = model();
        spec.account_fx = book.fx;
        spec.fee_value = 10.0;
        double units = 0.0;
        std::optional<double> level;
        double engine = 0.0;
        host.calculation = [&](Host& h) {
            units = h.physical_position().signed_units;
            level = h.native_liquidation_price();
            if (level) engine = host.marked_equity_at(*level, book.fx);
        };
        run_bars(host, spec, std::nullopt, {calm(0), calm(1), calm(2)});
        // The book stands as opened: no call has cut it.
        CHECK(host.margin_calls.empty());
        REQUIRE(units == book.units);
        REQUIRE(level.has_value());
        const double size = units < 0.0 ? -units : units;
        // expectation corrected: 829.95 -> 830 and 746.625 -> 746.66666666666674,
        // because a program's account sees the price as it is, also between two
        // ticks (docs/pages/native-engine.md, "Price grid"), as in version 1.16.0.
        near(engine, size * *level * spec.point_value * book.fx * 0.5);
    }
}

void overflowing_mark_reverts_on_next_bar() {
    auto s = clock_spec("equity-overflow");
    s.report_policy = NativeReportPolicy::KernelRecorded;
    s.initial_capital = 0x1.8p1023;
    s.point_value = 0x1p1022;
    s.price_tick = 1;
    for (double units : {1.0, -1.0}) {
        ClockHost host;
        host.open_units = units;
        const double entry = units > 0 ? 1 : 2;
        host.mark = entry;
        const Bar bars[] = {calm(0, entry), calm(1, entry), calm(2, entry + units), calm(3, entry)};
        begin(host, s, std::nullopt);
        host.run(bars, 4);
        // One favourable point adds 2^1022 to 3 * 2^1022. Only the sum overflows.
        REQUIRE(host.seen.size() == 1);
        CHECK(host.seen.front().units == units);
        CHECK(host.bars == 4);
        CHECK(host.last_run_status() == 0);
        REQUIRE(host.equity_curve_.size() == 4);
        CHECK(std::isinf(host.equity_curve_[2].equity) && host.equity_curve_[2].equity > 0);
        CHECK(host.equity_curve_.back().equity == s.initial_capital);
    }
}

// ── 10. The settlement inspection takes its rate (R5 lane E21) ──────────
// Two of the placement gate's three FX-bearing terms are the engine's pure
// settlement inspection: the resulting notional and the quoted charges. So
// the inspection takes the rate from its caller
// (BacktestEngine::inspect_native_settlement_scoped_at) and reads no clock;
// inspect_native_settlement_scoped() is that inspection at the presented
// clock's rate, bit for bit. Percent fee 1 %, LONG 5 at 100 held, a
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
            opening, fill, ex::Book{}, account_currency_fx_at(context.coordinate.effective_time_ms));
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
    // The clock's own inspection IS the rate-explicit one at the clock's rate.
    // expectation corrected: 1950 -> 5850 and 14.5 -> 43.5, as in 1.16.0's copy of this
    // test, because a question without a price's moment takes the rate of the instant
    // the run presents (docs/pages/native-engine.md).
    CHECK(host.at_clock.status == host.at_clock_rate.status);
    CHECK(host.at_clock.closed_units == host.at_clock_rate.closed_units);
    CHECK(host.at_clock.opened_units == host.at_clock_rate.opened_units);
    CHECK(host.at_clock.resulting_abs_units == host.at_clock_rate.resulting_abs_units);
    CHECK(host.at_clock.resulting_lot_count == host.at_clock_rate.resulting_lot_count);
    CHECK(host.at_clock.resulting_abs_notional == host.at_clock_rate.resulting_abs_notional);
    CHECK(host.at_clock.current_ticket == host.at_clock_rate.current_ticket);
    CHECK(host.at_clock.would_open == host.at_clock_rate.would_open);
    CHECK(host.at_clock.incoming_short == host.at_clock_rate.incoming_short);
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

    // make_command_context asks for the money as well and reads the host through
    // a const reference.
    const auto context = definitions_of(consumer, "NativeExecutionConsumer::make_command_context(");
    REQUIRE(context.size() == 1);
    CHECK(squeezed(context[0].first).find("(constNativeStrategyHost&engine,") != std::string::npos);
    CHECK(context[0].second.find("current_bar_") == std::string::npos);
    CHECK(context[0].second.find("const_cast") == std::string::npos);
    for (const char* head : {"NativeExecutionConsumer::submit_with_surface(",
                             "NativeExecutionConsumer::replace_with_surface("}) {
        const auto found = definitions_of(consumer, head);
        REQUIRE(found.size() == 1);
        CHECK(found[0].second.find("current_bar_") == std::string::npos);
    }

    // The machine's own picking of lots takes the engine const as well.
    // Source: strategy_handle.hpp, BacktestEngine is another name of NativeStrategyHost.
    const struct { const std::string& source; const char* head; const char* reads_only; } inspection[] = {
        {engine_execution, "BacktestEngine::inspect_native_settlement_scoped_at(", ")const"},
        {consumer, "NativeExecutionConsumer::what_if(", "(constNativeStrategyHost&engine,"},
        {consumer, "NativeExecutionConsumer::stage_cuts(", "constNativeStrategyHost&host,"},
        {engine_execution, "BacktestEngine::finish_native_settlement_stage(", ")const"},
        {engine_execution, "BacktestEngine::quote_execution_commissions(", ")const"},
        {engine_execution, "BacktestEngine::inspect_native_settlement_stage(", ")const"},
        {engine_execution, "BacktestEngine::marked_equity_at(", ")const"},
    };
    for (const auto& row : inspection) {
        const auto found = definitions_of(row.source, row.head);
        REQUIRE(found.size() == 1);
        CHECK(squeezed(found[0].first).find(row.reads_only) != std::string::npos);
        CHECK(found[0].second.find("current_bar_") == std::string::npos);
        CHECK(found[0].second.find("active_account_currency_fx") == std::string::npos);
        CHECK(found[0].second.find("const_cast") == std::string::npos);
    }
#else
    std::printf("  PINEFORGE_E21_KERNEL_FILES is undefined\n");
    CHECK(false);
#endif
}

void held_lot_uses_each_chart_close_and_rate() {
    auto spec = clock_spec("held-lot-curve");
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.point_value = 5.0;
    spec.fee_value = 1.0;
    const std::vector<Bar> bars{calm(0), calm(1), calm(2, 103), calm(3, 98), calm(4, 98)};
    // Each step stands at a bar's close, which has the moment of the next opening.
    const NativeFxCurve fx{{T + 3 * kMinute, T + 4 * kMinute, T + 5 * kMinute}, {2.0, 1.5, 3.0}};
    ClockHost host;
    host.open_units = 2.0;
    run_bars(host, spec, fx, bars);
    REQUIRE(host.seen.size() == 1 && host.lots().size() == 1);
    REQUIRE(host.seen.front().price == 100.0 && host.seen.front().units == 2.0);
    REQUIRE(host.equity_curve_.size() == bars.size());
    // The final two closes differ only in FX. The ticket at 100 costs 1.
    // expectation corrected: 999 -> 1000 plus the open profit, because an
    // entry's fee counts with its close (docs/pages/native-engine.md,
    // "Reporting for native hosts").
    const double rates[] = {2.0, 1.5, 3.0};
    for (std::size_t i = 2; i < bars.size(); ++i) {
        const auto& point = host.equity_curve_[i];
        const double gross = (bars[i].close - 100.0) * 2.0 * 5.0 * rates[i - 2];
        CHECK(point.time_ms == bars[i].timestamp);
        CHECK(point.open_profit == gross);
        CHECK(point.equity == 1000.0 + gross);
    }
}

// The curve has a point at T+1m and one at T+3m. The rate read at a moment is
// still there just before the moment that is named for it, and no longer then.
// Behind the last point, and without a curve, none is named.
void a_rate_stays_until_the_next_point() {
    constexpr auto never = std::numeric_limits<std::int64_t>::max();
    const std::vector<Bar> bars{calm(0), calm(1), calm(2), calm(3)};
    const NativeFxCurve curve{{T + kMinute, T + 3 * kMinute}, {2.0, 3.0}};
    ClockHost host;
    run_bars(host, clock_spec("fx-clock-until"), curve, bars);
    const struct { std::int64_t at, until; double rate, then; } rows[] = {
        {T, T + kMinute, 1.0, 2.0},
        {T + kMinute - 1, T + kMinute, 1.0, 2.0},
        {T + kMinute, T + 3 * kMinute, 2.0, 3.0},
        {T + 3 * kMinute - 1, T + 3 * kMinute, 2.0, 3.0},
    };
    for (const auto& row : rows) {
        CHECK(host.rate_until(row.at) == row.until);
        CHECK(host.rate_at(row.at) == row.rate);
        CHECK(host.rate_at(row.until - 1) == row.rate);
        CHECK(host.rate_at(row.until) == row.then);
    }
    CHECK(host.rate_until(T + 3 * kMinute) == never);
    ClockHost fixed;
    run_bars(fixed, clock_spec("fx-clock-fixed"), std::nullopt, bars);
    CHECK(fixed.rate_until(T) == never);
}

}  // namespace

int main() {
    test("a rate stays until the next point", a_rate_stays_until_the_next_point);
    test("held lot uses each chart close and rate", held_lot_uses_each_chart_close_and_rate);
    test("applied check converts at its own fill", applied_check_converts_at_its_own_fill);
    test("both terms convert at the cursor", both_terms_convert_at_the_cursor);
    test("one opening quote for the account at close", the_close_uses_one_rate_for_the_account);
    test("terminal FX follows the price bar", the_terminal_quote_belongs_to_the_price_bar);
    test("the receipt converts at the fill it booked", the_receipt_converts_at_the_fill_it_booked);
    test("batch and stream take the same instants", stream_twin);
    test("the tick route keeps its refusal", the_tick_route_keeps_its_refusal);
    test("placement gate converts at its acceptance point",
         placement_gate_converts_at_its_acceptance_point);
    test("a staged series prices each calculation at its moment",
         staged_series_prices_each_calculation_at_its_moment);
    test("the model spelling takes the same gate", the_model_spelling_takes_the_same_gate);
    test("placement gate refuses what its point cannot fund",
         placement_gate_refuses_what_its_point_cannot_fund);
    test("placement gate takes its equity at its point",
         placement_gate_takes_its_equity_at_its_point);
    test("placement gate nets its ticket at its point",
         placement_gate_nets_its_ticket_at_its_point);
    test("a crossed limit uses its fill price", crossed_limits_use_the_execution_price);
    test("a higher rate at the open refuses the buy", [] {
        market_buy_across_a_rate_change(2.5);
    });
    test("a lower rate at the open reduces the ticket", [] {
        market_buy_across_a_rate_change(0.5);
    });
    test("a resumed buy is asked at the rate of its fill",
         resumed_buy_is_asked_at_the_rate_of_its_fill);
    test("check frozen units before queuing", frozen_units_are_checked_at_acceptance);
    test("sub-unit addition is refused before placement", a_sub_unit_addition_is_refused);
    test("an activated limit is asked at its fill", an_activated_limit_already_inside_its_price);
    test("fund the precise remainder", a_small_remainder_uses_the_book_quantity);
    test("fund the resolved target", resolved_terms_set_the_whole_opening);
    test("partial fills keep the bound size", each_partial_fill_uses_the_bound_total);
    test("the fill is asked at the executable trigger", placement_uses_executable_levels);
    test("the first price uses directional ticks", admission_prices_each_side_on_the_declared_tick);
    test("unfunded cash is refused at the match", unfunded_cash_is_refused_at_the_match);
    test("signal size uses the funds of its fill at either sizing time", [] {
        signal_quantity_uses_the_funds_of_its_fill(no::SizeTime::AtAcceptance);
        signal_quantity_uses_the_funds_of_its_fill(no::SizeTime::AtMatch);
    });
    test("opening depends on the current position", opening_depends_on_the_position_at_execution);
    test("a reduction has no ceiling", a_reduction_has_no_ceiling);
    test("an addition within the funds fills at the open", addition_within_the_funds_fills_at_the_open);
    test("call tick and the call's own rate", call_uses_the_printed_tick_and_its_own_rate);
    test("a stop asks its money at the rate of its fill", stop_asks_its_money_at_the_rate_of_its_fill);
    test("paid fees use the rate of their fill", a_payment_uses_the_rate_of_its_fill);
    test("the turn keeps the target at equality", reversal_preserves_the_exact_target);
    test("signal price uses match bar equity and rate", signal_price_uses_match_bar_equity_and_rate);
    test("the freeze takes its equity at the same point",
         the_freeze_takes_its_equity_at_the_same_point);
    test("a gate without a curve is untouched", a_gate_without_a_curve_is_untouched);
    test("the stream gate decides what the batch decides",
         the_stream_gate_decides_what_the_batch_decides);
    test("one marked equity, one implementation", one_marked_equity_implementation);
    test("the margin look's equity is the marked equity",
         the_margin_equity_is_the_marked_equity);
    test("the next mark can be finite after an overflow", overflowing_mark_reverts_on_next_bar);
    test("the inspection converts at the rate it is given",
         the_inspection_converts_at_the_rate_it_is_given);
    test("submitting touches no clock", submitting_touches_no_clock);
    std::printf("E3 margin FX clock: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
