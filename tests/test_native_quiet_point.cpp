// Compare the same driver points with and without empty order collection.
//
// A quiet point still opens a budget, sets the rate and marks the position.
// Only a reply after the closing calculation reuses its tick. Eight witnesses:
//
//   1. Randomized runs with the short-cut on and off
//      (NativeExecutionConsumer::set_quiet_point_match), each configuration on
//      fresh hosts, must agree on every value: the continuation hash at every
//      bar and every applied fill, the broker and stream hashes, every fill's
//      event, book, equity, lots and rows, every trade with its excursions,
//      every open lot's excursions, every event's kind and ordinal (driver
//      points included), and the hosts' own counters. K3's randomized books
//      (1 to 100 live requests; every intrabar path; calculate-on-fills, the
//      quantizing grid and every-modeled-point recalculation, whose budgets
//      read the point epochs; and PERF-L1's guards off) and PERF-L2's hosts
//      (fee forms, account FX, a stepping FX curve under the margin model,
//      stream driving, host-owned excursions).
//   2. The count: on a host that places nothing, every driver point the run
//      records skips collection with the short-cut on (quiet_points() equals
//      the run's driver-point events), and runs collection with it off
//      (quiet_points() is zero); the randomized runs take it too.
//   3. A margin model with a changing rate still has quiet points.
//   4. After one buy the host sends nothing. A margin call still trades at
//      the low that finds the shortage.
//   5. A run looks at its own limits at a bar's open, at its close and behind a
//      fill, so a bar beside limits is as quiet as one without them. Red while
//      a run with limits walked every bar.
//   6. The randomized hosts of 1 beside limits that some of the runs reach.
//   7. A live print at which nothing can trade is quiet beside an order that waits, and so
//      is the opening of an interval without a print. Red while each of them opened a round.
//   8. The randomized hosts of 1 on live prints, on the ticks and between them, with
//      intervals that pass without one.
//   9. The randomized books of 1 whose program hears of its fills at the next price. The walk
//      itself has a short way for such a step, and the switch turns that off as well: no band is
//      drawn. Red while the walk took no notice of the switch.
//
// Source-free: this TU runs in the kernel-only profile.
#include "../src/native_execution_consumer.hpp"
#include "native_run_outcome_compare.hpp"

#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pineforge;

namespace {
using k3_book::BookConfig;
using k3_book::Path;
using outcome_compare::Tally;

Tally tally;
#define CHECK(condition) OUTCOME_CHECK(tally, condition)

struct Switches {
    bool quiet = true;
    bool guards = true;
};

void apply(NativeStrategyHost& host, Switches switches) {
    auto& consumer = NativeExecutionConsumer::bound(host);
    consumer.set_quiet_point_match(switches.quiet);
    consumer.set_point_guards(switches.guards);
}

std::uint64_t quiet_points(const NativeStrategyHost& host) {
    return NativeExecutionConsumer::bound(host).quiet_points();
}

class SwitchedBookHost final : public k3_book::BookHost {
public:
    SwitchedBookHost(const BookConfig& config, Switches switches) : BookHost(config) {
        apply(*this, switches);
    }
};

class SwitchedFusedHost final : public l2_fused::FusedHost {
public:
    SwitchedFusedHost(const l2_fused::Config& config, Switches switches) : FusedHost(config) {
        apply(*this, switches);
    }
};

// Places nothing: nothing is ever live, so every driver point is quiet.
class IdleHost final : public NativeStrategyHost {
public:
    explicit IdleHost(Switches switches) { apply(*this, switches); }
    std::vector<std::uint64_t> trace;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        trace.push_back(native_continuation_hash());
    }
};

// Keep the fixture's trade, equity and event comparisons, but let only the
// account trade after the first buy. No random replies or refusals.
class MarginHost final : public l2_fused::FusedHost {
public:
    using FusedHost::FusedHost;
    std::vector<native_order::MarginCallEvent> calls;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& at) override {
        last_close_ = bar.close;
        if (at.coordinate.interval_index == 0) {
            const auto buy = submit({native_order::Transact{10}, "buy", ""});
            CHECK(buy.status == native_order::SubmitStatus::Accepted);
        }
        outcome.trace.push_back(native_continuation_hash());
    }
    void on_native_applied(const native_order::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) override {
        outcome.trace.push_back(native_continuation_hash());
    }
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView&) const override {
        return NativePrecommitVerdict::Admit;
    }
    void on_native_margin_call(const native_order::MarginCallEvent& call) override {
        calls.push_back(call);
    }
};

