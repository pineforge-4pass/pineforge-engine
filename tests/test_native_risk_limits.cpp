/*
 * test_native_risk_limits.cpp — R5 lane L9: the generic native risk limits.
 *
 * Everything here is opt-in through NativeRunSpec::risk. The first scenario
 * pins that a spec WITHOUT the block books the same fills, the same report and
 * the same run-spec fold as the pre-L9 tree, so the adapter — which never sets
 * the field — is byte-identical by construction.
 *
 * Hand arithmetic throughout (point_value = 1, account fx = 1, no fee, no
 * slippage), so every equity below is exact in binary:
 *   equity(P)  = capital + realized + dir * (P - entry) * units
 *   drawdown   = running peak of equity - equity(P)
 *   intraday   = the day's opening equity - equity(P)
 * Limits are measured at every price the account looks at along the bar. The
 * open profit and loss counts there, with or without a close.
 */
#include "native_current_fixture.hpp"

#include <pineforge/pineforge.h>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

constexpr const char* kRiskLabel = "__kernel_risk__";

// ── Portable pins ───────────────────────────────────────────────────────
// A raw native_continuation_hash() constant is NOT pinnable: the consumer
// folds the run's resolved timezone identity, which since R5 lane E23 is the
// zone's CONTENT rather than the host's paths — the same value on every host,
// but a different one after a tzdata release that rewrites the zone's rules.
// The run specification and the finished report have separate digests.
// An unset risk block adds nothing to the specification.
// expectation corrected: 15437506464986222338 -> 7338385168451407203, because v19-B: this host keeps NativeEventRetention::Full to read its whole event record back, and the spec digest folds a retention that is not the default Window.
constexpr std::uint64_t kNeutralSpecDigest = 7338385168451407203ull;
// expectation corrected: 4693577342710743061 -> 13620273138707123361, because
// ten units rising from 100 to 104 give a run-up of 40 on a high of 100040.
constexpr std::uint64_t kNeutralReportDigest = 7024270302528241895ull;
constexpr std::size_t kNeutralEventCount = 39;

// ── Tape and spec ───────────────────────────────────────────────────────
// One price per bar (O=H=L=C), so a bar's open, its path and its close are the
// same number and every mark is unambiguous.
Bar flat_bar(std::int64_t timestamp, double price) {
    return {price, price, price, price, 1.0, timestamp};
}

constexpr std::int64_t kHour = 3600000LL;
constexpr std::int64_t kDay = 86400000LL;

std::vector<Bar> hourly(const std::vector<double>& prices, std::int64_t first = T) {
    std::vector<Bar> bars;
    bars.reserve(prices.size());
    for (std::size_t i = 0; i < prices.size(); ++i) {
        bars.push_back(flat_bar(first + static_cast<std::int64_t>(i) * kHour, prices[i]));
    }
    return bars;
}

NativeRunSpec risk_spec(const char* key, const char* tf = "60",
                        const char* session = "24x7") {
    NativeRunSpec s;
    // Reads its whole event record once the run has ended (V19-B).
    s.event_retention = NativeEventRetention::Full;
    s.identity = {key, 1};
    s.input_tf = tf;
    s.script_tf = tf;
    s.tickerid = "TEST:RISK";
    s.timezone = "UTC";
    s.session = session;
    s.initial_capital = 100000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    s.close_execution = NativeCloseExecution::AfterCalculation;
    return s;
}

NativeLossLimit loss(double value, bool percent = false) {
    NativeLossLimit limit;
    limit.value = value;
    limit.percent = percent;
    return limit;
}

// ── Host ────────────────────────────────────────────────────────────────
// One literal host: a rule per script-bar calculation, the risk ledger
// recorded at every bar, and every applied fill kept in order.
struct RiskHost final : Host {
    std::function<void(RiskHost&, int)> opening;
    std::function<void(RiskHost&, int)> rule;
    int bars = 0;
    std::vector<NativeRiskState> ledger;
    std::vector<std::string> applied_labels;

    void on_native_bar_open(const Bar&, const NativeDecisionContext& context) override {
        if (opening) opening(*this, context.coordinate.interval_index);
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        const int index = bars++;
        ledger.push_back(native_risk_state());
        if (rule) rule(*this, index);
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(event, context);
        applied_labels.push_back(event.request().label);
    }
};

void drive(RiskHost& host, const NativeRunSpec& s, const std::vector<Bar>& bars) {
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
}

std::vector<no::NativeRiskEvent> risk_events(const RiskHost& host) {
    return events<no::NativeRiskEvent>(host);
}

// The script-bar indices at which an opening was refused for `reason`.
std::vector<int> refused_bars(const RiskHost& host, no::MatchRejectReason reason) {
    std::vector<int> out;
    for (const auto& row : events<no::MatchRejectedEvent>(host)) {
        if (row.reason == reason) out.push_back(row.cursor.point.interval_index);
    }
    return out;
}

// expectation corrected: match -> submit, because a blocked opening gets no handle.
void check_call_refusals(const RiskHost& host, const std::vector<int>& expected) {
    std::vector<int> bars;
    for (const auto& row : events<no::RejectedEvent>(host)) {
        CHECK(row.reason == no::RequestRejectReason::PlacementAdmission);
        bars.push_back(row.decision_bar_index);
    }
    CHECK(bars == expected);
    CHECK(refused_bars(host, no::MatchRejectReason::RiskLimit).empty());
}

// The script-bar indices at which a request carrying `label` filled.
std::vector<int> filled_bars(const RiskHost& host, const char* label) {
    std::vector<int> out;
    for (const auto& row : events<no::ExecutionAppliedEvent>(host)) {
        if (row.request().label == label) out.push_back(row.cursor.point.interval_index);
    }
    return out;
}

// ── Report digest ───────────────────────────────────────────────────────
struct Fnv1a {
    std::uint64_t h = 1469598103934665603ULL;
    void bytes(const void* data, std::size_t n) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ULL; }
    }
    void u(std::uint64_t v) { bytes(&v, sizeof v); }
    void i(std::int64_t v) { bytes(&v, sizeof v); }
    void d(double v) { bytes(&v, sizeof v); }
};

struct Report {
    ReportC c{};
    explicit Report(const BacktestEngine& engine) { engine.fill_report(&c); }
    ~Report() { BacktestEngine::free_report(&c); }
    Report(const Report&) = delete;
    Report& operator=(const Report&) = delete;
};

std::uint64_t report_digest(const ReportC& report) {
    Fnv1a f;
    f.i(report.total_trades);
    f.i(report.trades_len);
    f.d(report.net_profit);
    for (int i = 0; i < report.trades_len; ++i) {
        const TradeC& t = report.trades[i];
        f.i(t.entry_time); f.i(t.exit_time);
        f.d(t.entry_price); f.d(t.exit_price);
        f.d(t.pnl); f.d(t.pnl_pct);
        f.i(t.is_long);
        f.d(t.max_runup); f.d(t.max_drawdown);
        f.d(t.qty); f.d(t.commission);
        f.i(t.entry_bar_index); f.i(t.exit_bar_index); f.i(t.open_at_end);
    }
    f.i(report.input_bars_processed);
    f.i(report.script_bars_processed);
    f.bytes(&report.metrics, sizeof report.metrics);
    f.i(report.broker_state_hash_len);
    for (std::int64_t i = 0; i < report.broker_state_hash_len; ++i)
        f.u(report.broker_state_hash[i]);
    return f.h;
}

