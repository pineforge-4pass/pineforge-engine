// Issue #1193: ticks-mode bar-open follow-ups compared against a separate batch
// run over the same bars.
//
// Each row runs a 24x7 calendar where every script bar is completed by its own
// last input, so no script bar closes lazily.
//
// Rows covered (source-free; runs in kernel-only and full profiles):
//   1.  order submitted from on_native_bar_open at a tick-formed open fills at
//       that opening print, matching batch record by record (time, price,
//       quantity, trades, position, balance); companion control verifies an
//       order submitted from on_native_tick at that same print still waits for
//       the next print;
//   2a. documented pin — opening print does not breach maintenance while a
//       later print in the same bar does: batch marks the bar's OHLC adverse
//       low at BarOpen (margin_sizing_price with has_margin_path_), while
//       ticks checks every print and liquidates at the first breaching print
//       (remaining timing and price difference against batch, #1199);
//   2b. documented pin — opening print breaches maintenance and a later print
//       is deeper: batch sizes one bar-open liquidation from the bar's low and
//       fills at the open, while ticks liquidates at the opening print and
//       liquidates again when the deeper print arrives (#1199);
//   3a. script timeframe above input timeframe (script "5" over input "1"),
//       comparing bar-open calls, margin events, risk events, orders, rejects,
//       fills, trades, position, and balance against batch;
//   3b. bar whose open is neither its high nor its low (open strictly inside
//       (low, high)), comparing bar-open calls, margin events, risk events,
//       orders, rejects, fills, trades, position, and balance against batch;
//   4.  documented pin — warm-up ending partway through a higher-timeframe
//       script bar (input_tf="1", script_tf="5"): pins that ticks runs bar 1's
//       bar-open checks at the first realtime print rather than at bar 1's
//       warm-up open.
#include "native_current_fixture.hpp"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

using namespace r4_test;

namespace {

constexpr std::int64_t kMinute = 60000LL;

Bar flat_bar(std::int64_t timestamp, double price, double volume = 1.0) {
    return {price, price, price, price, volume, timestamp};
}

NativeRunSpec base_spec(const char* key, const char* input_tf = "1",
                        const char* script_tf = "1", double capital = 1000.0,
                        NativeCloseExecution close_exec = NativeCloseExecution::AfterCalculation) {
    NativeRunSpec s;
    s.event_retention = NativeEventRetention::Full;
    s.identity = {key, 1};
    s.input_tf = input_tf;
    s.script_tf = script_tf;
    s.ticker = "T1193";
    s.tickerid = "TEST:T1193";
    s.type = "crypto";
    s.currency = "USD";
    s.basecurrency = "USD";
    s.description = "issue 1193 ticks bar-open followups";
    s.volumetype = "base";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = capital;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    s.close_execution = close_exec;
    return s;
}

NativeMarginModel margin_model(double initial, double maintenance,
                               NativeLiquidationSizing sizing = NativeLiquidationSizing::RestoreMinimum,
                               NativeLiquidationCheck check = NativeLiquidationCheck::PathAdverseExtreme) {
    NativeMarginModel m;
    m.initial_long = initial;
    m.initial_short = initial;
    m.maintenance_long = maintenance;
    m.maintenance_short = maintenance;
    m.sizing = sizing;
    m.check = check;
    return m;
}

NativeLossLimit loss_limit(double value, bool percent = false) {
    NativeLossLimit l;
    l.value = value;
    l.percent = percent;
    return l;
}

struct BarOpenRecord {
    int interval_index = -1;
    std::int64_t script_bar_open_ms = 0;
    std::int64_t effective_time_ms = 0;
    double bar_open = 0.0;
    NativePriceProvenance provenance = NativePriceProvenance::Confirmed;
};

struct MarginCheckRecord {
    int interval_index = -1;
    std::int64_t effective_time_ms = 0;
    double mark = 0.0;
    NativePriceProvenance provenance = NativePriceProvenance::Confirmed;
};

struct FollowupHost final : Host {
    std::function<void(FollowupHost&, int)> rule;
    std::function<void(FollowupHost&, const NativeDecisionContext&)> open_rule;
    std::function<void(FollowupHost&, const NativeTickContext&)> tick_rule;
    int bars = 0;
    std::vector<Bar> closed_bars;
    std::vector<BarOpenRecord> bar_opens;
    mutable std::vector<MarginCheckRecord> bar_open_margin_checks;
    std::vector<no::MarginCallEvent> margin_calls;