// Ten units from the first calculation on, and a sale far above them. An order always
// waits then, so only a bar that passes as a whole is quiet.
class HoldingHost final : public NativeStrategyHost {
public:
    explicit HoldingHost(Switches switches) { apply(*this, switches); }
    std::vector<std::uint64_t> quiet; // the points so far, at each calculation
    std::vector<double> peaks;        // the highest equity there
    void on_native_bar(const Bar&, const NativeDecisionContext& at) override {
        quiet.push_back(quiet_points(*this));
        peaks.push_back(native_risk_state().peak_equity);
        if (at.coordinate.interval_index != 0) return;
        native_order::Request sale{native_order::Transact{-10}, "far", ""};
        sale.trigger = native_order::Limit{1000};
        for (const auto& request : {native_order::Request{native_order::Transact{10}, "buy", ""}, sale})
            CHECK(submit(request).status == native_order::SubmitStatus::Accepted);
    }
};

std::vector<native_order::NativeRiskEvent> risk_stops(const NativeStrategyHost& host) {
    std::vector<native_order::NativeRiskEvent> stops;
    for (const auto& event : host.native_events(0)) {
        if (!event.command) continue;
        if (const auto* stop = std::get_if<native_order::NativeRiskEvent>(&*event.command))
            stops.push_back(*stop);
    }
    return stops;
}

enum class Recalc { Default, EveryModeledPoint };

struct BookRun {
    k3_book::Outcome outcome;
    std::uint64_t excursions = 0;
    std::uint64_t quiet = 0;
};

BookRun run_book(const BookConfig& config, Recalc recalc, Switches switches) {
    const k3_book::Tape tape = k3_book::make_tape(config);
    NativeRunSpec spec = k3_book::make_spec(config, tape);
    outcome_compare::walk_lower_bars(spec);
    if (recalc == Recalc::EveryModeledPoint) {
        spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
    }
    SwitchedBookHost host(config, switches);
    BookRun run;
    if (host.configure_native(spec).status != NativeSetupStatus::Applied) {
        run.outcome.error = "configure_native refused the spec";
        return run;
    }
    host.run(tape.bars.data(), static_cast<int>(tape.bars.size()));
    outcome_compare::finish(host);
    run.outcome = host.outcome;
    run.excursions = outcome_compare::excursion_digest(host, tape.bars.back().close);
    run.quiet = quiet_points(host);
    return run;
}

long book_quiet_total = 0;

void books_match_the_full_path() {
    int runs = 0;
    std::uint64_t seed = 61001;
    for (const int live : {1, 4, 12, 40, 100}) {
        for (const Path path : {Path::None, Path::Synthesized, Path::Lower}) {
            for (int variant = 0; variant < 5; ++variant) {
                BookConfig config;
                config.seed = seed++;
                config.live = live;
                config.bars = live >= 40 ? 25 : 60;
                config.path = path;
                config.calc_on_fills = variant == 1;
                config.quantize = variant == 2;
                const Recalc recalc = variant == 3 ? Recalc::EveryModeledPoint : Recalc::Default;
                // Variant 4 runs both computations with PERF-L1's guards off.
                const bool guards = variant != 4;
                const BookRun quick = run_book(config, recalc, {true, guards});
                const BookRun full = run_book(config, recalc, {false, guards});
                bool equal = outcome_compare::same(tally, quick.outcome, full.outcome);
                CHECK(quick.excursions == full.excursions);
                equal = equal && quick.excursions == full.excursions;
                CHECK(full.quiet == 0);
                book_quiet_total += static_cast<long>(quick.quiet);
                if (!equal) outcome_compare::describe(config, guards ? "" : "guards=off");
                ++runs;
            }
        }
    }
    std::printf("k3 books: %d configurations, %ld points matched by the short-cut\n", runs,
                book_quiet_total);
    // K3's books keep their working requests topped up, so few points are
    // quiet; the idle runs below take every point.
    CHECK(book_quiet_total > 400);
}

