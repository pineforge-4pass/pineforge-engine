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
 * Limits are measured at three points of each script bar: its open, its own
 * close calculation, and behind each fill, at that fill's price.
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
// expectation corrected: kNeutralReportDigest 7024270302528241895ull -> 4693577342710743061ull,
// because a report takes run-up and buy and hold from the recorded curve, and this run records none
// (docs/pages/native-engine.md, "derived from that curve"; docs/pages/metrics.md,
// "buy_hold_return"). No trade loses here and none is short, so their average bars are not numbers
// and no longer 0 (include/pineforge/pineforge.h, "NaN when num_losses == 0"). 1.16.0 stored this
// number too.
constexpr std::uint64_t kNeutralReportDigest = 4693577342710743061ull;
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

// expectation corrected: submit -> match, because "every opening is refused with
// MatchRejectReason::RiskLimit" (docs/pages/native-engine.md, "The block"). The
// call takes it.
void check_match_refusals(const RiskHost& host, const std::vector<int>& expected) {
    CHECK(events<no::RejectedEvent>(host).empty());
    CHECK(refused_bars(host, no::MatchRejectReason::RiskLimit) == expected);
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
            if (index >= 1) (void)put(self, tx(1.0, "probe"));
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
        // Bars 2 and 3 are blocked: the probe is refused at its match, the trim still trades.
        CHECK(filled_bars(host, "probe") == std::vector<int>{1});
        check_match_refusals(host, {2, 3});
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
            if (index >= 1) (void)put(self, tx(1.0, "probe"));
        };
        drive(host, s, hourly({100.0, 92.0, 88.0}));

        const auto fired = risk_events(host);
        REQUIRE(fired.size() == 1);
        CHECK(fired[0].kind == no::RiskLimitKind::MaxIntradayLoss);
        near(fired[0].limit, 1000.0);
        near(fired[0].observed, 1204.0);
        CHECK(fired[0].cursor.point.interval_index == 2);
        CHECK(filled_bars(host, "probe") == std::vector<int>{1});
        check_match_refusals(host, {2});

        const auto state = host.native_risk_state();
        CHECK(state.blocked);
        REQUIRE(state.reason.has_value());
        CHECK(*state.reason == no::RiskLimitKind::MaxIntradayLoss);
        CHECK(state.has_day);
        near(state.day_open_equity, 100000.0);
    }
}

// The day opens with what the account is worth before the open's orders trade,
// so their slippage and fees are losses of that day.
void intraday_loss_counts_the_opening_round() {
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
        // Source: docs/pages/native-engine.md, "Risk limits": the first test or fill of a day sets the
        // day's opening equity, the open is tested before its orders trade, and each fill is a test.
        // expectation corrected: queued 99990 -> 100000, because the open was tested before the two buys.
        // Mixed 99990 -> 99996: the buy in the open hook came first, at its own 101 with a fee of four.
        CHECK(host.ledger[1].day_open_equity == (immediate ? 99'996.0 : 100'000.0));
        CHECK(host.ledger[1].blocked != immediate);
        const auto fired = risk_events(host);
        REQUIRE(fired.size() == 1);
        CHECK(fired.front().kind == no::RiskLimitKind::MaxIntradayLoss);
        // expectation corrected: queued bar 2 -> bar 1, because the two fees of four reach the limit
        // behind the second fill. Mixed 8 -> 14: at 96 the two units from 101 mark at 99,982.
        CHECK(fired.front().cursor.point.interval_index == (immediate ? 2 : 1));
        CHECK(fired.front().observed == (immediate ? 14.0 : 8.0));
    }
}

