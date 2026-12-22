// Check margin on every live print. A call gets its turn after the next
// calculation or on the next print, subject to its original price ceiling.
// R1: both rebounds exceed the ceiling. R2: the next print and the bar end
// each take a call. C1: modeled prices have their own second round.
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
    void on_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }
};

// Rule 21f: a calculation after the look can take the call at this print.
// Seeing the print, or having calculated at the preceding fill, cannot.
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
        double before_call = 0;

        void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                                   NativeCalculationReason reason,
                                   const no::ExecutionAppliedEvent* cause) override {
            if (reason == NativeCalculationReason::BarClose && bar.timestamp == T)
                (void)put(*this, tx(entry));
            if (ctx.coordinate.effective_time_ms == breach
                && (reason == NativeCalculationReason::Tick
                    || (cause && cause->request().label == "trim")))
                before_call = physical_position().signed_units;
        }
    };
    struct ScheduledHost final : TimingHost, StreamCalculationSchedule {
        bool accepts_running_calculation() override { return true; }
        void finish_stream_prices(const Bar&) override {}
    };
    struct Scenario {
        Trigger trigger;
        bool trim;
        std::int64_t due;
    };
    const Scenario cases[] = {
        {Trigger::BarClose, false, next},
        {Trigger::EveryModeledPoint, false, breach},
        {Trigger::BarCloseAndFills, true, breach},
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
            s.margin->shortfall_multiple = 2;
            TimingHost ordinary;
            ScheduledHost scheduled;
            TimingHost& h = c.due == calculation ? scheduled : ordinary;
            h.entry = side * 20;
            REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
            REQUIRE(h.stream_begin(&warmup, 1, "1", "1"));
            REQUIRE(h.stream_push_tick({first, 1, 100, 1}));
            near(h.physical_position().signed_units, h.entry);
            if (c.trim) (void)put(h, reduce(1, "trim"));
            REQUIRE(h.stream_push_tick({breach, 2, mark, 1}));
            if (c.due == breach)
                near(h.before_call, side * (c.trim ? 19 : 20));
            else
                CHECK(events<no::MarginCallReceipt>(h).empty());
            if (c.due == calculation) REQUIRE(h.stream_push_calculation(mark, calculation));
            if (c.due == next) {
                auto limit = reduce(1, "recovery");
                limit.trigger = no::Limit{recovery};
                (void)put(h, limit);
            }
            if (c.due != end) REQUIRE(h.stream_push_tick({next, 3, recovery, 1}));
            REQUIRE(h.stream_advance_time(end));
            REQUIRE(h.stream_end(false));
            completed(h);
            const auto calls = events<no::MarginCallReceipt>(h);
            REQUIRE(calls.size() == 1);
            CHECK(calls[0].cursor.point.effective_time_ms == c.due);
            CHECK(calls[0].cursor.point.source_price_time_ms == (c.due == next ? next : breach));
            near(calls[0].call.fill_price, c.due == next ? recovery : mark);
            near(calls[0].call.units, c.trim ? 3 : 5);
            near(calls[0].call.equity, low_equity);
            near(calls[0].call.required, (c.trim ? 19 : 20) * mark * 0.5);
            if (c.due == next) {
                const auto fills = events<no::ExecutionAppliedEvent>(h);
                REQUIRE(fills.size() == 3);
                CHECK(fills[1].definition->origin == no::RequestOrigin::KernelLiquidation);
                CHECK(fills[2].request().label == "recovery");
                CHECK(fills[2].effective_time_ms() == next);
            }
        }
    }
}