void fused_hosts_match_the_full_path() {
    int runs = 0;
    long quiet_total = 0;
    for (const auto& config : outcome_compare::fused_configs(62001)) {
        SwitchedFusedHost quick_host(config, {true, true});
        SwitchedFusedHost full_host(config, {false, true});
        const auto quick = outcome_compare::run_fused(quick_host, config, outcome_compare::as_is);
        const auto full = outcome_compare::run_fused(full_host, config, outcome_compare::as_is);
        if (!outcome_compare::same(tally, quick, full)) outcome_compare::describe(config, "");
        CHECK(quiet_points(full_host) == 0);
        // expectation corrected: 0 -> >0 for margin with a curve, because
        // neither a margin look nor a rate change needs matching.
        CHECK(quiet_points(quick_host) > 0);
        quiet_total += static_cast<long>(quiet_points(quick_host));
        ++runs;
    }
    std::printf("l2 hosts: %d configurations, %ld points matched by the short-cut\n", runs,
                quiet_total);
}

void idle_runs_are_all_quiet() {
    int runs = 0;
    for (const Path path : {Path::None, Path::Synthesized, Path::Lower}) {
        for (const bool every_point : {false, true}) {
            BookConfig config;
            config.seed = 63001 + static_cast<std::uint64_t>(runs);
            config.bars = 40;
            config.path = path;
            const k3_book::Tape tape = k3_book::make_tape(config);
            NativeRunSpec spec = k3_book::make_spec(config, tape);
            outcome_compare::walk_lower_bars(spec);
            if (every_point) spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
            IdleHost quick({true, true});
            IdleHost full({false, true});
            for (IdleHost* host : {&quick, &full}) {
                CHECK(host->configure_native(spec).status == NativeSetupStatus::Applied);
                host->run(tape.bars.data(), static_cast<int>(tape.bars.size()));
                CHECK(host->native_state().kind == NativeLifecycleKind::Completed);
            }
            std::uint64_t driver_points = 0;
            for (const auto& event : quick.native_events(0)) {
                if (event.kind == NativeEventKind::Driver) ++driver_points;
            }
            // Witness 2: every recorded driver point, and only with it on.
            CHECK(driver_points >= 4 * tape.bars.size());
            CHECK(quiet_points(quick) == driver_points);
            CHECK(quiet_points(full) == 0);
            CHECK(quick.trace == full.trace);
            CHECK(quick.native_continuation_hash() == full.native_continuation_hash());
            CHECK(quick.broker_state_hash() == full.broker_state_hash());
            CHECK(quick.native_events(0).size() == full.native_events(0).size());
            ++runs;
        }
    }
    std::printf("idle runs: %d configurations, every driver point quiet\n", runs);
}

