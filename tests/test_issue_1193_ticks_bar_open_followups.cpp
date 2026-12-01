// Issue #1193 (round 1): pin current ticks-mode bar-open behaviour for items
// 2 and 4 against a separate batch host over the same bars.
//
// Each row runs a 24x7 calendar where every script bar is completed by its own
// last input, so no script bar is sealed lazily.
//
// Rows covered (source-free; runs in kernel-only and full profiles):
//   2a. opening print does not breach maintenance, while the bar's intrabar
//       low does: ticks marks the opening print (0 margin calls), batch marks
//       the modeled adverse low (1 margin call) across PathAdverseExtreme
//       (RestoreMinimum, Flatten) and PathAdverseExtremeMark (RestoreMinimum);
//   2b. opening print breaches maintenance and a later print in the same bar
//       is more adverse: both hosts fire a bar-open margin call, but ticks
//       marks and sizes at the opening print while batch marks and sizes at
//       the bar's modeled adverse low;
//   4.  warm-up that ends partway through a higher-timeframe script bar
//       (input_tf="1", script_tf="5"): pins that ticks runs the bar-open
//       callback, BarOpen margin check, and PreOpen risk check at the first
//       realtime print of that bar, beside the batch host's bar-open calls at
//       the bar's real open.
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

// Item 2a: opening print does not breach maintenance, intrabar low does.
// Setup: 24x7 UTC, input_tf = script_tf = "1", capital = 1200, initial = 0.5,
// maintenance = 0.5, point_value = 1, fx = 1, fee = 0.
// Bar 0 (warmup): flat 100 -> enters long 20 @ 100 at bar close.
//   Equity E(P) = 1200 + 20 * (P - 100) = 20*P - 800.
//   Required R(P) = 20 * P * 0.5 = 10*P.
//   Liquidation level L satisfies 20*L - 800 = 10*L -> L = 80.
// Bar 1: ticks 90, 64, 90 -> formed bar {90, 90, 64, 90}.
//   - Ticks BarOpen mark is the opening print 90 (has_margin_path_ cleared):
//     E(90) = 1000 >= R(90) = 900 -> no breach, 0 margin calls, pos 20, bal 1200.
//   - Batch BarOpen mark is the modeled adverse low 64 (has_margin_path_ true):
//     E(64) = 480 < R(64) = 640, unit_margin = 32 -> restore = 160 / 32 = 5.
//     * RestoreMinimum + PathAdverseExtreme:     fills 5  @ 80 -> pos 15, bal 1100.
//     * RestoreMinimum + PathAdverseExtremeMark: fills 5  @ 64 -> pos 15, bal 1020.
//     * Flatten        + PathAdverseExtreme:     fills 20 @ 80 -> pos  0, bal  800.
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
    };
    const Variant variants[] = {
        {"1193-m2a-restore-level", NativeLiquidationSizing::RestoreMinimum,
         NativeLiquidationCheck::PathAdverseExtreme, 80.0, 5.0, 15.0, 1100.0, -100.0},
        {"1193-m2a-restore-mark", NativeLiquidationSizing::RestoreMinimum,
         NativeLiquidationCheck::PathAdverseExtremeMark, 64.0, 5.0, 15.0, 1020.0, -180.0},
        {"1193-m2a-flatten-level", NativeLiquidationSizing::Flatten,
         NativeLiquidationCheck::PathAdverseExtreme, 80.0, 20.0, 0.0, 800.0, -400.0},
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

        // Pin margin events: batch liquidates on bar 1; ticks has no margin call.
        const auto batch_margin = events<no::MarginCallEvent>(batch);
        const auto ticks_margin = events<no::MarginCallEvent>(ticks);
        REQUIRE(batch_margin.size() == 1);
        REQUIRE(batch.margin_calls.size() == 1);
        CHECK(ticks_margin.empty());
        CHECK(ticks.margin_calls.empty());
        CHECK(batch_margin[0].side == no::Side::Long);
        CHECK(batch_margin[0].cursor.point.interval_index == 1);
        near(batch_margin[0].mark, v.batch_fill_price);
        near(batch_margin[0].units, v.batch_units);
        near(batch_margin[0].position_before, 20.0);
        near(batch_margin[0].position_after, v.batch_pos_after);

        // Pin fills, trades, position, and balance beside each other.
        const auto batch_fills = events<no::ExecutionAppliedEvent>(batch);
        const auto ticks_fills = events<no::ExecutionAppliedEvent>(ticks);
        REQUIRE(batch_fills.size() == 2);
        REQUIRE(ticks_fills.size() == 1);
        CHECK(batch_fills[1].definition->origin == no::RequestOrigin::KernelLiquidation);
        CHECK(batch_fills[1].interval_index() == 1);
        near(batch_fills[1].resolved_price, v.batch_fill_price);
        near(batch_fills[1].closed_units, v.batch_units);

        REQUIRE(batch.rows().size() == 1);
        CHECK(ticks.rows().empty());
        near(batch.rows().at(0).qty, v.batch_units);
        near(batch.rows().at(0).exit_price, v.batch_fill_price);
        near(batch.rows().at(0).pnl, v.batch_pnl);

        near(batch.physical_position().signed_units, v.batch_pos_after);
        near(batch.balance(), v.batch_balance);
        near(ticks.physical_position().signed_units, 20.0);
        near(ticks.balance(), 1200.0);
    }
}

