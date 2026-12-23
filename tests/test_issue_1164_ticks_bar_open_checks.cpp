// In observed-ticks mode, tick-formed and quiet carried slots must run the
// same bar-open margin and risk checks that a backtest runs.
//
// Rows covered (source-free; runs in kernel-only and full profiles):
//   1a-i.  tick-formed bar triggering a bar-open margin check, compared
//          record by record with a backtest of the same bars;
//   1a-ii. quiet carried slot triggering a bar-open margin check, compared
//          record by record with a backtest of the same bars;
//   1b-i.  tick-formed bar triggering a bar-open risk check (max_intraday_loss
//          FlattenAndBlock and max_drawdown BlockOpenings, and a max_drawdown
//          whose peak the warmup has raised), compared record by record with a
//          backtest of the same bars;
//   1b-ii. quiet carried slot triggering a bar-open risk check
//          (max_consecutive_loss_days across a UTC day boundary), compared
//          record by record with a backtest of the same bars;
//   3.     control row: a ticks-mode run with no margin or risk event keeps
//          its orders and fills unchanged;
//   4.     named refusals in ticks mode (higher-timeframe subscriptions,
//          account FX curves) remain refused;
//   5.     session-calendar "D" script over one-minute ticks (review finding
//          F1): a previous day that its own last slot never sealed is sealed
//          before the next day's bar-open checks, which run once, whether the
//          day opens with a print or with a quiet carried slot.
#include "native_current_fixture.hpp"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

constexpr std::int64_t kMinute = 60000LL;
constexpr std::int64_t kHour = 3600000LL;

Bar flat_bar(std::int64_t timestamp, double price, double volume = 1.0) {
    return {price, price, price, price, volume, timestamp};
}

NativeRunSpec base_spec(const char* key, const char* tf = "1",
                        double capital = 1000.0,
                        NativeCloseExecution close_exec = NativeCloseExecution::AfterCalculation) {
    NativeRunSpec s;
    s.event_retention = NativeEventRetention::Full;
    s.identity = {key, 1};
    s.input_tf = tf;
    s.script_tf = tf;
    s.ticker = "T1164";
    s.tickerid = "TEST:T1164";
    s.type = "crypto";
    s.currency = "USD";
    s.basecurrency = "USD";
    s.description = "issue 1164 ticks bar-open checks";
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

NativeLossLimit loss_limit(double value, bool percent = false) {
    NativeLossLimit l;
    l.value = value;
    l.percent = percent;
    return l;
}

struct TicksHost final : Host {
    std::function<void(TicksHost&, int)> rule;
    int bars = 0;
    int bar_open_calls = 0;
    std::vector<no::MarginCallEvent> margin_calls;

    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        ++bar_open_calls;
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        const int index = bars++;
        if (rule) rule(*this, index);
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }
};