    void on_native_bar_open(const Bar& bar, const NativeDecisionContext& ctx) override {
        bar_opens.push_back(BarOpenRecord{
            ctx.coordinate.interval_index,
            ctx.script_bar_open_ms,
            ctx.coordinate.effective_time_ms,
            bar.open,
            ctx.coordinate.provenance,
        });
        if (open_rule) open_rule(*this, ctx);
    }
    void on_native_tick(const Bar&, const NativeTickContext& ctx) override {
        if (tick_rule) tick_rule(*this, ctx);
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        closed_bars.push_back(bar);
        const int index = bars++;
        if (rule) rule(*this, index);
    }
    bool margin_check_allowed(const NativeMarginCheckPoint& point) const override {
        if (point.kind == NativeMarginCheckKind::BarOpen) {
            bar_open_margin_checks.push_back(MarginCheckRecord{
                point.cursor.point.interval_index,
                point.cursor.point.effective_time_ms,
                point.mark,
                point.cursor.point.provenance,
            });
        }
        return true;
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }
};

void compare_runs(const FollowupHost& batch, const FollowupHost& ticks) {
    CHECK(ticks.bars == batch.bars);
    REQUIRE(ticks.closed_bars.size() == batch.closed_bars.size());
    for (std::size_t i = 0; i < batch.closed_bars.size(); ++i) {
        CHECK(ticks.closed_bars[i].timestamp == batch.closed_bars[i].timestamp);
        near(ticks.closed_bars[i].open, batch.closed_bars[i].open);
        near(ticks.closed_bars[i].high, batch.closed_bars[i].high);
        near(ticks.closed_bars[i].low, batch.closed_bars[i].low);
        near(ticks.closed_bars[i].close, batch.closed_bars[i].close);
        near(ticks.closed_bars[i].volume, batch.closed_bars[i].volume);
    }

    REQUIRE(ticks.bar_opens.size() == batch.bar_opens.size());
    for (std::size_t i = 0; i < batch.bar_opens.size(); ++i) {
        CHECK(ticks.bar_opens[i].interval_index == batch.bar_opens[i].interval_index);
        CHECK(ticks.bar_opens[i].script_bar_open_ms == batch.bar_opens[i].script_bar_open_ms);
        CHECK(ticks.bar_opens[i].effective_time_ms == batch.bar_opens[i].effective_time_ms);
        near(ticks.bar_opens[i].bar_open, batch.bar_opens[i].bar_open);
    }

    near(ticks.physical_position().signed_units, batch.physical_position().signed_units);
    near(ticks.balance(), batch.balance());

    const auto batch_accepted = events<no::AcceptedEvent>(batch);
    const auto ticks_accepted = events<no::AcceptedEvent>(ticks);
    REQUIRE(ticks_accepted.size() == batch_accepted.size());
    for (std::size_t i = 0; i < batch_accepted.size(); ++i) {
        CHECK(ticks_accepted[i].request().label == batch_accepted[i].request().label);
        CHECK(ticks_accepted[i].request().comment == batch_accepted[i].request().comment);
        CHECK(ticks_accepted[i].definition->origin == batch_accepted[i].definition->origin);
        CHECK(ticks_accepted[i].request().intent.index()
              == batch_accepted[i].request().intent.index());
        CHECK(ticks_accepted[i].request().trigger.index()
              == batch_accepted[i].request().trigger.index());
    }

    const auto batch_fills = events<no::ExecutionAppliedEvent>(batch);
    const auto ticks_fills = events<no::ExecutionAppliedEvent>(ticks);
    REQUIRE(ticks_fills.size() == batch_fills.size());
    for (std::size_t i = 0; i < batch_fills.size(); ++i) {
        CHECK(ticks_fills[i].request().label == batch_fills[i].request().label);
        CHECK(ticks_fills[i].request().comment == batch_fills[i].request().comment);
        CHECK(ticks_fills[i].definition->origin == batch_fills[i].definition->origin);
        CHECK(ticks_fills[i].interval_index() == batch_fills[i].interval_index());
        CHECK(ticks_fills[i].cursor.point.effective_time_ms
              == batch_fills[i].cursor.point.effective_time_ms);
        near(ticks_fills[i].resolved_price, batch_fills[i].resolved_price);
        near(ticks_fills[i].opened_units, batch_fills[i].opened_units);
        near(ticks_fills[i].closed_units, batch_fills[i].closed_units);
    }

    const auto batch_rejects = events<no::MatchRejectedEvent>(batch);
    const auto ticks_rejects = events<no::MatchRejectedEvent>(ticks);
    REQUIRE(ticks_rejects.size() == batch_rejects.size());
    for (std::size_t i = 0; i < batch_rejects.size(); ++i) {
        CHECK(ticks_rejects[i].request().label == batch_rejects[i].request().label);
        CHECK(ticks_rejects[i].reason == batch_rejects[i].reason);
        CHECK(ticks_rejects[i].cursor.point.interval_index
              == batch_rejects[i].cursor.point.interval_index);
        CHECK(ticks_rejects[i].cursor.point.effective_time_ms
              == batch_rejects[i].cursor.point.effective_time_ms);
    }

    const auto batch_margin = events<no::MarginCallEvent>(batch);
    const auto ticks_margin = events<no::MarginCallEvent>(ticks);
    REQUIRE(ticks_margin.size() == batch_margin.size());
    for (std::size_t i = 0; i < batch_margin.size(); ++i) {
        CHECK(ticks_margin[i].side == batch_margin[i].side);
        CHECK(ticks_margin[i].cursor.point.interval_index
              == batch_margin[i].cursor.point.interval_index);
        CHECK(ticks_margin[i].cursor.point.effective_time_ms
              == batch_margin[i].cursor.point.effective_time_ms);
        near(ticks_margin[i].mark, batch_margin[i].mark);
        near(ticks_margin[i].units, batch_margin[i].units);
        near(ticks_margin[i].position_before, batch_margin[i].position_before);
        near(ticks_margin[i].position_after, batch_margin[i].position_after);
    }

    const auto batch_risk = events<no::NativeRiskEvent>(batch);
    const auto ticks_risk = events<no::NativeRiskEvent>(ticks);
    REQUIRE(ticks_risk.size() == batch_risk.size());
    for (std::size_t i = 0; i < batch_risk.size(); ++i) {
        CHECK(ticks_risk[i].kind == batch_risk[i].kind);
        CHECK(ticks_risk[i].cursor.point.interval_index
              == batch_risk[i].cursor.point.interval_index);
        CHECK(ticks_risk[i].cursor.point.effective_time_ms
              == batch_risk[i].cursor.point.effective_time_ms);
        near(ticks_risk[i].limit, batch_risk[i].limit);
        near(ticks_risk[i].observed, batch_risk[i].observed);
    }

    REQUIRE(ticks.rows().size() == batch.rows().size());
    for (std::size_t i = 0; i < batch.rows().size(); ++i) {
        const Trade expected = batch.rows().at(i);
        const Trade actual = ticks.rows().at(i);
        CHECK(actual.entry_id == expected.entry_id);
        CHECK(actual.exit_id == expected.exit_id);
        CHECK(actual.exit_comment == expected.exit_comment);
        CHECK(actual.is_long == expected.is_long);
        CHECK(actual.entry_bar_index == expected.entry_bar_index);
        CHECK(actual.exit_bar_index == expected.exit_bar_index);
        near(actual.qty, expected.qty);
        near(actual.entry_price, expected.entry_price);
        near(actual.exit_price, expected.exit_price);
        near(actual.pnl, expected.pnl);
    }
}

// Item 1: an order submitted from on_native_bar_open at a tick-formed open
// fills at that opening print, matching batch replay on time, price, quantity,
// and every other record.
// Setup: 24x7 UTC, input_tf = script_tf = "1", capital = 10000, NextEligiblePoint.
// Bar 0 (warmup): flat 100.
// Bar 1 (ticks): 100 at T+1m, 104 at T+1m+1s, 102 at T+1m+2s -> {100, 104, 100, 102}.
// Bar 2 (ticks): 106 at T+2m -> flat 106.
// Leg (a): on_native_bar_open at bar 1 submits market buy 10 "open_buy";
//   on_native_bar at bar 1 submits flat "exit". Both batch and ticks fill
//   "open_buy" at (T+1m, 100, 10) and "exit" at (T+2m, 106, 10), pnl = +60,
//   balance = 10060. Fails on c1450b10 because record_pre_open_birth and
//   pre_open_birth_eligible require NativePathPhase::Open while ObservedPrint
//   carries NativePathPhase::None, delaying "open_buy" to (T+1m+1s, 104).
// Leg (b): control — an order submitted from on_native_tick at that same
//   opening print still waits for the next print (T+1m+1s, 104), pnl = +20.
void row_1_bar_open_order_at_opening_print() {
    const std::vector<Bar> formed = {
        flat_bar(T, 100.0, 1.0),
        {100.0, 104.0, 100.0, 102.0, 3.0, T + kMinute},
        flat_bar(T + 2 * kMinute, 106.0, 1.0),
    };
    auto exit_rule = [](FollowupHost& h, int index) {
        if (index == 1) (void)put(h, flat("exit"));
    };
    auto open_rule = [](FollowupHost& h, const NativeDecisionContext& ctx) {
        if (ctx.coordinate.interval_index == 1) {
            (void)put(h, tx(10.0, "open_buy"));
        }
    };

    // Leg (a): market order from on_native_bar_open at a tick-formed open.
    {
        auto s = base_spec("1193-p1-open-order", "1", "1", 10000.0,
                           NativeCloseExecution::NextEligiblePoint);

        FollowupHost batch;
        batch.open_rule = open_rule;
        batch.rule = exit_rule;
        REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
        batch.run(formed.data(), static_cast<int>(formed.size()));
        completed(batch);

        FollowupHost ticks;
        ticks.open_rule = open_rule;
        ticks.rule = exit_rule;
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(&formed[0], 1, "1", "1"));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute, 1, 100.0, 1.0}));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 1000, 2, 104.0, 1.0}));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 2000, 3, 102.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kMinute, 4, 106.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        const auto bf = events<no::ExecutionAppliedEvent>(batch);
        REQUIRE(bf.size() == 2);
        CHECK(bf[0].request().label == "open_buy");
        CHECK(bf[0].interval_index() == 1);
        CHECK(bf[0].cursor.point.effective_time_ms == T + kMinute);
        near(bf[0].resolved_price, 100.0);
        near(bf[0].opened_units, 10.0);
        CHECK(bf[1].request().label == "exit");
        CHECK(bf[1].interval_index() == 2);
        CHECK(bf[1].cursor.point.effective_time_ms == T + 2 * kMinute);
        near(bf[1].resolved_price, 106.0);
        near(bf[1].closed_units, 10.0);
        near(batch.balance(), 10060.0);
        near(batch.physical_position().signed_units, 0.0);

        compare_runs(batch, ticks);
    }

    // Leg (b): control — on_native_tick at the opening print still waits for
    // the next print.
    {
        auto s = base_spec("1193-p1-tick-control", "1", "1", 10000.0,
                           NativeCloseExecution::NextEligiblePoint);
        FollowupHost ticks;
        ticks.tick_rule = [](FollowupHost& h, const NativeTickContext& ctx) {
            if (ctx.sequence == 1) (void)put(h, tx(10.0, "tick_buy"));
        };
        ticks.rule = exit_rule;
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(&formed[0], 1, "1", "1"));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute, 1, 100.0, 1.0}));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 1000, 2, 104.0, 1.0}));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 2000, 3, 102.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kMinute, 4, 106.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        const auto tf = events<no::ExecutionAppliedEvent>(ticks);
        REQUIRE(tf.size() == 2);
        CHECK(tf[0].request().label == "tick_buy");
        CHECK(tf[0].interval_index() == 1);
        CHECK(tf[0].cursor.point.effective_time_ms == T + kMinute + 1000);
        near(tf[0].resolved_price, 104.0);
        near(tf[0].opened_units, 10.0);
        CHECK(tf[1].request().label == "exit");
        CHECK(tf[1].interval_index() == 2);
        CHECK(tf[1].cursor.point.effective_time_ms == T + 2 * kMinute);
        near(tf[1].resolved_price, 106.0);
        near(tf[1].closed_units, 10.0);
        near(ticks.balance(), 10020.0);
        near(ticks.physical_position().signed_units, 0.0);
    }
}