// Item 2b: opening print already breaches maintenance, and a later print in
// the same bar is more adverse.
// Setup: 24x7 UTC, input_tf = script_tf = "1", capital = 1000, initial = 0.5,
// maintenance = 0.5, RestoreMinimum, PathAdverseExtreme.
// Bar 0 (warmup): flat 100 -> enters long 20 @ 100 at bar close.
//   E(P) = 1000 + 20 * (P - 100) = 20*P - 1000; R(P) = 10*P; level L = 100.
// Bar 1: ticks 80, 64, 80 -> formed bar {80, 80, 64, 80}.
//   Both hosts gap through L = 100 at the open and fill at 80, but size from
//   different BarOpen marks:
//   - Ticks BarOpen mark is opening print 80:
//     E(80) = 600 < R(80) = 800, unit_margin = 40 -> restore = 200 / 40 = 5.
//     Fills 5 @ 80 -> pnl = -100, pos = 15, balance = 900.
//     AfterApplied at 80: E = 900 - 300 = 600 == R = 15 * 40 = 600 -> no 2nd call.
//   - Batch BarOpen mark is modeled adverse low 64:
//     E(64) = 280 < R(64) = 640, unit_margin = 32 -> restore = 360 / 32 = 11.25.
//     Fills 11.25 @ 80 -> pnl = -225, pos = 8.75, balance = 775.
//     AfterApplied at 64: E = 775 - 315 = 460 >= R = 8.75 * 32 = 280 -> no 2nd call.
// Bar 2: flat 85 -> safe in both hosts (ticks E=675 > R=637.5; batch E=643.75 > R=371.875).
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

    // Both record one margin call on bar 1 filled at 80, with different sizes.
    const auto batch_margin = events<no::MarginCallEvent>(batch);
    const auto ticks_margin = events<no::MarginCallEvent>(ticks);
    REQUIRE(batch_margin.size() == 1);
    REQUIRE(ticks_margin.size() == 1);
    CHECK(batch_margin[0].side == no::Side::Long);
    CHECK(ticks_margin[0].side == no::Side::Long);
    CHECK(batch_margin[0].cursor.point.interval_index == 1);
    CHECK(ticks_margin[0].cursor.point.interval_index == 1);
    near(batch_margin[0].mark, 80.0);
    near(ticks_margin[0].mark, 80.0);
    near(batch_margin[0].units, 11.25);
    near(ticks_margin[0].units, 5.0);
    near(batch_margin[0].position_before, 20.0);
    near(ticks_margin[0].position_before, 20.0);
    near(batch_margin[0].position_after, 8.75);
    near(ticks_margin[0].position_after, 15.0);

    REQUIRE(batch.rows().size() == 1);
    REQUIRE(ticks.rows().size() == 1);
    near(batch.rows().at(0).qty, 11.25);
    near(batch.rows().at(0).pnl, -225.0);
    near(ticks.rows().at(0).qty, 5.0);
    near(ticks.rows().at(0).pnl, -100.0);

    near(batch.physical_position().signed_units, 8.75);
    near(batch.balance(), 775.0);
    near(ticks.physical_position().signed_units, 15.0);
    near(ticks.balance(), 900.0);
}

// Item 4: warm-up that ends partway through a higher-timeframe script bar.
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
    test("2a-margin-mark-open-not-adverse-no-open-breach",
         row_2a_margin_mark_open_not_adverse_no_open_breach);
    test("2b-margin-mark-open-breaches-deeper-low",
         row_2b_margin_mark_open_breaches_deeper_low);
    test("4-warmup-ends-mid-script-bar",
         row_4_warmup_ends_mid_script_bar);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