void compare_runs(const TicksHost& batch, const TicksHost& ticks) {
    CHECK(batch.bars == ticks.bars);
    CHECK(batch.bar_open_calls == ticks.bar_open_calls);
    near(ticks.physical_position().signed_units, batch.physical_position().signed_units);
    near(ticks.balance(), batch.balance());

    const auto batch_accepted = events<no::AcceptedEvent>(batch);
    const auto ticks_accepted = events<no::AcceptedEvent>(ticks);
    REQUIRE(ticks_accepted.size() == batch_accepted.size());
    for (std::size_t i = 0; i < batch_accepted.size(); ++i) {
        CHECK(ticks_accepted[i].request().label == batch_accepted[i].request().label);
        CHECK(ticks_accepted[i].request().comment == batch_accepted[i].request().comment);
        CHECK(ticks_accepted[i].definition->origin == batch_accepted[i].definition->origin);
        CHECK(ticks_accepted[i].request().intent.index() == batch_accepted[i].request().intent.index());
        CHECK(ticks_accepted[i].request().trigger.index() == batch_accepted[i].request().trigger.index());
    }

    const auto batch_fills = events<no::ExecutionAppliedEvent>(batch);
    const auto ticks_fills = events<no::ExecutionAppliedEvent>(ticks);
    REQUIRE(ticks_fills.size() == batch_fills.size());
    for (std::size_t i = 0; i < batch_fills.size(); ++i) {
        CHECK(ticks_fills[i].request().label == batch_fills[i].request().label);
        CHECK(ticks_fills[i].request().comment == batch_fills[i].request().comment);
        CHECK(ticks_fills[i].definition->origin == batch_fills[i].definition->origin);
        CHECK(ticks_fills[i].interval_index() == batch_fills[i].interval_index());
        // expectation corrected: 88 and 99 -> 88 both, because a limit's close trades at the print that broke it.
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
    }

    const auto batch_margin = events<no::MarginCallEvent>(batch);
    const auto ticks_margin = events<no::MarginCallEvent>(ticks);
    REQUIRE(ticks_margin.size() == batch_margin.size());
    for (std::size_t i = 0; i < batch_margin.size(); ++i) {
        CHECK(ticks_margin[i].cursor.point.interval_index
              == batch_margin[i].cursor.point.interval_index);
        near(ticks_margin[i].fill_price, batch_margin[i].fill_price);
        near(ticks_margin[i].units, batch_margin[i].units);
    }

    const auto batch_risk = events<no::NativeRiskEvent>(batch);
    const auto ticks_risk = events<no::NativeRiskEvent>(ticks);
    REQUIRE(ticks_risk.size() == batch_risk.size());
    for (std::size_t i = 0; i < batch_risk.size(); ++i) {
        CHECK(ticks_risk[i].kind == batch_risk[i].kind);
        CHECK(ticks_risk[i].cursor.point.interval_index
              == batch_risk[i].cursor.point.interval_index);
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

// Same entry and same call; the live one carries the time of its opening print.
void compare_shared(const TicksHost& batch, const TicksHost& ticks, const TradeTick& opening) {
    CHECK(batch.bars == ticks.bars);
    CHECK(batch.bar_open_calls == ticks.bar_open_calls);
    const auto batch_fills = events<no::ExecutionAppliedEvent>(batch);
    const auto ticks_fills = events<no::ExecutionAppliedEvent>(ticks);
    REQUIRE(batch_fills.size() == 2);
    REQUIRE(ticks_fills.size() == batch_fills.size());
    for (std::size_t i = 0; i < batch_fills.size(); ++i) {
        CHECK(ticks_fills[i].request().label == batch_fills[i].request().label);
        CHECK(ticks_fills[i].definition->origin == batch_fills[i].definition->origin);
        CHECK(ticks_fills[i].interval_index() == batch_fills[i].interval_index());
        near(ticks_fills[i].closed_units, batch_fills[i].closed_units);
    }
    near(ticks_fills[0].resolved_price, batch_fills[0].resolved_price);
    near(ticks_fills[1].resolved_price, opening.price);
    CHECK(ticks_fills[1].effective_time_ms() == opening.timestamp);
    const auto batch_margin = events<no::MarginCallEvent>(batch);
    const auto ticks_margin = events<no::MarginCallEvent>(ticks);
    REQUIRE(ticks_margin.size() == batch_margin.size());
    for (std::size_t i = 0; i < batch_margin.size(); ++i) {
        CHECK(ticks_margin[i].cursor.point.interval_index
              == batch_margin[i].cursor.point.interval_index);
        near(ticks_margin[i].equity, batch_margin[i].equity);
        near(ticks_margin[i].required, batch_margin[i].required);
        near(ticks_margin[i].fill_price, opening.price);
        CHECK(ticks_margin[i].cursor.point.effective_time_ms == opening.timestamp);
    }
}

// Row 1a-i: tick-formed bar triggers a bar-open margin check.
// Bar 0 (warmup): long 20 @ 100, capital 1000, initial = maintenance = 0.5.
// Bar 1 (ticks): tick 1 gaps to 90 (equity 800 < required 900 -> breach at
// open), tick 2 recovers to 95. Formed bar is {90, 95, 90, 95}.
// Fails on 59f94dae3f1100505b98763863c48326600fb649 because observed-ticks
// skips deliver_bar_open_checks, leaving 0 margin calls and position 20.
void row_1a_tick_formed_margin() {
    struct Variant {
        const char* key;
        double expected_units;
    };
    // The shortage, (900 - 800) / (90 * 0.5), cut to steps of 1e-8.
    const double restore = 2.22222222;
    const Variant variants[] = {
        // expectation corrected: 2.22222222 -> 8.88888888, because the run
        // asks for four times the shortage: 8.888888888 cut to steps.
        {"1164-m-restore-level", 4 * restore},
    };
    const std::vector<Bar> formed = {
        flat_bar(T, 100.0, 1.0),
        {90.0, 95.0, 90.0, 95.0, 2.0, T + kMinute},
        flat_bar(T + 2 * kMinute, 95.0, 1.0),
    };
    for (const auto& v : variants) {
        auto s = base_spec(v.key);
        s.margin = margin_model(0.5, 0.5);
        auto rule = [](TicksHost& h, int index) {
            if (index == 0) (void)put(h, tx(20.0, "entry"));
        };

        // expectation corrected: 2.22222223 -> 2.22222222, because a call
        // sells the shortage cut to whole steps (docs/pages/native-engine.md).
        // Less than one step stays uncovered and makes no second call.
        TicksHost single;
        single.rule = rule;
        REQUIRE(single.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(single.stream_begin(&formed[0], 1, "1", "1"));
        REQUIRE(single.stream_push_tick(TradeTick{T + kMinute + 1000, 1, 90.0, 1.0}));
        // expectation corrected: the call at the second print -> at the first,
        // because "a margin call trades at once" (docs/pages/native-engine.md).
        REQUIRE(single.margin_calls.size() == 1);
        near(single.margin_calls.front().units, restore);
        near(single.margin_calls.front().fill_price, 90.0);
        near(single.physical_position().signed_units, 20.0 - restore);
        REQUIRE(single.stream_push_tick(TradeTick{T + kMinute + 2000, 2, 90.0, 1.0}));
        CHECK(single.margin_calls.size() == 1);
        REQUIRE(single.stream_end(false));
        completed(single);

        s.margin->margin_call_multiple = 4.0;
        TicksHost batch;
        batch.rule = rule;
        REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
        batch.run(formed.data(), static_cast<int>(formed.size()));
        completed(batch);

        TicksHost ticks;
        ticks.rule = rule;
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(&formed[0], 1, "1", "1"));
        const TradeTick opening{T + kMinute + 1000, 1, 90.0, 1.0};
        REQUIRE(ticks.stream_push_tick(opening));
        CHECK(ticks.margin_calls.size() == 1);
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 2000, 2, 95.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kMinute + 1000, 3, 95.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        // The open's look finds the account short (800 < 900) and the call trades there:
        // 4 * (900 - 800) / (90 * 0.5), cut down to 1e-8 units, @ 90.
        REQUIRE(batch.margin_calls.size() == 1);
        near(batch.margin_calls[0].fill_price, 90.0);
        near(batch.margin_calls[0].units, 8.88888888);
        // expectation corrected: 95 at the next print -> 90 at the opening print, because
        // "a margin call trades at once" (docs/pages/native-engine.md).
        REQUIRE(ticks.margin_calls.size() == 1);
        near(ticks.margin_calls[0].fill_price, opening.price);
        near(ticks.margin_calls[0].units, v.expected_units);
        compare_shared(batch, ticks, opening);
    }
}

// Row 1a-ii: a quiet carried slot behind a warmup that leaves a shortage.
// Bar 0 (warmup): long 40 @ 100, capital 1000, initial 0.25, maintenance 0.5.
// (2000 - 1000) / 50 = 20 units are short, and the call sells them at the same close.
// Bar 1: quiet carried slot at 100 (equity 1000, required 1000: no second call).
void row_1a_quiet_carried_margin() {
    struct QuietCarriedHost final : Host {
        int bars = 0;
        int bar_open_calls = 0;
        std::vector<no::MarginCallEvent> margin_calls;
        void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
            ++bar_open_calls;
        }
        void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
            Host::on_native_bar(bar, context);
            if (bars++ == 0) (void)put(*this, tx(40.0, "entry"));
        }
        void on_native_margin_call(const no::MarginCallEvent& event) override {
            margin_calls.push_back(event);
        }
    };

    const std::vector<Bar> formed = {
        flat_bar(T, 100.0, 1.0),
        flat_bar(T + kMinute, 100.0, 0.0),
    };
    auto s = base_spec("1164-q-margin");
    s.margin = margin_model(0.25, 0.5);

    QuietCarriedHost batch;
    REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
    batch.run(formed.data(), static_cast<int>(formed.size()));
    completed(batch);

    QuietCarriedHost ticks;
    REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(ticks.stream_begin(&formed[0], 1, "1", "1"));
    REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

    // Source: this row as version 1.16.0 has it: the same bars, openings and one call
    // of 20 units in both runs. expectation corrected: the call came in the quiet
    // minute -> at the warmup's close, because "a margin call trades at once"
    // (docs/pages/native-engine.md).
    CHECK(ticks.bars == batch.bars);
    CHECK(ticks.bar_open_calls == batch.bar_open_calls);
    REQUIRE(ticks.margin_calls.size() == 1);
    REQUIRE(batch.margin_calls.size() == 1);
    near(ticks.margin_calls[0].fill_price, 100.0);
    near(ticks.margin_calls[0].units, 20.0);
    near(ticks.physical_position().signed_units, 20.0);
    near(ticks.physical_position().signed_units, batch.physical_position().signed_units);
    const auto bf = events<no::ExecutionAppliedEvent>(batch);
    const auto tf = events<no::ExecutionAppliedEvent>(ticks);
    REQUIRE(tf.size() == bf.size());
    for (std::size_t i = 0; i < bf.size(); ++i) {
        CHECK(tf[i].request().label == bf[i].request().label);
        CHECK(tf[i].interval_index() == bf[i].interval_index());
        near(tf[i].resolved_price, bf[i].resolved_price);
        near(tf[i].opened_units, bf[i].opened_units);
        near(tf[i].closed_units, bf[i].closed_units);
    }
}