// Item 2a (documented pin): opening print does not breach maintenance, later
// intrabar low does. Batch deliver_confirmed_script sets has_margin_path_ = true
// over the complete bar so margin_sizing_price scans bar.low (64) at BarOpen;
// ticks checks every print as it arrives (#1199), so bar 1's BarOpen print (90)
// does not breach and the later print (64 at T+1m+2s) fires and fills the
// liquidation at 64, leaving the expected timing and price difference vs batch.
// Setup: 24x7 UTC, input_tf = script_tf = "1", capital = 1200, initial = 0.5,
// maintenance = 0.5, point_value = 1, fx = 1, fee = 0.
// Bar 0 (warmup): flat 100 -> enters long 20 @ 100 at bar close.
//   Equity E(P) = 1200 + 20 * (P - 100) = 20*P - 800.
//   Required R(P) = 20 * P * 0.5 = 10*P.
//   Liquidation level L satisfies 20*L - 800 = 10*L -> L = 80.
// Bar 1: ticks 90 (T+1m+1s), 64 (T+1m+2s), 90 (T+1m+3s) -> {90, 90, 64, 90}.
//   - Ticks BarOpen mark is 90 (no breach); 2nd print (64 at T+1m+2s) breaches
//     (E(64) = 480 < R(64) = 640, unit_margin = 32 -> restore = 5) and fills at 64:
//     * RestoreMinimum + PathAdverseExtreme:     fills 5  @ 64 -> pos 15, bal 1020, pnl -180.
//     * RestoreMinimum + PathAdverseExtremeMark: fills 5  @ 64 -> pos 15, bal 1020, pnl -180.
//     * Flatten        + PathAdverseExtreme:     fills 20 @ 64 -> pos  0, bal  480, pnl -720.
//   - Batch BarOpen mark is the modeled adverse low 64 (has_margin_path_ true)
//     at T+1m:
//     * RestoreMinimum + PathAdverseExtreme:     fills 5  @ 80 -> pos 15, bal 1100, pnl -100.
//     * RestoreMinimum + PathAdverseExtremeMark: fills 5  @ 64 -> pos 15, bal 1020, pnl -180.
//     * Flatten        + PathAdverseExtreme:     fills 20 @ 80 -> pos  0, bal  800, pnl -400.
// Bar 2: flat 90 -> no breach in either host (E(90) >= R(90)).
void row_2a_margin_mark_open_not_adverse_no_open_breach() {
    struct Variant {
        const char* key;
        NativeLiquidationSizing sizing;
        NativeLiquidationCheck check;
        double batch_fill_price;
        double batch_units;
        double batch_pos_after;
        double batch_balance;
        double batch_pnl;
        double ticks_balance;
        double ticks_pnl;
    };
    const Variant variants[] = {
        {"1193-m2a-restore-level", NativeLiquidationSizing::RestoreMinimum,
         NativeLiquidationCheck::PathAdverseExtreme, 80.0, 5.0, 15.0, 1100.0, -100.0,
         1020.0, -180.0},
        {"1193-m2a-restore-mark", NativeLiquidationSizing::RestoreMinimum,
         NativeLiquidationCheck::PathAdverseExtremeMark, 64.0, 5.0, 15.0, 1020.0, -180.0,
         1020.0, -180.0},
        {"1193-m2a-flatten-level", NativeLiquidationSizing::Flatten,
         NativeLiquidationCheck::PathAdverseExtreme, 80.0, 20.0, 0.0, 800.0, -400.0,
         480.0, -720.0},
    };
    const std::vector<Bar> formed = {
        flat_bar(T, 100.0, 1.0),
        {90.0, 90.0, 64.0, 90.0, 3.0, T + kMinute},
        flat_bar(T + 2 * kMinute, 90.0, 1.0),
    };
    auto rule = [](FollowupHost& h, int index) {
        if (index == 0) (void)put(h, tx(20.0, "entry"));
    };

    for (const auto& v : variants) {
        auto s = base_spec(v.key, "1", "1", 1200.0);
        s.margin = margin_model(0.5, 0.5, v.sizing, v.check);

        FollowupHost batch;
        batch.rule = rule;
        REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
        batch.run(formed.data(), static_cast<int>(formed.size()));
        completed(batch);

        FollowupHost ticks;
        ticks.rule = rule;
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(&formed[0], 1, "1", "1"));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 1000, 1, 90.0, 1.0}));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 2000, 2, 64.0, 1.0}));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 3000, 3, 90.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kMinute + 1000, 4, 90.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        CHECK(batch.bars == 3);
        CHECK(ticks.bars == 3);
        CHECK(batch.bar_opens.size() == 3);
        CHECK(ticks.bar_opens.size() == 3);

        // Pin BarOpen margin marks bar by bar.
        REQUIRE(batch.bar_open_margin_checks.size() == 3);
        REQUIRE(ticks.bar_open_margin_checks.size() == 3);
        near(batch.bar_open_margin_checks[0].mark, 100.0);
        near(ticks.bar_open_margin_checks[0].mark, 100.0);
        CHECK(batch.bar_open_margin_checks[1].interval_index == 1);
        CHECK(ticks.bar_open_margin_checks[1].interval_index == 1);
        near(batch.bar_open_margin_checks[1].mark, 64.0);
        near(ticks.bar_open_margin_checks[1].mark, 90.0);
        near(batch.bar_open_margin_checks[2].mark, 90.0);
        near(ticks.bar_open_margin_checks[2].mark, 90.0);

        // Pin margin events: batch liquidates at bar 1 open (T+1m); ticks
        // liquidates at the first breaching print (T+1m+2s @ 64).
        const auto batch_margin = events<no::MarginCallEvent>(batch);
        const auto ticks_margin = events<no::MarginCallEvent>(ticks);
        REQUIRE(batch_margin.size() == 1);
        REQUIRE(batch.margin_calls.size() == 1);
        // expectation corrected (#1199): ticks checks margin at every print and fires one margin call at the breaching print 64.
        REQUIRE(ticks_margin.size() == 1);
        // expectation corrected (#1199): ticks delivers the margin-call callback when the breaching print 64 liquidates.
        REQUIRE(ticks.margin_calls.size() == 1);
        CHECK(batch_margin[0].side == no::Side::Long);
        CHECK(batch_margin[0].cursor.point.interval_index == 1);
        CHECK(batch_margin[0].cursor.point.effective_time_ms == T + kMinute);
        near(batch_margin[0].mark, v.batch_fill_price);
        near(batch_margin[0].units, v.batch_units);
        near(batch_margin[0].position_before, 20.0);
        near(batch_margin[0].position_after, v.batch_pos_after);
        // expectation corrected (#1199): ticks margin call records the breaching print's time (T+1m+2s) and price (64), differing from batch's T+1m and level fill.
        CHECK(ticks_margin[0].side == no::Side::Long);
        CHECK(ticks_margin[0].cursor.point.interval_index == 1);
        CHECK(ticks_margin[0].cursor.point.effective_time_ms == T + kMinute + 2000);
        near(ticks_margin[0].mark, 64.0);
        near(ticks_margin[0].units, v.batch_units);
        near(ticks_margin[0].position_before, 20.0);
        near(ticks_margin[0].position_after, v.batch_pos_after);

        // Pin fills, trades, position, and balance beside each other.
        const auto batch_fills = events<no::ExecutionAppliedEvent>(batch);
        const auto ticks_fills = events<no::ExecutionAppliedEvent>(ticks);
        REQUIRE(batch_fills.size() == 2);
        // expectation corrected (#1199): ticks now applies the liquidation fill at the breaching print 64 in addition to the entry fill.
        REQUIRE(ticks_fills.size() == 2);
        CHECK(batch_fills[1].definition->origin == no::RequestOrigin::KernelLiquidation);
        CHECK(batch_fills[1].interval_index() == 1);
        CHECK(batch_fills[1].cursor.point.effective_time_ms == T + kMinute);
        near(batch_fills[1].resolved_price, v.batch_fill_price);
        near(batch_fills[1].closed_units, v.batch_units);
        CHECK(ticks_fills[1].definition->origin == no::RequestOrigin::KernelLiquidation);
        CHECK(ticks_fills[1].interval_index() == 1);
        CHECK(ticks_fills[1].cursor.point.effective_time_ms == T + kMinute + 2000);
        near(ticks_fills[1].resolved_price, 64.0);
        near(ticks_fills[1].closed_units, v.batch_units);

        REQUIRE(batch.rows().size() == 1);
        // expectation corrected (#1199): ticks closes one liquidation trade at the breaching print price 64.
        REQUIRE(ticks.rows().size() == 1);
        near(batch.rows().at(0).qty, v.batch_units);
        near(batch.rows().at(0).exit_price, v.batch_fill_price);
        near(batch.rows().at(0).pnl, v.batch_pnl);
        near(ticks.rows().at(0).qty, v.batch_units);
        near(ticks.rows().at(0).exit_price, 64.0);
        near(ticks.rows().at(0).pnl, v.ticks_pnl);

        near(batch.physical_position().signed_units, v.batch_pos_after);
        near(batch.balance(), v.batch_balance);
        // expectation corrected (#1199): ticks ends with the post-liquidation position reduced at print 64.
        near(ticks.physical_position().signed_units, v.batch_pos_after);
        // expectation corrected (#1199): ticks ends with the balance after realizing the liquidation fill at 64.
        near(ticks.balance(), v.ticks_balance);
    }
}

