// Check margin on every live print. A call trades at the print that finds the
// shortage, before the calculation there.
// R1: a later print takes the call. R2: two prints in a row each take one.
// C1: the modeled prices of a confirmed bar do the same.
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

NativeMarginModel margin_model(double initial, double maintenance) {
    NativeMarginModel m;
    m.initial_long = initial;
    m.initial_short = initial;
    m.maintenance_long = maintenance;
    m.maintenance_short = maintenance;
    return m;
}

struct MarginHost : Host {
    std::function<void(MarginHost&, int)> rule;
    int bars = 0;
    std::vector<no::MarginCallEvent> margin_calls;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        const int index = bars++;
        if (rule) rule(*this, index);
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }
};

// docs/pages/native-engine.md: "A margin call trades at once, at the price at
// which the account's look finds the shortage". No calculation and no later
// print takes part in that.
// expectation corrected: the next print at 90 or 110, a later calculation or
// the bar's end -> the print of the shortage at 80 or 120.
void live_call_timing() {
    using Trigger = NativeCalculationTrigger;
    const Bar warmup = flat_bar(T, 100);
    constexpr auto first = T + kMinute + 1000;
    constexpr auto breach = first + 1000;
    constexpr auto calculation = breach + 500;
    constexpr auto next = breach + 1000;
    constexpr auto end = T + 2 * kMinute;
    struct TimingHost : Host {
        double entry = 0;
        double seen = 0;

        void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                                   NativeCalculationReason reason,
                                   const no::ExecutionAppliedEvent* cause) override {
            if (reason == NativeCalculationReason::BarClose && bar.timestamp == T)
                (void)put(*this, tx(entry));
            if (ctx.coordinate.effective_time_ms == breach
                && (reason == NativeCalculationReason::Tick
                    || (cause && cause->request().label == "trim")))
                seen = physical_position().signed_units;
        }
    };
    struct ScheduledHost final : TimingHost {
        NativeStreamMarks native_stream_marks() override { return NativeStreamMarks::Calculation; }
    };
    struct Scenario {
        Trigger trigger;
        bool trim;
        std::int64_t follows;  // what the stream brings after the shortage
    };
    const Scenario cases[] = {
        {Trigger::BarClose, false, next},
        {Trigger::EveryModeledPoint, false, next},
        {Trigger::BarCloseAndFills, true, next},
        {Trigger::BarCloseAndFills, false, next},
        {Trigger::BarClose, false, calculation},
        {Trigger::BarClose, false, end},
    };
    for (const int side : {1, -1}) {
        // Long: 700 equity vs 800 required at 80. Short: 1050 vs 1200 at 120.
        // Two restores give 2 * (100/40 or 150/60) = 5. Trimming one unit
        // leaves 19 and the same equity: 2 * (60/40 or 90/60) = 3.
        const double low_equity = side > 0 ? 700 : 1050;
        const double mark = side > 0 ? 80 : 120;
        const double recovery = side > 0 ? 90 : 110;
        for (const auto& c : cases) {
            auto s = base_spec("live-call-timing", "1", "1", low_equity + 400,
                               NativeCloseExecution::NextEligiblePoint);
            s.calculation = c.trigger;
            s.margin = margin_model(0.5, 0.5);
            s.margin->margin_call_multiple = 2;
            TimingHost ordinary;
            ScheduledHost scheduled;
            TimingHost& h = c.follows == calculation ? scheduled : ordinary;
            h.entry = side * 20;
            REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
            REQUIRE(h.stream_begin(&warmup, 1, "1", "1"));
            REQUIRE(h.stream_push_tick({first, 1, 100, 1}));
            near(h.physical_position().signed_units, h.entry);
            if (c.trim) (void)put(h, reduce(1, "trim"));
            REQUIRE(h.stream_push_tick({breach, 2, mark, 1}));
            CHECK(events<no::MarginCallEvent>(h).size() == 1);
            // The calculation of the print reads the 15 the call has left. The
            // one that answers the trim's own fill comes before the look.
            if (c.trigger == Trigger::EveryModeledPoint) near(h.seen, side * 15);
            if (c.trim) near(h.seen, side * 19);
            if (c.follows == calculation) REQUIRE(h.stream_push_calculation(mark, calculation));
            if (c.follows == next) {
                auto limit = reduce(1, "recovery");
                limit.trigger = no::Limit{recovery};
                (void)put(h, limit);
            }
            if (c.follows != end) REQUIRE(h.stream_push_tick({next, 3, recovery, 1}));
            REQUIRE(h.stream_advance_time(end));
            REQUIRE(h.stream_end(false));
            completed(h);
            const auto calls = events<no::MarginCallEvent>(h);
            REQUIRE(calls.size() == 1);
            CHECK(calls[0].cursor.point.effective_time_ms == breach);
            CHECK(calls[0].cursor.point.source_price_time_ms == breach);
            near(calls[0].fill_price, mark);
            near(calls[0].units, c.trim ? 3 : 5);
            near(calls[0].equity, low_equity);
            // expectation corrected: half of 19 and 20 units -> of 16 and 15, because the event
            // tells what the sale leaves (native_order.hpp, MarginCallEvent).
            near(calls[0].required, (c.trim ? 16 : 15) * mark * 0.5);
            if (c.follows == next) {
                const auto fills = events<no::ExecutionAppliedEvent>(h);
                const std::size_t call = c.trim ? 2 : 1;
                REQUIRE(fills.size() == call + 2);
                CHECK(fills[call].definition->origin == no::RequestOrigin::KernelLiquidation);
                CHECK(fills[call + 1].request().label == "recovery");
                CHECK(fills[call + 1].effective_time_ms() == next);
            }
        }
    }
}