void lone_margin_call_matches_the_full_path() {
    constexpr auto start = l2_fused::kT0;
    constexpr auto step = 5 * l2_fused::kMinute;
    const Bar bars[] = {{100, 100, 100, 100, 1, start},
                        {100, 100, 100, 100, 1, start + step},
                        {90, 90, 80, 80, 1, start + 2 * step},
                        {79, 79, 79, 79, 1, start + 3 * step}};
    const NativeFxCurve curve{{start, start + step, start + 2 * step, start + 3 * step},
                              {1, 1.125, 1.5, 1.25}};
    // At 80 the ten units need 600 against 900 - 50 - 300 = 550. The call's own
    // fee of 50 is missing as well, so it sells 4 * (50 + 50) / 60 = 6 whole units.
    // The 900 - 50 - 50 - 6 * 30 = 620 left cover the other four:
    // 620 - 4 * 30 = 500 against 4 * 60 = 240.
    l2_fused::Config config;
    config.margin = true;
    config.fx = l2_fused::Fx::Curve;
    config.fee_kind = NativeFeeKind::CashPerExecution;
    config.fee_value = 50;
    auto spec = l2_fused::make_spec(config, {});
    spec.quantity_grid = 1;
    MarginHost quick(config), full(config);
    for (auto* host : {&quick, &full}) {
        apply(*host, {host == &quick, true});
        CHECK(host->configure_native(spec).status == NativeSetupStatus::Applied);
        CHECK(host->configure_native_fx_curve(curve).status == NativeSetupStatus::Applied);
        host->run(bars, 4);
        outcome_compare::finish(*host);
        CHECK(host->outcome.completed);
    }
    CHECK(quiet_points(quick) > 0);
    CHECK(quiet_points(full) == 0);
    const auto n = quick.calls.size();
    const auto& q = quick.outcome;
    const auto& f = full.outcome;
    const bool aligned = n > 0 && n == full.calls.size() && q.trades > 0 && q.trades == f.trades
        && q.events > 0 && q.events == f.events;
    CHECK(aligned);
    if (!aligned) {
        std::fprintf(stderr, "NOT COMPARED: expected equal nonzero counts (quick/full): "
                     "calls %zu/%zu, trades %d/%d, events %zu/%zu\n",
                     n, full.calls.size(), q.trades, f.trades, q.events, f.events);
        return;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const auto& a = quick.calls[i];
        const auto& b = full.calls[i];
        CHECK(a.units == b.units);
        CHECK(a.fill_price == b.fill_price);
        CHECK(a.bar_time_ms == b.bar_time_ms);
    }
    // expectation corrected: a last call at the next open -> the one call at the
    // low, because it sells the whole shortage and "a margin call trades at once"
    // (docs/pages/native-engine.md).
    CHECK(n == 1);
    // expectation corrected: 3 -> 6, because the call covers its own fee too:
    // 4 * (50 + 50) / 60 and not 4 * 50 / 60.
    // Source: docs/pages/native-engine.md: "A fee per order is added to the missing money."
    CHECK(full.calls.back().units == 6);
    CHECK(full.calls.back().bar_time_ms == bars[2].timestamp);
    CHECK(full.calls.back().fill_price == bars[2].low);
    outcome_compare::same(tally, q, f);
}

// Ten units from 100 are worth 10 a point. The highest equity is the 20 of the close at
// 102 and not the 80 of the high before it. The run may lose 100 from there: the low at 92
// is only passed, and the next close at 92 is the first look that finds 20 + 80 lost.
void limits_leave_a_bar_quiet() {
    constexpr auto start = l2_fused::kT0;
    constexpr auto step = 5 * l2_fused::kMinute;
    const Bar bars[] = {{100, 100, 100, 100, 1, start},
                        {100, 100, 100, 100, 1, start + step},
                        {100, 108, 97, 102, 1, start + 2 * step},
                        {102, 103, 98, 99, 1, start + 3 * step},
                        {99, 99, 92, 93, 1, start + 4 * step},
                        {93, 93, 90, 92, 1, start + 5 * step},
                        {92, 92, 92, 92, 1, start + 6 * step}};
    l2_fused::Config config;
    config.fee_value = 0;
    auto spec = l2_fused::make_spec(config, {}); // with a million
    HoldingHost quick({true, true}), full({false, true}), unlimited({true, true});
    for (auto* host : {&unlimited, &quick, &full}) {
        CHECK(host->configure_native(spec).status == NativeSetupStatus::Applied);
        host->run(bars, 7);
        CHECK(host->native_state().kind == NativeLifecycleKind::Completed);
        spec.risk.emplace().max_drawdown = NativeLossLimit{100}; // for the next two
    }
    const double kept = 1.0e6, best = kept + 20;
    const std::vector<double> peaks{kept, kept, kept, best, best, best, best};
    for (const auto* host : {&quick, &full}) {
        CHECK(host->peaks == peaks);
        const auto stops = risk_stops(*host);
        CHECK(stops.size() == 1);
        if (stops.size() != 1) continue;
        CHECK(stops[0].limit == 100);
        CHECK(stops[0].observed == 100);
        CHECK(stops[0].cursor.point.interval_index == 5);
    }
    CHECK(unlimited.quiet.size() == 7 && unlimited.quiet.back() > unlimited.quiet[1]);
    CHECK(quick.quiet == unlimited.quiet);
    CHECK(quiet_points(full) == 0);
}