// Item 2b (documented pin): opening print already breaches maintenance, and a
// later print in the same bar is more adverse. Batch deliver_confirmed_script
// sets has_margin_path_ = true over the complete bar so margin_sizing_price
// sizes one open fill from bar.low (64); ticks checks every print as it arrives
// (#1199), liquidating at the opening print (80) and liquidating again when
// the deeper print (64) breaches the remaining position.
// Setup: 24x7 UTC, input_tf = script_tf = "1", capital = 1000, initial = 0.5,
// maintenance = 0.5, RestoreMinimum, PathAdverseExtreme.
// Bar 0 (warmup): flat 100 -> enters long 20 @ 100 at bar close.
//   E(P) = 1000 + 20 * (P - 100) = 20*P - 1000; R(P) = 10*P; level L = 100.
// Bar 1: ticks 80 (T+1m+1s), 64 (T+1m+2s), 80 (T+1m+3s) -> {80, 80, 64, 80}.
//   - Ticks BarOpen mark is opening print 80 (T+1m+1s):
//     E(80) = 600 < R(80) = 800, unit_margin = 40 -> restore = 200 / 40 = 5.
//     Fills 5 @ 80 -> pnl = -100, pos = 15, balance = 900.
//     AfterApplied at 80: E = 900 - 300 = 600 == R = 15 * 40 = 600 -> no 2nd call at 80.
//     Then 2nd print (64 at T+1m+2s) breaches the remaining 15 units:
//     E(64) = 900 + 15*(64 - 100) = 360 < R(64) = 15*32 = 480,
//     unit_margin = 32 -> restore = 120 / 32 = 3.75.
//     Fills 3.75 @ 64 -> pnl = -135, pos = 11.25, balance = 765.
//     AfterApplied at 64: E = 765 - 405 = 360 == R = 11.25*32 = 360 -> no 3rd call.
//   - Batch BarOpen mark is modeled adverse low 64 (T+1m):
//     E(64) = 280 < R(64) = 640, unit_margin = 32 -> restore = 360 / 32 = 11.25.
//     Fills 11.25 @ 80 -> pnl = -225, pos = 8.75, balance = 775.
//     AfterApplied at 64: E = 775 - 315 = 460 >= R = 8.75 * 32 = 280 -> no 2nd call.
// Bar 2: flat 85 -> safe in both hosts (ticks E=596.25 > R=478.125; batch E=643.75 > R=371.875).
void row_2b_margin_mark_open_breaches_deeper_low() {
    const std::vector<Bar> formed = {
        flat_bar(T, 100.0, 1.0),
        {80.0, 80.0, 64.0, 80.0, 3.0, T + kMinute},
        flat_bar(T + 2 * kMinute, 85.0, 1.0),
    };
    auto rule = [](FollowupHost& h, int index) {
        if (index == 0) (void)put(h, tx(20.0, "entry"));
    };
    auto s = base_spec("1193-m2b-both-breach", "1", "1", 1000.0);
    s.margin = margin_model(0.5, 0.5, NativeLiquidationSizing::RestoreMinimum,
                            NativeLiquidationCheck::PathAdverseExtreme);

    FollowupHost batch;
    batch.rule = rule;
    REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
    batch.run(formed.data(), static_cast<int>(formed.size()));
    completed(batch);

    FollowupHost ticks;
    ticks.rule = rule;
    REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(ticks.stream_begin(&formed[0], 1, "1", "1"));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 1000, 1, 80.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 2000, 2, 64.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 3000, 3, 80.0, 1.0}));
    REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kMinute + 1000, 4, 85.0, 1.0}));
    REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

    CHECK(batch.bars == 3);
    CHECK(ticks.bars == 3);
    CHECK(batch.bar_opens.size() == 3);
    CHECK(ticks.bar_opens.size() == 3);

    // Pin BarOpen margin marks bar by bar.
    REQUIRE(batch.bar_open_margin_checks.size() == 3);
    REQUIRE(ticks.bar_open_margin_checks.size() == 3);
    near(batch.bar_open_margin_checks[0].mark, 100.0);
    near(ticks.bar_open_margin_checks[0].mark, 100.0);
    near(batch.bar_open_margin_checks[1].mark, 64.0);
    near(ticks.bar_open_margin_checks[1].mark, 80.0);
    near(batch.bar_open_margin_checks[2].mark, 85.0);
    near(ticks.bar_open_margin_checks[2].mark, 85.0);

    // Batch records one margin call at bar 1 open (T+1m, 11.25 @ 80); ticks
    // records two calls: 5 @ 80 at T+1m+1s, then 3.75 @ 64 at T+1m+2s.
    const auto batch_margin = events<no::MarginCallEvent>(batch);
    const auto ticks_margin = events<no::MarginCallEvent>(ticks);
    REQUIRE(batch_margin.size() == 1);
    // expectation corrected (#1199): ticks checks the deeper print 64 and fires a second margin call after the opening-print liquidation.
    REQUIRE(ticks_margin.size() == 2);
    CHECK(batch_margin[0].side == no::Side::Long);
    CHECK(ticks_margin[0].side == no::Side::Long);
    CHECK(batch_margin[0].cursor.point.interval_index == 1);
    CHECK(ticks_margin[0].cursor.point.interval_index == 1);
    CHECK(batch_margin[0].cursor.point.effective_time_ms == T + kMinute);
    CHECK(ticks_margin[0].cursor.point.effective_time_ms == T + kMinute + 1000);
    near(batch_margin[0].mark, 80.0);
    near(ticks_margin[0].mark, 80.0);
    near(batch_margin[0].units, 11.25);
    near(ticks_margin[0].units, 5.0);
    near(batch_margin[0].position_before, 20.0);
    near(ticks_margin[0].position_before, 20.0);
    near(batch_margin[0].position_after, 8.75);
    near(ticks_margin[0].position_after, 15.0);
    // expectation corrected (#1199): ticks second margin call fills 3.75 at the deeper print (T+1m+2s, price 64).
    CHECK(ticks_margin[1].side == no::Side::Long);
    CHECK(ticks_margin[1].cursor.point.interval_index == 1);
    CHECK(ticks_margin[1].cursor.point.effective_time_ms == T + kMinute + 2000);
    near(ticks_margin[1].mark, 64.0);
    near(ticks_margin[1].units, 3.75);
    near(ticks_margin[1].position_before, 15.0);
    near(ticks_margin[1].position_after, 11.25);

    REQUIRE(batch.rows().size() == 1);
    // expectation corrected (#1199): ticks closes two liquidation trades (5 @ 80 at open, 3.75 @ 64 at the deeper print).
    REQUIRE(ticks.rows().size() == 2);
    near(batch.rows().at(0).qty, 11.25);
    near(batch.rows().at(0).pnl, -225.0);
    near(ticks.rows().at(0).qty, 5.0);
    near(ticks.rows().at(0).pnl, -100.0);
    near(ticks.rows().at(1).qty, 3.75);
    near(ticks.rows().at(1).exit_price, 64.0);
    near(ticks.rows().at(1).pnl, -135.0);

    near(batch.physical_position().signed_units, 8.75);
    near(batch.balance(), 775.0);
    // expectation corrected (#1199): ticks remaining position is 11.25 after the second liquidation at print 64.
    near(ticks.physical_position().signed_units, 11.25);
    // expectation corrected (#1199): ticks balance is 765 after realizing both the 5 @ 80 and 3.75 @ 64 liquidations.
    near(ticks.balance(), 765.0);
}