// A restart replays the saved inputs. The call has traded with the second
// print, so another trade at the same time and price finds no shortage:
// 15 units at 80 need 600 and the account holds 1000 - 15 * 20 = 700.
void replay_a_call() {
    auto s = base_spec("live-call-replay", "1", "1", 1100, NativeCloseExecution::NextEligiblePoint);
    s.margin = margin_model(0.5, 0.5);
    s.margin->margin_call_multiple = 2;
    const Bar warmup = flat_bar(T, 100);
    const TradeTick prefix[] = {{T + kMinute + 1000, 1, 100, 1},
                                {T + kMinute + 2000, 2, 80, 1}};
    MarginHost live, replay;
    for (auto* h : {&live, &replay}) {
        h->rule = [](MarginHost& host, int i) {
            if (i == 0) (void)put(host, tx(20));
        };
        REQUIRE(h->configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(h->stream_begin(&warmup, 1, "1", "1"));
    }
    for (const auto& tick : prefix) REQUIRE(live.stream_push_tick(tick));
    const auto saved = live.native_continuation_hash();
    REQUIRE(replay.stream_push_ticks(prefix, 2));
    CHECK(replay.native_continuation_hash() == saved);
    for (auto* h : {&live, &replay}) {
        // expectation corrected: no call behind the second print -> one.
        CHECK(h->margin_calls.size() == 1);
        REQUIRE(h->stream_push_tick({prefix[1].timestamp, 3, 80, 1}));
        REQUIRE(h->margin_calls.size() == 1);
        near(h->margin_calls[0].units, 5); // 2 * (800 - 700) / 40
        near(h->margin_calls[0].fill_price, 80);
        near(h->physical_position().signed_units, 15);
        REQUIRE(h->stream_end(false));
        completed(*h);
    }
    CHECK(replay.native_continuation_hash() == live.native_continuation_hash());
}

// At 80, equity is 1100 - 20*20 = 700 against 20*40 = 800.
// Two restores sell 2*100/40 = 5 there and leave 1100 - 5*20 = 1000.
NativeRunSpec call_spec(const char* key) {
    auto s = base_spec(key, "1", "1", 1100);
    s.margin = margin_model(0.5, 0.5);
    s.margin->margin_call_multiple = 2;
    return s;
}

void push_to_the_call(MarginHost& h, const NativeRunSpec& s) {
    const Bar warmup = flat_bar(T, 100);
    h.rule = [](MarginHost& host, int i) {
        if (i == 0) (void)put(host, tx(20));
    };
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(h.stream_begin(&warmup, 1, "1", "1"));
    REQUIRE(h.stream_push_tick({T + kMinute + 1000, 1, 100, 1}));
    REQUIRE(h.stream_push_tick({T + kMinute + 2000, 2, 80, 1}));
    REQUIRE(h.margin_calls.size() == 1);
    CHECK(h.margin_calls[0].id == "Margin call 0");
    near(h.margin_calls[0].units, 5);
    near(h.margin_calls[0].fill_price, 80);
    near(h.margin_calls[0].equity, 700);
    // expectation corrected: 800 -> 15 * 40, because the event tells what the sale leaves
    // (native_order.hpp, MarginCallEvent).
    near(h.margin_calls[0].required, 600);
}

// Nothing of a call waits, so cancelling everything takes none back. The 15
// left stay covered: 1000 - 15*20 = 700 against 600 at 80.
// expectation corrected: a cancelled call and "Margin call 1" at 90, balance
// 1050 -> "Margin call 0" at 80, balance 1000.
void cancel_behind_a_call() {
    MarginHost h;
    push_to_the_call(h, call_spec("live-call-cancel"));
    CHECK(h.cancel_all() == 0);
    near(h.physical_position().signed_units, 15);
    near(h.balance(), 1000);
    REQUIRE(h.stream_push_tick({T + kMinute + 3000, 3, 90, 1}));
    REQUIRE(h.stream_push_tick({T + kMinute + 4000, 4, 80, 1}));
    REQUIRE(h.stream_push_tick({T + kMinute + 5000, 5, 90, 1}));
    REQUIRE(h.stream_end(false));
    completed(h);
    CHECK(h.margin_calls.size() == 1);
    near(h.physical_position().signed_units, 15);
    near(h.balance(), 1000);
}

void trim_behind_a_call() {
    struct ScheduledHost final : MarginHost {
        NativeStreamMarks native_stream_marks() override { return NativeStreamMarks::Calculation; }
    } h;
    push_to_the_call(h, call_spec("live-call-trim"));
    h.rule = [](MarginHost& host, int) {
        (void)r4_test::apply(host, put(host, reduce(1, "trim")));
    };
    // The trim leaves 14 units and 1000 - 20 = 980. At 80 that is
    // 980 - 14*20 = 700 against 14*40 = 560, so no second call.
    // expectation corrected: 2 units behind the trim -> 5 before it,
    // 17 held -> 14, balance 1040 -> 980.
    REQUIRE(h.stream_push_calculation(80, T + kMinute + 2500));
    h.rule = {};
    near(h.physical_position().signed_units, 14);
    near(h.balance(), 980);
    REQUIRE(h.stream_push_tick({T + kMinute + 3000, 3, 90, 1}));
    REQUIRE(h.stream_end(false));
    completed(h);
    const auto calls = events<no::MarginCallEvent>(h);
    REQUIRE(calls.size() == 1);
    // expectation corrected: the calculation's time -> the print's.
    CHECK(calls[0].cursor.point.effective_time_ms == T + kMinute + 2000);
    CHECK(calls[0].cursor.point.source_price_time_ms == T + kMinute + 2000);
}

void daily_loss_behind_a_call() {
    auto s = call_spec("live-call-daily-loss");
    NativeRiskLimits limits;
    limits.max_intraday_loss = NativeLossLimit{400, false};
    limits.day_basis = NativeRiskDay::CalendarDayInTimezone;
    limits.action = NativeRiskAction::FlattenAndBlock;
    s.risk = limits;
    MarginHost h;
    push_to_the_call(h, s);
    // The call's fill is a test of the limit: the loss is 1100 - 700 = 400.
    // The limit's close takes the 15 the call has left, at the same print.
    // expectation corrected: no call and 20 at the bar's end -> 5, then 15.
    REQUIRE(h.stream_advance_time(T + 2 * kMinute));
    REQUIRE(h.stream_end(false));
    completed(h);
    const auto breaches = events<no::NativeRiskEvent>(h);
    REQUIRE(breaches.size() == 1);
    CHECK(breaches[0].kind == no::RiskLimitKind::MaxIntradayLoss);
    near(breaches[0].observed, 400);
    CHECK(h.margin_calls.size() == 1);
    CHECK(events<no::MarginCallEvent>(h).size() == 1);
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].definition->origin == no::RequestOrigin::KernelLiquidation);
    CHECK(fills[2].definition->origin == no::RequestOrigin::KernelRisk);
    CHECK(fills[2].effective_time_ms() == T + kMinute + 2000);
    near(fills[2].resolved_price, 80);
    near(fills[2].closed_units, 15);
    near(h.physical_position().signed_units, 0);
    near(h.balance(), 700);
}