// "the day's opening equity: in the hook of that opening, what the account is
// worth there" (docs/pages/native-engine.md, "Risk limits"). A unit bought at
// 100 for a fee of four is ten up at the second day's opening: 100006. The hook
// buys another there, whose fee makes it 100002.
void the_hook_at_a_days_opening_sees_its_equity() {
    for (const int way : {1, -1}) {
        auto s = risk_spec("hook-at-the-opening");
        s.fee_value = 4;
        s.risk.emplace().max_intraday_loss = loss(50000);
        RiskHost host;
        std::vector<double> seen;
        host.rule = [way](RiskHost& self, int index) {
            if (index == 0) (void)put(self, tx(way, "overnight"));
        };
        host.opening = [&seen, way](RiskHost& self, int index) {
            seen.push_back(self.native_risk_state().day_open_equity);
            if (index != 2) return;
            (void)r4_test::apply(self, put(self, tx(way, "at the opening")));
            seen.push_back(self.native_risk_state().day_open_equity);
        };
        drive(host, s, {flat_bar(T, 100), flat_bar(T + kHour, 100 + 2 * way),
                        flat_bar(T + kDay, 100 + 10 * way),
                        flat_bar(T + kDay + kHour, 100 + 12 * way)});
        CHECK((seen == std::vector<double>{100000, 100000, 100006, 100002, 100002}));
        REQUIRE(host.ledger.size() == 4);
        CHECK(host.ledger[0].day_open_equity == 100000);
        CHECK(host.ledger[2].day_open_equity == 100002);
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

// The run's first open: two fees of three count against a limit of five.
void opening_fees_count_as_a_loss() {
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
    // expectation corrected: 99994 -> 100000 and the breach from bar 2 to bar 0, because the open is tested before
    // its orders trade and each fill is a test (docs/pages/native-engine.md, "Risk limits").
    CHECK(host.ledger[0].day_open_equity == 100000);
    CHECK(host.ledger[1].blocked);
    const auto fired = risk_events(host);
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].cursor.point.interval_index == 0);
    CHECK(fired[0].observed == 6);
}

// "A day's realized result is the change in realized balance across it: a finite
// loss extends the consecutive-loss streak, a finite zero or gain resets it"
// (docs/pages/native-engine.md, "Risk limits"). Day 1 closes one unit with a
// gain of 99 - 90 = 9, day 2 closes nothing.
void a_day_that_closes_nothing_is_not_lost() {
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
    // expectation corrected: 1 -> 0, because the unit still held falls from
    // 101 to 100 that day, but no trade closes with a loss.
    CHECK(host.ledger[4].consecutive_loss_days == 0);
}

// "The bar begins at the first sub-bar's open, also if the chart gives another
// one." (docs/pages/native-engine.md, "Sub-bars")
void first_smaller_open_begins_the_day() {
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
    // expectation corrected: no breach -> one of 10, because both units are
    // bought at the first sub-bar's open, 110, and not the first at 100.
    const auto fired = risk_events(host);
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].limit == 5 && fired[0].observed == 10);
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
        if (index >= 1) (void)put(self, tx(1.0, "probe"));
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
    check_match_refusals(host, {2, 3});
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
        host.rule = [](RiskHost& self, int index) {
            if (index == 0) (void)put(self, tx(100.0, "enter"));
            if (index >= 1) (void)put(self, tx(1.0, "probe"));
        };
        drive(host, s, midnight_tape());

        check_match_refusals(host, row.refused);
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
        host.rule = [](RiskHost& self, int index) {
            if (index > 0) (void)put(self, flat("exit"));
            (void)put(self, tx(10.0, "enter"));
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
            check_match_refusals(host, {3});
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

// The run trades with its account, so that says what a day has closed. Another sum
// beside it moves no count.
void the_account_tells_a_lost_day() {
    auto s = risk_spec("losing-day-of-the-account", "D");
    s.risk.emplace().max_consecutive_loss_days = 2;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        self.poison_net(1000.0 * index); // the engine's sum for the report, higher on every day
        if (index == 0) (void)put(self, tx(10.0, "enter"));
        if (index == 1) (void)put(self, flat("exit"));
    };
    drive(host, s, {flat_bar(T, 100.0), flat_bar(T + kDay, 99.0), flat_bar(T + 2 * kDay, 99.0)});
    // Day 1 closes ten units one lower: 10 * (99 - 100) = -10.
    CHECK(filled_bars(host, "exit") == std::vector<int>{1});
    CHECK(host.native_risk_state().consecutive_loss_days == 1);
}