// ------------------------------------------------------------------- 1
// A spec with no risk block books exactly what it booked before L9: the same
// fills, the same report, the same run-spec fold. A round trip plus a refused
// opening, so admission, matching and settlement all take part.
void round_trip_rule(RiskHost& host, int index) {
    switch (index) {
    case 0: (void)put(host, tx(10.0, "enter")); break;
    case 2: (void)put(host, tx(10.0, "add")); break;
    case 4: (void)put(host, flat("exit")); break;
    default: break;
    }
}

void neutral_without_risk() {
    auto s = risk_spec("l9-neutral");
    s.max_abs_units = 15.0;        // the existing cap refuses the add
    RiskHost host;
    host.rule = round_trip_rule;
    drive(host, s, hourly({100.0, 101.0, 102.0, 103.0, 104.0, 105.0}));

    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 2);
    CHECK(refused_bars(host, no::MatchRejectReason::MaxAbsUnits) == std::vector<int>{2});
    CHECK(host.trade_count() == 1);
    const auto count = host.native_events(0).size();
    if (count != kNeutralEventCount) {
        std::printf("  neutral event count %zu, pinned %zu\n", count, kNeutralEventCount);
    }
    CHECK(count == kNeutralEventCount);
    {
        Report report(host);
        const auto digest = report_digest(report.c);
        if (digest != kNeutralReportDigest) {
            const auto& equity = report.c.metrics.equity;
            std::printf("  neutral report digest %llu, pinned %llu, drawdown %.17g (%.17g%%), run-up %.17g (%.17g%%)\n",
                        static_cast<unsigned long long>(digest),
                        static_cast<unsigned long long>(kNeutralReportDigest),
                        equity.max_equity_drawdown, equity.max_equity_drawdown_pct,
                        equity.max_equity_runup, equity.max_equity_runup_pct);
        }
        CHECK(digest == kNeutralReportDigest);
    }
    // The portable half: the run-spec fold this run applies is pinned, stating
    // `risk` as absent keeps it exactly there, and declaring a block moves it.
    const auto digest = native_run_spec_digest(s);
    if (digest != kNeutralSpecDigest) {
        std::printf("  neutral spec digest %llu, pinned %llu\n",
                    static_cast<unsigned long long>(digest),
                    static_cast<unsigned long long>(kNeutralSpecDigest));
    }
    CHECK(digest == kNeutralSpecDigest);
    auto stated = s;
    stated.risk.reset();
    CHECK(native_run_spec_digest(stated) == kNeutralSpecDigest);
    // Presence is the opt-in: a block with no limit in it at all still moves
    // the fold, and each field moves it further.
    auto declared = s;
    declared.risk = NativeRiskLimits{};
    CHECK(native_run_spec_digest(declared) != kNeutralSpecDigest);
    auto with_drawdown = declared;
    with_drawdown.risk->max_drawdown = loss(1000.0);
    CHECK(native_run_spec_digest(with_drawdown) != native_run_spec_digest(declared));
    auto percent_form = with_drawdown;
    percent_form.risk->max_drawdown = loss(1000.0, true);
    CHECK(native_run_spec_digest(percent_form) != native_run_spec_digest(with_drawdown));
    auto by_day = declared;
    by_day.risk->day_basis = NativeRiskDay::CalendarDayInTimezone;
    CHECK(native_run_spec_digest(by_day) != native_run_spec_digest(declared));
    auto by_action = declared;
    by_action.risk->action = NativeRiskAction::FlattenAndBlock;
    CHECK(native_run_spec_digest(by_action) != native_run_spec_digest(declared));

    // The run-level half, compared between two runs in this process rather
    // than against a constant: the same spec with `risk` spelled out as absent
    // books the same trades and reaches the same continuation.
    RiskHost restated;
    restated.rule = round_trip_rule;
    drive(restated, stated, hourly({100.0, 101.0, 102.0, 103.0, 104.0, 105.0}));
    CHECK(restated.trade_count() == 1);
    CHECK(restated.native_continuation_hash() == host.native_continuation_hash());
    CHECK(risk_events(host).empty());

    // Nothing of the ledger exists for a run that declared no block.
    const auto state = host.native_risk_state();
    CHECK(!state.blocked);
    CHECK(!state.reason.has_value());
    CHECK(!state.has_day);
    CHECK(state.fills_today == 0);
    CHECK(state.consecutive_loss_days == 0);
    near(state.peak_equity, 0.0);
    near(state.day_open_equity, 0.0);
}

// ------------------------------------------------------------------- 2
// Long 100 @ 100 booked at bar 0's close. Every later bar's open is a risk
// evaluation point, and the peak equity is the 100000 of bar 0's own open:
//   bar 1 @ 92 : equity 99200, drawdown  800  (limit 1000: no breach), so the
//                bar's own 1-unit probe is admitted and fills at 92
//   bar 2 @ 88 : equity 98796 = 100000 - 100*12 - 1*4, drawdown 1204 >= 1000
// The percent form is the same threshold spelled as 1 % of the 100000 peak.
void drawdown_absolute_and_percent() {
    for (const bool percent : {false, true}) {
        auto s = risk_spec(percent ? "l9-dd-pct" : "l9-dd-abs");
        NativeRiskLimits limits;
        limits.max_drawdown = percent ? loss(1.0, true) : loss(1000.0);
        s.risk = limits;
        RiskHost host;
        host.rule = [](RiskHost& self, int index) {
            if (index == 0) (void)put(self, tx(100.0, "enter"));
            if (index == 1) (void)put(self, tx(1.0, "probe"));
            if (index >= 2) expect_placement_refusal(self, tx(1.0, "probe"));
            if (index == 3) (void)put(self, reduce(10.0, "trim"));
        };
        drive(host, s, hourly({100.0, 92.0, 88.0, 88.0}));

        const auto fired = risk_events(host);
        REQUIRE(fired.size() == 1);
        CHECK(fired[0].kind == no::RiskLimitKind::MaxDrawdown);
        near(fired[0].limit, 1000.0);
        near(fired[0].observed, 1204.0);
        CHECK(fired[0].cursor.point.interval_index == 2);
        CHECK(fired[0].cursor.point.path_phase == NativePathPhase::Open);
        // Bars 2 and 3 are blocked: the probe is refused at the call, the trim still trades.
        CHECK(filled_bars(host, "probe") == std::vector<int>{1});
        check_call_refusals(host, {2, 3});
        CHECK(filled_bars(host, "trim") == std::vector<int>{3});
        near(host.physical_position().signed_units, 91.0);
        // No flatten: BlockOpenings leaves the book exactly as it was.
        CHECK(filled_bars(host, kRiskLabel).empty());

        const auto state = host.native_risk_state();
        CHECK(state.blocked);
        REQUIRE(state.reason.has_value());
        CHECK(*state.reason == no::RiskLimitKind::MaxDrawdown);
        near(state.peak_equity, 100000.0);
        REQUIRE(host.ledger.size() == 4);
        CHECK(!host.ledger[1].blocked);
        CHECK(host.ledger[2].blocked);
    }
}