// R1: 20 bought at 100 need 10P. Equity = 1200 + 20(P - 100), so
// the level is 80 and both 95 and 85 are safe.
// expectation corrected: 5 @ 70 at the rebound -> 5 @ 64 at the print that
// finds the shortage (docs/pages/native-engine.md: "A margin call trades at
// once").
void row_r1_later_print_takes_the_call() {
    const Bar warmup = flat_bar(T, 100);
    auto s = base_spec("1199-r1-restore-level", "1", "1", 1200);
    s.margin = margin_model(0.5, 0.5);
    MarginHost ticks;
    ticks.rule = [](MarginHost& h, int index) {
        if (index == 0) (void)put(h, tx(20, "entry"));
    };
    REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(ticks.stream_begin(&warmup, 1, "1", "1"));
    REQUIRE(ticks.stream_push_tick({T + kMinute + 1000, 1, 95, 1}));
    CHECK(ticks.margin_calls.empty());
    REQUIRE(ticks.stream_push_tick({T + kMinute + 2000, 2, 85, 1}));
    CHECK(ticks.margin_calls.empty());

    // At 64: equity 480, need 640. Sell 160/32 = 5 there: 15 left and
    // 1200 - 5*36 = 1020. The new level is (1500 - 1020) / 7.5 = 64.
    REQUIRE(ticks.stream_push_tick({T + kMinute + 3000, 3, 64, 1}));
    REQUIRE(ticks.margin_calls.size() == 1);
    near(ticks.margin_calls[0].units, 5);
    near(ticks.margin_calls[0].fill_price, 64);
    near(ticks.physical_position().signed_units, 15);
    near(ticks.balance(), 1020);
    near(ticks.native_liquidation_price().value_or(0), 64);

    // At 70, 1020 - 15*30 = 570 covers 15*35 = 525, and 90 does too.
    REQUIRE(ticks.stream_push_tick({T + kMinute + 4000, 4, 70, 1}));
    REQUIRE(ticks.stream_push_tick({T + kMinute + 5000, 5, 90, 1}));
    REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
    REQUIRE(ticks.stream_push_tick({T + 2 * kMinute + 1000, 6, 90, 1}));
    REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

    CHECK(ticks.bars == 3);
    CHECK(ticks.margin_calls.size() == 1);
    const auto m = events<no::MarginCallEvent>(ticks);
    REQUIRE(m.size() == 1);
    // Behind the sale 1020 - 15*36 = 480 stands against 15*32 = 480, so 64 is the new level.
    CHECK(m[0].side == no::Side::Long);
    near(m[0].mark, 64);
    near(m[0].equity, 480);
    near(m[0].required, 480);
    near(m[0].liquidation_price, 64);
    near(m[0].position_before, 20);
    near(m[0].position_after, 15);
    const auto fills = events<no::ExecutionAppliedEvent>(ticks);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].interval_index() == 0);
    near(fills[0].resolved_price, 100);
    near(fills[0].opened_units, 20);
    CHECK(ticks.rows().size() == 1);
    near(ticks.physical_position().signed_units, 15);
    // expectation corrected: 1050 -> 1020, sold at 64 instead of 70.
    near(ticks.balance(), 1020);
}