// Source of the four rows from here on: docs/pages/native-engine.md, "Risk limits":
// "N consecutive days have each closed with a realized loss", and what a day's
// realized result is, as in version 1.16.0. What is still held is no result.
void consecutive_loss_days_ignore_open_lots() {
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
    // Both days end with an open loss, of 1 and of 2, and close nothing.
    drive(host, s, {flat_bar(T, 100.0), flat_bar(T + kHour, 99.0),
                    flat_bar(T + kDay, 97.0), flat_bar(T + kDay + kHour, 98.0),
                    flat_bar(T + 2 * kDay, 120.0)});
    REQUIRE(host.ledger.size() == 5);
    // Derived from rule 3, rule 13 and rule 16 (machine play); no TradingView reading
    REQUIRE(filled_bars(host, "hold") == std::vector<int>{0});
    // expectation corrected: 1 and 2 lost days, a close at 120 for 20 -> none,
    // no breach, and the unit is still held, because open lots don't count.
    CHECK(host.ledger[2].consecutive_loss_days == 0);
    CHECK(host.ledger[4].consecutive_loss_days == 0);
    CHECK(risk_events(host).empty());
    CHECK(filled_bars(host, kRiskLabel).empty());
    CHECK(host.net() == 0.0);
    CHECK(host.physical_position().signed_units == 1.0);
}

void open_loss_does_not_outweigh_a_closed_gain() {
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
    // The day has closed one trade, with 100 - 98 = 2 earned. The three units
    // it still holds are worth just less than those two on the tick of 100.
    // expectation corrected: one lost day, blocked, a close at 103 for 9 in all
    // -> no lost day, and three units still held, because open lots don't count.
    CHECK(host.native_risk_state().consecutive_loss_days == 0);
    CHECK(!host.native_risk_state().blocked);
    CHECK(filled_bars(host, kRiskLabel).empty());
    CHECK(host.net() == 2.0);
    CHECK(host.physical_position().signed_units == 3.0);
}

void a_day_that_only_buys_is_not_lost() {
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
    // (3 * 102.4) / 3 is one binary64 step above the closing tick.
    // expectation corrected: one lost day and a close on the next -> neither,
    // because the day closes no trade.
    REQUIRE(filled_bars(host, "three") == std::vector<int>{0});
    CHECK(host.native_risk_state().consecutive_loss_days == 0);
    CHECK(filled_bars(host, kRiskLabel).empty());
}