// Row 1b-i: tick-formed bar triggers a bar-open risk check.
// Bar 0 (warmup): submits buy 100 "enter". Bar 1 (warmup): fills 100 @ 100,
// submits buy 1 "probe". Bar 2 (ticks): tick 1 opens at 88 (-1200 >= 1000
// limit), tick 2 recovers to 99 (-100 < 1000 so close alone would never fire).
void row_1b_tick_formed_risk() {
    const std::vector<Bar> formed = {
        flat_bar(T, 100.0, 1.0),
        flat_bar(T + kHour, 100.0, 1.0),
        {88.0, 99.0, 88.0, 99.0, 2.0, T + 2 * kHour},
    };
    auto rule = [](TicksHost& h, int index) {
        if (index == 0) (void)put(h, tx(100.0, "enter"));
        if (index == 1) (void)put(h, tx(1.0, "probe"));
    };
    struct Variant {
        const char* key;
        bool intraday;
        NativeRiskAction action;
        no::RiskLimitKind expected_kind;
        double expected_pos;
    };
    const Variant variants[] = {
        {"1164-r-intraday", true, NativeRiskAction::FlattenAndBlock,
         no::RiskLimitKind::MaxIntradayLoss, 0.0},
        // expectation corrected: 101 -> 100, because the open is tested before its orders trade
        // (docs/pages/native-engine.md, "Risk limits"), so the block refuses the probe.
        {"1164-r-drawdown", false, NativeRiskAction::BlockOpenings,
         no::RiskLimitKind::MaxDrawdown, 100.0},
    };
    for (const auto& v : variants) {
        auto s = base_spec(v.key, "60", 100000.0, NativeCloseExecution::NextEligiblePoint);
        NativeRiskLimits limits;
        if (v.intraday) limits.max_intraday_loss = loss_limit(1000.0);
        else limits.max_drawdown = loss_limit(1000.0);
        limits.day_basis = NativeRiskDay::CalendarDayInTimezone;
        limits.action = v.action;
        s.risk = limits;

        TicksHost batch;
        batch.rule = rule;
        REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
        batch.run(formed.data(), static_cast<int>(formed.size()));
        completed(batch);

        TicksHost ticks;
        ticks.rule = rule;
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(formed.data(), 2, "60", "60"));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kHour + 1000, 1, 88.0, 1.0}));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kHour + 2000, 2, 99.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 3 * kHour));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        const auto fired = events<no::NativeRiskEvent>(ticks);
        REQUIRE(fired.size() == 1);
        CHECK(fired[0].kind == v.expected_kind);
        CHECK(fired[0].cursor.point.interval_index == 2);
        // expectation corrected: a filled probe -> 1 refused, for the same reason.
        const auto rejects = events<no::MatchRejectedEvent>(ticks);
        REQUIRE(rejects.size() == 1);
        CHECK(rejects[0].reason == no::MatchRejectReason::RiskLimit);
        CHECK(rejects[0].request().label == "probe");
        const auto fills = events<no::ExecutionAppliedEvent>(ticks);
        REQUIRE(fills.size() == (v.intraday ? 2u : 1u));
        near(ticks.physical_position().signed_units, v.expected_pos);
        if (v.intraday) {
            // expectation corrected: 101 units at the next print's 99 -> 100 at the 88 that broke the limit,
            // because the close trades at once: 100000 - 100 * (100 - 88) = 98800 in both runs.
            near(fills.back().closed_units, 100.0);
            near(fills.back().resolved_price, 88.0);
            near(ticks.balance(), 98800.0);
        }
        compare_runs(batch, ticks);
    }
}