// R2: each shortage is sold at its own print.
// expectation corrected: 5 @ 64 and 6.25 @ 80, 8.75 left, balance 695 ->
// 5 @ 80 and 3.75 @ 64, 11.25 left, balance 765, because a call trades at once
// (docs/pages/native-engine.md).
void row_r2_each_print_takes_a_call() {
    const Bar warmup = flat_bar(T, 100);
    const auto open = T + kMinute + 1000;
    const auto low = open + 1000;
    const auto rebound = low + 1000;
    const auto end = T + 2 * kMinute;
    auto s = base_spec("1199-r2b-open-then-deeper", "1", "1", 1000);
    s.margin = margin_model(0.5, 0.5);
    MarginHost ticks;
    ticks.rule = [](MarginHost& h, int index) {
        if (index == 0) (void)put(h, tx(20, "entry"));
    };
    REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(ticks.stream_begin(&warmup, 1, "1", "1"));

    // At 80: 1000 - 20*20 = 600 against 20*40 = 800. Sell 200/40 = 5
    // there: 20 - 5 = 15 left, 1000 - 5*20 = 900.
    REQUIRE(ticks.stream_push_tick({open, 1, 80, 1}));
    REQUIRE(ticks.margin_calls.size() == 1);
    near(ticks.physical_position().signed_units, 15);
    near(ticks.balance(), 900);
    near(ticks.native_liquidation_price().value_or(0), (1500 - 900) / 7.5);

    // At 64: 900 - 15*36 = 360 against 15*32 = 480. Sell 120/32 = 3.75
    // there: 15 - 3.75 = 11.25 left, 900 - 3.75*36 = 765.
    REQUIRE(ticks.stream_push_tick({low, 2, 64, 1}));
    REQUIRE(ticks.margin_calls.size() == 2);
    near(ticks.physical_position().signed_units, 11.25);
    near(ticks.balance(), 765);
    near(ticks.native_liquidation_price().value_or(0), (1125 - 765) / 5.625);

    // At 80, 765 - 11.25*20 = 540 covers 11.25*40 = 450.
    REQUIRE(ticks.stream_push_tick({rebound, 3, 80, 1}));
    CHECK(ticks.margin_calls.size() == 2);

    REQUIRE(ticks.stream_advance_time(end));
    REQUIRE(ticks.stream_push_tick({end + 1000, 4, 85, 1}));
    REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

    const auto calls = events<no::MarginCallEvent>(ticks);
    const auto fills = events<no::ExecutionAppliedEvent>(ticks);
    REQUIRE(calls.size() == 2);
    REQUIRE(ticks.margin_calls.size() == 2);
    REQUIRE(fills.size() == 3);
    REQUIRE(ticks.rows().size() == 2);
    const auto check_sale = [&](std::size_t i, std::int64_t time, std::int64_t source,
                                NativePriceProvenance provenance, double price, double units,
                                double equity, double required, double before, double after) {
        const auto& fill = fills[i + 1];
        CHECK(fill.definition->origin == no::RequestOrigin::KernelLiquidation);
        for (const auto* point : {&calls[i].cursor.point, &fill.cursor.point}) {
            CHECK(point->interval_index == 1);
            CHECK(point->effective_time_ms == time);
            CHECK(point->source_price_time_ms == source);
            CHECK(point->provenance == provenance);
        }
        const auto& notice = ticks.margin_calls[i];
        for (const auto* call : {&calls[i], &notice}) {
            near(call->fill_price, price);
            near(call->units, units);
            near(call->equity, equity);
            near(call->required, required);
            near(call->liquidation_price, price);
            near(call->position_before, before);
            near(call->position_after, after);
        }
        near(fill.resolved_price, price);
        near(fill.closed_units, units);
        near(ticks.rows().at(i).qty, units);
        near(ticks.rows().at(i).exit_price, price);
        near(ticks.rows().at(i).pnl, units * (price - 100));
    };
    // expectation corrected: required 800 -> 15 * 40 and 480 -> 11.25 * 32, because the event tells
    // what the sale leaves (native_order.hpp, MarginCallEvent). The money ends at the sale's price.
    check_sale(0, open, open, NativePriceProvenance::ObservedPrint, 80, 5, 600, 600, 20, 15);
    check_sale(1, low, low, NativePriceProvenance::ObservedPrint, 64, 3.75, 360, 360, 15, 11.25);
    near(ticks.physical_position().signed_units, 11.25);
    near(ticks.balance(), 765);
}