void a_lower_close_alone_loses_no_day() {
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
    const double thresholds[] = {100};
    const double ticks[] = {1, 4};
    host.set_price_tick_table(thresholds, ticks, 1);
    const Bar bars[] = {flat_bar(T, 104.0), flat_bar(T + kHour, 103.0),
                        flat_bar(T + kDay, 104.0)};
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    host.run(bars, 3, s.input_tf, s.script_tf, InputsMap{}, symbol);
    REQUIRE(host.native_state().kind == NativeLifecycleKind::Completed);
    REQUIRE(host.price_tick_table().tick_at(103.0) == 4.0);
    // The day ends at 103, one below the purchase, and closes no trade.
    // expectation corrected: one lost day and a close on the next -> neither.
    REQUIRE(filled_bars(host, "one") == std::vector<int>{0});
    CHECK(host.native_risk_state().consecutive_loss_days == 0);
    CHECK(filled_bars(host, kRiskLabel).empty());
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
        if (index == 4) (void)put(self, tx(10.0, "probe"));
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
    check_match_refusals(trial, {4});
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
    check_match_refusals(host, {1});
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
// The close calculation is the third evaluation point. Bar 1 OPENS at the
// running peak and closes 12 lower, so the drawdown does not exist at its
// open and does exist at its close:
//   bar 1 open  @ 100 : equity 100000, drawdown    0  (limit 1000: nothing)
//   bar 1 close @  88 : equity  98800, drawdown 1200  (>= 1000: breach)
// The probe the host submits in that same calculation is matched after it,
// so it is the very next opening — and it is refused. Nothing is refused
// earlier: the ledger the host itself reads at that calculation, before the
// close evaluation, is still open.
void drawdown_at_close_blocks_the_same_point() {
    auto s = risk_spec("l9-close-point");
    NativeRiskLimits limits;
    limits.max_drawdown = loss(1000.0);
    s.risk = limits;
    RiskHost host;
    host.rule = [](RiskHost& self, int index) {
        if (index == 0) (void)put(self, tx(100.0, "enter"));
        if (index >= 1) (void)put(self, tx(1.0, "probe"));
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
    // Measured at bar 1, not bar 2: the close of the bar the drawdown
    // appeared in.
    CHECK(fired[0].cursor.point.interval_index == 1);
    // "`cursor` is the point it was measured at" (include/pineforge/native_order.hpp):
    // the calculation, which is no corner of the bar's way.
    CHECK(fired[0].cursor.point.provenance == NativePriceProvenance::Calculation);
    CHECK(fired[0].cursor.point.path_phase == NativePathPhase::None);
    CHECK(filled_bars(host, "enter") == std::vector<int>{0});
    CHECK(filled_bars(host, "probe").empty());
    // The low on the way is no test: the block begins at the close, behind the
    // call of bar 1 (docs/pages/native-engine.md, "Risk limits").
    check_match_refusals(host, {1, 2});
    near(host.physical_position().signed_units, 100.0);
    REQUIRE(host.ledger.size() == 3);
    CHECK(!host.ledger[0].blocked);
    // expectation corrected: blocked -> open, for the same reason.
    CHECK(!host.ledger[1].blocked);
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

// "percent: of that opening equity", and the percent is divided by 100 first
// (docs/pages/native-engine.md, "Risk limits"). The day opens with 100. 7 / 100
// of it is the number just above 7, so a loss of 7 goes on. 57 / 100 of it is
// the number just below 57, and a loss of that number stops.
// expectation corrected: 100 * percent / 100 -> 100 * (percent / 100), because
// that is the form of every run recorded on TradingView with a loss of exactly
// the limit.
void a_daily_loss_in_percent_is_decided_by_the_last_bit() {
    const double above_43 = std::nextafter(43.0, 100.0);
    const struct { double percent, limit; int way; double goes_on, stops; } rows[] = {
        {7, std::nextafter(7.0, 8.0), 1, 93, std::nextafter(93.0, 0.0)},
        {7, std::nextafter(7.0, 8.0), -1, 107, std::nextafter(107.0, 200.0)},
        {57, std::nextafter(57.0, 0.0), 1, std::nextafter(above_43, 100.0), above_43},
    };
    for (const auto& row : rows) {
        for (const double price : {row.goes_on, row.stops}) {
            auto s = risk_spec("daily-loss-in-percent");
            s.initial_capital = 100;
            s.price_tick = 0; // these prices lie on no tick
            s.risk.emplace().max_intraday_loss = loss(row.percent, true);
            RiskHost host;
            host.rule = [&row](RiskHost& self, int index) {
                if (index == 0) (void)put(self, tx(row.way, "enter"));
            };
            drive(host, s, hourly({100, price}));
            const auto fired = risk_events(host);
            REQUIRE(fired.size() == (price == row.stops ? 1u : 0u));
            CHECK(host.native_risk_state().blocked == !fired.empty());
            if (fired.empty()) continue;
            CHECK(fired[0].kind == no::RiskLimitKind::MaxIntradayLoss);
            CHECK(fired[0].limit == row.limit && fired[0].observed == std::abs(100 - price));
        }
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
            (void)put(self, tx(-150.0, "turn"));
            (void)put(self, {no::ReverseTo{-50.0}, "target", ""});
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
    check_match_refusals(host, {1, 1});
    CHECK(host.applied_labels == (std::vector<std::string>{"enter", "trim", "part", "rest"}));
    near(host.physical_position().signed_units, 0.0);
}

// A size fixed at its call is asked there for its side and for the block as well, one
// sized at the match only at its fill (docs/pages/native-engine.md, "Placement-time
// admission"). First a sale from flat for 1000 at 100, where only longs may open. Then
// long 100 from 100 has lost 1200 at 88, so the day is stopped until midnight. At its
// last calculation 880 buy ten units at 88, and those could trade on the next day.
void a_size_fixed_at_its_call_is_asked_there() {
    for (const bool fixed : {true, false}) {
        const auto send = [&](RiskHost& self, no::Side side, double money) {
            const auto time = fixed ? no::SizeTime::AtAcceptance : no::SizeTime::AtMatch;
            const no::Request ten{no::Sized{side, no::CashValue{money}, time}, "ten", ""};
            if (fixed) expect_placement_refusal(self, ten);
            else (void)expect_acceptance(self, ten);
        };
        auto s = risk_spec("fixed-at-the-call", "60", "1800-1700");
        s.close_execution = NativeCloseExecution::NextEligiblePoint;
        s.allowed_open_directions = NativeOpenDirections::Long;
        NativeRiskLimits limits;
        limits.max_intraday_loss = loss(1000.0);
        limits.day_basis = NativeRiskDay::CalendarDayInTimezone;
        s.risk = limits;
        RiskHost host;
        host.rule = [&](RiskHost& self, int index) {
            if (index == 0) {
                send(self, no::Side::Short, 1000.0);
                (void)put(self, tx(100.0, "enter"));
            }
            if (index == 5) send(self, no::Side::Long, 880.0);
        };
        drive(host, s, midnight_tape());
        CHECK(filled_bars(host, "enter") == std::vector<int>{1});
        CHECK(refused_bars(host, no::MatchRejectReason::OpeningDirection)
              == (fixed ? std::vector<int>{} : std::vector<int>{1}));
        CHECK(filled_bars(host, "ten") == (fixed ? std::vector<int>{} : std::vector<int>{6}));
    }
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
// The former test_engine_risk drove the ADAPTER's strategy.risk.* rules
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
//       * MG14 (day key): the old adapter keyed the day on mday*100+month of
//         the chart timezone.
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
            if (index >= 1) (void)put(self, tx(1.0, "probe"));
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
        check_match_refusals(host, {2, 3});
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
                if (index == 2) (void)put(self, tx(probe, "probe"));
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
            check_match_refusals(host, {2});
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
            if (index == probe) (void)put(self, tx(1.0, "probe"));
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
        check_match_refusals(trial, {probe});
        CHECK(filled_bars(trial, "probe").empty());
    }
}

}  // namespace

int main() {
    test("a day that closes nothing", a_day_that_closes_nothing_is_not_lost);
    test("the first smaller open begins the day", first_smaller_open_begins_the_day);
    test("fees of the first open", opening_fees_count_as_a_loss);
    test("neutral-without-risk", neutral_without_risk);
    test("drawdown", drawdown_absolute_and_percent);
    test("intraday-loss", intraday_loss_absolute_and_percent);
    test("intraday-loss-opening-round", intraday_loss_counts_the_opening_round);
    test("hook-at-a-days-opening", the_hook_at_a_days_opening_sees_its_equity);
    test("opening-mark-threshold", opening_mark_does_not_evaluate_the_loss_threshold);
    test("flatten-and-block", flatten_and_block_issues_one_kernel_flatten);
    test("day-basis", intraday_block_lifts_by_day_basis);
    test("consecutive-loss-days", consecutive_loss_days_counts_realized_losses);
    test("losing-day-of-the-account", the_account_tells_a_lost_day);
    test("consecutive-loss-days-open-lot", consecutive_loss_days_ignore_open_lots);
    test("losing-day-closed-gain", open_loss_does_not_outweigh_a_closed_gain);
    test("losing-day-only-buys", a_day_that_only_buys_is_not_lost);
    test("losing-day-lower-close", a_lower_close_alone_loses_no_day);
    test("consecutive-loss-days-zero-result", consecutive_loss_days_resets_on_zero_result);
    test("consecutive-loss-days-gap", consecutive_loss_days_keeps_streak_across_days_without_bars);
    test("fills-per-day", fills_per_day_counts_and_resets);
    test("close-point", drawdown_at_close_blocks_the_same_point);
    test("drawdown-from-an-open-peak", drawdown_counts_from_an_open_peak);
    test("open-loss-recovers", recovered_open_loss_is_no_breach);
    test("short-percent-drawdown", short_percent_drawdown_uses_the_raised_peak);
    test("daily-loss-in-percent", a_daily_loss_in_percent_is_decided_by_the_last_bit);
    test("blocked-turn", blocked_turn_is_refused_whole);
    test("size-fixed-at-its-call", a_size_fixed_at_its_call_is_asked_there);
    test("configuration", configuration_is_validated);
    test("twin-adapter-risk-halts", twin_of_adapter_risk_halts);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