// The live part stops at the level that the warmup has raised. A drawdown counts "from its
// running peak by at least the limit (percent: of that peak)" (docs/pages/native-engine.md,
// "Risk limits"). 100 units at 100 have gained 1000 at 110, so the peak is 101000.
// The first print, 99, leaves 99900: 1100 below the peak, and only 100 below the capital,
// which would stop nothing. The limit is a sum, 1000, or 1 % of the peak, 1010.
// A short is the mirror, with 90 and 101.
void warmup_raises_the_level_of_a_limit() {
    struct Variant {
        NativeLossLimit most;
        double limit;
    };
    const Variant variants[] = {{loss_limit(1000.0), 1000.0}, {loss_limit(1.0, true), 1010.0}};
    for (const auto& v : variants) {
        for (const double side : {1.0, -1.0}) {
            const double best = 100.0 + 10.0 * side, stop = 100.0 - side;
            const std::vector<Bar> formed = {
                flat_bar(T, 100.0),
                flat_bar(T + kHour, 100.0),
                flat_bar(T + 2 * kHour, best),
                {stop, std::max(stop, best), std::min(stop, best), best, 2.0, T + 3 * kHour},
            };
            auto rule = [side](TicksHost& h, int index) {
                if (index == 0) (void)put(h, tx(100.0 * side, "enter"));
            };
            auto s = base_spec("raised-peak", "60", 100000.0, NativeCloseExecution::NextEligiblePoint);
            NativeRiskLimits limits;
            limits.max_drawdown = v.most;
            limits.action = NativeRiskAction::FlattenAndBlock;
            s.risk = limits;

            TicksHost batch;
            batch.rule = rule;
            REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
            batch.run(formed.data(), static_cast<int>(formed.size()));
            completed(batch);

            TicksHost ticks;
            ticks.rule = rule;
            REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
            REQUIRE(ticks.stream_begin(formed.data(), 3, "60", "60"));
            REQUIRE(events<no::NativeRiskEvent>(ticks).empty());
            REQUIRE(ticks.stream_push_tick(TradeTick{T + 3 * kHour + 1000, 1, stop, 1.0}));
            REQUIRE(ticks.stream_push_tick(TradeTick{T + 3 * kHour + 2000, 2, best, 1.0}));
            REQUIRE(ticks.stream_advance_time(T + 4 * kHour));
            REQUIRE(ticks.stream_end(false));
            completed(ticks);

            const auto fired = events<no::NativeRiskEvent>(ticks);
            REQUIRE(fired.size() == 1);
            CHECK(fired[0].kind == no::RiskLimitKind::MaxDrawdown);
            near(fired[0].limit, v.limit);
            near(fired[0].observed, 1100.0);
            const auto fills = events<no::ExecutionAppliedEvent>(ticks);
            REQUIRE(fills.size() == 2);
            CHECK(fills[1].definition->origin == no::RequestOrigin::KernelRisk);
            near(fills[1].closed_units, 100.0);
            near(fills[1].resolved_price, stop);
            near(ticks.balance(), 99900.0);
            compare_runs(batch, ticks);
        }
    }
}