// Item 3a: script timeframe above input timeframe (script "5" over input "1"),
// aligned warm-up boundary, comparing bar-open calls, margin events, risk
// events, orders, rejects, fills, trades, position, and balance against batch.
// Setup: 24x7 UTC, input_tf = "1", script_tf = "5", capital = 1000,
// initial = maintenance = 0.5, Flatten + PathAdverseExtreme (L = 100),
// max_drawdown = 150 (BlockOpenings), AfterCalculation.
// Script bar 0 [T, T+5m) (warmup): 5 flat 100 bars -> enters long 20 @ 100.
// Script bar 1 [T+5m, T+10m) (realtime): opens at T+5m @ 90 -> BarOpen Flatten
//   fills 20 @ 90 (bal 800, pnl -200) and PreOpen risk fires MaxDrawdown
//   (observed 200 >= 150, BlockOpenings). Close rule submits "close_probe",
//   rejected by RiskLimit at AfterCalculationClose (T+10m).
// Script bar 2 [T+10m, T+15m) (realtime): on_native_bar_open at T+10m submits
//   "open_probe", rejected by RiskLimit at bar 2's opening print (T+10m).
//   Fails on c1450b10 because "open_probe" is deferred to T+11m.
void row_3a_higher_script_tf_bar_open_checks() {
    std::vector<Bar> inputs;
    inputs.reserve(15);
    for (int i = 0; i < 5; ++i) {
        inputs.push_back(flat_bar(T + i * kMinute, 100.0, 1.0));
    }
    inputs.push_back(Bar{90.0, 95.0, 90.0, 95.0, 2.0, T + 5 * kMinute});
    for (int i = 6; i < 15; ++i) {
        inputs.push_back(flat_bar(T + i * kMinute, 95.0, 1.0));
    }

    auto rule = [](FollowupHost& h, int index) {
        if (index == 0) (void)put(h, tx(20.0, "entry"));
        if (index == 1) (void)put(h, tx(5.0, "close_probe"));
    };
    auto open_rule = [](FollowupHost& h, const NativeDecisionContext& ctx) {
        if (ctx.coordinate.interval_index == 2) (void)put(h, tx(5.0, "open_probe"));
    };

    auto s = base_spec("1193-p3a-htf-5m", "1", "5", 1000.0,
                       NativeCloseExecution::AfterCalculation);
    s.margin = margin_model(0.5, 0.5, NativeLiquidationSizing::Flatten,
                            NativeLiquidationCheck::PathAdverseExtreme);
    NativeRiskLimits limits;
    limits.max_drawdown = loss_limit(150.0);
    limits.day_basis = NativeRiskDay::CalendarDayInTimezone;
    limits.action = NativeRiskAction::BlockOpenings;
    s.risk = limits;

    FollowupHost batch;
    batch.rule = rule;
    batch.open_rule = open_rule;
    REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
    batch.run(inputs.data(), static_cast<int>(inputs.size()));
    completed(batch);

    FollowupHost ticks;
    ticks.rule = rule;
    ticks.open_rule = open_rule;
    REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(ticks.stream_begin(inputs.data(), 5, "1", "5"));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 5 * kMinute, 1, 90.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 5 * kMinute + 1000, 2, 95.0, 1.0}));
    for (int i = 6; i < 10; ++i) {
        REQUIRE(ticks.stream_push_tick(
            TradeTick{T + i * kMinute, static_cast<std::uint64_t>(i - 3), 95.0, 1.0}));
    }
    REQUIRE(ticks.stream_advance_time(T + 10 * kMinute));
    for (int i = 10; i < 15; ++i) {
        REQUIRE(ticks.stream_push_tick(
            TradeTick{T + i * kMinute, static_cast<std::uint64_t>(i - 3), 95.0, 1.0}));
    }
    REQUIRE(ticks.stream_advance_time(T + 15 * kMinute));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

    CHECK(batch.bars == 3);
    CHECK(batch.bar_opens.size() == 3);
    const auto bm = events<no::MarginCallEvent>(batch);
    REQUIRE(bm.size() == 1);
    CHECK(bm[0].side == no::Side::Long);
    CHECK(bm[0].cursor.point.interval_index == 1);
    CHECK(bm[0].cursor.point.effective_time_ms == T + 5 * kMinute);
    near(bm[0].mark, 90.0);
    near(bm[0].units, 20.0);
    const auto br = events<no::NativeRiskEvent>(batch);
    REQUIRE(br.size() == 1);
    CHECK(br[0].kind == no::RiskLimitKind::MaxDrawdown);
    CHECK(br[0].cursor.point.interval_index == 1);
    CHECK(br[0].cursor.point.effective_time_ms == T + 5 * kMinute);
    near(br[0].limit, 150.0);
    near(br[0].observed, 200.0);
    const auto brej = events<no::MatchRejectedEvent>(batch);
    REQUIRE(brej.size() == 2);
    CHECK(brej[0].request().label == "close_probe");
    CHECK(brej[0].reason == no::MatchRejectReason::RiskLimit);
    CHECK(brej[0].cursor.point.interval_index == 1);
    CHECK(brej[0].cursor.point.effective_time_ms == T + 10 * kMinute);
    CHECK(brej[1].request().label == "open_probe");
    CHECK(brej[1].reason == no::MatchRejectReason::RiskLimit);
    CHECK(brej[1].cursor.point.interval_index == 2);
    CHECK(brej[1].cursor.point.effective_time_ms == T + 10 * kMinute);
    near(batch.physical_position().signed_units, 0.0);
    near(batch.balance(), 800.0);

    compare_runs(batch, ticks);
}