// A restart replays the saved inputs. Even the same time AND price count
// as the next print when the feed delivers another trade.
void replay_waiting_call() {
    auto s = base_spec("live-call-replay", "1", "1", 1100, NativeCloseExecution::NextEligiblePoint);
    s.margin = margin_model(0.5, 0.5);
    s.margin->shortfall_multiple = 2;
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
        CHECK(h->margin_calls.empty());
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
// Two restores ask for 2*100/40 = 5. The ceiling 700/(.5*15)
// admits a rebound to 90, where 1100 - 20*10 = 900 covers 900.
NativeRunSpec waiting_spec(const char* key) {
    auto s = base_spec(key, "1", "1", 1100);
    s.margin = margin_model(0.5, 0.5);
    s.margin->shortfall_multiple = 2;
    return s;
}

void start_waiting_call(MarginHost& h, const NativeRunSpec& s) {
    const Bar warmup = flat_bar(T, 100);
    h.rule = [](MarginHost& host, int i) {
        if (i == 0) (void)put(host, tx(20));
    };
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(h.stream_begin(&warmup, 1, "1", "1"));
    REQUIRE(h.stream_push_tick({T + kMinute + 1000, 1, 100, 1}));
    REQUIRE(h.stream_push_tick({T + kMinute + 2000, 2, 80, 1}));
    CHECK(h.margin_calls.empty());
    near(h.physical_position().signed_units, 20);
}

void cancel_waiting_call() {
    MarginHost h;
    start_waiting_call(h, waiting_spec("live-call-cancel"));
    // The call has no host handle to count. Cancelling everything
    // still spends its number and prevents the sale at 90.
    CHECK(h.cancel_all() == 0);
    REQUIRE(h.stream_push_tick({T + kMinute + 3000, 3, 90, 1}));
    CHECK(h.margin_calls.empty());
    near(h.physical_position().signed_units, 20);
    near(h.balance(), 1100);
    REQUIRE(h.stream_push_tick({T + kMinute + 4000, 4, 80, 1}));
    CHECK(h.margin_calls.empty());
    REQUIRE(h.stream_push_tick({T + kMinute + 5000, 5, 90, 1}));
    REQUIRE(h.stream_end(false));
    completed(h);
    REQUIRE(h.margin_calls.size() == 1);
    CHECK(h.margin_calls[0].id == "Margin call 1");
    near(h.margin_calls[0].units, 5);
    near(h.margin_calls[0].fill_price, 90);
    near(h.balance(), 1050); // 1100 - 5*10
}

void recount_waiting_call() {
    struct ScheduledHost final : MarginHost, StreamCalculationSchedule {
        bool accepts_running_calculation() override { return true; }
        void finish_stream_prices(const Bar&) override {}
    } h;
    start_waiting_call(h, waiting_spec("live-call-recount"));
    h.rule = [](MarginHost& host, int) {
        (void)r4_test::apply(host, put(host, reduce(1, "trim")));
    };
    // The lot look precedes posting the trim's loss. With 19 held,
    // 1100 - 19*20 = 720 against 19*40 = 760 recounts 2*40/40 = 2.
    // expectation corrected: "Margin call 0" with 700 and 800 -> "Margin call 1"
    // with 720 and 760, because a fresh shortage makes a new call with the next
    // number. That was measured on TradingView for one waiting order, 61 of 61.
    const auto read = T + kMinute + 2500;
    REQUIRE(h.stream_push_calculation(80, read));
    h.rule = {};
    REQUIRE(h.margin_calls.size() == 1);
    CHECK(h.margin_calls[0].id == "Margin call 1");
    near(h.margin_calls[0].units, 2);
    near(h.margin_calls[0].fill_price, 80);
    near(h.margin_calls[0].equity, 720);
    near(h.margin_calls[0].required, 760);
    near(h.physical_position().signed_units, 17); // 20 - 1 - 2
    near(h.balance(), 1040); // 1100 - 3*20
    REQUIRE(h.stream_push_tick({T + kMinute + 3000, 3, 90, 1}));
    REQUIRE(h.stream_end(false));
    completed(h);
    const auto calls = events<no::MarginCallReceipt>(h);
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].cursor.point.effective_time_ms == read);
    CHECK(calls[0].cursor.point.source_price_time_ms == read - 500);
}