// ------------------------------------------------------------------- 3
// The same tape against the day's opening equity instead of the peak. The day
// opens at bar 0 with a flat book, so day_open_equity is 100000 and both the
// absolute 1000 and the 1 % form breach at bar 2, at the same 1204.
void intraday_loss_absolute_and_percent() {
    for (const bool percent : {false, true}) {
        auto s = risk_spec(percent ? "l9-intra-pct" : "l9-intra-abs");
        NativeRiskLimits limits;
        limits.max_intraday_loss = percent ? loss(1.0, true) : loss(1000.0);
        s.risk = limits;
        RiskHost host;
        host.rule = [](RiskHost& self, int index) {
            if (index == 0) (void)put(self, tx(100.0, "enter"));
            if (index == 1) (void)put(self, tx(1.0, "probe"));
            if (index == 2) expect_placement_refusal(self, tx(1.0, "probe"));
        };
        drive(host, s, hourly({100.0, 92.0, 88.0}));

        const auto fired = risk_events(host);
        REQUIRE(fired.size() == 1);
        CHECK(fired[0].kind == no::RiskLimitKind::MaxIntradayLoss);
        near(fired[0].limit, 1000.0);
        near(fired[0].observed, 1204.0);
        CHECK(fired[0].cursor.point.interval_index == 2);
        CHECK(filled_bars(host, "probe") == std::vector<int>{1});
        check_call_refusals(host, {2});

        const auto state = host.native_risk_state();
        CHECK(state.blocked);
        REQUIRE(state.reason.has_value());
        CHECK(*state.reason == no::RiskLimitKind::MaxIntradayLoss);
        CHECK(state.has_day);
        near(state.day_open_equity, 100000.0);
    }
}

void intraday_loss_starts_after_the_opening_round() {
    auto s = risk_spec("opening-round");
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    s.price_tick = 1.0;
    s.slippage_ticks = 1;
    s.fee_value = 4.0;
    NativeRiskLimits limits;
    limits.max_intraday_loss = loss(8.0);
    s.risk = limits;
    for (bool immediate : {false, true}) {
        RiskHost host;
        host.rule = [immediate](RiskHost& self, int index) {
            if (index != 0) return;
            (void)put(self, tx(1.0, "queued"));
            if (!immediate) (void)put(self, tx(1.0, "second"));
        };
        if (immediate) {
            host.opening = [](RiskHost& self, int index) {
                if (index == 1) (void)r4_test::apply(self, put(self, tx(1.0, "second")));
            };
        }
        drive(host, s, {flat_bar(T, 100.0), flat_bar(T + kDay, 100.0),
                        flat_bar(T + kDay + kHour, 96.0)});
        if (host.ledger.size() != 3) {
            std::fprintf(stderr, "NOT COMPARED %s: expected 3 bars, got %zu, error '%s'\n",
                         immediate ? "mixed" : "queued", host.ledger.size(), host.last_error().c_str());
            CHECK(false);
            continue;
        }
        // Derived from rule 2, rule 3, rule 13 and rule 16 (machine play); no TradingView reading
        if (host.ledger[1].fills_today != 2) {
            std::fprintf(stderr, "NOT COMPARED %s: expected 2 opening fills, got %llu\n",
                         immediate ? "mixed" : "queued",
                         static_cast<unsigned long long>(host.ledger[1].fills_today));
            CHECK(false);
            continue;
        }
        // Derived from rule 2, rule 17 and rule 22 (machine play); no TradingView reading
        // Two buys at 101 marked at 100, with two fees of four.
        CHECK(host.ledger[1].day_open_equity == 99'990.0);
        CHECK(!host.ledger[1].blocked);
        // Derived from rule 1, rule 2, rule 17 and rule 22 (machine play); no TradingView reading
        // At 96 the same two units mark at 99,982, eight below the opening balance.
        const auto fired = risk_events(host);
        REQUIRE(fired.size() == 1);
        CHECK(fired.front().kind == no::RiskLimitKind::MaxIntradayLoss);
        CHECK(fired.front().cursor.point.interval_index == 2);
        CHECK(fired.front().observed == 8.0);
    }
}

void opening_mark_does_not_evaluate_the_loss_threshold() {
    auto s = risk_spec("opening-mark");
    NativeRiskLimits limits;
    limits.max_intraday_loss = loss(0x1p1023, true);
    s.risk = limits;
    RiskHost host;
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    const Bar bar = flat_bar(T, 100.0);
    host.run(&bar, 1);
    // The percentage times the opening balance overflows. The loss is zero.
    CHECK(host.bars == 1);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed); // moved: an overflow carries on and prints absent
    CHECK(host.last_run_status() == 0 && host.last_error().empty()); // moved: an overflow carries on and prints absent
    CHECK(risk_events(host).empty()); // moved: an overflow carries on and prints absent
}

// "Mark at the opening quote after the first round of fills and their fees have settled."
void opening_fees_set_the_baseline() {
    auto s = risk_spec("fees-at-open");
    s.fee_value = 3;
    s.risk.emplace().max_intraday_loss = loss(5);
    RiskHost host;
    host.beginning = [](Host& b) {
        put(b, tx(1, "first"));
        put(b, tx(1, "second"));
    };
    drive(host, s, hourly({100, 100, 97}));
    REQUIRE(host.ledger.size() == 3);
    CHECK(host.ledger[0].day_open_equity == 99994);
    CHECK(!host.ledger[1].blocked);
    const auto fired = risk_events(host);
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].cursor.point.interval_index == 2);
    CHECK(fired[0].observed == 6);
}

// "a day loses if the equity at its end, open profit included, is below that of the day before; a day that doesn't sets the count back."
void daily_mark_is_not_the_slipped_sale() {
    auto s = risk_spec("daily-mark");
    s.price_tick = 1;
    s.slippage_ticks = 2;
    s.risk.emplace().max_consecutive_loss_days = 2;
    RiskHost host;
    host.rule = [](RiskHost& h, int i) {
        if (i == 0) put(h, tx(2));
        if (i == 2) put(h, reduce(1));
    };
    drive(host, s, {flat_bar(T, 88), flat_bar(T + kHour, 100),
                    flat_bar(T + kDay, 101), flat_bar(T + 2*kDay, 100),
                    flat_bar(T + 3*kDay, 100)});
    REQUIRE(host.ledger.size() == 5);
    REQUIRE(host.rows().size() == 1);
    CHECK(host.rows()[0].exit_price == 99);
    CHECK(host.ledger[3].consecutive_loss_days == 0);
    CHECK(host.ledger[4].consecutive_loss_days == 1);
}

// "Mark at the opening quote after the first round of fills and their fees have settled."
void child_open_does_not_reset_the_day() {
    auto s = risk_spec("child-open");
    s.risk.emplace().max_intraday_loss = loss(5);
    IntrabarPath::lower_tf lower;
    lower.tf = "30";
    lower.bars = {{110, 110, 105, 105, 3, T}};
    s.intrabar.value = lower;
    RiskHost host;
    host.beginning = [](Host& h) {
        put(h, tx(1));
        put(h, {no::Transact{1}, "second", "", no::Stop{105}});
    };
    drive(host, s, {{100, 110, 100, 105, 3, T}});
    CHECK(risk_events(host).empty());
    CHECK(host.native_risk_state().day_open_equity == s.initial_capital);
}

