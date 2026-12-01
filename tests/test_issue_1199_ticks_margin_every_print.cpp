// Issue #1199: in live ticks mode, check margin at every print as it arrives
// and liquidate at the first print that breaches, at that print's time and
// price. Confirmed bars (and backtest/replay) stay unchanged.
//
// Rows covered (source-free; runs in kernel-only and full profiles):
//   R1. opening print does not breach; a later print inside the same script
//       bar does -> live ticks run liquidates immediately at THAT print (its
//       time and price), checked across RestoreMinimum/PathAdverseExtreme,
//       RestoreMinimum/PathAdverseExtremeMark, and Flatten/PathAdverseExtreme;
//   R2. opening print itself breaches -> live ticks run liquidates at the
//       opening print (Flatten leg + RestoreMinimum leg whose deeper later
//       print inside the same bar breaches the remaining position and
//       liquidates at that later print);
//   C1. control (confirmed bars, no ticks) -> the bar-open margin check still
//       marks the bar's adverse extreme and liquidates identically to today.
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
    s.ticker = "T1199";
    s.tickerid = "TEST:T1199";
    s.type = "crypto";
    s.currency = "USD";
    s.basecurrency = "USD";
    s.description = "issue 1199 live ticks margin every print";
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

struct MarginCheckRecord {
    NativeMarginCheckKind kind = NativeMarginCheckKind::BarOpen;
    int interval_index = -1;
    std::int64_t effective_time_ms = 0;
    double mark = 0.0;
    NativePriceProvenance provenance = NativePriceProvenance::Confirmed;
};

struct MarginHost final : Host {
    std::function<void(MarginHost&, int)> rule;
    int bars = 0;
    mutable std::vector<MarginCheckRecord> bar_open_margin_checks;
    mutable std::vector<MarginCheckRecord> intrabar_margin_checks;
    std::vector<no::MarginCallEvent> margin_calls;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        const int index = bars++;
        if (rule) rule(*this, index);
    }
    bool margin_check_allowed(const NativeMarginCheckPoint& point) const override {
        const MarginCheckRecord rec{
            point.kind,
            point.cursor.point.interval_index,
            point.cursor.point.effective_time_ms,
            point.mark,
            point.cursor.point.provenance,
        };
        if (point.kind == NativeMarginCheckKind::BarOpen) {
            bar_open_margin_checks.push_back(rec);
        } else if (point.kind == NativeMarginCheckKind::IntrabarSample) {
            intrabar_margin_checks.push_back(rec);
        }
        return true;
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }
};