// The limits are money or a percent, close what is held or don't, and count both kinds of
// a day. Midnight in New York falls into each run.
void limits_match_the_full_path() {
    int runs = 0;
    std::size_t stops = 0;
    for (const auto& config : outcome_compare::fused_configs(64001)) {
        const int variant = runs++ % 4;
        const bool percent = variant % 2 != 0;
        const auto limited = [&](NativeRunSpec& spec) {
            const auto most = [&](double money) {
                return NativeLossLimit{percent ? money / spec.initial_capital * 100 : money, percent};
            };
            NativeRiskLimits risk;
            if (variant != 2) risk.max_intraday_loss = most(25);
            if (variant >= 2) risk.max_drawdown = most(60);
            if (variant == 0) risk.max_consecutive_loss_days = 1;
            if (variant == 3) risk.max_fills_per_day = 12;
            if (variant < 2) risk.day_basis = NativeRiskDay::CalendarDayInTimezone;
            if (percent) risk.action = NativeRiskAction::FlattenAndBlock;
            spec.risk = risk;
            spec.timezone = "America/New_York";
        };
        SwitchedFusedHost quick_host(config, {true, true});
        SwitchedFusedHost full_host(config, {false, true});
        const auto quick = outcome_compare::run_fused(quick_host, config, limited);
        const auto full = outcome_compare::run_fused(full_host, config, limited);
        if (!outcome_compare::same(tally, quick, full)) outcome_compare::describe(config, "limits");
        CHECK(quiet_points(full_host) == 0);
        CHECK(quiet_points(quick_host) > 0);
        stops += risk_stops(quick_host).size();
    }
    std::printf("limits: %d configurations, %zu stops\n", runs, stops);
    CHECK(stops > 0);
}

// The first of six prints buys the ten units. At the other five nothing can trade, nor at the
// opening of the interval behind them, which passes without a print.
void prints_beside_a_waiting_order_are_quiet() {
    constexpr auto start = l2_fused::kT0;
    constexpr auto step = 5 * l2_fused::kMinute;
    const Bar before{100, 100, 100, 100, 1, start};
    l2_fused::Config config;
    config.fee_value = 0;
    HoldingHost quick({true, true}), full({false, true});
    for (auto* host : {&quick, &full}) {
        CHECK(host->configure_native(l2_fused::make_spec(config, {})).status == NativeSetupStatus::Applied);
        CHECK(host->stream_begin(&before, 1, "5", "5"));
        std::vector<std::uint64_t> points; // behind each print
        for (const double price : {100.0, 101.0, 99.0, 103.0, 103.0, 98.0}) {
            const std::uint64_t number = points.size() + 1;
            const auto time = start + step + static_cast<std::int64_t>(number);
            CHECK(host->stream_push_tick({time, number, price, 1}));
            points.push_back(quiet_points(*host));
        }
        CHECK(host->physical_position().signed_units == 10);
        CHECK(points.back() - points.front() == (host == &quick ? 5u : 0u));
        CHECK(host->stream_advance_time(start + 3 * step));
        CHECK((quiet_points(*host) > points.back()) == (host == &quick));
        CHECK(host->stream_end());
    }
    CHECK(quick.native_continuation_hash() == full.native_continuation_hash());
    CHECK(quick.broker_state_hash() == full.broker_state_hash());
}

// A tape behind its first two bars as live prints, four to a minute and two of three beside
// their tick. Every seventh bar passes without one.
template <class Host, class Config, class Tape>
std::uint64_t compare_prints(const Config& config, const Tape& tape, const NativeRunSpec& spec) {
    Host quick(config, {true, true}), full(config, {false, true});
    for (auto* host : {&quick, &full}) {
        CHECK(host->configure_native(spec).status == NativeSetupStatus::Applied);
        bool ok = host->stream_begin(tape.bars.data(), 2, "5", "5");
        std::uint64_t number = 0;
        for (std::size_t minute = 10; minute < tape.minutes.size(); ++minute) {
            if (minute / 5 % 7 == 6) continue;
            const Bar& bar = tape.minutes[minute];
            auto time = bar.timestamp;
            for (const double price : {bar.open, bar.high, bar.low, bar.close}) {
                const double beside = 0.1 * static_cast<double>(number % 3); // the tick is 0.25
                ok = ok && host->stream_push_tick({time, ++number, price + beside, 1});
                time += l2_fused::kMinute / 4;
            }
        }
        if (ok) host->stream_end();
        outcome_compare::finish(*host);
    }
    const double last = tape.bars.back().close;
    const auto quick_excursions = outcome_compare::excursion_digest(quick, last);
    const auto full_excursions = outcome_compare::excursion_digest(full, last);
    CHECK(quick_excursions == full_excursions);
    if (!outcome_compare::same(tally, quick.outcome, full.outcome) || quick_excursions != full_excursions)
        outcome_compare::describe(config, "live prints");
    CHECK(quiet_points(full) == 0);
    return quiet_points(quick);
}