// ------------------------------------------------------------------- 4
// FlattenAndBlock: the breach closes the book with exactly one
// kernel-originated Flatten at the point it was measured at, and then blocks.
void flatten_and_block_issues_one_kernel_flatten() {
    auto s = risk_spec("l9-flatten");
    NativeRiskLimits limits;
    limits.max_drawdown = loss(1000.0);
    limits.action = NativeRiskAction::FlattenAndBlock;
    s.risk = limits;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) (void)put(self, tx(100.0, "enter"));
        if (index == 1) (void)put(self, tx(1.0, "probe"));
        if (index >= 2) expect_placement_refusal(self, tx(1.0, "probe"));
    };
    drive(host, s, hourly({100.0, 92.0, 88.0, 88.0}));

    const auto fired = risk_events(host);
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].kind == no::RiskLimitKind::MaxDrawdown);
    near(fired[0].limit, 1000.0);
    near(fired[0].observed, 1204.0);

    // Exactly one kernel request, and it is the kernel's own authorship.
    std::size_t kernel_accepts = 0;
    for (const auto& row : events<no::AcceptedEvent>(host)) {
        if (row.request().label != kRiskLabel) continue;
        ++kernel_accepts;
        REQUIRE(row.definition != nullptr);
        CHECK(row.definition->origin == no::RequestOrigin::KernelRisk);
    }
    CHECK(kernel_accepts == 1);
    CHECK(filled_bars(host, kRiskLabel) == std::vector<int>{2});
    for (const auto& row : events<no::ExecutionAppliedEvent>(host)) {
        if (row.request().label != kRiskLabel) continue;
        near(row.resolved_price, 88.0);
        near(row.closed_units, 101.0);
    }
    near(host.physical_position().signed_units, 0.0);
    // The host saw the flatten as an ordinary applied fill.
    CHECK(host.applied_labels == (std::vector<std::string>{"enter", "probe", kRiskLabel}));
    // Realized -1204 and blocked from bar 2 on; bar 3's probe is refused too,
    // and the block does not issue a second flatten on a flat book.
    near(host.net(), -1204.0);
    CHECK(host.native_risk_state().blocked);
    check_call_refusals(host, {2, 3});
}

// ------------------------------------------------------------------- 5
// The intraday block lasts to the end of ITS day, and the two day bases
// disagree about where that is. The session is 1800-1700, so the session day
// runs from 18:00 to 17:00 the next civil date while the calendar day in the
// spec timezone turns at midnight.
//
// Hourly tape from 18:00 (T is 2025-01-06 00:00 UTC):
//   index 0 = 18:00 day 1   long 100 @ 100 at its close
//   index 2 = 20:00 day 1   88 -> intraday loss 1200 >= 1000 : breach
//   index 6 = 00:00 day 2   the calendar day turns here
//   index 7 = 01:00 day 2
//   index 8 = 18:00 day 2   the session day turns here (17:00 is out of
//                           session and is not in the tape)
std::vector<Bar> midnight_tape() {
    const std::int64_t open = T + 18 * kHour;
    std::vector<Bar> bars;
    const double prices[] = {100.0, 100.0, 88.0, 88.0, 88.0, 88.0, 88.0, 88.0};
    for (int i = 0; i < 8; ++i) {
        bars.push_back(flat_bar(open + static_cast<std::int64_t>(i) * kHour, prices[i]));
    }
    // 18:00 of the next civil day: a new session day, skipping the 17:00 gap.
    bars.push_back(flat_bar(open + kDay, 88.0));
    return bars;
}

void intraday_block_lifts_by_day_basis() {
    struct Case {
        const char* key;
        NativeRiskDay basis;
        std::vector<int> refused;
        int first_open_again;
    };
    const Case cases[] = {
        // Session day: 18:00 day 1 through 01:00 day 2 are one day, so the
        // block holds until the 18:00 bar of the next session day.
        {"l9-session-day", NativeRiskDay::SessionDay, {2, 3, 4, 5, 6, 7}, 8},
        // Calendar day in UTC: midnight lifts it.
        {"l9-calendar-day", NativeRiskDay::CalendarDayInTimezone, {2, 3, 4, 5}, 6},
    };
    for (const auto& row : cases) {
        auto s = risk_spec(row.key, "60", "1800-1700");
        NativeRiskLimits limits;
        limits.max_intraday_loss = loss(1000.0);
        limits.day_basis = row.basis;
        s.risk = limits;
        RiskHost host;
        host.rule = [&row](RiskHost& self, int index) {
            if (index == 0) (void)put(self, tx(100.0, "enter"));
            else if (index >= 2 && index < row.first_open_again)
                expect_placement_refusal(self, tx(1.0, "probe"));
            else (void)put(self, tx(1.0, "probe"));
        };
        drive(host, s, midnight_tape());

        check_call_refusals(host, row.refused);
        const auto opened = filled_bars(host, "probe");
        REQUIRE(opened.size() >= 2);
        CHECK(opened[0] == 1);
        CHECK(opened[1] == row.first_open_again);
        // Exactly one breach: the new day re-arms rather than re-firing.
        CHECK(risk_events(host).size() == 1);
        CHECK(!host.native_risk_state().blocked);
    }
}

// ------------------------------------------------------------------- 6
// Consecutive loss days count the days that CLOSE with a realized loss, and a
// day that closes with a realized profit restarts the count. Daily bars, so
// one bar is one day; the streak is settled when the next day opens.
//   day 0  open 10 @ 100
//   day 1  flatten at 99  (-10 realized) and re-open 10
//   day 2  flatten at 98  (-10 realized) and re-open 10  -> streak 1 at open
//   day 3  the day-3 open settles day 2: streak 2 -> breach with a limit of 2
void consecutive_loss_days_counts_realized_losses() {
    struct Case {
        const char* key;
        double day_two_price;   // 98 = a second losing day, 101 = a winning one
        bool breaches;
    };
    const Case cases[] = {
        {"l9-loss-days", 98.0, true},
        {"l9-loss-days-reset", 101.0, false},
    };
    for (const auto& row : cases) {
        auto s = risk_spec(row.key, "D");
        NativeRiskLimits limits;
        limits.max_consecutive_loss_days = 2;
        s.risk = limits;
        RiskHost host;
        host.rule = [&row](RiskHost& self, int index) {
            if (index > 0) (void)put(self, flat("exit"));
            if (index == 3 && row.breaches) expect_placement_refusal(self, tx(10.0, "enter"));
            else (void)put(self, tx(10.0, "enter"));
        };
        std::vector<Bar> bars;
        const double prices[] = {100.0, 99.0, row.day_two_price, 100.0};
        for (int i = 0; i < 4; ++i) {
            bars.push_back(flat_bar(T + static_cast<std::int64_t>(i) * kDay, prices[i]));
        }
        drive(host, s, bars);

        const auto fired = risk_events(host);
        if (row.breaches) {
            REQUIRE(fired.size() == 1);
            CHECK(fired[0].kind == no::RiskLimitKind::MaxConsecutiveLossDays);
            near(fired[0].limit, 2.0);
            near(fired[0].observed, 2.0);
            CHECK(fired[0].cursor.point.interval_index == 3);
            check_call_refusals(host, {3});
            // The exit of day 3 is a reduce and still passes.
            CHECK(filled_bars(host, "exit") == (std::vector<int>{1, 2, 3}));
            CHECK(host.native_risk_state().consecutive_loss_days == 2);
        } else {
            CHECK(fired.empty());
            CHECK(refused_bars(host, no::MatchRejectReason::RiskLimit).empty());
            // Day 2 closed +20 (short of nothing: the 10 units bought at 99
            // were flattened at 101), which restarted the count.
            CHECK(host.native_risk_state().consecutive_loss_days == 0);
        }
    }
}