void daily_loss_replaces_waiting_call() {
    auto s = waiting_spec("live-call-daily-loss");
    NativeRiskLimits limits;
    limits.max_intraday_loss = NativeLossLimit{400, false};
    limits.day_basis = NativeRiskDay::CalendarDayInTimezone;
    limits.action = NativeRiskAction::FlattenAndBlock;
    s.risk = limits;
    MarginHost h;
    start_waiting_call(h, s);
    // At the closing calculation the loss is 1100 - 700 = 400.
    // The forced sale takes all 20 in place of the waiting sale of 5.
    REQUIRE(h.stream_advance_time(T + 2 * kMinute));
    REQUIRE(h.stream_end(false));
    completed(h);
    const auto breaches = events<no::NativeRiskEvent>(h);
    REQUIRE(breaches.size() == 1);
    CHECK(breaches[0].kind == no::RiskLimitKind::MaxIntradayLoss);
    near(breaches[0].observed, 400);
    CHECK(h.margin_calls.empty());
    CHECK(events<no::MarginCallReceipt>(h).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].definition->origin == no::RequestOrigin::KernelRisk);
    CHECK(fills[1].effective_time_ms() == T + 2 * kMinute);
    near(fills[1].resolved_price, 80);
    near(fills[1].closed_units, 20);
    near(h.physical_position().signed_units, 0);
    near(h.balance(), 700);
}

// R1: 20 bought at 100 need 10P. Equity = 1200 + 20(P - 100), so
// the level is 80 and both 95 and 85 are safe.
// expectation corrected: 5 @ 64 -> no sale, because each next price
// exceeds the ceiling. No realized loss leaves 1200 and all 20 units.
void row_r1_rebounds_exceed_both_ceilings() {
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

    // At 64: equity 480, need 640. Ask for 160/32 = 5; ceiling 480/(.5*15) = 64.
    REQUIRE(ticks.stream_push_tick({T + kMinute + 3000, 3, 64, 1}));
    CHECK(ticks.margin_calls.empty());
    near(ticks.physical_position().signed_units, 20);
    near(ticks.balance(), 1200);
    near(ticks.native_liquidation_price().value_or(0), 80);

    // At 70: equity 600, need 700. Ask for 100/35 rounded down to
    // 2.85714285; 600/(.5*(20 - 2.85714285)) is just below 70.
    REQUIRE(ticks.stream_push_tick({T + kMinute + 4000, 4, 70, 1}));
    CHECK(ticks.margin_calls.empty());
    // At 90: equity 1000 covers 900. The refused sale is gone.
    REQUIRE(ticks.stream_push_tick({T + kMinute + 5000, 5, 90, 1}));
    REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
    REQUIRE(ticks.stream_push_tick({T + 2 * kMinute + 1000, 6, 90, 1}));
    REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

    CHECK(ticks.bars == 3);
    CHECK(ticks.margin_calls.empty());
    CHECK(events<no::MarginCallReceipt>(ticks).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(ticks);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].interval_index() == 0);
    near(fills[0].resolved_price, 100);
    near(fills[0].opened_units, 20);
    CHECK(ticks.rows().size() == 0);
    near(ticks.physical_position().signed_units, 20);
    near(ticks.balance(), 1200);
}

