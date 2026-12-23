// In observed-ticks mode only a real bar gets bar-open margin and risk checks.
//
// Rows covered (source-free; runs in kernel-only and full profiles):
//   1a-i.  tick-formed bar triggering a bar-open margin check, compared
//          record by record with a backtest of the same bars;
//   1a-ii. no bar-open margin check during an empty minute;
//   1b-i.  tick-formed bar triggering a bar-open risk check (max_intraday_loss
//          FlattenAndBlock and max_drawdown BlockOpenings), compared record by
//          record with a backtest of the same bars;
//   1b-ii. no day rollover check until the first print of the new day;
//   3.     control row: a ticks-mode run with no margin or risk event keeps
//          its orders and fills unchanged;
//   4.     named refusals in ticks mode (higher-timeframe subscriptions,
//          account FX curves) remain refused;
//   5.     session-calendar "D" script over one-minute ticks (review finding
//          F1): a previous day that its own last slot never sealed is sealed
//          before the next day's bar-open checks, which require a print.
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
    void on_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }
};

void compare_runs(const TicksHost& batch, const TicksHost& ticks, double reply_move = 0.0) {
    CHECK(batch.bars == ticks.bars);
    CHECK(batch.bar_open_calls == ticks.bar_open_calls);
    near(ticks.physical_position().signed_units, batch.physical_position().signed_units);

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
    double balance_change = 0;
    for (std::size_t i = 0; i < batch_fills.size(); ++i) {
        CHECK(ticks_fills[i].request().label == batch_fills[i].request().label);
        CHECK(ticks_fills[i].request().comment == batch_fills[i].request().comment);
        CHECK(ticks_fills[i].definition->origin == batch_fills[i].definition->origin);
        CHECK(ticks_fills[i].interval_index() == batch_fills[i].interval_index());
        // expectation corrected: 88 both -> 88 and 99, because rule 22 (7) takes the next print without a calculation (src/order_run.cpp:141).
        const double move = batch_fills[i].definition->origin == no::RequestOrigin::KernelRisk
            ? reply_move : 0.0;
        near(ticks_fills[i].resolved_price, batch_fills[i].resolved_price + move);
        balance_change += move * batch_fills[i].closed_units;
        near(ticks_fills[i].opened_units, batch_fills[i].opened_units);
        near(ticks_fills[i].closed_units, batch_fills[i].closed_units);
    }

    // expectation corrected: 98800 both -> 98800 and 99911, because rule 22 (7) moves the whole balance to the next print (src/order_run.cpp:141).
    near(ticks.balance(), batch.balance() + balance_change);
    const auto batch_rejects = events<no::MatchRejectedEvent>(batch);
    const auto ticks_rejects = events<no::MatchRejectedEvent>(ticks);
    REQUIRE(ticks_rejects.size() == batch_rejects.size());
    for (std::size_t i = 0; i < batch_rejects.size(); ++i) {
        CHECK(ticks_rejects[i].request().label == batch_rejects[i].request().label);
        CHECK(ticks_rejects[i].reason == batch_rejects[i].reason);
        CHECK(ticks_rejects[i].cursor.point.interval_index
              == batch_rejects[i].cursor.point.interval_index);
    }

    const auto batch_margin = events<no::MarginCallReceipt>(batch);
    const auto ticks_margin = events<no::MarginCallReceipt>(ticks);
    REQUIRE(ticks_margin.size() == batch_margin.size());
    for (std::size_t i = 0; i < batch_margin.size(); ++i) {
        CHECK(ticks_margin[i].cursor.point.interval_index
              == batch_margin[i].cursor.point.interval_index);
        near(ticks_margin[i].call.fill_price, batch_margin[i].call.fill_price);
        near(ticks_margin[i].call.units, batch_margin[i].call.units);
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
        // expectation corrected: both lots at 88 -> both at 99 live, because rule 22 (7) closes all held units together (src/source/order_link.cpp:633).
        near(actual.exit_price, expected.exit_price + reply_move);
        // expectation corrected: -1200 and 0 -> -100 and 11 live, because rule 22 (7) takes the next print for both lots (src/order_run.cpp:141).
        near(actual.pnl, expected.pnl + expected.qty * reply_move);
    }
}