void consecutive_loss_days_mark_open_lots_at_the_close() {
    auto s = risk_spec("marked-loss-days");
    s.report_policy = NativeReportPolicy::HostRecorded;
    NativeRiskLimits limits;
    limits.max_consecutive_loss_days = 2;
    limits.action = NativeRiskAction::FlattenAndBlock;
    s.risk = limits;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) (void)put(self, tx(1.0, "hold"));
    };
    // The second day gains from its open but loses from the first close.
    // The gap to 120 is outside both completed days.
    drive(host, s, {flat_bar(T, 100.0), flat_bar(T + kHour, 99.0),
                    flat_bar(T + kDay, 97.0), flat_bar(T + kDay + kHour, 98.0),
                    flat_bar(T + 2 * kDay, 120.0)});
    REQUIRE(host.ledger.size() == 5);
    // Derived from rule 3, rule 13 and rule 16 (machine play); no TradingView reading
    REQUIRE(filled_bars(host, "hold") == std::vector<int>{0});
    // Derived from rule 17 and rule 22 (machine play); no TradingView reading
    CHECK(host.ledger[2].consecutive_loss_days == 1);
    CHECK(host.ledger[4].consecutive_loss_days == 2);
    const auto fired = risk_events(host);
    REQUIRE(fired.size() == 1);
    CHECK(fired.front().kind == no::RiskLimitKind::MaxConsecutiveLossDays);
    CHECK(fired.front().cursor.point.interval_index == 4);
    CHECK(filled_bars(host, kRiskLabel) == std::vector<int>{4});
    CHECK(host.net() == 20.0);
    CHECK(host.physical_position().signed_units == 0.0);
}

void losing_day_marks_the_whole_position_on_tick() {
    auto s = risk_spec("weighted-day-close");
    s.initial_capital = 64.0;
    s.price_tick = 1.0;
    NativeRiskLimits limits;
    limits.max_consecutive_loss_days = 1;
    limits.action = NativeRiskAction::FlattenAndBlock;
    s.risk = limits;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) (void)put(self, tx(1.0, "first"));
        if (index == 1) (void)put(self, flat("take"));
        if (index == 2) (void)put(self, tx(1.0, "one"));
        if (index == 3) (void)put(self, tx(2.0, "two"));
        if (index == 4) {
            // Derived from rule 3, rule 15 and rule 17 (machine play); no TradingView reading
            CHECK(self.net() == 2.0);
            CHECK(self.physical_position().signed_units == 3.0);
            CHECK(self.physical_position().average_price == 302.0 / 3.0);
        }
    };
    drive(host, s, {flat_bar(T, 98.0), flat_bar(T + kHour, 100.0),
                    flat_bar(T + 2 * kHour, 100.0), flat_bar(T + 3 * kHour, 101.0),
                    flat_bar(T + 4 * kHour, 100.25), flat_bar(T + kDay, 103.0)});
    // Derived from rule 1, rule 17 and rule 22 (machine play); no TradingView reading
    // Mark 100.25 at 100. With two earned and three units at 302 / 3,
    // 66 + (100 - 302 / 3) * 3 is just below 64 in binary64.
    CHECK(host.native_risk_state().consecutive_loss_days == 1);
    CHECK(host.native_risk_state().blocked);
    // The sale at 103 adds (103 - 100) + 2 * (103 - 101) to the two earned.
    CHECK(filled_bars(host, kRiskLabel) == std::vector<int>{5});
    CHECK(host.net() == 9.0);
    CHECK(host.physical_position().signed_units == 0.0);
}

void losing_day_weights_a_single_fill() {
    auto s = risk_spec("weighted-single-fill");
    s.initial_capital = 512.0;
    s.price_tick = 0.1;
    NativeRiskLimits limits;
    limits.max_consecutive_loss_days = 1;
    limits.action = NativeRiskAction::FlattenAndBlock;
    s.risk = limits;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) (void)put(self, tx(3.0, "three"));
    };
    drive(host, s, {flat_bar(T, 102.4), flat_bar(T + kDay, 103.0)});
    // Derived from rule 17 and rule 22 (machine play); no TradingView reading
    // (3 * 102.4) / 3 is one binary64 step above the closing tick.
    // The close is below 512, even though all units came in one fill.
    REQUIRE(filled_bars(host, "three") == std::vector<int>{0});
    CHECK(host.native_risk_state().consecutive_loss_days == 1);
    CHECK(filled_bars(host, kRiskLabel) == std::vector<int>{1});
}

void losing_day_uses_the_declared_tick() {
    auto s = risk_spec("declared-closing-tick");
    s.initial_capital = 512.0;
    s.price_tick = 1.0;
    NativeRiskLimits limits;
    limits.max_consecutive_loss_days = 1;
    limits.action = NativeRiskAction::FlattenAndBlock;
    s.risk = limits;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) (void)put(self, tx(1.0, "one"));
    };
    SymInfo symbol;
    symbol.mintick = s.price_tick;
    symbol.tick_table = {{100}, {1, 4}};
    const Bar bars[] = {flat_bar(T, 104.0), flat_bar(T + kHour, 103.0),
                        flat_bar(T + kDay, 104.0)};
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    host.run(bars, 3, s.input_tf, s.script_tf, InputsMap{}, symbol);
    REQUIRE(host.native_state().kind == NativeLifecycleKind::Completed);
    REQUIRE(host.price_tick_table().tick_at(103.0) == 4.0);
    // Derived from rule 1, rule 17 and rule 22 (machine play); no TradingView reading
    // The declared tick keeps 103, so the close marks at 511. A band
    // of four would round back to the entry price and erase the loss.
    REQUIRE(filled_bars(host, "one") == std::vector<int>{0});
    CHECK(host.native_risk_state().consecutive_loss_days == 1);
    CHECK(filled_bars(host, kRiskLabel) == std::vector<int>{2});
}

void consecutive_loss_days_resets_on_zero_result() {
    auto s = risk_spec("l9-loss-days-zero");
    NativeRiskLimits limits;
    limits.max_consecutive_loss_days = 2;
    s.risk = limits;
    RiskHost trial;
    trial.rule = [](RiskHost& self, int index) {
        if (index == 0 || index == 3) (void)put(self, tx(10.0, "enter"));
        if (index == 1 || index == 4) (void)put(self, flat("exit"));
        if (index == 5) (void)put(self, tx(10.0, "probe"));
    };
    drive(trial, s, {
        flat_bar(T, 100.0),
        flat_bar(T + kHour, 99.0),
        flat_bar(T + kDay, 100.0),              // day 2: no orders
        flat_bar(T + 2 * kDay, 100.0),
        flat_bar(T + 2 * kDay + kHour, 99.0),
        flat_bar(T + 3 * kDay, 100.0),
    });

    REQUIRE(trial.ledger.size() == 6);
    // Each result is settled on the first bar of the next risk day.
    CHECK(trial.ledger[2].consecutive_loss_days == 1);
    CHECK(trial.ledger[3].consecutive_loss_days == 0);
    CHECK(trial.ledger[5].consecutive_loss_days == 1);
    CHECK(risk_events(trial).empty());
    CHECK(refused_bars(trial, no::MatchRejectReason::RiskLimit).empty());
    CHECK(filled_bars(trial, "probe") == std::vector<int>{5});
}

// Control: this row also passes on main.
void consecutive_loss_days_keeps_streak_across_days_without_bars() {
    auto s = risk_spec("l9-loss-days-gap");
    NativeRiskLimits limits;
    limits.max_consecutive_loss_days = 2;
    s.risk = limits;
    RiskHost trial;
    trial.rule = [](RiskHost& self, int index) {
        if (index == 0 || index == 2) (void)put(self, tx(10.0, "enter"));
        if (index == 1 || index == 3) (void)put(self, flat("exit"));
        if (index == 4) expect_placement_refusal(self, tx(10.0, "probe"));
    };
    drive(trial, s, {
        flat_bar(T, 100.0),
        flat_bar(T + kHour, 99.0),
        flat_bar(T + 3 * kDay, 100.0),          // day 4 follows day 1
        flat_bar(T + 3 * kDay + kHour, 99.0),
        flat_bar(T + 4 * kDay, 100.0),
    });

    CHECK(trial.trade_count() == 2);
    const auto fired = risk_events(trial);
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].kind == no::RiskLimitKind::MaxConsecutiveLossDays);
    CHECK(fired[0].cursor.point.interval_index == 4);
    check_call_refusals(trial, {4});
    CHECK(filled_bars(trial, "probe").empty());
}