// C1 (control): confirmed bars, no ticks. Each point of the modeled bar is
// looked at in turn; a call found at a point trades there, at its price.
//
// Hand derivation:
//   24x7 UTC, input_tf = script_tf = "1", initial = maintenance = 0.5, pv = 1,
//   fx = 1, fee = 0. Bar 0 flat 100 -> enters long 20 @ 100.
//   Case 1: capital = 1200 (L = 80), bar 1 = {90, 90, 64, 90}, bar 2 flat 90:
//     the open 90 is safe; the low 64's look: E(64) = 480 < R(64) = 640, restore = 5.
//     four restores fill 20 @ 64 -> flat, bal 480, pnl -720.
//   Case 2: capital = 1000 (L = 100), bar 1 = {80, 80, 64, 80}, bar 2 flat 85:
//     the open 80's look: E(80) = 600 < R(80) = 800, restore = 5.
//     Four restores fill 20 @ 80 -> flat, bal 600, pnl -400.
void row_c1_confirmed_bars_unchanged() {
    struct Call {
        double fill_price;
        double units;
        double pnl;
    };
    struct Case {
        const char* key;
        double capital;
        Bar bar1;
        double bar2_price;
        std::vector<Call> calls;
        double pos_after;
        double balance;
    };
    // expectation corrected: 5 and 5 + 3.75 -> 20 each, because the
    // configured multiple of four exhausts the holding at the first halt.
    const Case cases[] = {
        {"1199-c1-restore-level", 1200.0,
         Bar{90.0, 90.0, 64.0, 90.0, 3.0, T + kMinute}, 90.0,
         {{64.0, 20.0, -720.0}}, 0.0, 480.0},
        {"1199-c1-open-and-deeper-low", 1000.0,
         Bar{80.0, 80.0, 64.0, 80.0, 3.0, T + kMinute}, 85.0,
         {{80.0, 20.0, -400.0}}, 0.0, 600.0},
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
        s.margin = margin_model(0.5, 0.5);
        s.margin->margin_call_multiple = 4;

        MarginHost batch;
        batch.rule = rule;
        REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
        batch.run(bars.data(), static_cast<int>(bars.size()));
        completed(batch);

        CHECK(batch.bars == 3);

        const auto m = events<no::MarginCallEvent>(batch);
        REQUIRE(m.size() == c.calls.size());
        REQUIRE(batch.margin_calls.size() == c.calls.size());
        const auto fills = events<no::ExecutionAppliedEvent>(batch);
        REQUIRE(fills.size() == 1 + c.calls.size());
        REQUIRE(batch.rows().size() == c.calls.size());
        for (std::size_t i = 0; i < c.calls.size(); ++i) {
            CHECK(m[i].cursor.point.interval_index == 1);
            CHECK(m[i].cursor.point.effective_time_ms == T + kMinute);
            near(m[i].fill_price, c.calls[i].fill_price);
            near(m[i].units, c.calls[i].units);

            CHECK(fills[i + 1].definition->origin == no::RequestOrigin::KernelLiquidation);
            CHECK(fills[i + 1].interval_index() == 1);
            CHECK(fills[i + 1].cursor.point.effective_time_ms == T + kMinute);
            near(fills[i + 1].resolved_price, c.calls[i].fill_price);
            near(fills[i + 1].closed_units, c.calls[i].units);

            near(batch.rows().at(i).qty, c.calls[i].units);
            near(batch.rows().at(i).exit_price, c.calls[i].fill_price);
            near(batch.rows().at(i).pnl, c.calls[i].pnl);
        }
        near(batch.physical_position().signed_units, c.pos_after);
        near(batch.balance(), c.balance);
    }
}

}  // namespace

int main() {
    test("live-call-timing", live_call_timing);
    test("replay-a-call", replay_a_call);
    test("cancel-behind-a-call", cancel_behind_a_call);
    test("trim-behind-a-call", trim_behind_a_call);
    test("daily-loss-behind-a-call", daily_loss_behind_a_call);
    test("R1-later-print-takes-the-call", row_r1_later_print_takes_the_call);
    test("R2-each-print-takes-a-call", row_r2_each_print_takes_a_call);
    test("C1-confirmed-bars-unchanged",
         row_c1_confirmed_bars_unchanged);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