// R1: the opening print does NOT breach; a later print inside the same script
// bar DOES breach. The live ticks run liquidates immediately at THAT print,
// at that print's exact time and price.
//
// Hand derivation:
//   24x7 UTC, input_tf = script_tf = "1", capital = 1200, initial = 0.5,
//   maintenance = 0.5, point_value = 1, account_fx = 1, fee = 0.
//   Bar 0 (warmup, T): flat 100 -> enters long 20 @ 100 at bar close.
//     E(P) = 1200 + 20 * (P - 100) = 20*P - 800.
//     R(P) = 20 * P * 0.5 = 10*P.
//     Liquidation level L satisfies 20*L - 800 = 10*L -> L = 80.
//   Bar 1 [T+1m, T+2m), 5 ticks:
//     t1 = T+1m+1s, price 95 (opening print): E(95)=1100 >= R(95)=950 -> safe.
//     t2 = T+1m+2s, price 85 (2nd print):     E(85)= 900 >= R(85)=850 -> safe.
//     t3 = T+1m+3s, price 64 (3rd print, FIRST breaching print):
//       E(64) = 1200 + 20*(64 - 100) = 480 < R(64) = 20*64*0.5 = 640.
//       unit_margin = 64 * 0.5 = 32; restore = (640 - 480) / 32 = 160 / 32 = 5.
//       Discrete ObservedPrint at 64 fills the armed Stop at 64:
//       * RestoreMinimum + PathAdverseExtreme (Stop @ 80):
//         fills 5 @ 64 at t3 -> pnl = 5*(64 - 100) = -180, pos = 15, bal = 1020;
//         post-fill E(64) = 1020 + 15*(-36) = 480 == R(64) = 15*32 = 480,
//         new L = 64 (1020 + 15*(L-100) = 7.5*L -> 7.5*L = 480 -> L = 64).
//       * RestoreMinimum + PathAdverseExtremeMark (Stop @ 64):
//         fills 5 @ 64 at t3 -> pnl = -180, pos = 15, bal = 1020, E=R=480, L=64.
//       * Flatten + PathAdverseExtreme (Stop @ 80, Flatten 20):
//         fills 20 @ 64 at t3 -> pnl = 20*(64 - 100) = -720, pos = 0, bal = 480,
//         post-fill E = 480, R = 0, no liquidation_price (flat).
//     t4 = T+1m+4s, price 70:
//       RestoreMinimum: E(70) = 1020 - 450 = 570 >= R(70) = 525 -> safe.
//       Flatten: flat -> safe.
//     t5 = T+1m+5s, price 90:
//       RestoreMinimum: E(90) = 1020 - 150 = 870 >= R(90) = 675 -> safe.
//       Flatten: flat -> safe.
//   Bar 2 [T+2m, T+3m), 1 tick at T+2m+1s, price 90 -> safe in all variants.
void row_r1_later_print_breaches_liquidates_at_that_print() {
    struct Variant {
        const char* key;
        NativeLiquidationSizing sizing;
        NativeLiquidationCheck check;
        double units;
        double pos_after;
        double balance;
        double pnl;
        double equity_after;
        double required_after;
        bool has_liq_price_after;
        double liq_price_after;
    };
    const Variant variants[] = {
        {"1199-r1-restore-level", NativeLiquidationSizing::RestoreMinimum,
         NativeLiquidationCheck::PathAdverseExtreme,
         5.0, 15.0, 1020.0, -180.0, 480.0, 480.0, true, 64.0},
        {"1199-r1-restore-mark", NativeLiquidationSizing::RestoreMinimum,
         NativeLiquidationCheck::PathAdverseExtremeMark,
         5.0, 15.0, 1020.0, -180.0, 480.0, 480.0, true, 64.0},
        {"1199-r1-flatten-level", NativeLiquidationSizing::Flatten,
         NativeLiquidationCheck::PathAdverseExtreme,
         20.0, 0.0, 480.0, -720.0, 480.0, 0.0, false, 0.0},
    };
    const Bar warmup = flat_bar(T, 100.0, 1.0);
    const std::int64_t t1 = T + kMinute + 1000;
    const std::int64_t t2 = T + kMinute + 2000;
    const std::int64_t t3 = T + kMinute + 3000;
    const std::int64_t t4 = T + kMinute + 4000;
    const std::int64_t t5 = T + kMinute + 5000;
    const std::int64_t t6 = T + 2 * kMinute + 1000;

    for (const auto& v : variants) {
        auto s = base_spec(v.key, "1", "1", 1200.0);
        s.margin = margin_model(0.5, 0.5, v.sizing, v.check);

        MarginHost ticks;
        ticks.rule = [](MarginHost& h, int index) {
            if (index == 0) (void)put(h, tx(20.0, "entry"));
        };
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(&warmup, 1, "1", "1"));

        // Opening print (95) and 2nd print (85) do not breach.
        REQUIRE(ticks.stream_push_tick(TradeTick{t1, 1, 95.0, 1.0}));
        CHECK(ticks.margin_calls.empty());
        REQUIRE(ticks.stream_push_tick(TradeTick{t2, 2, 85.0, 1.0}));
        CHECK(ticks.margin_calls.empty());

        // 3rd print (64) breaches and liquidates immediately at t3 @ 64.
        REQUIRE(ticks.stream_push_tick(TradeTick{t3, 3, 64.0, 1.0}));
        REQUIRE(ticks.margin_calls.size() == 1);
        CHECK(ticks.margin_calls[0].cursor.point.effective_time_ms == t3);
        near(ticks.margin_calls[0].mark, 64.0);
        near(ticks.physical_position().signed_units, v.pos_after);
        near(ticks.balance(), v.balance);

        // Later prints in bar 1 and bar 2 do not breach again.
        REQUIRE(ticks.stream_push_tick(TradeTick{t4, 4, 70.0, 1.0}));
        REQUIRE(ticks.stream_push_tick(TradeTick{t5, 5, 90.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
        REQUIRE(ticks.stream_push_tick(TradeTick{t6, 6, 90.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        CHECK(ticks.bars == 3);
        REQUIRE(ticks.bar_open_margin_checks.size() == 3);
        near(ticks.bar_open_margin_checks[0].mark, 100.0);
        CHECK(ticks.bar_open_margin_checks[1].effective_time_ms == t1);
        near(ticks.bar_open_margin_checks[1].mark, 95.0);
        CHECK(ticks.bar_open_margin_checks[2].effective_time_ms == t6);
        near(ticks.bar_open_margin_checks[2].mark, 90.0);

        REQUIRE(ticks.intrabar_margin_checks.size() == 4);
        CHECK(ticks.intrabar_margin_checks[0].effective_time_ms == t2);
        near(ticks.intrabar_margin_checks[0].mark, 85.0);
        CHECK(ticks.intrabar_margin_checks[1].effective_time_ms == t3);
        near(ticks.intrabar_margin_checks[1].mark, 64.0);
        CHECK(ticks.intrabar_margin_checks[2].effective_time_ms == t4);
        near(ticks.intrabar_margin_checks[2].mark, 70.0);
        CHECK(ticks.intrabar_margin_checks[3].effective_time_ms == t5);
        near(ticks.intrabar_margin_checks[3].mark, 90.0);

        const auto m = events<no::MarginCallEvent>(ticks);
        REQUIRE(m.size() == 1);
        REQUIRE(ticks.margin_calls.size() == 1);
        CHECK(m[0].side == no::Side::Long);
        CHECK(m[0].cursor.point.interval_index == 1);
        CHECK(m[0].cursor.point.effective_time_ms == t3);
        CHECK(m[0].cursor.point.source_price_time_ms == t3);
        CHECK(m[0].cursor.point.provenance == NativePriceProvenance::ObservedPrint);
        near(m[0].mark, 64.0);
        near(m[0].equity, v.equity_after);
        near(m[0].required, v.required_after);
        CHECK(m[0].liquidation_price.has_value() == v.has_liq_price_after);
        if (v.has_liq_price_after) near(*m[0].liquidation_price, v.liq_price_after);
        near(m[0].units, v.units);
        near(m[0].position_before, 20.0);
        near(m[0].position_after, v.pos_after);

        const auto fills = events<no::ExecutionAppliedEvent>(ticks);
        REQUIRE(fills.size() == 2);
        CHECK(fills[1].definition->origin == no::RequestOrigin::KernelLiquidation);
        CHECK(fills[1].interval_index() == 1);
        CHECK(fills[1].cursor.point.effective_time_ms == t3);
        CHECK(fills[1].cursor.point.source_price_time_ms == t3);
        CHECK(fills[1].cursor.point.provenance == NativePriceProvenance::ObservedPrint);
        near(fills[1].resolved_price, 64.0);
        near(fills[1].opened_units, 0.0);
        near(fills[1].closed_units, v.units);

        REQUIRE(ticks.rows().size() == 1);
        CHECK(ticks.rows().at(0).is_long);
        CHECK(ticks.rows().at(0).entry_bar_index == 0);
        CHECK(ticks.rows().at(0).exit_bar_index == 1);
        near(ticks.rows().at(0).qty, v.units);
        near(ticks.rows().at(0).entry_price, 100.0);
        near(ticks.rows().at(0).exit_price, 64.0);
        near(ticks.rows().at(0).pnl, v.pnl);
        near(ticks.physical_position().signed_units, v.pos_after);
        near(ticks.balance(), v.balance);
    }
}

// R2: the opening print itself breaches -> the live ticks run liquidates at
// the opening print.
//
// Hand derivation:
//   24x7 UTC, input_tf = script_tf = "1", capital = 1000, initial = 0.5,
//   maintenance = 0.5, point_value = 1, account_fx = 1, fee = 0.
//   Bar 0 (warmup, T): flat 100 -> enters long 20 @ 100 at bar close.
//     E(P) = 1000 + 20*(P - 100) = 20*P - 1000; R(P) = 10*P; L = 100.
//   Leg (a) Flatten + PathAdverseExtreme:
//     Bar 1 ticks:
//       t1 = T+1m+1s, price 80 (opening print breaches: E(80)=600 < R(80)=800):
//         fills 20 @ 80 at t1 -> pnl = -400, pos = 0, bal = 600, E=600, R=0.
//       t2 = T+1m+2s, price 70: flat -> IntrabarSample checked, no 2nd call.
//     Bar 2 tick at T+2m+1s, price 90: flat -> BarOpen checked, no call.
//   Leg (b) RestoreMinimum + PathAdverseExtreme (with deeper 2nd print):
//     Bar 1 ticks:
//       t1 = T+1m+1s, price 80 (opening print breaches):
//         E(80) = 600 < R(80) = 800, unit_margin = 40 -> restore = 200/40 = 5.
//         fills 5 @ 80 at t1 -> pnl = -100, pos = 15, bal = 900, E=600, R=600,
//         new L = 80 (900 + 15*(L-100) = 7.5*L -> 7.5*L = 600 -> L = 80).
//       t2 = T+1m+2s, price 64 (2nd print breaches remaining 15 units):
//         E(64) = 900 + 15*(64 - 100) = 360 < R(64) = 15*32 = 480,
//         unit_margin = 32 -> restore = 120 / 32 = 3.75.
//         fills 3.75 @ 64 at t2 -> pnl = 3.75*(-36) = -135, pos = 11.25,
//         bal = 765, E = 765 + 11.25*(-36) = 360 == R = 11.25*32 = 360, L = 64.
//       t3 = T+1m+3s, price 80: E(80) = 765 - 225 = 540 >= R(80) = 450 -> safe.
//     Bar 2 tick at T+2m+1s, price 85: E(85) = 596.25 >= R(85) = 478.125 -> safe.
void row_r2_opening_print_breaches_liquidates_at_opening_print() {
    const Bar warmup = flat_bar(T, 100.0, 1.0);
    const std::int64_t t1 = T + kMinute + 1000;
    const std::int64_t t2 = T + kMinute + 2000;
    const std::int64_t t3 = T + kMinute + 3000;
    const std::int64_t t4 = T + 2 * kMinute + 1000;
    auto rule = [](MarginHost& h, int index) {
        if (index == 0) (void)put(h, tx(20.0, "entry"));
    };

    // Leg (a): opening print breaches and flattens immediately at t1 @ 80.
    {
        auto s = base_spec("1199-r2a-open-flatten", "1", "1", 1000.0);
        s.margin = margin_model(0.5, 0.5, NativeLiquidationSizing::Flatten,
                                NativeLiquidationCheck::PathAdverseExtreme);
        MarginHost ticks;
        ticks.rule = rule;
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(&warmup, 1, "1", "1"));
        REQUIRE(ticks.stream_push_tick(TradeTick{t1, 1, 80.0, 1.0}));
        REQUIRE(ticks.margin_calls.size() == 1);
        CHECK(ticks.margin_calls[0].cursor.point.effective_time_ms == t1);
        near(ticks.margin_calls[0].mark, 80.0);
        near(ticks.physical_position().signed_units, 0.0);
        near(ticks.balance(), 600.0);

        REQUIRE(ticks.stream_push_tick(TradeTick{t2, 2, 70.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
        REQUIRE(ticks.stream_push_tick(TradeTick{t4, 3, 90.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        REQUIRE(ticks.bar_open_margin_checks.size() == 3);
        CHECK(ticks.bar_open_margin_checks[1].effective_time_ms == t1);
        near(ticks.bar_open_margin_checks[1].mark, 80.0);
        REQUIRE(ticks.intrabar_margin_checks.size() == 1);
        CHECK(ticks.intrabar_margin_checks[0].effective_time_ms == t2);
        near(ticks.intrabar_margin_checks[0].mark, 70.0);

        const auto m = events<no::MarginCallEvent>(ticks);
        REQUIRE(m.size() == 1);
        CHECK(m[0].side == no::Side::Long);
        CHECK(m[0].cursor.point.interval_index == 1);
        CHECK(m[0].cursor.point.effective_time_ms == t1);
        CHECK(m[0].cursor.point.source_price_time_ms == t1);
        CHECK(m[0].cursor.point.provenance == NativePriceProvenance::ObservedPrint);
        near(m[0].mark, 80.0);
        near(m[0].equity, 600.0);
        near(m[0].required, 0.0);
        CHECK(!m[0].liquidation_price.has_value());
        near(m[0].units, 20.0);
        near(m[0].position_before, 20.0);
        near(m[0].position_after, 0.0);

        const auto fills = events<no::ExecutionAppliedEvent>(ticks);
        REQUIRE(fills.size() == 2);
        CHECK(fills[1].definition->origin == no::RequestOrigin::KernelLiquidation);
        CHECK(fills[1].cursor.point.effective_time_ms == t1);
        near(fills[1].resolved_price, 80.0);
        near(fills[1].closed_units, 20.0);
        REQUIRE(ticks.rows().size() == 1);
        near(ticks.rows().at(0).qty, 20.0);
        near(ticks.rows().at(0).exit_price, 80.0);
        near(ticks.rows().at(0).pnl, -400.0);
    }

    // Leg (b): opening print breaches (RestoreMinimum), then deeper print in
    // the same bar breaches the remaining position at t2 @ 64.
    {
        auto s = base_spec("1199-r2b-open-then-deeper", "1", "1", 1000.0);
        s.margin = margin_model(0.5, 0.5, NativeLiquidationSizing::RestoreMinimum,
                                NativeLiquidationCheck::PathAdverseExtreme);
        MarginHost ticks;
        ticks.rule = rule;
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(&warmup, 1, "1", "1"));

        REQUIRE(ticks.stream_push_tick(TradeTick{t1, 1, 80.0, 1.0}));
        REQUIRE(ticks.margin_calls.size() == 1);
        CHECK(ticks.margin_calls[0].cursor.point.effective_time_ms == t1);
        near(ticks.margin_calls[0].mark, 80.0);
        near(ticks.margin_calls[0].units, 5.0);
        near(ticks.physical_position().signed_units, 15.0);
        near(ticks.balance(), 900.0);

        REQUIRE(ticks.stream_push_tick(TradeTick{t2, 2, 64.0, 1.0}));
        REQUIRE(ticks.margin_calls.size() == 2);
        CHECK(ticks.margin_calls[1].cursor.point.effective_time_ms == t2);
        near(ticks.margin_calls[1].mark, 64.0);
        near(ticks.margin_calls[1].units, 3.75);
        near(ticks.physical_position().signed_units, 11.25);
        near(ticks.balance(), 765.0);

        REQUIRE(ticks.stream_push_tick(TradeTick{t3, 3, 80.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
        REQUIRE(ticks.stream_push_tick(TradeTick{t4, 4, 85.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        REQUIRE(ticks.bar_open_margin_checks.size() == 3);
        REQUIRE(ticks.intrabar_margin_checks.size() == 2);
        CHECK(ticks.intrabar_margin_checks[0].effective_time_ms == t2);
        near(ticks.intrabar_margin_checks[0].mark, 64.0);
        CHECK(ticks.intrabar_margin_checks[1].effective_time_ms == t3);
        near(ticks.intrabar_margin_checks[1].mark, 80.0);

        const auto m = events<no::MarginCallEvent>(ticks);
        REQUIRE(m.size() == 2);
        CHECK(m[0].cursor.point.interval_index == 1);
        CHECK(m[0].cursor.point.effective_time_ms == t1);
        CHECK(m[0].cursor.point.provenance == NativePriceProvenance::ObservedPrint);
        near(m[0].mark, 80.0);
        near(m[0].units, 5.0);
        near(m[0].position_before, 20.0);
        near(m[0].position_after, 15.0);
        CHECK(m[1].cursor.point.interval_index == 1);
        CHECK(m[1].cursor.point.effective_time_ms == t2);
        CHECK(m[1].cursor.point.provenance == NativePriceProvenance::ObservedPrint);
        near(m[1].mark, 64.0);
        near(m[1].equity, 360.0);
        near(m[1].required, 360.0);
        REQUIRE(m[1].liquidation_price.has_value());
        near(*m[1].liquidation_price, 64.0);
        near(m[1].units, 3.75);
        near(m[1].position_before, 15.0);
        near(m[1].position_after, 11.25);

        REQUIRE(ticks.rows().size() == 2);
        near(ticks.rows().at(0).qty, 5.0);
        near(ticks.rows().at(0).exit_price, 80.0);
        near(ticks.rows().at(0).pnl, -100.0);
        near(ticks.rows().at(1).qty, 3.75);
        near(ticks.rows().at(1).exit_price, 64.0);
        near(ticks.rows().at(1).pnl, -135.0);
    }
}

// C1 (control): confirmed bars, no ticks. The bar-open margin check keeps
// has_margin_path_ = true over the modeled bar, marks the bar's adverse low
// (64), emits no IntrabarSample checks, and liquidates identically to today.
//
// Hand derivation:
//   24x7 UTC, input_tf = script_tf = "1", initial = maintenance = 0.5, pv = 1,
//   fx = 1, fee = 0. Bar 0 flat 100 -> enters long 20 @ 100.
//   Cases 1-3: capital = 1200 (L = 80), bar 1 = {90, 90, 64, 90}, bar 2 flat 90:
//     BarOpen marks bar.low = 64: E(64) = 480 < R(64) = 640, restore = 5.
//     * RestoreMinimum + PathAdverseExtreme:     fills 5  @ 80 -> pos 15, bal 1100, pnl -100.
//     * RestoreMinimum + PathAdverseExtremeMark: fills 5  @ 64 -> pos 15, bal 1020, pnl -180.
//     * Flatten        + PathAdverseExtreme:     fills 20 @ 80 -> pos  0, bal  800, pnl -400.
//   Case 4: capital = 1000 (L = 100), bar 1 = {80, 80, 64, 80}, bar 2 flat 85:
//     BarOpen marks bar.low = 64: E(64) = 280 < R(64) = 640, restore = 360/32 = 11.25.
//     * RestoreMinimum + PathAdverseExtreme:     fills 11.25 @ 80 -> pos 8.75, bal 775, pnl -225.
void row_c1_confirmed_bars_unchanged() {
    struct Case {
        const char* key;
        double capital;
        Bar bar1;
        double bar2_price;
        NativeLiquidationSizing sizing;
        NativeLiquidationCheck check;
        double fill_price;
        double units;
        double pos_after;
        double balance;
        double pnl;
    };
    const Case cases[] = {
        {"1199-c1-restore-level", 1200.0,
         Bar{90.0, 90.0, 64.0, 90.0, 3.0, T + kMinute}, 90.0,
         NativeLiquidationSizing::RestoreMinimum, NativeLiquidationCheck::PathAdverseExtreme,
         80.0, 5.0, 15.0, 1100.0, -100.0},
        {"1199-c1-restore-mark", 1200.0,
         Bar{90.0, 90.0, 64.0, 90.0, 3.0, T + kMinute}, 90.0,
         NativeLiquidationSizing::RestoreMinimum, NativeLiquidationCheck::PathAdverseExtremeMark,
         64.0, 5.0, 15.0, 1020.0, -180.0},
        {"1199-c1-flatten-level", 1200.0,
         Bar{90.0, 90.0, 64.0, 90.0, 3.0, T + kMinute}, 90.0,
         NativeLiquidationSizing::Flatten, NativeLiquidationCheck::PathAdverseExtreme,
         80.0, 20.0, 0.0, 800.0, -400.0},
        {"1199-c1-open-and-deeper-low", 1000.0,
         Bar{80.0, 80.0, 64.0, 80.0, 3.0, T + kMinute}, 85.0,
         NativeLiquidationSizing::RestoreMinimum, NativeLiquidationCheck::PathAdverseExtreme,
         80.0, 11.25, 8.75, 775.0, -225.0},
    };
    auto rule = [](MarginHost& h, int index) {
        if (index == 0) (void)put(h, tx(20.0, "entry"));
    };

    for (const auto& c : cases) {
        const std::vector<Bar> bars = {
            flat_bar(T, 100.0, 1.0),
            c.bar1,
            flat_bar(T + 2 * kMinute, c.bar2_price, 1.0),
        };
        auto s = base_spec(c.key, "1", "1", c.capital);
        s.margin = margin_model(0.5, 0.5, c.sizing, c.check);

        MarginHost batch;
        batch.rule = rule;
        REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
        batch.run(bars.data(), static_cast<int>(bars.size()));
        completed(batch);

        CHECK(batch.bars == 3);
        REQUIRE(batch.bar_open_margin_checks.size() == 3);
        CHECK(batch.intrabar_margin_checks.empty());
        CHECK(batch.bar_open_margin_checks[1].interval_index == 1);
        CHECK(batch.bar_open_margin_checks[1].effective_time_ms == T + kMinute);
        CHECK(batch.bar_open_margin_checks[1].provenance == NativePriceProvenance::ModeledOHLCOpen);
        near(batch.bar_open_margin_checks[1].mark, 64.0);

        const auto m = events<no::MarginCallEvent>(batch);
        REQUIRE(m.size() == 1);
        REQUIRE(batch.margin_calls.size() == 1);
        CHECK(m[0].side == no::Side::Long);
        CHECK(m[0].cursor.point.interval_index == 1);
        CHECK(m[0].cursor.point.effective_time_ms == T + kMinute);
        near(m[0].mark, c.fill_price);
        near(m[0].units, c.units);
        near(m[0].position_before, 20.0);
        near(m[0].position_after, c.pos_after);

        const auto fills = events<no::ExecutionAppliedEvent>(batch);
        REQUIRE(fills.size() == 2);
        CHECK(fills[1].definition->origin == no::RequestOrigin::KernelLiquidation);
        CHECK(fills[1].interval_index() == 1);
        CHECK(fills[1].cursor.point.effective_time_ms == T + kMinute);
        near(fills[1].resolved_price, c.fill_price);
        near(fills[1].closed_units, c.units);

        REQUIRE(batch.rows().size() == 1);
        near(batch.rows().at(0).qty, c.units);
        near(batch.rows().at(0).exit_price, c.fill_price);
        near(batch.rows().at(0).pnl, c.pnl);
        near(batch.physical_position().signed_units, c.pos_after);
        near(batch.balance(), c.balance);
    }
}

}  // namespace

int main() {
    test("R1-later-print-breaches-liquidates-at-that-print",
         row_r1_later_print_breaches_liquidates_at_that_print);
    test("R2-opening-print-breaches-liquidates-at-opening-print",
         row_r2_opening_print_breaches_liquidates_at_opening_print);
    test("C1-confirmed-bars-unchanged",
         row_c1_confirmed_bars_unchanged);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