// ------------------------------------------------------------------- 7
// Applied fills per day. Two fills at bar 0's close reach a limit of 2, so
// every later opening OF THAT DAY is refused; the next day restarts the count.
void fills_per_day_counts_and_resets() {
    auto s = risk_spec("l9-fills");
    NativeRiskLimits limits;
    limits.max_fills_per_day = 2;
    s.risk = limits;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) {
            (void)put(self, tx(1.0, "enter"));
            (void)put(self, tx(1.0, "enter"));
        } else if (index == 1) {
            expect_placement_refusal(self, tx(1.0, "probe"));
        } else {
            (void)put(self, tx(1.0, "probe"));
        }
    };
    // Two hours of day 1, then the first hour of the next civil day.
    std::vector<Bar> bars = {
        flat_bar(T, 100.0),
        flat_bar(T + kHour, 100.0),
        flat_bar(T + kDay, 100.0),
    };
    drive(host, s, bars);

    const auto fired = risk_events(host);
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].kind == no::RiskLimitKind::MaxFillsPerDay);
    near(fired[0].limit, 2.0);
    near(fired[0].observed, 2.0);
    CHECK(fired[0].cursor.point.interval_index == 0);
    CHECK(filled_bars(host, "enter").size() == 2);
    check_call_refusals(host, {1});
    CHECK(filled_bars(host, "probe") == std::vector<int>{2});
    // The ledger the host read at each bar: two fills on day 1 and blocked,
    // one fill on day 2 and open again.
    REQUIRE(host.ledger.size() == 3);
    CHECK(host.ledger[1].fills_today == 2);
    CHECK(host.ledger[1].blocked);
    CHECK(host.ledger[2].fills_today == 0);
    CHECK(!host.ledger[2].blocked);
    CHECK(host.ledger[2].day_ordinal == host.ledger[1].day_ordinal + 1);
    CHECK(!host.native_risk_state().blocked);
}

// ------------------------------------------------------------------ 7b
void drawdown_at_close_blocks_the_same_point() {
    auto s = risk_spec("l9-close-point");
    NativeRiskLimits limits;
    limits.max_drawdown = loss(1000.0);
    s.risk = limits;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) (void)put(self, tx(100.0, "enter"));
        if (index >= 1) expect_placement_refusal(self, tx(1.0, "probe"));
    };
    const std::vector<Bar> bars = {
        flat_bar(T, 100.0),
        {100.0, 100.0, 88.0, 88.0, 1.0, T + kHour},   // opens at the peak, closes 12 down
        flat_bar(T + 2 * kHour, 88.0),
    };
    drive(host, s, bars);

    const auto fired = risk_events(host);
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].kind == no::RiskLimitKind::MaxDrawdown);
    near(fired[0].limit, 1000.0);
    near(fired[0].observed, 1200.0);
    CHECK(fired[0].cursor.point.interval_index == 1);
    CHECK(filled_bars(host, "enter") == std::vector<int>{0});
    CHECK(filled_bars(host, "probe").empty());
    check_call_refusals(host, {1, 2});
    near(host.physical_position().signed_units, 100.0);
    REQUIRE(host.ledger.size() == 3);
    CHECK(!host.ledger[0].blocked);
    // expectation corrected: open -> blocked, because the account looks at the low before the calculation.
    CHECK(host.ledger[1].blocked);
    CHECK(host.ledger[2].blocked);
    const auto state = host.native_risk_state();
    CHECK(state.blocked);
    REQUIRE(state.reason.has_value());
    CHECK(*state.reason == no::RiskLimitKind::MaxDrawdown);
}

// ------------------------------------------------------------------ 7c
// Long 100 @ 100, with no close at all:
//   110    : equity 101000, the new peak
//   100    : equity 100000, a fall of 1000 against a limit of 1000: reached
//   100.01 : equity 100001, a fall of  999: one price step short, nothing
void drawdown_counts_from_an_open_peak() {
    for (const bool reached : {true, false}) {
        auto s = risk_spec(reached ? "l9-open-peak" : "l9-open-peak-short-of-limit");
        NativeRiskLimits limits;
        limits.max_drawdown = loss(1000.0);
        limits.action = NativeRiskAction::FlattenAndBlock;
        s.risk = limits;
        RiskHost host;
        host.rule = [](RiskHost& self, int index) {
            if (index == 0) (void)put(self, tx(100.0, "enter"));
        };
        const double back = reached ? 100.0 : 100.01;
        drive(host, s, hourly({100.0, 110.0, back, back}));

        near(host.native_risk_state().peak_equity, 101000.0);
        CHECK(host.native_risk_state().blocked == reached);
        near(host.physical_position().signed_units, reached ? 0.0 : 100.0);
        CHECK(filled_bars(host, kRiskLabel)
              == (reached ? std::vector<int>{2} : std::vector<int>{}));
        const auto fired = risk_events(host);
        REQUIRE(fired.size() == (reached ? 1u : 0u));
        if (!reached) continue;
        CHECK(fired[0].kind == no::RiskLimitKind::MaxDrawdown);
        CHECK(fired[0].cursor.point.interval_index == 2);
        near(fired[0].limit, 1000.0);
        near(fired[0].observed, 1000.0);
    }
}

// Long 100 @ 100: 91 leaves equity 99100, a fall of 900 under the limit of
// 1000, and 100 brings it back to the peak it started from.
void recovered_open_loss_is_no_breach() {
    auto s = risk_spec("l9-open-loss-recovers");
    NativeRiskLimits limits;
    limits.max_drawdown = loss(1000.0);
    limits.action = NativeRiskAction::FlattenAndBlock;
    s.risk = limits;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) (void)put(self, tx(100.0, "enter"));
    };
    drive(host, s, hourly({100.0, 91.0, 100.0, 100.0}));
    CHECK(risk_events(host).empty());
    CHECK(!host.native_risk_state().blocked);
    near(host.native_risk_state().peak_equity, 100000.0);
    near(host.physical_position().signed_units, 100.0);
}

// Short 100 @ 100, limit 2 %:
//   75    : equity 102500, the new peak, so the limit is 2050 and no longer 2000
//   95.5  : equity 100450, a fall of 2050: reached
//   95.49 : equity 100451, a fall of 2049: over 2000, but under 2050
void short_percent_drawdown_uses_the_raised_peak() {
    for (const bool reached : {true, false}) {
        auto s = risk_spec(reached ? "l9-short-percent" : "l9-short-percent-short-of-limit");
        NativeRiskLimits limits;
        limits.max_drawdown = loss(2.0, true);
        limits.action = NativeRiskAction::FlattenAndBlock;
        s.risk = limits;
        RiskHost host;
        host.rule = [](RiskHost& self, int index) {
            if (index == 0) (void)put(self, tx(-100.0, "enter"));
        };
        const double back = reached ? 95.5 : 95.49;
        drive(host, s, hourly({100.0, 75.0, back, back}));

        near(host.native_risk_state().peak_equity, 102500.0);
        CHECK(host.native_risk_state().blocked == reached);
        near(host.physical_position().signed_units, reached ? 0.0 : -100.0);
        const auto fired = risk_events(host);
        REQUIRE(fired.size() == (reached ? 1u : 0u));
        if (!reached) continue;
        CHECK(fired[0].kind == no::RiskLimitKind::MaxDrawdown);
        CHECK(fired[0].cursor.point.interval_index == 2);
        near(fired[0].limit, 2050.0);
        near(fired[0].observed, 2050.0);
    }
}