// Same entry and opening decision; only the live call waits for another print.
void compare_shared(const TicksHost& batch, const TicksHost& ticks, const TradeTick& next) {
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
    near(ticks_fills[1].resolved_price, next.price);
    CHECK(ticks_fills[1].effective_time_ms() == next.timestamp);
    const auto batch_margin = events<no::MarginCallReceipt>(batch);
    const auto ticks_margin = events<no::MarginCallReceipt>(ticks);
    REQUIRE(ticks_margin.size() == batch_margin.size());
    for (std::size_t i = 0; i < batch_margin.size(); ++i) {
        CHECK(ticks_margin[i].cursor.point.interval_index
              == batch_margin[i].cursor.point.interval_index);
        near(ticks_margin[i].call.equity, batch_margin[i].call.equity);
        near(ticks_margin[i].call.required, batch_margin[i].call.required);
        near(ticks_margin[i].call.fill_price, next.price);
        CHECK(ticks_margin[i].cursor.point.effective_time_ms == next.timestamp);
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
    // Rule 21b cuts the restore to steps before multiplying.
    const double restore = 2.22222222;  // (900 - 800) / (90 * 0.5)
    const Variant variants[] = {
        // expectation corrected: 2.22222222 -> 8.88888888, because rules :220
        // specifies four times the restore and rules :223 rejects the smaller cut.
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

        // expectation corrected: 0 -> 1 call, because a single restore
        // must cover the shortage. The first step covering 100/45 is
        // 2.22222223; the remaining 17.77777777 units fit at 90.
        const double covering = restore + 1e-8;
        TicksHost single;
        single.rule = rule;
        REQUIRE(single.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(single.stream_begin(&formed[0], 1, "1", "1"));
        REQUIRE(single.stream_push_tick(TradeTick{T + kMinute + 1000, 1, 90.0, 1.0}));
        CHECK(single.margin_calls.empty());
        near(single.physical_position().signed_units, 20.0);
        REQUIRE(single.stream_push_tick(TradeTick{T + kMinute + 2000, 2, 90.0, 1.0}));
        REQUIRE(single.margin_calls.size() == 1);
        near(single.margin_calls.front().units, covering);
        near(single.margin_calls.front().fill_price, 90.0);
        near(single.physical_position().signed_units, 20.0 - covering);
        REQUIRE(single.stream_end(false));
        completed(single);

        s.margin->shortfall_multiple = 4.0;
        TicksHost batch;
        batch.rule = rule;
        REQUIRE(batch.configure_native(s).status == NativeSetupStatus::Applied);
        batch.run(formed.data(), static_cast<int>(formed.size()));
        completed(batch);

        TicksHost ticks;
        ticks.rule = rule;
        REQUIRE(ticks.configure_native(s).status == NativeSetupStatus::Applied);
        REQUIRE(ticks.stream_begin(&formed[0], 1, "1", "1"));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + kMinute + 1000, 1, 90.0, 1.0}));
        CHECK(ticks.margin_calls.empty());
        const TradeTick recovery{T + kMinute + 2000, 2, 95.0, 1.0};
        REQUIRE(ticks.stream_push_tick(recovery));
        REQUIRE(ticks.stream_advance_time(T + 2 * kMinute));
        REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kMinute + 1000, 3, 95.0, 1.0}));
        REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
        REQUIRE(ticks.stream_end(false));
        completed(ticks);

        // The open's look finds the account short (800 < 900); the call trades in the open's
        // second round: 4 * (900 - 800) / (90 * 0.5), cut down to 1e-8 units, @ 90.
        REQUIRE(batch.margin_calls.size() == 1);
        near(batch.margin_calls[0].fill_price, 90.0);
        near(batch.margin_calls[0].units, 8.88888888);
        // expectation corrected: 90 -> 95, because rule 21f takes the same
        // 8.88888888 units at the next print, one second after the look.
        REQUIRE(ticks.margin_calls.size() == 1);
        near(ticks.margin_calls[0].fill_price, recovery.price);
        near(ticks.margin_calls[0].units, v.expected_units);
        compare_shared(batch, ticks, recovery);
    }
}