// Row 1b-ii: quiet carried slot triggers a bar-open risk check across a day
// rollover (max_consecutive_loss_days = 1 blocks a pending Day-2 opening).
void row_1b_quiet_carried_risk() {
    auto s = base_spec("1164-q-risk", "60", 100000.0, NativeCloseExecution::NextEligiblePoint);
    NativeRiskLimits limits;
    limits.max_consecutive_loss_days = 1;
    limits.day_basis = NativeRiskDay::CalendarDayInTimezone;
    limits.action = NativeRiskAction::BlockOpenings;
    s.risk = limits;

    const std::int64_t day1_21 = T + 21 * kHour;
    const std::vector<Bar> formed = {
        flat_bar(day1_21, 100.0, 1.0),
        flat_bar(day1_21 + kHour, 100.0, 1.0),
        flat_bar(day1_21 + 2 * kHour, 90.0, 1.0),
        flat_bar(day1_21 + 3 * kHour, 90.0, 0.0),  // Day 2 00:00 UTC
    };
    auto rule = [](TicksHost& h, int index) {
        if (index == 0) (void)put(h, tx(10.0, "enter"));
        if (index == 1) (void)put(h, flat("exit"));
        if (index == 2) (void)put(h, tx(5.0, "day2_probe"));
    };

    TicksHost batch;
    batch.rule = rule;
    REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
    batch.run(formed.data(), static_cast<int>(formed.size()));
    completed(batch);

    TicksHost ticks;
    ticks.rule = rule;
    REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(ticks.stream_begin(formed.data(), 3, "60", "60"));
    REQUIRE(ticks.stream_advance_time(day1_21 + 4 * kHour));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

    // Source: this row as version 1.16.0 has it. expectation corrected: the
    // check waited for a print -> it comes in the new day's quiet first hour,
    // because the clock makes the bars.
    const auto fired = events<no::NativeRiskEvent>(ticks);
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].kind == no::RiskLimitKind::MaxConsecutiveLossDays);
    CHECK(fired[0].cursor.point.interval_index == 3);
    const auto rejects = events<no::MatchRejectedEvent>(ticks);
    REQUIRE(rejects.size() == 1);
    CHECK(rejects[0].reason == no::MatchRejectReason::RiskLimit);
    CHECK(rejects[0].request().label == "day2_probe");
    near(ticks.physical_position().signed_units, 0.0);
    compare_runs(batch, ticks);
}