// Long 100 @ 100 blocked at 88 by an open loss of 1200. An order that would
// turn the position trades no part of itself; one that only closes trades.
void blocked_turn_is_refused_whole() {
    auto s = risk_spec("l9-blocked-turn");
    NativeRiskLimits limits;
    limits.max_drawdown = loss(1000.0);
    s.risk = limits;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) (void)put(self, tx(100.0, "enter"));
        if (index == 1) {
            expect_placement_refusal(self, tx(-150.0, "turn"));
            expect_placement_refusal(self, {no::ReverseTo{-50.0}, "target", ""});
        }
        if (index == 2) {
            near(self.physical_position().signed_units, 100.0);
            (void)put(self, reduce(40.0, "trim"));
            (void)put(self, tx(-10.0, "part"));
        }
        if (index == 3) {
            near(self.physical_position().signed_units, 50.0);
            (void)put(self, flat("rest"));
        }
    };
    drive(host, s, hourly({100.0, 88.0, 88.0, 88.0}));
    CHECK(risk_events(host).size() == 1);
    CHECK(host.native_risk_state().blocked);
    check_call_refusals(host, {1, 1});
    CHECK(host.applied_labels == (std::vector<std::string>{"enter", "trim", "part", "rest"}));
    near(host.physical_position().signed_units, 0.0);
}

// ------------------------------------------------------------------- 8
// Configuration: every limit is validated, and a zero count is named.
void configuration_is_validated() {
    struct Case {
        const char* key;
        std::function<void(NativeRiskLimits&)> spoil;
        NativeRunSpecError error;
        NativeRunSpecField field;
    };
    const Case cases[] = {
        {"l9-bad-dd", [](NativeRiskLimits& r) { r.max_drawdown = loss(0.0); },
         NativeRunSpecError::NotFinitePositive, NativeRunSpecField::RiskDrawdown},
        {"l9-bad-intra", [](NativeRiskLimits& r) { r.max_intraday_loss = loss(-1.0); },
         NativeRunSpecError::NotFinitePositive, NativeRunSpecField::RiskIntradayLoss},
        {"l9-bad-days", [](NativeRiskLimits& r) { r.max_consecutive_loss_days = 0; },
         NativeRunSpecError::ZeroRiskLimit, NativeRunSpecField::RiskLossDays},
        {"l9-bad-fills", [](NativeRiskLimits& r) { r.max_fills_per_day = 0; },
         NativeRunSpecError::ZeroRiskLimit, NativeRunSpecField::RiskFillsPerDay},
        {"l9-bad-basis", [](NativeRiskLimits& r) {
             r.day_basis = static_cast<NativeRiskDay>(7);
         },
         NativeRunSpecError::UnknownRiskDay, NativeRunSpecField::RiskDayBasis},
        {"l9-bad-action", [](NativeRiskLimits& r) {
             r.action = static_cast<NativeRiskAction>(9);
         },
         NativeRunSpecError::UnknownRiskAction, NativeRunSpecField::RiskAction},
    };
    for (const auto& row : cases) {
        auto s = risk_spec(row.key);
        NativeRiskLimits limits;
        row.spoil(limits);
        s.risk = limits;
        RiskHost host;
        const auto setup = host.configure_native(s);
        CHECK(setup.status == NativeSetupStatus::Failed);
        CHECK(setup.validation.error == row.error);
        CHECK(setup.validation.field == row.field);
    }
    // A declared block with no limit at all is legal and inert.
    auto empty = risk_spec("l9-empty");
    empty.risk = NativeRiskLimits{};
    RiskHost host;
    REQUIRE(host.configure_native(empty).status == NativeSetupStatus::Applied);
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) (void)put(self, tx(10.0, "enter"));
    };
    const auto bars = hourly({100.0, 90.0, 80.0});
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    CHECK(risk_events(host).empty());
    CHECK(!host.native_risk_state().blocked);
    // The ledger still runs: a declared block keeps its day and its peak.
    CHECK(host.native_risk_state().has_day);
    near(host.native_risk_state().peak_equity, 100000.0);
}