// Item 3b: a bar whose open is neither its high nor its low (open strictly
// inside (low, high)), comparing bar-open calls, margin events, risk events,
// orders, rejects, fills, trades, position, and balance against batch.
// Bar 0 (warmup): flat 100 -> enters long 20 @ 100 (L = 100, peak = 1000).
// Bar 1 (ticks): 90, 96, 82, 94 -> formed {90, 96, 82, 94} (low 82 < open 90
//   < high 96). Opening print 90 breaches maintenance (Flatten fills 20 @ 90)
//   and PreOpen MaxDrawdown (observed 200 >= 150, BlockOpenings). Close rule
//   submits "close_probe", rejected at AfterCalculationClose (T+2m).
// Bar 2 (ticks): 94 at T+2m, 94 at T+2m+1s; on_native_bar_open submits
//   "open_probe", rejected at T+2m (fails on c1450b10 where it lands at T+2m+1s).
void row_3b_open_not_adverse_extreme() {
    const std::vector<Bar> formed = {
        flat_bar(T, 100.0, 1.0),
        {90.0, 96.0, 82.0, 94.0, 4.0, T + kMinute},
        flat_bar(T + 2 * kMinute, 94.0, 2.0),
    };
    auto rule = [](FollowupHost& h, int index) {
        if (index == 0) (void)put(h, tx(20.0, "entry"));
        if (index == 1) (void)put(h, tx(5.0, "close_probe"));
    };
    auto open_rule = [](FollowupHost& h, const NativeDecisionContext& ctx) {
        if (ctx.coordinate.interval_index == 2) (void)put(h, tx(5.0, "open_probe"));
    };

    auto s = base_spec("1193-p3b-open-not-extreme", "1", "1", 1000.0,
                       NativeCloseExecution::AfterCalculation);
    s.margin = margin_model(0.5, 0.5, NativeLiquidationSizing::Flatten,
                            NativeLiquidationCheck::PathAdverseExtreme);
    NativeRiskLimits limits;
    limits.max_drawdown = loss_limit(150.0);
    limits.day_basis = NativeRiskDay::CalendarDayInTimezone;
    limits.action = NativeRiskAction::BlockOpenings;
    s.risk = limits;

    FollowupHost batch;
    batch.rule = rule;
    batch.open_rule = open_rule;
    REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
    batch.run(formed.data(), static_cast<int>(formed.size()));
    completed(batch);

    FollowupHost ticks;
    ticks.rule = rule;
    ticks.open_rule = open_rule;
    REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(ticks.stream_begin(&formed[0], 1, "1", "1"));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute, 1, 90.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 1000, 2, 96.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 2000, 3, 82.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 3000, 4, 94.0, 1.0}));
    REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kMinute, 5, 94.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kMinute + 1000, 6, 94.0, 1.0}));
    REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

    CHECK(batch.bars == 3);
    CHECK(batch.bar_opens.size() == 3);
    const auto bm = events<no::MarginCallEvent>(batch);
    REQUIRE(bm.size() == 1);
    CHECK(bm[0].side == no::Side::Long);
    CHECK(bm[0].cursor.point.interval_index == 1);
    CHECK(bm[0].cursor.point.effective_time_ms == T + kMinute);
    near(bm[0].mark, 90.0);
    near(bm[0].units, 20.0);
    const auto br = events<no::NativeRiskEvent>(batch);
    REQUIRE(br.size() == 1);
    CHECK(br[0].kind == no::RiskLimitKind::MaxDrawdown);
    CHECK(br[0].cursor.point.interval_index == 1);
    CHECK(br[0].cursor.point.effective_time_ms == T + kMinute);
    near(br[0].limit, 150.0);
    near(br[0].observed, 200.0);
    const auto brej = events<no::MatchRejectedEvent>(batch);
    REQUIRE(brej.size() == 2);
    CHECK(brej[0].request().label == "close_probe");
    CHECK(brej[0].reason == no::MatchRejectReason::RiskLimit);
    CHECK(brej[0].cursor.point.interval_index == 1);
    CHECK(brej[0].cursor.point.effective_time_ms == T + 2 * kMinute);
    CHECK(brej[1].request().label == "open_probe");
    CHECK(brej[1].reason == no::MatchRejectReason::RiskLimit);
    CHECK(brej[1].cursor.point.interval_index == 2);
    CHECK(brej[1].cursor.point.effective_time_ms == T + 2 * kMinute);
    near(batch.physical_position().signed_units, 0.0);
    near(batch.balance(), 800.0);

    compare_runs(batch, ticks);
}