// Row 3: control row — a ticks-mode run with no margin or risk event keeps
// its orders and fills unchanged, with and without non-breaching limits.
void row_3_control_unchanged() {
    const std::vector<Bar> formed = {
        flat_bar(T, 100.0, 1.0),
        {100.0, 102.0, 100.0, 101.0, 3.0, T + kMinute},
        flat_bar(T + 2 * kMinute, 101.0, 0.0),  // quiet carried slot
        flat_bar(T + 3 * kMinute, 103.0, 1.0),
        flat_bar(T + 4 * kMinute, 104.0, 1.0),
    };
    auto rule = [](TicksHost& h, int index) {
        if (index == 0) (void)put(h, tx(5.0, "enter"));
        if (index == 1) (void)put(h, reduce(2.0, "trim"));
        if (index == 3) (void)put(h, flat("close"));
    };
    for (const bool with_nonbreaching_guards : {false, true}) {
        auto s = base_spec(with_nonbreaching_guards ? "1164-ctrl-guards" : "1164-ctrl-plain",
                           "1", 10000.0, NativeCloseExecution::NextEligiblePoint);
        if (with_nonbreaching_guards) {
            s.margin = margin_model(0.2, 0.1);
            NativeRiskLimits limits;
            limits.max_drawdown = loss_limit(50000.0);
            limits.max_intraday_loss = loss_limit(50000.0);
            s.risk = limits;
        }

        TicksHost batch;
        batch.rule = rule;
        REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
        batch.run(formed.data(), static_cast<int>(formed.size()));
        completed(batch);

        TicksHost ticks;
        ticks.rule = rule;
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(&formed[0], 1, "1", "1"));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 1000, 1, 100.0, 1.0}));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 2000, 2, 102.0, 1.0}));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 3000, 3, 101.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + 3 * kMinute + 1000, 4, 103.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 4 * kMinute));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + 4 * kMinute + 1000, 5, 104.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 5 * kMinute));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        CHECK(ticks.margin_calls.empty());
        CHECK(events<no::NativeRiskEvent>(ticks).empty());
        near(ticks.physical_position().signed_units, 0.0);
        // 10000 + 2 * (101 - 100) + 3 * (104 - 100). Source: this row as version
        // 1.16.0 has it. expectation corrected: 10018 -> 10014, because the trim
        // trades in the quiet minute 2 at 101 and not at minute 3's print, 103.
        near(ticks.balance(), 10014.0);
        compare_runs(batch, ticks);
    }
}

// Row 4: documented ticks-mode refusals (higher-timeframe subscriptions,
// account FX curves) stay refusals. A time without trades is no tick.
// Expectation corrected: the time was refused -> it is taken, because it makes no
// bar and converts nothing (docs/pages/native-engine.md, "Stream limitations").
void row_4_ticks_refusals_preserved() {
    const Bar warmup = flat_bar(T, 100.0, 1.0);
    {
        auto s = base_spec("1164-refuse-htf");
        NativeTimeframeSubscription sub;
        sub.tf = "5";
        s.subscriptions.push_back(sub);
        TicksHost h;
        REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(h.stream_begin(&warmup, 1, "1", "1"));
        CHECK(!h.stream_push_tick(TradeTick{T + kMinute + 1000, 1, 100.0, 1.0}));
        CHECK(h.last_error().find("confirmed-bar") != std::string::npos);
        CHECK(h.stream_advance_time(T + 2 * kMinute));
        CHECK(h.last_error().empty());
    }
    {
        auto s = base_spec("1164-refuse-fx");
        TicksHost h;
        REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
        NativeFxCurve curve;
        curve.effective_from_ms = {T, T + kMinute};
        curve.account_per_quote = {1.0, 1.1};
        REQUIRE(h.configure_native_fx_curve(curve).status == NativeSetupStatus::Applied);
        REQUIRE(h.stream_begin(&warmup, 1, "1", "1"));
        CHECK(!h.stream_push_tick(TradeTick{T + kMinute + 1000, 1, 100.0, 1.0}));
        CHECK(h.last_error().find("confirmed-bar") != std::string::npos);
        CHECK(h.stream_advance_time(T + 2 * kMinute));
        CHECK(h.last_error().empty());
    }
}