// R2: the opening shortage waits a print. A later shortage waits until
// the bar ends, using the last print's price and source time.
// expectation corrected: 5 @ 80 then 3.75 @ 64 -> 5 @ 64 then 2 @ 80,
// because the recovery exceeds the second call's ceiling.
void row_r2_next_print_then_bar_end() {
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

    // At 80: 1000 - 20*20 = 600 against 20*40 = 800. Ask for
    // 200/40 = 5, ceiling 600/(.5*15) = 80.
    REQUIRE(ticks.stream_push_tick({open, 1, 80, 1}));
    CHECK(ticks.margin_calls.empty());
    near(ticks.physical_position().signed_units, 20);
    near(ticks.balance(), 1000);

    // Sell 5 at 64: 20 - 5 = 15 left, 1000 - 5*36 = 820.
    REQUIRE(ticks.stream_push_tick({low, 2, 64, 1}));
    REQUIRE(ticks.margin_calls.size() == 1);
    near(ticks.physical_position().signed_units, 15);
    near(ticks.balance(), 820);
    near(ticks.native_liquidation_price().value_or(0), (1500 - 820) / 7.5);

    // At 64: 820 - 15*36 = 280 against 15*32 = 480. The 200/32 = 6.25
    // sale has ceiling 280/(.5*8.75) = 64, so 80 rejects it.
    REQUIRE(ticks.stream_push_tick({rebound, 3, 80, 1}));
    CHECK(ticks.margin_calls.size() == 1);
    near(ticks.physical_position().signed_units, 15);
    near(ticks.balance(), 820);

    // At 80: 820 - 15*20 = 520 against 15*40 = 600. Sell 80/40 = 2
    // at the ceiling 520/(.5*13) = 80. Balance 820 - 2*20 = 780.
    REQUIRE(ticks.stream_advance_time(end));
    REQUIRE(ticks.margin_calls.size() == 2);
    near(ticks.physical_position().signed_units, 13);
    near(ticks.balance(), 780);
    near(ticks.native_liquidation_price().value_or(0), 80); // (1300 - 780)/6.5
    REQUIRE(ticks.stream_push_tick({end + 1000, 4, 85, 1}));
    REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

    const auto calls = events<no::MarginCallReceipt>(ticks);
    const auto fills = events<no::ExecutionAppliedEvent>(ticks);
    REQUIRE(calls.size() == 2);
    REQUIRE(ticks.margin_calls.size() == 2);
    REQUIRE(fills.size() == 3);
    REQUIRE(ticks.rows().size() == 2);
    const auto check_sale = [&](std::size_t i, std::int64_t time, std::int64_t source,
                                NativePriceProvenance provenance, double price, double units,
                                double equity, double required) {
        const auto& fill = fills[i + 1];
        CHECK(fill.definition->origin == no::RequestOrigin::KernelLiquidation);
        for (const auto* point : {&calls[i].cursor.point, &fill.cursor.point}) {
            CHECK(point->interval_index == 1);
            CHECK(point->effective_time_ms == time);
            CHECK(point->source_price_time_ms == source);
            CHECK(point->provenance == provenance);
        }
        const auto& notice = ticks.margin_calls[i];
        for (const auto* call : {&calls[i].call, &notice}) {
            near(call->fill_price, price);
            near(call->units, units);
            near(call->equity, equity);
            near(call->required, required);
        }
        near(fill.resolved_price, price);
        near(fill.closed_units, units);
        near(ticks.rows().at(i).qty, units);
        near(ticks.rows().at(i).exit_price, price);
        near(ticks.rows().at(i).pnl, units * (price - 100));
    };
    check_sale(0, low, low, NativePriceProvenance::ObservedPrint, 64, 5, 600, 800);
    check_sale(1, end, rebound, NativePriceProvenance::AfterCalculationClose, 80, 2, 520, 600);
    near(ticks.physical_position().signed_units, 13);
    near(ticks.balance(), 780);
}

// C1 (control): confirmed bars, no ticks. Each point of the modeled bar is
// looked at in turn; a call found at a point's look trades in that point's
// second round, at that point's price.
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
        s.margin->shortfall_multiple = 4;

        MarginHost batch;
        batch.rule = rule;
        REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
        batch.run(bars.data(), static_cast<int>(bars.size()));
        completed(batch);

        CHECK(batch.bars == 3);

        const auto m = events<no::MarginCallReceipt>(batch);
        REQUIRE(m.size() == c.calls.size());
        REQUIRE(batch.margin_calls.size() == c.calls.size());
        const auto fills = events<no::ExecutionAppliedEvent>(batch);
        REQUIRE(fills.size() == 1 + c.calls.size());
        REQUIRE(batch.rows().size() == c.calls.size());
        for (std::size_t i = 0; i < c.calls.size(); ++i) {
            CHECK(m[i].cursor.point.interval_index == 1);
            CHECK(m[i].cursor.point.effective_time_ms == T + kMinute);
            near(m[i].call.fill_price, c.calls[i].fill_price);
            near(m[i].call.units, c.calls[i].units);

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
    test("replay-waiting-call", replay_waiting_call);
    test("cancel-waiting-call", cancel_waiting_call);
    test("recount-waiting-call", recount_waiting_call);
    test("daily-loss-replaces-waiting-call", daily_loss_replaces_waiting_call);
    test("R1-rebounds-exceed-both-ceilings", row_r1_rebounds_exceed_both_ceilings);
    test("R2-next-print-then-bar-end", row_r2_next_print_then_bar_end);
    test("C1-confirmed-bars-unchanged",
         row_c1_confirmed_bars_unchanged);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