// Item 4 (documented pin): warm-up that ends partway through a higher-timeframe
// script bar. stream_begin leaves input_mode_ unselected (so a confirmed-bar
// stream later completes script_ through deliver_confirmed_script), warm-up
// inputs only accumulate into script_.agg without walking match_point, and the
// realtime prints of bar 1 do not exist at warm-up end. Ticks therefore runs
// bar 1's bar-open checks at the first realtime print rather than at bar 1's
// warm-up open.
// Setup: 24x7 UTC, input_tf = "1", script_tf = "5", capital = 1050,
// initial = maintenance = 0.5, Flatten + PathAdverseExtreme,
// max_drawdown = 150 (BlockOpenings).
// Script bar 0 [T, T+5m): 5 warmup 1m bars flat at 100 -> enters long 20 @ 100.
//   Liquidation level L: 1050 + 20*(L - 100) = 10*L -> L = 95. Peak equity = 1050.
// Script bar 1 [T+5m, T+10m):
//   - inputs 5..6 (T+5m, T+6m) flat at 100 are part of warmup (n_warmup = 7),
//     so warm-up ends with script bar 1 open in script_ but partial_ empty.
//   - input 7 (T+7m): ticks 90 (T+7m+1s), 95 (T+7m+2s) -> {90, 95, 90, 95, 2}.
//   - inputs 8..9 (T+8m, T+9m): ticks 95 -> flat 95.
//   - aggregated script bar 1 = {100, 100, 90, 95, 6, T+5m}.
//   Batch runs bar 1's bar-open checks at its real open T+5m (open = 100):
//     - on_native_bar_open at T+5m, open 100, ModeledOHLCOpen;
//     - BarOpen margin check marks low 90 -> Flatten stop @ 95 fills @ 95 (bal 950);
//     - PreOpen risk sees price 100 (drawdown 0 < 150), Applied sees 95 (100 < 150)
//       -> 0 risk events.
//   Ticks leaves bar 1 unopened at stream_begin end (1 bar-open call so far),
//   then runs bar 1's bar-open checks at the first realtime print T+7m+1s (90):
//     - on_native_bar_open at T+7m+1s, open 90, ObservedPrint;
//     - BarOpen margin check marks 90 -> Flatten stop @ 95 fills @ 90 (bal 850);
//     - PreOpen risk sees price 90 (equity 850, drawdown 200 >= 150) -> 1 MaxDrawdown.
// Script bar 2 [T+10m, T+15m): 5 realtime 1m bars flat at 95, opening cleanly
// at its own first tick T+10m+1s.
void row_4_warmup_ends_mid_script_bar() {
    std::vector<Bar> inputs;
    inputs.reserve(15);
    for (int i = 0; i < 7; ++i) {
        inputs.push_back(flat_bar(T + i * kMinute, 100.0, 1.0));
    }
    inputs.push_back(Bar{90.0, 95.0, 90.0, 95.0, 2.0, T + 7 * kMinute});
    for (int i = 8; i < 15; ++i) {
        inputs.push_back(flat_bar(T + i * kMinute, 95.0, 1.0));
    }

    auto rule = [](FollowupHost& h, int index) {
        if (index == 0) (void)put(h, tx(20.0, "entry"));
    };
    auto s = base_spec("1193-warmup-mid-script", "1", "5", 1050.0);
    s.margin = margin_model(0.5, 0.5, NativeLiquidationSizing::Flatten,
                            NativeLiquidationCheck::PathAdverseExtreme);
    NativeRiskLimits limits;
    limits.max_drawdown = loss_limit(150.0);
    limits.day_basis = NativeRiskDay::CalendarDayInTimezone;
    limits.action = NativeRiskAction::BlockOpenings;
    s.risk = limits;

    FollowupHost batch;
    batch.rule = rule;
    REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
    batch.run(inputs.data(), static_cast<int>(inputs.size()));
    completed(batch);

    FollowupHost ticks;
    ticks.rule = rule;
    REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(ticks.stream_begin(inputs.data(), 7, "1", "5"));

    // After warm-up ends 2 minutes into script bar 1, only bar 0 has opened.
    CHECK(ticks.bars == 1);
    CHECK(ticks.bar_opens.size() == 1);
    CHECK(ticks.bar_open_margin_checks.size() == 1);
    CHECK(ticks.margin_calls.empty());
    CHECK(events<no::NativeRiskEvent>(ticks).empty());

    // First realtime print (inside slot 7, two minutes after bar 1 opened)
    // fires bar 1's bar-open callback, margin check, and risk check right here.
    const std::int64_t first_live_ms = T + 7 * kMinute + 1000;
    REQUIRE(ticks.stream_push_tick(TradeTick{first_live_ms, 1, 90.0, 1.0}));
    CHECK(ticks.bars == 1);
    REQUIRE(ticks.bar_opens.size() == 2);
    CHECK(ticks.bar_opens[1].interval_index == 1);
    CHECK(ticks.bar_opens[1].script_bar_open_ms == T + 5 * kMinute);
    CHECK(ticks.bar_opens[1].effective_time_ms == first_live_ms);
    near(ticks.bar_opens[1].bar_open, 90.0);
    CHECK(ticks.bar_opens[1].provenance == NativePriceProvenance::ObservedPrint);
    REQUIRE(ticks.bar_open_margin_checks.size() == 2);
    CHECK(ticks.bar_open_margin_checks[1].effective_time_ms == first_live_ms);
    near(ticks.bar_open_margin_checks[1].mark, 90.0);
    REQUIRE(ticks.margin_calls.size() == 1);
    REQUIRE(events<no::NativeRiskEvent>(ticks).size() == 1);

    // Remaining prints of script bar 1 must not re-fire bar-open checks.
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 7 * kMinute + 2000, 2, 95.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 8 * kMinute + 1000, 3, 95.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 9 * kMinute + 1000, 4, 95.0, 1.0}));
    REQUIRE(ticks.stream_advance_time(T + 10 * kMinute));
    CHECK(ticks.bars == 2);
    CHECK(ticks.bar_opens.size() == 2);
    CHECK(ticks.bar_open_margin_checks.size() == 2);

    // Script bar 2 [T+10m, T+15m): completes normally from its own inputs.
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 10 * kMinute + 1000, 5, 95.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 11 * kMinute + 1000, 6, 95.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 12 * kMinute + 1000, 7, 95.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 13 * kMinute + 1000, 8, 95.0, 1.0}));
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 14 * kMinute + 1000, 9, 95.0, 1.0}));
    REQUIRE(ticks.stream_advance_time(T + 15 * kMinute));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

    // Both hosts form the same three 5-minute script bars.
    REQUIRE(batch.bars == 3);
    REQUIRE(ticks.bars == 3);
    REQUIRE(batch.closed_bars.size() == 3);
    REQUIRE(ticks.closed_bars.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(ticks.closed_bars[i].timestamp == batch.closed_bars[i].timestamp);
        near(ticks.closed_bars[i].open, batch.closed_bars[i].open);
        near(ticks.closed_bars[i].high, batch.closed_bars[i].high);
        near(ticks.closed_bars[i].low, batch.closed_bars[i].low);
        near(ticks.closed_bars[i].close, batch.closed_bars[i].close);
        near(ticks.closed_bars[i].volume, batch.closed_bars[i].volume);
    }

    // Compare bar-open calls beside each other across all three script bars.
    REQUIRE(batch.bar_opens.size() == 3);
    REQUIRE(ticks.bar_opens.size() == 3);
    // Bar 0 (completed during warmup): identical.
    CHECK(batch.bar_opens[0].effective_time_ms == T);
    CHECK(ticks.bar_opens[0].effective_time_ms == T);
    near(batch.bar_opens[0].bar_open, 100.0);
    near(ticks.bar_opens[0].bar_open, 100.0);
    CHECK(batch.bar_opens[0].provenance == NativePriceProvenance::ModeledOHLCOpen);
    CHECK(ticks.bar_opens[0].provenance == NativePriceProvenance::ModeledOHLCOpen);
    // Bar 1 (warmup ended mid-bar): batch at real open T+5m (100), ticks at T+7m+1s (90).
    CHECK(batch.bar_opens[1].interval_index == 1);
    CHECK(batch.bar_opens[1].script_bar_open_ms == T + 5 * kMinute);
    CHECK(batch.bar_opens[1].effective_time_ms == T + 5 * kMinute);
    near(batch.bar_opens[1].bar_open, 100.0);
    CHECK(batch.bar_opens[1].provenance == NativePriceProvenance::ModeledOHLCOpen);
    CHECK(ticks.bar_opens[1].effective_time_ms == first_live_ms);
    near(ticks.bar_opens[1].bar_open, 90.0);
    CHECK(ticks.bar_opens[1].provenance == NativePriceProvenance::ObservedPrint);
    // Bar 2 (full realtime bar): batch at T+10m, ticks at first print T+10m+1s.
    CHECK(batch.bar_opens[2].effective_time_ms == T + 10 * kMinute);
    CHECK(ticks.bar_opens[2].effective_time_ms == T + 10 * kMinute + 1000);
    near(batch.bar_opens[2].bar_open, 95.0);
    near(ticks.bar_opens[2].bar_open, 95.0);

    REQUIRE(batch.bar_open_margin_checks.size() == 3);
    REQUIRE(ticks.bar_open_margin_checks.size() == 3);
    CHECK(batch.bar_open_margin_checks[1].effective_time_ms == T + 5 * kMinute);
    CHECK(ticks.bar_open_margin_checks[1].effective_time_ms == first_live_ms);
    near(batch.bar_open_margin_checks[1].mark, 90.0);
    near(ticks.bar_open_margin_checks[1].mark, 90.0);

    // Pin the resulting margin and risk events beside each other.
    const auto batch_margin = events<no::MarginCallEvent>(batch);
    const auto ticks_margin = events<no::MarginCallEvent>(ticks);
    REQUIRE(batch_margin.size() == 1);
    REQUIRE(ticks_margin.size() == 1);
    CHECK(batch_margin[0].cursor.point.interval_index == 1);
    CHECK(ticks_margin[0].cursor.point.interval_index == 1);
    CHECK(batch_margin[0].cursor.point.effective_time_ms == T + 5 * kMinute);
    CHECK(ticks_margin[0].cursor.point.effective_time_ms == first_live_ms);
    near(batch_margin[0].mark, 95.0);
    near(ticks_margin[0].mark, 90.0);
    near(batch_margin[0].units, 20.0);
    near(ticks_margin[0].units, 20.0);
    near(batch.balance(), 950.0);
    near(ticks.balance(), 850.0);
    near(batch.physical_position().signed_units, 0.0);
    near(ticks.physical_position().signed_units, 0.0);

    const auto batch_risk = events<no::NativeRiskEvent>(batch);
    const auto ticks_risk = events<no::NativeRiskEvent>(ticks);
    CHECK(batch_risk.empty());
    REQUIRE(ticks_risk.size() == 1);
    CHECK(ticks_risk[0].kind == no::RiskLimitKind::MaxDrawdown);
    CHECK(ticks_risk[0].cursor.point.interval_index == 1);
    CHECK(ticks_risk[0].cursor.point.effective_time_ms == first_live_ms);
    near(ticks_risk[0].limit, 150.0);
    near(ticks_risk[0].observed, 200.0);
}

}  // namespace

int main() {
    test("1-bar-open-order-at-opening-print",
         row_1_bar_open_order_at_opening_print);
    test("2a-margin-mark-open-not-adverse-no-open-breach",
         row_2a_margin_mark_open_not_adverse_no_open_breach);
    test("2b-margin-mark-open-breaches-deeper-low",
         row_2b_margin_mark_open_breaches_deeper_low);
    test("3a-higher-script-tf-bar-open-checks",
         row_3a_higher_script_tf_bar_open_checks);
    test("3b-open-not-adverse-extreme",
         row_3b_open_not_adverse_extreme);
    test("4-warmup-ends-mid-script-bar",
         row_4_warmup_ends_mid_script_bar);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