// Row 5 (review finding F1): the first input of a day can find the "D" bar of
// the day before still open. Here the feed says that it sends closing prints
// (NativeRunSpec::closing_prints), so day 1 waits behind its last slot for one,
// and none comes. That input must seal it first: the new day's bar-open checks
// then run once, after the previous day's calculation.
//
// Session 09:30-16:00 UTC, script "D" over input "1", capital 1000, drawdown
// limit 150 (BlockOpenings). Day 1 (a Monday) is the warmup's only bar, the
// session's last slot 15:59, flat at 100: nothing seals it at 16:00. Its
// calculation (bar 0) buys, filled at its close 100. The batch includes
// served flat bars through day 2; the ticks run advances to day 3's open.
//   Leg (a), day 2 opens with a print (deliver_tick): long 20, initial =
//   maintenance = 0.5. The print at 09:30:00 is 90: equity 800 < required
//   0.5 * 20 * 90 = 900, so the bar-open margin check sizes four restores
//   (8.88888888 units), and the loss of 200 is over the limit, so the same
//   look records MaxDrawdown. Both sales trade at 90.
//   Leg (b), day 2 opens quiet: long 40, initial 0.25, maintenance 0.5. The
//   entry needs 0.5 * 40 * 100 = 2000 of the 1000 there are, so both runs sell
//   1000 / 50 = 20 units at day 1's close. All 390 slots of day 2 are carried
//   at 100 and find nothing short. No loss, no risk event.
// Fails on b854fa621800e2259d095cc9702c789d01a6cf6a because day 2's first
// input runs the bar-open checks before day 1 is sealed (no position yet); the
// slot's contribution then seals day 1, whose calculation clears the partial
// bar, and the 09:31 slot opens day 2 again: three bar-open calls against two,
// and the margin call at 09:31 (in leg (a) at mark 95, with no risk event).
// Both drivers are right on their own feed, so this row pins the difference.
void row_5_session_daily_stale_seal() {
    struct DailyHost final : Host {
        struct OpenCall {
            std::int64_t bar_index;
            std::int64_t time_ms;
        };
        double entry_units = 0.0;
        int bars = 0;
        std::vector<OpenCall> open_calls;
        void on_native_bar_open(const Bar&, const NativeDecisionContext& context) override {
            open_calls.push_back(OpenCall{
                static_cast<std::int64_t>(context.coordinate.interval_index),
                static_cast<std::int64_t>(context.coordinate.effective_time_ms)});
        }
        void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
            Host::on_native_bar(bar, context);
            if (bars++ == 0) (void)put(*this, tx(entry_units, "entry"));
        }
    };
    struct Leg {
        const char* name;
        const char* key;
        bool opens_with_print;
        NativeMarginModel margin;
        double entry_units;
        double open_mark;
        double liquidated_units;
        std::size_t risk_events;
    };
    // derived from rule 18c: every size is cut down to whole units (1e-8 without a declared step), never rounded up.
    const Leg legs[] = {
        // expectation corrected: 2.22222222 -> 8.88888888, because the run
        // asks for four times the shortage: 8.888888888 cut to steps.
        {"a-print-open", "1164-f1-print-open", true, {0.5, 0.5, 0.5, 0.5, 4.0}, 20.0, 90.0, 8.88888888, 1},
        {"b-quiet-open", "1164-f1-quiet-open", false, margin_model(0.25, 0.5), 40.0, 100.0, 20.0, 0},
    };
    // 2024-03-04 00:00:00 UTC is a Monday: the three days are Monday to Wednesday.
    const std::int64_t monday = 1709510400000LL;
    const std::int64_t session_open = 9 * kHour + 30 * kMinute;
    const int session_slots = 390;  // 09:30 .. 15:59
    const std::int64_t day1_last = monday + session_open + (session_slots - 1) * kMinute;
    const std::int64_t day2 = monday + 24 * kHour + session_open;
    const std::int64_t day3 = day2 + 24 * kHour;

    for (const Leg& leg : legs) {
        const int failures_before = failures;
        auto s = base_spec(leg.key);
        s.script_tf = "D";
        s.session = "0930-1600";
        s.closing_prints = true;
        s.margin = leg.margin;
        NativeRiskLimits limits;
        limits.max_drawdown = loss_limit(150.0);
        limits.day_basis = NativeRiskDay::CalendarDayInTimezone;
        limits.action = NativeRiskAction::BlockOpenings;
        s.risk = limits;

        const double carried = leg.opens_with_print ? 95.0 : 100.0;
        std::vector<Bar> formed;
        formed.push_back(flat_bar(day1_last, 100.0, 1.0));
        if (leg.opens_with_print) {
            formed.push_back(Bar{90.0, 95.0, 90.0, 95.0, 2.0, day2});
        } else {
            formed.push_back(flat_bar(day2, carried, 0.0));
        }
        for (int slot = 1; slot < session_slots; ++slot) {
            formed.push_back(flat_bar(day2 + slot * kMinute, carried, 0.0));
        }

        DailyHost batch;
        batch.entry_units = leg.entry_units;
        REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
        batch.run(formed.data(), static_cast<int>(formed.size()));
        completed(batch);

        DailyHost ticks;
        ticks.entry_units = leg.entry_units;
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(formed.data(), 1, "1", "D"));
        if (leg.opens_with_print) {
            // The opening print is stamped on the slot's own label, the time
            // the batch gives the day's open.
            REQUIRE(ticks.stream_push_tick(TradeTick{day2, 1, 90.0, 1.0}));
            REQUIRE(ticks.stream_push_tick(TradeTick{day2 + 30000, 2, 95.0, 1.0}));
        }
        REQUIRE(ticks.stream_advance_time(day3));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        // The batch against the hand-derived values above.
        CHECK(batch.bars == 2);
        CHECK(batch.open_calls.size() == 2);
        if (batch.open_calls.size() == 2) {
            CHECK(batch.open_calls[0].bar_index == 0);
            CHECK(batch.open_calls[0].time_ms == day1_last);
            CHECK(batch.open_calls[1].bar_index == 1);
            CHECK(batch.open_calls[1].time_ms == day2);
        }
        // expectation corrected: leg (b) day 2's open -> day 1's close, because the entry leaves its
        // shortage there and "a margin call trades at once" (docs/pages/native-engine.md).
        const int call_bar = leg.opens_with_print ? 1 : 0;
        const auto batch_margin = events<no::MarginCallEvent>(batch);
        CHECK(batch_margin.size() == 1);
        if (batch_margin.size() == 1) {
            CHECK(batch_margin[0].cursor.point.interval_index == call_bar);
            if (leg.opens_with_print) CHECK(batch_margin[0].cursor.point.effective_time_ms == day2);
            near(batch_margin[0].fill_price, leg.open_mark);
            near(batch_margin[0].units, leg.liquidated_units);
        }
        const auto batch_risk = events<no::NativeRiskEvent>(batch);
        CHECK(batch_risk.size() == leg.risk_events);
        if (batch_risk.size() == 1 && batch_margin.size() == 1) {
            CHECK(batch_risk[0].ordinal < batch_margin[0].applied.ordinal);
            CHECK(batch_risk[0].kind == no::RiskLimitKind::MaxDrawdown);
            CHECK(batch_risk[0].cursor.point.interval_index == 1);
            CHECK(batch_risk[0].cursor.point.path_phase == NativePathPhase::Open);
            CHECK(batch_risk[0].cursor.point.effective_time_ms == day2);
            near(batch_risk[0].limit, 150.0);
            near(batch_risk[0].observed, 200.0);
        }
        near(batch.physical_position().signed_units, leg.entry_units - leg.liquidated_units);

        // Source: this row as version 1.16.0 has it: the ticks run has the batch's
        // bars, openings and calls. expectation corrected for leg (b): one bar, one
        // opening and no call -> two, two and one, because the clock makes the bars.
        CHECK(ticks.bars == batch.bars);
        CHECK(ticks.open_calls.size() == 2);
        for (std::size_t i = 0; i < ticks.open_calls.size(); ++i) {
            CHECK(ticks.open_calls[i].bar_index == static_cast<std::int64_t>(i));
            CHECK(ticks.open_calls[i].time_ms == (i == 0 ? day1_last : day2));
        }
        // Leg (b)'s call is at day 1's close here too, like in the batch.
        const auto ticks_margin = events<no::MarginCallEvent>(ticks);
        CHECK(ticks_margin.size() == 1);
        for (std::size_t i = 0; i < ticks_margin.size(); ++i) {
            CHECK(ticks_margin[i].cursor.point.interval_index == call_bar);
            // expectation corrected: leg (a) day2 + 30s @ 95 -> day2 @ 90, for the same reason.
            if (leg.opens_with_print) CHECK(ticks_margin[i].cursor.point.effective_time_ms == day2);
            near(ticks_margin[i].fill_price, leg.open_mark);
            near(ticks_margin[i].units, leg.liquidated_units);
        }
        const auto ticks_risk = events<no::NativeRiskEvent>(ticks);
        CHECK(ticks_risk.size() == batch_risk.size());
        for (std::size_t i = 0; i < batch_risk.size() && i < ticks_risk.size(); ++i) {
            CHECK(ticks_risk[i].kind == batch_risk[i].kind);
            CHECK(ticks_risk[i].cursor.point.interval_index
                  == batch_risk[i].cursor.point.interval_index);
            CHECK(ticks_risk[i].cursor.point.effective_time_ms
                  == batch_risk[i].cursor.point.effective_time_ms);
            near(ticks_risk[i].limit, batch_risk[i].limit);
            near(ticks_risk[i].observed, batch_risk[i].observed);
        }
        near(ticks.physical_position().signed_units, batch.physical_position().signed_units);
        std::printf("5-session-daily-stale-seal leg %s: %d failures\n", leg.name,
                    failures - failures_before);
    }
}

}  // namespace

int main() {
    test("1a-tick-formed-margin", row_1a_tick_formed_margin);
    test("1a-quiet-carried-margin", row_1a_quiet_carried_margin);
    test("1b-tick-formed-risk", row_1b_tick_formed_risk);
    test("1b-raised-level", warmup_raises_the_level_of_a_limit);
    test("1b-quiet-carried-risk", row_1b_quiet_carried_risk);
    test("3-control-unchanged", row_3_control_unchanged);
    test("4-ticks-refusals-preserved", row_4_ticks_refusals_preserved);
    test("5-session-daily-stale-seal", row_5_session_daily_stale_seal);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