// Row 1a-ii: the warmup buy leaves a shortage. A clock advance alone
// cannot fill it. Keep the served flat bar as a separate batch control.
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
        void on_margin_call(const no::MarginCallEvent& event) override {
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
    // Source: derived: rules :224, one warmup, zero new bars or trades in the quiet minute.
    CHECK(ticks.bars == 1);
    CHECK(ticks.bar_open_calls == 1);
    CHECK(ticks.margin_calls.empty());
    near(ticks.physical_position().signed_units, 40.0);
    REQUIRE(ticks.stream_push_tick(TradeTick{T + 2 * kMinute, 1, 100.0, 1.0}));
    REQUIRE(ticks.stream_advance_time(T + 3 * kMinute));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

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
// limit), tick 2 recovers to 99 and takes the waiting sale of 101.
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
        // expectation corrected: 100 -> 101, because rule 22 (7) finishes the opening round before the look (src/source/order_link.cpp:612).
        {"1164-r-drawdown", false, NativeRiskAction::BlockOpenings,
         no::RiskLimitKind::MaxDrawdown, 101.0},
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
        const auto rejects = events<no::MatchRejectedEvent>(ticks);
        // expectation corrected: 1 -> 0, because rule 22 (7) lets the waiting order trade before the block (src/source/order_link.cpp:347).
        CHECK(rejects.empty());
        const auto fills = events<no::ExecutionAppliedEvent>(ticks);
        REQUIRE(fills.size() == (v.intraday ? 3u : 2u));
        // expectation corrected: rejected -> one bought at 88, because rule 22 (7) counts the fill before checking the balance (src/source/order_link.cpp:608).
        CHECK(fills[1].opened_units == 1.0 && fills[1].resolved_price == 88.0);
        // expectation corrected: rejected probe -> filled probe, because rule 22 (7) leaves the opening round intact (src/source/order_link.cpp:596).
        CHECK(fills[1].request().label == "probe");
        near(ticks.physical_position().signed_units, v.expected_pos);
        if (v.intraday) {
            near(fills.back().closed_units, 101.0);
            near(fills.back().resolved_price, 99.0);
            near(batch.balance(), 98800.0);
            near(ticks.balance(), 99911.0);
        }
        compare_runs(batch, ticks, v.intraday ? 99.0 - 88.0 : 0.0);
    }
}