void live_prints_match_the_full_path() {
    int runs = 0;
    std::uint64_t quiet = 0, seed = 65001;
    for (const int live : {1, 4, 12}) {
        for (int variant = 0; variant < 5; ++variant) {
            BookConfig config;
            config.seed = seed++;
            config.live = live;
            config.bars = 60;
            config.calc_on_fills = variant == 1;
            config.quantize = variant == 2 || variant == 3;
            const auto tape = k3_book::make_tape(config);
            auto spec = k3_book::make_spec(config, tape);
            if (variant == 3) spec.grid_rounding = NativeGridRounding::Directional;
            if (variant == 4) spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
            quiet += compare_prints<SwitchedBookHost>(config, tape, spec);
            ++runs;
        }
    }
    // Smaller bars have no part in live prints, and a run with a rate curve takes none.
    for (const auto& config : outcome_compare::fused_configs(66001)) {
        if (config.path != l2_fused::Path::None || config.fx == l2_fused::Fx::Curve) continue;
        const auto tape = l2_fused::make_tape(config);
        quiet += compare_prints<SwitchedFusedHost>(config, tape, l2_fused::make_spec(config, tape));
        ++runs;
    }
    std::printf("live prints: %d configurations, %llu points matched by the short-cut\n", runs,
                static_cast<unsigned long long>(quiet));
    CHECK(quiet > 0);
}

void steps_match_the_full_path() {
    int runs = 0;
    std::uint64_t seed = 67001, drawn = 0;
    const auto told_later = [](NativeRunSpec& spec) { spec.order_rules.fills_told_at_next_price = true; };
    const auto bands = [](const NativeStrategyHost& host) {
        return NativeExecutionConsumer::bound(host).order_link()->bands_drawn();
    };
    for (const int live : {1, 4, 12}) {
        for (const Path path : {Path::None, Path::Synthesized, Path::Lower}) {
            for (const bool on_fills : {false, true}) {
                BookConfig config;
                config.seed = seed++;
                config.live = live;
                config.bars = 60;
                config.path = path;
                config.calc_on_fills = on_fills;
                SwitchedBookHost quick_host(config, {true, true}), full_host(config, {false, true});
                const auto quick = outcome_compare::run_book(quick_host, config, told_later);
                const auto full = outcome_compare::run_book(full_host, config, told_later);
                if (!outcome_compare::same(tally, quick, full)) outcome_compare::describe(config, "one step");
                if (bands(full_host) != 0) outcome_compare::describe(config, "a band on the full path");
                CHECK(bands(full_host) == 0);
                drawn += bands(quick_host);
                ++runs;
            }
        }
    }
    std::printf("one step from price to price: %d configurations, %llu bands on the short ways\n", runs,
                static_cast<unsigned long long>(drawn));
    CHECK(drawn > 0);
}

}  // namespace

int main() {
    books_match_the_full_path();
    fused_hosts_match_the_full_path();
    idle_runs_are_all_quiet();
    lone_margin_call_matches_the_full_path();
    limits_leave_a_bar_quiet();
    limits_match_the_full_path();
    prints_beside_a_waiting_order_are_quiet();
    live_prints_match_the_full_path();
    steps_match_the_full_path();
    if (tally.failures != 0) {
        std::fprintf(stderr, "test_native_quiet_point: %d failure(s) in %ld checks\n",
                     tally.failures, tally.checks);
        return 1;
    }
    std::printf("test_native_quiet_point: ok (%ld checks)\n", tally.checks);
    return 0;
}