// ------------------------------------------------------------------ TWIN
// tests/test_engine_risk.cpp drives the ADAPTER's strategy.risk.* rules
// through its protected surface (RiskProbe). Two of its scenarios are
// reproduced here on a bare native host with the generic limits.
//
// (a) test_intraday_loss_absolute_halt: capital 100000, max_intraday_loss
//     1000 absolute, a long 100 @ 100 carried into a day that opened at
//     100000; the tick at 92 does not fire (-800), the tick at 88 does
//     (-1200): the position is closed at that tick, orders are blocked for
//     the day, nothing latches, and the next chart-day lifts the block.
//
//     The native run books the SAME sequence bar for bar: no breach at 92,
//     the breach at 88 with the position flattened at 88, openings refused
//     for the rest of that day and admitted again on the next day. The
//     measured loss is 1204 rather than TV's 1200 because this run also
//     admits a 1-unit probe at the 92 bar, which marks its own -4 at 88.
//
//     Itemized differences, each a named TradingView quirk:
//       * MG14 (day key): TV keys the day on chart_day_key, the composite
//         mday*100+month of the chart timezone (pine_adapter.cpp:11461-11485).
//         The kernel keys on the calendar day ordinal of the spec timezone.
//         Same boundary here, different key.
//       * MG12 (cancel-pending): TV's forced close also withdraws the working
//         orders. The kernel blocks openings and leaves every working order
//         where it is.
//       * MG12 (fill pricing and comment): TV submits its Flatten with
//         NearestTick pricing and the legacy comment "Close Position (Max
//         intraday Loss)"; the kernel books AsPresented at the evaluation
//         point under its own engine-owned label.
//       * MG12 (threshold epsilon): TV compares loss + 1e-9*max(1,|limit|)
//         >= limit (pine_adapter.cpp:11607-11609); the kernel compares
//         exactly. Both fire at -1200 against 1000.
//       * MG12 (unbooked closing fill): TV excludes the closing fill's own
//         realized P&L at its own tick; the kernel marks equity as it stands.
//
// (b) test_max_drawdown_absolute_halt: max_drawdown 5000 absolute latches at
//     exactly 5000 of observed drawdown and refuses entries in BOTH
//     directions, without closing anything.
//
//     Itemized difference: MG10 (sampling). TV measures against the engine's
//     own max_drawdown_ tracker, which samples every processed bar and tick;
//     the kernel measures at its two evaluation points (script-bar open,
//     applied drain). The two agree on this tape because each bar's open is
//     its whole path.
void twin_of_adapter_risk_halts() {
    // (a) the intraday-loss half.
    {
        auto s = risk_spec("l9-twin-intraday");
        NativeRiskLimits limits;
        limits.max_intraday_loss = loss(1000.0);
        limits.day_basis = NativeRiskDay::CalendarDayInTimezone;
        limits.action = NativeRiskAction::FlattenAndBlock;
        s.risk = limits;
        RiskHost host;
        host.rule = [](RiskHost& self, int index) {
            if (index == 0) (void)put(self, tx(100.0, "enter"));
            else if (index == 2 || index == 3) expect_placement_refusal(self, tx(1.0, "probe"));
            else (void)put(self, tx(1.0, "probe"));
        };
        std::vector<Bar> bars = {
            flat_bar(T, 100.0),           // day 1 opens flat: E_day = 100000
            flat_bar(T + kHour, 92.0),    // -800: no fire, exactly as TV
            flat_bar(T + 2 * kHour, 88.0),// -1200: fire
            flat_bar(T + 3 * kHour, 88.0),// still blocked, same day
            flat_bar(T + kDay, 88.0),     // next chart-day: open again
        };
        drive(host, s, bars);

        const auto fired = risk_events(host);
        REQUIRE(fired.size() == 1);
        CHECK(fired[0].kind == no::RiskLimitKind::MaxIntradayLoss);
        CHECK(fired[0].cursor.point.interval_index == 2);
        // 1204, not TV's 1200: bar 1's admitted probe marks its own -4 here.
        near(fired[0].observed, 1204.0);
        // Closed at the breach point, like TV's close at the firing tick.
        const auto flattens = filled_bars(host, kRiskLabel);
        REQUIRE(flattens.size() == 1);
        CHECK(flattens[0] == 2);
        near(host.physical_position().signed_units, 1.0);  // bar 4's probe
        // Blocked for the rest of the day, open again on the next one.
        check_call_refusals(host, {2, 3});
        CHECK(filled_bars(host, "probe") == (std::vector<int>{1, 4}));
        // Nothing latched: the run is open again on the next day.
        CHECK(!host.native_risk_state().blocked);
    }
    // (b) the drawdown half. Two runs on the same tape, one probing the long
    // side and one the short. Both probes would open units, so both are refused.
    {
        struct Direction {
            const char* key;
            double probe;          // +1 adds to the long book, -200 reverses it
            bool probe_before;     // whether the same probe runs before the breach
            double observed;
        };
        const Direction directions[] = {
            // The long probe of bar 1 is admitted and marks its own -0.01 at
            // bar 2, so the observed drawdown is 5000.01.
            {"l9-twin-dd-long", 1.0, true, 5000.01},
            // Nothing is added before the breach, so the drawdown is exactly
            // 5000 against a 5000 limit: the threshold is reached, not passed.
            {"l9-twin-dd-short", -200.0, false, 5000.0},
        };
        for (const auto& row : directions) {
            auto s = risk_spec(row.key);
            NativeRiskLimits limits;
            limits.max_drawdown = loss(5000.0);
            s.risk = limits;
            RiskHost host;
            const double probe = row.probe;
            const bool before = row.probe_before;
            host.rule = [probe, before](RiskHost& self, int index) {
                if (index == 0) (void)put(self, tx(100.0, "enter"));
                if (index == 1 && before) (void)put(self, tx(probe, "probe"));
                if (index == 2) expect_placement_refusal(self, tx(probe, "probe"));
            };
            std::vector<Bar> bars = {
                flat_bar(T, 100.0),
                flat_bar(T + kHour, 50.01),      // drawdown 4999: no block
                flat_bar(T + 2 * kHour, 50.0),   // drawdown at/over 5000: block
            };
            drive(host, s, bars);

            const auto fired = risk_events(host);
            REQUIRE(fired.size() == 1);
            CHECK(fired[0].kind == no::RiskLimitKind::MaxDrawdown);
            CHECK(fired[0].cursor.point.interval_index == 2);
            CHECK(fired[0].cursor.point.path_phase == NativePathPhase::Open);
            near(fired[0].limit, 5000.0);
            near(fired[0].observed, row.observed);
            // Refused after the breach, admitted before it. The reversal is
            // refused whole, so its closing units do not trade either.
            check_call_refusals(host, {2});
            CHECK(filled_bars(host, "probe")
                  == (before ? std::vector<int>{1} : std::vector<int>{}));
            // Nothing was closed: the block refuses openings, it does not
            // close the book.
            CHECK(filled_bars(host, kRiskLabel).empty());
            CHECK(host.native_risk_state().blocked);
            near(host.physical_position().signed_units, before ? 101.0 : 100.0);
        }
    }
    // Mirrors test_pine_max_cons_loss_days_empty_sessions_reset_streak.
    {
        auto s = risk_spec("l9-twin-loss-days");
        NativeRiskLimits limits;
        limits.max_consecutive_loss_days = 2;
        s.risk = limits;
        std::vector<Bar> bars;
        std::vector<int> entries;
        for (int day = 1; day < 9; ++day) {
            const auto open = T + (day - 1) * kDay;
            const int index = static_cast<int>(bars.size());
            bars.push_back(flat_bar(open, 100.0));
            if (day == 2 || day == 4 || day == 6) continue;
            entries.push_back(index);
            bars.push_back(flat_bar(open + kHour, 90.0));
        }
        const int probe = static_cast<int>(bars.size());
        bars.push_back(flat_bar(T + 8 * kDay, 100.0));
        RiskHost trial;
        trial.rule = [&entries, probe](RiskHost& self, int index) {
            for (int entry : entries) {
                if (index == entry) (void)put(self, tx(1.0, "enter"));
                if (index == entry + 1) (void)put(self, flat("exit"));
            }
            if (index == probe) expect_placement_refusal(self, tx(1.0, "probe"));
        };
        drive(trial, s, bars);

        // Sessions 2, 4 and 6 reset the count; only 7 and 8 lose in a row.
        CHECK(trial.trade_count() == 5);
        for (std::size_t i = 0; i < trial.closed_trade_count(); ++i) {
            CHECK(trial.closed_trade(i).pnl < 0.0);
        }
        const auto fired = risk_events(trial);
        REQUIRE(fired.size() == 1);
        CHECK(fired[0].kind == no::RiskLimitKind::MaxConsecutiveLossDays);
        CHECK(fired[0].cursor.point.interval_index == probe);
        check_call_refusals(trial, {probe});
        CHECK(filled_bars(trial, "probe").empty());
    }
}

}  // namespace

int main() {
    test("closing equity uses the quote", daily_mark_is_not_the_slipped_sale);
    test("opening basis is set once", child_open_does_not_reset_the_day);
    test("fees in the opening baseline", opening_fees_set_the_baseline);
    test("neutral-without-risk", neutral_without_risk);
    test("drawdown", drawdown_absolute_and_percent);
    test("intraday-loss", intraday_loss_absolute_and_percent);
    test("intraday-loss-opening-round", intraday_loss_starts_after_the_opening_round);
    test("opening-mark-threshold", opening_mark_does_not_evaluate_the_loss_threshold);
    test("flatten-and-block", flatten_and_block_issues_one_kernel_flatten);
    test("day-basis", intraday_block_lifts_by_day_basis);
    test("consecutive-loss-days", consecutive_loss_days_counts_realized_losses);
    test("consecutive-loss-days-open-lot", consecutive_loss_days_mark_open_lots_at_the_close);
    test("losing-day-weighted-close", losing_day_marks_the_whole_position_on_tick);
    test("losing-day-single-fill", losing_day_weights_a_single_fill);
    test("losing-day-declared-tick", losing_day_uses_the_declared_tick);
    test("consecutive-loss-days-zero-result", consecutive_loss_days_resets_on_zero_result);
    test("consecutive-loss-days-gap", consecutive_loss_days_keeps_streak_across_days_without_bars);
    test("fills-per-day", fills_per_day_counts_and_resets);
    test("close-point", drawdown_at_close_blocks_the_same_point);
    test("drawdown-from-an-open-peak", drawdown_counts_from_an_open_peak);
    test("open-loss-recovers", recovered_open_loss_is_no_breach);
    test("short-percent-drawdown", short_percent_drawdown_uses_the_raised_peak);
    test("blocked-turn", blocked_turn_is_refused_whole);
    test("configuration", configuration_is_validated);
    test("twin-adapter-risk-halts", twin_of_adapter_risk_halts);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