// Row 1b-ii: a quiet rollover cannot evaluate the new day's opening risk.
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
    // Source: derived: rules :224, day two's empty first hour adds neither a bar nor a decision.
    CHECK(ticks.bars == 3);
    CHECK(ticks.bar_open_calls == 3);
    CHECK(events<no::NativeRiskEvent>(ticks).empty());
    CHECK(events<no::MatchRejectedEvent>(ticks).empty());
    REQUIRE(ticks.stream_push_tick(TradeTick{day1_21 + 4 * kHour, 1, 90.0, 1.0}));
    REQUIRE(ticks.stream_advance_time(day1_21 + 5 * kHour));
    REQUIRE(ticks.stream_end(false));
    completed(ticks);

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
        // Source: derived: rules :224, no bar between minutes 1 and 3.
        flat_bar(T + 3 * kMinute, 103.0, 1.0),
        flat_bar(T + 4 * kMinute, 104.0, 1.0),
    };
    auto rule = [](TicksHost& h, int index) {
        if (index == 0) (void)put(h, tx(5.0, "enter"));
        if (index == 1) (void)put(h, reduce(2.0, "trim"));
        // Source: derived: rules :224, minute 3 is now the third calculation, index 2.
        if (index == 2) (void)put(h, flat("close"));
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
        // Source: derived: rules :224, 10000 + 2 * (103 - 100) + 3 * (104 - 100).
        near(ticks.balance(), 10018.0);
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

// Row 5 (review finding F1): a session calendar ends every daily bar's last
// slot before the bar's nominal end, so no "D" bar over one-minute input is
// sealed by its own last slot; the first input of the next day finds it still
// open. That input must seal it first: the new day's bar-open checks then run
// once, after the previous day's calculation.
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
//   look records MaxDrawdown. The batch sale trades at 90, the live one at 95.
//   Leg (b) supplies no day 2 ticks. Only the batch has a second day:
//   the served flat bars at 100 give its open a margin check.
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
        // expectation corrected: 2.22222222 -> 8.88888888, because rules :220
        // multiplies the cut by four before the FIFO price test (rules :223).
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
        const auto batch_margin = events<no::MarginCallReceipt>(batch);
        CHECK(batch_margin.size() == 1);
        if (batch_margin.size() == 1) {
            CHECK(batch_margin[0].cursor.point.interval_index == 1);
            CHECK(batch_margin[0].cursor.point.effective_time_ms == day2);
            near(batch_margin[0].call.fill_price, leg.open_mark);
            near(batch_margin[0].call.units, leg.liquidated_units);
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

        // Source: derived: rules :224, no day 2 print in leg (b): only day 1 opens
        // and closes. All 390 absent minutes add zero checks and zero trades.
        const std::size_t opens = leg.opens_with_print ? 2 : 1;
        CHECK(ticks.bars == (leg.opens_with_print ? 2 : 1));
        CHECK(ticks.open_calls.size() == opens);
        for (std::size_t i = 0; i < opens && i < ticks.open_calls.size(); ++i) {
            CHECK(ticks.open_calls[i].bar_index == static_cast<std::int64_t>(i));
            CHECK(ticks.open_calls[i].time_ms == (i == 0 ? day1_last : day2));
        }
        const auto ticks_margin = events<no::MarginCallReceipt>(ticks);
        // Source: derived: rules :224, no second open means no second-day liquidation.
        CHECK(ticks_margin.size() == (leg.opens_with_print ? 1u : 0u));
        for (std::size_t i = 0; i < ticks_margin.size(); ++i) {
            CHECK(ticks_margin[i].cursor.point.interval_index == 1);
            // expectation corrected: day2 @ 90 -> day2 + 30s @ 95,
            // because the opening look sizes the call and rule 21f delays its fill.
            CHECK(ticks_margin[i].cursor.point.effective_time_ms == day2 + 30000);
            near(ticks_margin[i].call.fill_price, 95.0);
            near(ticks_margin[i].call.units, leg.liquidated_units);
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
        // Source: derived: rules :224, the unprinted day leaves the full entry in place.
        near(ticks.physical_position().signed_units,
             leg.opens_with_print ? leg.entry_units - leg.liquidated_units : leg.entry_units);
        std::printf("5-session-daily-stale-seal leg %s: %d failures\n", leg.name,
                    failures - failures_before);
    }
}

}  // namespace

int main() {
    test("1a-tick-formed-margin", row_1a_tick_formed_margin);
    test("1a-quiet-carried-margin", row_1a_quiet_carried_margin);
    test("1b-tick-formed-risk", row_1b_tick_formed_risk);
    test("1b-quiet-carried-risk", row_1b_quiet_carried_risk);
    test("3-control-unchanged", row_3_control_unchanged);
    test("4-ticks-refusals-preserved", row_4_ticks_refusals_preserved);
    test("5-session-daily-stale-seal", row_5_session_daily_stale_seal);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
