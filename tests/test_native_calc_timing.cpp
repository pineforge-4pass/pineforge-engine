// Native calculation timing for a bare NativeStrategyHost: the
// NativeCalculationTrigger cadence, the OrderFill cascade and its per-point
// bound, the EveryModeledPoint tick cadence, the lower-timeframe sub-bar
// hook, the OpenOnly bar-open view and the partial-bar accessor.
//
// Witnesses, all independent of the feature under test:
//   1. the BarClose default delivers exactly the callback sequence, the fills
//      and the continuation hash a clean b01ef03 build delivers, and drives
//      zero recalculations;
//   2. BarCloseAndFills: a host that refills on its own fill produces the
//      cascade entry -> applied -> recalculate -> execute -> applied ... in
//      that order, and max_recalculations_per_point = 2 stops it after two
//      recalculations while the third fill is still applied and delivered;
//   3. EveryModeledPoint: one Tick per nonclosing halt in batch and one
//      per observed print in a stream, with one closing call per chart bar
//      and current_partial_bar() tracking the
//      bar so far up to that cursor;
//   4. on_native_sub_bar fires once per retained lower-timeframe sub-bar and
//      never for a plain confirmed or synthesized path;
//   5. OpenOnly hands the bar-open callback H = L = C = open and volume 0
//      while the applied and close callbacks keep the complete bar, and the
//      fills are exactly the ones Complete books;
//   6. recalculations record no report point: under KernelRecorded the curve
//      still has one point per script bar;
//   7. a default spec hashes to the pre-L5 continuation constant;
//
// This TU is source-free and runs in the kernel-only profile.

#include "native_calc_timing_fixture.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using namespace l5_fixture;

// ---- 1. the BarClose default surface --------------------------------------

// The cadence folds into the run-spec fold only once the trigger or the
// open-bar view is non-default, so a BarClose spec folds exactly the pre-L5
// fields. That is pinned as native_run_spec_digest() and not as a continuation
// hash: the continuation identity also folds the run's resolved timezone
// identity, which since R5 lane E23 is the zone's CONTENT rather than the
// host's paths — portable across hosts, but a raw constant would still pin the
// installed tzdata release. Observed on THIS tree for base_spec("native-calc-timing");
// it guards the fold's field list and order, while the neutrality claim is the
// equalities in test_bar_close_default — including the callback log, the book
// and the recalculation counters, which are the pre-L5 contract itself.
constexpr std::uint64_t kDefaultSpecDigest = 12300031127478902007ull;

class DefaultHost final : public NativeStrategyHost {
public:
    std::vector<std::string> log;
    int bars = 0;

    void on_native_bar_open(const Bar& bar, const NativeDecisionContext&) override {
        log.push_back("open@" + stamp(bar.timestamp) + " " + fmt(bar.open) + "/"
                      + fmt(bar.high) + "/" + fmt(bar.low) + "/" + fmt(bar.close));
    }
    void on_native_applied(const native_order::ExecutionAppliedEvent& applied,
                           const NativeDecisionContext&) override {
        log.push_back("applied#" + std::to_string(static_cast<unsigned long long>(applied.ordinal))
                      + " px=" + fmt(applied.resolved_price)
                      + " t=" + stamp(applied.effective_time_ms()));
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        ++bars;
        log.push_back("bar@" + stamp(bar.timestamp));
        if (bars == 1) submit_market({order_action::Transact{1.0}, "e", ""});
        if (bars == 4) submit_market({execution::Flatten{}, "x", ""});
    }
};

void test_bar_close_default() {
    scenario = "BarClose default";
    const auto bars = minute_bars(6);
    DefaultHost host;
    CHECK(host.configure_native(base_spec("native-calc-timing")).status
          == NativeSetupStatus::Applied);
    const auto ready_identity = host.native_continuation_hash();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());

    const std::vector<std::string> want = {
        "open@0 100.0000/102.0000/99.0000/101.0000",
        "bar@0",
        "open@60000 101.0000/103.0000/100.0000/102.0000",
        "applied#8 px=101.0000 t=60000",
        "bar@60000",
        "open@120000 102.0000/104.0000/101.0000/103.0000",
        "bar@120000",
        "open@180000 103.0000/105.0000/102.0000/104.0000",
        "bar@180000",
        "open@240000 104.0000/106.0000/103.0000/105.0000",
        "applied#26 px=104.0000 t=240000",
        "bar@240000",
        "open@300000 105.0000/107.0000/104.0000/106.0000",
        "bar@300000",
    };
    report_log(host.log, want);
    CHECK(host.log == want);
    CHECK(host.physical_position().lot_count == 0);
    CHECK(host.closed_trade_count() == 1);
    // The default cadence drives no recalculation at all: every calculation
    // of the run is the script bar's own.
    CHECK(host.native_recalculation_count() == 0);
    CHECK(host.native_recalculations_skipped() == 0);
    // 7. hash neutrality against the pre-L5 tip, stated portably.
    const auto base = base_spec("native-calc-timing");
    const auto digest = native_run_spec_digest(base);
    if (digest != kDefaultSpecDigest) {
        std::printf("  spec digest %llu, pinned %llu\n",
                    static_cast<unsigned long long>(digest),
                    static_cast<unsigned long long>(kDefaultSpecDigest));
    }
    CHECK(digest == kDefaultSpecDigest);

    // Spelling all three cadence fields out at their defaults folds nothing,
    // and the recalculation bound is inert while the cadence is BarClose.
    auto stated = base;
    stated.calculation = NativeCalculationTrigger::BarClose;
    stated.max_recalculations_per_point = 8;
    stated.open_bar_view = NativeOpenBarView::Complete;
    stated.exact_waypoint_execution = false;
    CHECK(native_run_spec_digest(stated) == kDefaultSpecDigest);
    auto bound_only = base;
    bound_only.max_recalculations_per_point = 3;
    CHECK(native_run_spec_digest(bound_only) == kDefaultSpecDigest);

    // Moving the trigger, or the open-bar view on its own, is what moves it.
    auto moved = base;
    moved.calculation = NativeCalculationTrigger::BarCloseAndFills;
    CHECK(native_run_spec_digest(moved) != kDefaultSpecDigest);
    auto open_only = base;
    open_only.open_bar_view = NativeOpenBarView::OpenOnly;
    CHECK(native_run_spec_digest(open_only) != kDefaultSpecDigest);

    // The same three facts at run level, compared between runs in this process
    // so no continuation constant is needed: the restated defaults reproduce
    // this run's callback log and identity, and the opted-in spec cannot share
    // that identity.
    DefaultHost restated;
    CHECK(restated.configure_native(stated).status == NativeSetupStatus::Applied);
    CHECK(restated.native_continuation_hash() == ready_identity);
    restated.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
                 MagnifierDistribution::ENDPOINTS);
    CHECK(restated.last_error().empty());
    CHECK(restated.log == want);
    CHECK(restated.native_recalculation_count() == 0);
    CHECK(restated.native_recalculations_skipped() == 0);
    CHECK(restated.native_continuation_hash() == host.native_continuation_hash());

    DefaultHost opted;
    CHECK(opted.configure_native(moved).status == NativeSetupStatus::Applied);
    opted.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
              MagnifierDistribution::ENDPOINTS);
    CHECK(opted.last_error().empty());
    CHECK(opted.native_continuation_hash() != host.native_continuation_hash());

    auto exact = base;
    exact.exact_waypoint_execution = true;
    static_assert(PINEFORGE_HAS_EXACT_WAYPOINT_EXECUTION_V1 == 1);
    CHECK(native_run_spec_digest(exact) != kDefaultSpecDigest);
    auto invalid = exact;
    invalid.calculation = static_cast<NativeCalculationTrigger>(99);
    CHECK(validate_native_run_spec(invalid).error == NativeRunSpecError::UnknownCalculationTrigger);
    DefaultHost waypoints;
    CHECK(waypoints.configure_native(exact).status == NativeSetupStatus::Applied);
    CHECK(waypoints.native_continuation_hash() != ready_identity);
    waypoints.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
                  MagnifierDistribution::ENDPOINTS);
    CHECK(waypoints.last_error().empty());
    CHECK(waypoints.native_continuation_hash() != host.native_continuation_hash());
}

// The BarClose calculation reaches on_native_recalculate too, and its default
// forwarding is what a host that never overrode it already sees.
class RoutedHost final : public NativeStrategyHost {
public:
    std::vector<std::string> log;
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               NativeCalculationReason reason,
                               const native_order::ExecutionAppliedEvent* cause) override {
        log.push_back("recalc reason=" + std::to_string(static_cast<int>(reason))
                      + " cause=" + (cause ? "yes" : "no")
                      + " t=" + stamp(ctx.coordinate.effective_time_ms));
        NativeStrategyHost::on_native_recalculate(bar, ctx, reason, cause);
    }
    int forwarded = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override { ++forwarded; }
};

void test_every_calculation_is_routed() {
    scenario = "calculation routing";
    const auto bars = minute_bars(3);
    RoutedHost host;
    CHECK(host.configure_native(base_spec("native-calc-routing")).status
          == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    const std::vector<std::string> want = {
        "recalc reason=0 cause=no t=60000",
        "recalc reason=0 cause=no t=120000",
        "recalc reason=0 cause=no t=180000",
    };
    report_log(host.log, want);
    CHECK(host.log == want);
    CHECK(host.forwarded == 3);
}

// ---- 2. the fill cascade and its per-point bound ---------------------------

class CascadeHost final : public NativeStrategyHost {
public:
    std::vector<std::string> log;
    int bars = 0;
    double target_units = 4.0;

    void on_native_applied(const native_order::ExecutionAppliedEvent& applied,
                           const NativeDecisionContext&) override {
        log.push_back("applied#" + std::to_string(static_cast<unsigned long long>(applied.ordinal))
                      + " px=" + fmt(applied.resolved_price));
    }
    void on_native_recalculate(const Bar&, const NativeDecisionContext&,
                               NativeCalculationReason reason,
                               const native_order::ExecutionAppliedEvent* cause) override {
        if (reason == NativeCalculationReason::BarClose) {
            if (++bars == 1) submit_market({order_action::Transact{1.0}, "seed", ""});
            return;
        }
        CHECK(reason == NativeCalculationReason::OrderFill);
        CHECK(cause != nullptr);
        log.push_back("recalc cause#"
                      + std::to_string(cause ? static_cast<unsigned long long>(cause->ordinal) : 0ull)
                      + " units=" + fmt(physical_position().signed_units));
        if (std::abs(physical_position().signed_units) >= target_units) return;
        const auto submitted = submit_market({order_action::Transact{1.0}, "refill", ""});
        CHECK(submitted.handle.has_value());
        if (!submitted.handle) return;
        const auto outcome = execute_current({*submitted.handle,
                                              NativeCurrentPriceRule::AsPresented});
        CHECK(std::holds_alternative<native_order::ExecutionAppliedEvent>(outcome));
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

void test_fill_cascade() {
    scenario = "BarCloseAndFills cascade";
    const auto bars = minute_bars(4);
    auto spec = base_spec("native-calc-cascade");
    spec.calculation = NativeCalculationTrigger::BarCloseAndFills;

    // (a) a budget the host's own rule never reaches.
    CascadeHost wide;
    CHECK(wide.configure_native(spec).status == NativeSetupStatus::Applied);
    wide.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(wide.last_error().empty());
    const std::vector<std::string> want_wide = {
        "applied#8 px=101.0000",
        "recalc cause#8 units=1.0000",
        "applied#11 px=101.0000",
        "recalc cause#11 units=2.0000",
        "applied#14 px=101.0000",
        "recalc cause#14 units=3.0000",
        "applied#17 px=101.0000",
        "recalc cause#17 units=4.0000",
    };
    report_log(wide.log, want_wide);
    CHECK(wide.log == want_wide);
    CHECK(same(wide.physical_position().signed_units, 4.0));
    CHECK(wide.native_recalculation_count() == 4);
    CHECK(wide.native_recalculations_skipped() == 0);

    // (b) the same rule against a two-recalculation budget: the third fill is
    // still applied and still delivered, it just drives no calculation.
    auto bounded_spec = spec;
    bounded_spec.max_recalculations_per_point = 2;
    CascadeHost bounded;
    CHECK(bounded.configure_native(bounded_spec).status == NativeSetupStatus::Applied);
    bounded.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
                MagnifierDistribution::ENDPOINTS);
    CHECK(bounded.last_error().empty());
    const std::vector<std::string> want_bounded = {
        "applied#8 px=101.0000",
        "recalc cause#8 units=1.0000",
        "applied#11 px=101.0000",
        "recalc cause#11 units=2.0000",
        "applied#14 px=101.0000",
    };
    report_log(bounded.log, want_bounded);
    CHECK(bounded.log == want_bounded);
    CHECK(same(bounded.physical_position().signed_units, 3.0));
    CHECK(bounded.physical_position().lot_count == 3);
    CHECK(bounded.native_recalculation_count() == 2);
    CHECK(bounded.native_recalculations_skipped() == 1);

    // (c) the same host under the default trigger: the fills the seed order
    // books are delivered, and not one of them recalculates.
    CascadeHost closed;
    CHECK(closed.configure_native(base_spec("native-calc-cascade-off")).status
          == NativeSetupStatus::Applied);
    closed.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
               MagnifierDistribution::ENDPOINTS);
    CHECK(closed.last_error().empty());
    CHECK(closed.log == std::vector<std::string>{"applied#8 px=101.0000"});
    CHECK(same(closed.physical_position().signed_units, 1.0));
    CHECK(closed.native_recalculation_count() == 0);
    CHECK(closed.native_recalculations_skipped() == 0);
}

// ---- 3/4. every modeled point, and the sub-bar hook ------------------------

class PointHost final : public NativeStrategyHost {
public:
    std::vector<std::string> log;
    int ticks = 0;
    int sub_bars = 0;

    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               NativeCalculationReason reason,
                               const native_order::ExecutionAppliedEvent*) override {
        if (reason == NativeCalculationReason::Tick) ++ticks;
        log.push_back(std::string(reason == NativeCalculationReason::BarClose ? "close" : "tick")
                      + " t=" + stamp(ctx.coordinate.effective_time_ms)
                      + " bar.c=" + fmt(bar.close) + " partial=" + partial_of(*this));
    }
    void on_native_sub_bar(const Bar& sub, const NativeDecisionContext& ctx) override {
        ++sub_bars;
        log.push_back("sub t=" + stamp(sub.timestamp) + " idx=" + std::to_string(ctx.sub_index)
                      + " partial=" + partial_of(*this));
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

void test_every_modeled_point_confirmed() {
    scenario = "EveryModeledPoint, confirmed path";
    const auto bars = minute_bars(2);
    auto spec = base_spec("native-calc-points-plain");
    spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
    PointHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());

    // Source: derived from rule 24: 2 bars × (3 ticks + 1 closing call) = 8 calls.
    const std::vector<std::string> want = {
        "tick t=0 bar.c=101.0000 partial=100.0000/100.0000/100.0000/100.0000 v=0.0000",
        "tick t=0 bar.c=101.0000 partial=100.0000/100.0000/99.0000/99.0000 v=0.0000",
        "tick t=0 bar.c=101.0000 partial=100.0000/102.0000/99.0000/102.0000 v=0.0000",
        "close t=60000 bar.c=101.0000 partial=none",
        "tick t=60000 bar.c=102.0000 partial=101.0000/101.0000/101.0000/101.0000 v=0.0000",
        "tick t=60000 bar.c=102.0000 partial=101.0000/101.0000/100.0000/100.0000 v=0.0000",
        "tick t=60000 bar.c=102.0000 partial=101.0000/103.0000/100.0000/103.0000 v=0.0000",
        "close t=120000 bar.c=102.0000 partial=none",
    };
    report_log(host.log, want);
    CHECK(host.log == want);
    // Source: derived from rule 24: 2 bars × (1 open + 2 extremes) = 6 ticks.
    CHECK(host.ticks == 6);
    // Source: derived from rule 24: 6 ticks + 0 counted closing calls = 6 recalculations.
    CHECK(host.native_recalculation_count() == 6);
    // 4. no retained lower feed, so the sub-bar hook never fires.
    CHECK(host.sub_bars == 0);
}

void test_every_modeled_point_intrabar() {
    scenario = "EveryModeledPoint, lower-timeframe path";
    const auto lower = minute_bars(6);
    auto spec = base_spec("native-calc-points-lower", "3");
    spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
    IntrabarPath::lower_tf path;
    path.bars = lower;
    path.tf = "1";
    path.samples = 4;
    spec.intrabar.value = path;
    PointHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(lower.data(), static_cast<int>(lower.size()), "1", "3", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());

    // Source: derived: rules :49,54-57,249, six smaller bars give 6 * 4 - 2 final returns = 22 ticks.
    CHECK(host.ticks == 22);
    // Source: derived: rules :54-57,74,249, 22 ticks plus zero counted closes = 22 recalculations.
    CHECK(host.native_recalculation_count() == 22);
    CHECK(host.sub_bars == 6);

    // The first sub-bar's own walk, in order, with the bar so far following
    // the cursor and its volume accruing only once the sub-bar completes.
    const std::vector<std::string> head = {
        "tick t=0 bar.c=103.0000 partial=100.0000/100.0000/100.0000/100.0000 v=0.0000",
        "tick t=0 bar.c=103.0000 partial=100.0000/100.0000/99.0000/99.0000 v=0.0000",
        "tick t=0 bar.c=103.0000 partial=100.0000/102.0000/99.0000/102.0000 v=0.0000",
        "tick t=0 bar.c=103.0000 partial=100.0000/102.0000/99.0000/101.0000 v=0.0000",
        "sub t=0 idx=0 partial=100.0000/102.0000/99.0000/101.0000 v=10.0000",
        "tick t=60000 bar.c=103.0000 partial=100.0000/102.0000/99.0000/101.0000 v=10.0000",
    };
    // Source: derived: rules :49,54-57,249, 22 ticks + 6 smaller bars + 2 closes = 30 calls.
    CHECK(host.log.size() == 30);
    if (host.log.size() != 30) return;
    std::vector<std::string> got(host.log.begin(),
                                 host.log.begin() + static_cast<long>(head.size()));
    report_log(got, head);
    CHECK(got == head);
    // Source: derived: rules :54-57,249, 11 ticks + 3 smaller bars end at index 14 - 1.
    CHECK(host.log[13] == "sub t=120000 idx=2 partial=100.0000/104.0000/99.0000/103.0000 v=33.0000");
    // Source: derived: rules :54-57,249, the first closing call follows 11 + 3 calls.
    CHECK(host.log[14] == "close t=180000 bar.c=103.0000 partial=none");
    // Source: derived: rules :54-57,249, the second closing call ends at index 2 * 15 - 1.
    CHECK(host.log[29] == "close t=360000 bar.c=106.0000 partial=none");
}

// The bar in progress has no volume from the first finer bar without one, as
// the finished bar has none.
void test_intrabar_without_volume() {
    scenario = "a finer bar without volume";
    struct Host final : NativeStrategyHost {
        std::vector<double> so_far;
        double finished = 0;
        void on_native_bar(const Bar& bar, const NativeDecisionContext&) override { finished = bar.volume; }
        void on_native_sub_bar(const Bar&, const NativeDecisionContext&) override {
            const auto partial = current_partial_bar();
            so_far.push_back(partial ? partial->volume : 0);
        }
    } host;
    auto lower = minute_bars(3);  // The first minute has volume 10.
    lower[1].volume = std::numeric_limits<double>::quiet_NaN();
    auto spec = base_spec("native-calc-no-volume", "3");
    spec.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
    IntrabarPath::lower_tf path;
    path.bars = lower;
    path.tf = "1";
    path.samples = 4;
    spec.intrabar.value = path;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(lower.data(), static_cast<int>(lower.size()), "1", "3", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(std::isnan(host.finished));
    CHECK(host.so_far.size() == 3 && host.so_far[0] == 10 && std::isnan(host.so_far[1])
          && std::isnan(host.so_far[2]));
}

void test_distribution_point_across_sub_bars() {
    scenario = "chart waypoint across sub-bars";
    struct Host final : NativeStrategyHost {
        int first_close = 0;
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
        void on_native_sub_bar(const Bar&, const NativeDecisionContext& ctx) override {
            if (ctx.sub_index == 0) first_close = ctx.coordinate.distribution_point;
        }
    } host;

    const Bar chart{10, 14, 7, 11, 2, 0};
    auto spec = base_spec("chart-waypoint", "2");
    spec.input_tf = "2";
    spec.path_order = NativePathOrder::HighFirst;
    spec.event_retention = NativeEventRetention::Full;
    IntrabarPath::lower_tf path;
    path.tf = "1";
    path.bars = {{10, 14, 9, 12, 1, 0}, {12, 13, 7, 11, 1, 60000}};
    path.sample_eligibility = IntrabarPath::SampleEligibility::DistributionSamples;
    path.distribution = MagnifierDistribution::ENDPOINTS;
    path.samples = 4;
    spec.intrabar.value = path;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(&chart, 1, "2", "2", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());

    std::vector<int> points;
    for (const auto& row : host.native_events(0))
        if (row.driver) points.push_back(row.driver->coordinate.distribution_point);
    // Source: derived: two children with four endpoints each meet at indices 3 and 4.
    CHECK(points.size() == 8);
    if (points.size() != 8) return;
    // Both prints at 12 follow chart O=10 and H=14, before L=7 and C=11.
    // The last chart waypoint is 1 + one turn = 2; negate only the child open.
    CHECK(host.first_close == 2 && points[3] == 2 && points[4] == -2);
}

// Each list of requests is placed in one post-match decision, in order. Observe
// the book both on entry to the body and immediately after submission.
class WaypointHost : public NativeStrategyHost {
public:
    std::vector<std::vector<native_order::Request>> placements;
    std::vector<NativeCoordinate> decisions;
    std::vector<double> positions;
    std::vector<std::size_t> visible_fills;
    std::vector<native_order::ExecutionAppliedEvent> fills;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    void on_native_applied(const native_order::ExecutionAppliedEvent& event,
                           const NativeDecisionContext&) override {
        fills.push_back(event);
    }
    void on_native_recalculate(const Bar&, const NativeDecisionContext& ctx,
                               NativeCalculationReason reason,
                               const native_order::ExecutionAppliedEvent*) override {
        if (reason != NativeCalculationReason::Tick) return;
        place_orders(ctx.coordinate);
    }
    void place_orders(const NativeCoordinate& at) {
        const auto i = decisions.size();
        decisions.push_back(at);
        positions.push_back(physical_position().signed_units);
        visible_fills.push_back(fills.size());
        if (i >= placements.size()) return;
        for (const auto& request : placements[i]) {
            CHECK(submit(request).status == native_order::SubmitStatus::Accepted);
            CHECK(physical_position().signed_units == positions.back());
            CHECK(fills.size() == visible_fills.back());
        }
    }
    void walk(NativeRunSpec spec, const std::vector<Bar>& bars) {
        spec.exact_waypoint_execution = true;
        spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
        CHECK(configure_native(spec).status == NativeSetupStatus::Applied);
        run(bars.data(), static_cast<int>(bars.size()), spec.input_tf, spec.script_tf);
        CHECK(last_error().empty());
    }
};

class DestinationHost final : public WaypointHost {
public:
    void on_native_recalculate(const Bar&, const NativeDecisionContext& ctx,
                               NativeCalculationReason reason,
                               const native_order::ExecutionAppliedEvent*) override {
        // Source: derived: rules :57,74,249, each chart close replaces one tick for order placement.
        CHECK(reason == NativeCalculationReason::Tick || reason == NativeCalculationReason::BarClose);
        place_orders(ctx.coordinate);
    }

    void on_native_applied(const native_order::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& ctx) override {
        WaypointHost::on_native_applied(event, ctx);
        // This fill is already at the end of a zero-length leg. Its callback
        // can submit, but that market needs another destination.
        if (event.request().label == "4")
            CHECK(submit_market({order_action::Transact{1}, "5", ""}).handle.has_value());
    }
};

void test_later_market_destination() {
    scenario = "later market destination";
    const std::vector<Bar> bars{
        {100, 102.25, 10.3, 99.25, 10, 0},
        {104.25, 104.25, 104.25, 104.25, 1, 60000},
        {112.25, 112.25, 112.25, 112.25, 0, 120000},
        {110, 111, 109, 110, 10, 180000},
    };
    using Phase = NativePathPhase;
    using Origin = NativePriceProvenance;
    for (bool lower : {false, true}) {
        for (bool high_first : {false, true}) {
            auto spec = base_spec("market-destination", lower ? "2" : "1");
            spec.path_order = high_first ? NativePathOrder::HighFirst : NativePathOrder::LowFirst;
            spec.event_retention = NativeEventRetention::Full;
            spec.price_grid = NativePriceGrid::QuantizeFills;
            spec.price_tick = 1;
            spec.slippage_ticks = 1;
            if (lower) {
                IntrabarPath::lower_tf path;
                path.tf = "1";
                path.bars = bars;
                spec.intrabar.value = path;
            }
            DestinationHost host;
            host.placements.resize(8);
            for (std::size_t i = 0; i < host.placements.size(); ++i) {
                if (i == 5) continue;
                native_order::Request request{order_action::Transact{1}, std::to_string(i), ""};
                const auto next = static_cast<int>(i + 1);
                request.destination = native_order::PathPoint{
                    next / (lower ? 8 : 4), lower ? next / 4 % 2 : 0, next % 4};
                host.placements[i].push_back(request);
            }
            host.walk(spec, bars);
            std::vector<NativeDriverPoint> drivers;
            for (const auto& row : host.native_events(0))
                if (row.driver) drivers.push_back(*row.driver);
            // Four driver points per bar, including the final return.
            const std::size_t count = 16;
            // Source: derived: rules :47,54-57,249, subtract four plain closes or two chart closes from 16.
            const std::size_t tick_count = lower ? 14 : 12;
            CHECK(drivers.size() == count);
            CHECK(host.native_recalculation_count() == tick_count);
            CHECK(host.decisions.size() == count);
            CHECK(host.fills.size() == 8);
            if (drivers.size() != count || host.native_recalculation_count() != tick_count
                || host.decisions.size() != count || host.fills.size() != 8)
                continue;
            const Phase phases[]{Phase::Open, high_first ? Phase::High : Phase::Low,
                                 high_first ? Phase::Low : Phase::High, Phase::Close};
            const double quotes[]{100, high_first ? 102.25 : 10.3, high_first ? 10.3 : 102.25,
                                  99.25, 104.25, 104.25, 104.25, 104.25, 112.25};
            for (std::size_t i = 0; i <= 8; ++i) {
                const auto& driver = drivers[i];
                const auto phase = phases[i % 4];
                const bool open = phase == Phase::Open;
                CHECK(driver.coordinate.path_phase == phase);
                CHECK(driver.coordinate.provenance == (open ? Origin::ModeledOHLCOpen
                      : lower && phase == Phase::Close ? Origin::ModeledOHLCClose : Origin::Confirmed));
                CHECK(driver.matching);
                CHECK(driver.excursion == !open);
                CHECK(driver.raw_price == quotes[i]);
                const auto& decision = host.decisions[i];
                // Source: derived: rules :47,54-57,249, every fourth or eighth point has one separate closing call.
                if ((i + 1) % (lower ? 8 : 4) == 0) {
                    CHECK(decision.provenance == Origin::Calculation);
                    CHECK(decision.ordinal > driver.coordinate.ordinal);
                } else {
                    CHECK(driver.coordinate.ordinal == decision.ordinal);
                }
                CHECK(host.positions[i] == static_cast<double>(i));
                CHECK(host.visible_fills[i] == i);
                if (i == 0) continue;
                const auto& fill = host.fills[i - 1];
                CHECK(fill.request().label == std::to_string(i - 1));
                CHECK(fill.cursor.point.ordinal == driver.coordinate.ordinal);
                CHECK(fill.birth().acceptance_ordinal > host.decisions[i - 1].ordinal);
                CHECK(fill.birth().acceptance_ordinal < driver.coordinate.ordinal);
                CHECK(fill.cursor.t == (open ? 0.0 : 1.0));
                CHECK(fill.raw_price == quotes[i]);
                CHECK(fill.resolved_price == std::round(quotes[i]) + 1);
            }
            CHECK(host.decisions[1].effective_time_ms == host.decisions[2].effective_time_ms);
            CHECK(host.decisions[7].interval_index + 1 == host.decisions[8].interval_index);
        }
    }
}

class CrossingHost final : public WaypointHost {
public:
    mutable int endpoint_admissions = 0;
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        if (view.definition->request.label != "half") return NativePrecommitVerdict::Admit;
        ++endpoint_admissions;
        return view.cursor.t == 1 && physical_position().signed_units == 4
                && view.inspected_closed_units == 2
            ? NativePrecommitVerdict::Admit : NativePrecommitVerdict::Refuse;
    }
};

// The main line starts priced orders at the eligible cursor.
void test_crossings_start_at_the_cursor() {
    scenario = "crossings start at the cursor";
    auto spec = base_spec("eligible-cursor");
    spec.path_order = NativePathOrder::LowFirst;
    WaypointHost host;
    host.placements = {{{order_action::Transact{1}, "limit", "", native_order::Limit{98}},
                        {order_action::Transact{1}, "stop", "", native_order::Stop{102}}}};
    for (auto& order : host.placements.front()) order.destination = native_order::PathPoint{0, 0, 2};
    host.walk(spec, {{100, 108, 96, 100, 10, 0}});
    CHECK(host.fills.size() == 2);
    if (host.fills.size() != 2) return;
    // Halfway down: 100 - 4 / 2 = 98. Halfway up: 96 + 12 / 2 = 102.
    CHECK(host.fills[0].cursor.point.path_phase == NativePathPhase::Low);
    CHECK(host.fills[0].cursor.t == 0.5 && host.fills[0].resolved_price == 98);
    CHECK(host.fills[1].cursor.point.path_phase == NativePathPhase::High);
    CHECK(host.fills[1].cursor.t == 0.5 && host.fills[1].resolved_price == 102);
}

void test_priced_crossing_before_endpoint_market() {
    scenario = "priced crossing before endpoint market";
    using namespace native_order;
    for (bool high_first : {false, true}) {
        const double next_open = high_first ? 110 : 94;
        const std::vector<Bar> bars{{100, 108, 96, 100, 10, 0},
                                    {next_open, next_open + 1, next_open - 1, next_open, 10, 60000}};
        auto spec = base_spec("priced-before-market");
        spec.path_order = high_first ? NativePathOrder::HighFirst : NativePathOrder::LowFirst;
        // The older market cannot bind or size its half until the crossing
        // buys four. The third request missed its level on the consumed leg;
        // only the next opening gap reaches it after its birth.
        const Trigger crossing = high_first ? Trigger{Limit{102}} : Trigger{Stop{102}};
        const Trigger missed = high_first ? Trigger{Stop{106}} : Trigger{Limit{98}};
        CrossingHost host;
        host.placements = {{}, {{native_order::Reduce{ScopeFraction{0.5}}, "half", ""},
                                {order_action::Transact{4}, "cross", "", crossing}},
                               {{order_action::Transact{1}, "gap", "", missed}}};
        host.placements[1][0].destination = PathPoint{0, 0, 2};
        host.walk(spec, bars);
        CHECK(host.endpoint_admissions == 1);
        // Source: derived: rules :47,62,68,249, four less half leaves two at the turn and the next open adds one.
        CHECK((host.positions == std::vector<double>{0, 0, 2, 3, 3, 3}));
        // Source: derived: rules :47,62,68,249, two fills at the turn plus one at the next open give three.
        CHECK((host.visible_fills == std::vector<std::size_t>{0, 0, 2, 3, 3, 3}));
        CHECK(host.fills.size() == 3);
        // Source: derived: rules :47,74,249, 2 * 3 = 6 ticks.
        CHECK(host.decisions.size() == 6);
        if (host.fills.size() != 3 || host.decisions.size() != 6) continue;
        const auto& priced = host.fills[0];
        const auto& market = host.fills[1];
        const auto& gap = host.fills[2];
        CHECK(priced.request().label == "cross" && priced.resolved_price == 102 && priced.opened_units == 4);
        CHECK(priced.cursor.point.ordinal == host.decisions[2].ordinal && priced.cursor.t == 0.5);
        CHECK(market.request().label == "half" && market.closed_units == 2);
        CHECK(market.resolved_price == (high_first ? 96 : 108));
        CHECK(market.cursor.point.ordinal == host.decisions[2].ordinal && market.cursor.t == 1);
        CHECK(gap.request().label == "gap" && gap.resolved_price == next_open);
        // Source: derived: rules :47,74,249, the next open follows 1 + 2 ticks.
        CHECK(gap.cursor.point.ordinal == host.decisions[3].ordinal && gap.cursor.t == 0);
    }
}

void test_marketable_at_birth_fills_at_placement_quote() {
    scenario = "a stop or limit already marketable at birth fills at the placement quote";
    const std::vector<Bar> bars{{100, 102, 96, 99, 10, 0}, {104, 105, 103, 104, 10, 60000}};
    auto spec = base_spec("marketable-at-birth");
    spec.path_order = NativePathOrder::HighFirst;
    spec.price_grid = NativePriceGrid::QuantizeFills;
    spec.price_tick = 1;
    spec.slippage_ticks = 0;
    spec.limit_fill_penetration_ticks = 0;
    for (const auto& trigger : {native_order::Trigger{native_order::Stop{100}},
                                native_order::Trigger{native_order::Limit{104}}}) {
        WaypointHost host;
        host.placements = {{}, {{order_action::Transact{1}, "priced", "", trigger},
                                {order_action::Transact{1}, "market", ""}}};
        host.placements[1][1].destination = native_order::PathPoint{0, 0, 2};
        host.walk(spec, bars);
        // Source: derived: rules :47,62,68,74,249, 1 + 1 units at the second turn stay open for three more ticks.
        CHECK((host.positions == std::vector<double>{0, 0, 2, 2, 2, 2}));
        // Source: derived: rules :47,62,68,74,249, both fills precede the last four of six ticks.
        CHECK((host.visible_fills == std::vector<std::size_t>{0, 0, 2, 2, 2, 2}));
        CHECK(host.fills.size() == 2);
        // Source: derived: rules :47,74,249, 2 * 3 = 6 ticks.
        CHECK(host.decisions.size() == 6);
        if (host.fills.size() != 2 || host.decisions.size() != 6) continue;
        const auto& priced = host.fills[0];
        const auto& market = host.fills[1];
        CHECK(priced.request().label == "priced" && priced.resolved_price == 102);
        CHECK(priced.cursor.point.ordinal == host.decisions[2].ordinal && priced.cursor.t == 0);
        CHECK(priced.birth().acceptance_ordinal > host.decisions[1].ordinal);
        CHECK(priced.birth().acceptance_ordinal < priced.cursor.point.ordinal);
        CHECK(market.request().label == "market" && market.resolved_price == 96);
        CHECK(market.cursor.point.ordinal == host.decisions[2].ordinal && market.cursor.t == 1);
    }
}

void test_sub_bar_hook_needs_a_lower_feed() {
    scenario = "sub-bar hook";
    const auto bars = minute_bars(6);
    // A synthesized path samples the script bar's own OHLC: it retains no
    // lower bars, so it has no sub-bars of its own to deliver.
    auto spec = base_spec("native-calc-synth", "3");
    IntrabarPath::synthesized synthesized;
    synthesized.samples = 4;
    spec.intrabar.value = synthesized;
    PointHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "3", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.sub_bars == 0);
    // The cadence is untouched by the hook: BarClose still calculates once
    // per script bar and drives no recalculation.
    CHECK(host.ticks == 0);
    CHECK(host.native_recalculation_count() == 0);

    // The same lower feed, at the default trigger: the hook is not a cadence
    // and fires for every retained sub-bar anyway.
    auto lower_spec = base_spec("native-calc-lower-default", "3");
    IntrabarPath::lower_tf path;
    path.bars = bars;
    path.tf = "1";
    path.samples = 4;
    lower_spec.intrabar.value = path;
    PointHost lower_host;
    CHECK(lower_host.configure_native(lower_spec).status == NativeSetupStatus::Applied);
    lower_host.run(bars.data(), static_cast<int>(bars.size()), "1", "3", false, 4,
                   MagnifierDistribution::ENDPOINTS);
    CHECK(lower_host.last_error().empty());
    CHECK(lower_host.sub_bars == 6);
    CHECK(lower_host.ticks == 0);
    CHECK(lower_host.native_recalculation_count() == 0);
}

// ---- 3 (stream half). one Tick recalculation per observed print ------------

class StreamHost final : public NativeStrategyHost {
public:
    std::vector<std::string> log;
    void on_native_tick(const Bar& bar, const NativeTickContext&) override {
        log.push_back("observed " + fmt(bar.close) + " partial=" + partial_of(*this));
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext&,
                               NativeCalculationReason reason,
                               const native_order::ExecutionAppliedEvent*) override {
        if (reason == NativeCalculationReason::BarClose) {
            log.push_back("close " + fmt(bar.close));
            return;
        }
        log.push_back("tick " + fmt(bar.close) + " partial=" + partial_of(*this));
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

void test_every_modeled_point_stream() {
    scenario = "EveryModeledPoint, observed prints";
    auto spec = base_spec("native-calc-stream");
    spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
    StreamHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar warmup{100.0, 100.0, 100.0, 100.0, 1.0, -60000};
    CHECK(host.stream_begin(&warmup, 1, "1", "1"));
    const std::size_t after_warmup = host.log.size();
    const TradeTick ticks[] = {{0, 1, 100.5, 2.0}, {10000, 2, 101.5, 3.0},
                               {20000, 3, 99.5, 1.0}, {60000, 4, 102.0, 4.0}};
    for (const auto& tick : ticks) CHECK(host.stream_push_tick(tick));
    CHECK(host.stream_end(true));
    CHECK(host.last_error().empty());

    // The observation hook stays ahead of the recalculation: each print is
    // observed, matched, then recalculated once, with the bar so far carrying
    // that print's price and its traded quantity.
    const std::vector<std::string> want = {
        "observed 100.5000 partial=100.5000/100.5000/100.5000/100.5000 v=2.0000",
        "tick 100.5000 partial=100.5000/100.5000/100.5000/100.5000 v=2.0000",
        "observed 101.5000 partial=100.5000/101.5000/100.5000/101.5000 v=5.0000",
        "tick 101.5000 partial=100.5000/101.5000/100.5000/101.5000 v=5.0000",
        "observed 99.5000 partial=100.5000/101.5000/99.5000/99.5000 v=6.0000",
        "tick 99.5000 partial=100.5000/101.5000/99.5000/99.5000 v=6.0000",
        "close 99.5000",
        "observed 102.0000 partial=102.0000/102.0000/102.0000/102.0000 v=4.0000",
        "tick 102.0000 partial=102.0000/102.0000/102.0000/102.0000 v=4.0000",
        "close 102.0000",
    };
    std::vector<std::string> got(host.log.begin() + static_cast<long>(after_warmup),
                                 host.log.end());
    report_log(got, want);
    CHECK(got == want);
}

void test_running_bar_with_matching_timeframes() {
    scenario = "running bar with matching timeframes";
    struct Host final : NativeStrategyHost, StreamCalculationSchedule {
        Bar last{};
        bool accepts_running_calculation() override { return true; }
        void finish_stream_prices(const Bar&) override {}
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
        void on_native_recalculate(const Bar& bar, const NativeDecisionContext&,
                                   NativeCalculationReason,
                                   const native_order::ExecutionAppliedEvent*) override {
            last = bar;
        }
    } host;
    auto spec = base_spec("running-bar");
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar warmup{40, 40, 40, 40, 1, 0};
    CHECK(host.stream_begin(&warmup, 1, "1", "1"));
    const TradeTick trades[] = {{61000, 1, 41, 2}, {63000, 2, 56, 3}, {66000, 3, 47, 4}};
    CHECK(host.stream_push_ticks(trades, 3));
    CHECK(host.stream_push_calculation(47, 66000));
    const auto& bar = host.last;
    CHECK(bar.timestamp == 60000 && bar.open == 41 && bar.high == 56
          && bar.low == 41 && bar.close == 47 && bar.volume == 9);
    CHECK(host.stream_end(false));
}

// ---- 5. the open-bar view --------------------------------------------------

class ViewHost final : public NativeStrategyHost {
public:
    std::vector<std::string> log;
    std::vector<double> fills;
    int bars = 0;

    static std::string shape(const Bar& bar) {
        return fmt(bar.open) + "/" + fmt(bar.high) + "/" + fmt(bar.low) + "/"
            + fmt(bar.close) + " v=" + fmt(bar.volume);
    }
    void on_native_bar_open(const Bar& bar, const NativeDecisionContext&) override {
        log.push_back("open " + shape(bar) + " partial=" + partial_of(*this));
    }
    void on_native_applied(const native_order::ExecutionAppliedEvent& applied,
                           const NativeDecisionContext&) override {
        fills.push_back(applied.resolved_price);
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               NativeCalculationReason reason,
                               const native_order::ExecutionAppliedEvent* cause) override {
        if (reason != NativeCalculationReason::BarClose) {
            log.push_back("fill-recalc " + shape(bar));
            return;
        }
        log.push_back("bar " + shape(bar));
        if (++bars == 1) submit_market({order_action::Transact{1.0}, "e", ""});
        (void)ctx;
        (void)cause;
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

void test_open_bar_view() {
    scenario = "open-bar view";
    const auto bars = minute_bars(3);
    auto complete_spec = base_spec("native-calc-view");
    complete_spec.calculation = NativeCalculationTrigger::BarCloseAndFills;
    ViewHost complete;
    CHECK(complete.configure_native(complete_spec).status == NativeSetupStatus::Applied);
    complete.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
                 MagnifierDistribution::ENDPOINTS);
    CHECK(complete.last_error().empty());

    auto open_only_spec = complete_spec;
    open_only_spec.open_bar_view = NativeOpenBarView::OpenOnly;
    ViewHost open_only;
    CHECK(open_only.configure_native(open_only_spec).status == NativeSetupStatus::Applied);
    open_only.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
                  MagnifierDistribution::ENDPOINTS);
    CHECK(open_only.last_error().empty());

    const std::vector<std::string> want_complete = {
        "open 100.0000/102.0000/99.0000/101.0000 v=10.0000 partial=100.0000/100.0000/100.0000/100.0000 v=0.0000",
        "bar 100.0000/102.0000/99.0000/101.0000 v=10.0000",
        "open 101.0000/103.0000/100.0000/102.0000 v=11.0000 partial=101.0000/101.0000/101.0000/101.0000 v=0.0000",
        "fill-recalc 101.0000/103.0000/100.0000/102.0000 v=11.0000",
        "bar 101.0000/103.0000/100.0000/102.0000 v=11.0000",
        "open 102.0000/104.0000/101.0000/103.0000 v=12.0000 partial=102.0000/102.0000/102.0000/102.0000 v=0.0000",
        "bar 102.0000/104.0000/101.0000/103.0000 v=12.0000",
    };
    report_log(complete.log, want_complete);
    CHECK(complete.log == want_complete);

    // OpenOnly masks exactly the bar-open callback: H = L = C = open and no
    // volume. The applied recalculation and the close calculation keep the
    // complete bar, and current_partial_bar() is the same either way.
    const std::vector<std::string> want_open_only = {
        "open 100.0000/100.0000/100.0000/100.0000 v=0.0000 partial=100.0000/100.0000/100.0000/100.0000 v=0.0000",
        "bar 100.0000/102.0000/99.0000/101.0000 v=10.0000",
        "open 101.0000/101.0000/101.0000/101.0000 v=0.0000 partial=101.0000/101.0000/101.0000/101.0000 v=0.0000",
        "fill-recalc 101.0000/103.0000/100.0000/102.0000 v=11.0000",
        "bar 101.0000/103.0000/100.0000/102.0000 v=11.0000",
        "open 102.0000/102.0000/102.0000/102.0000 v=0.0000 partial=102.0000/102.0000/102.0000/102.0000 v=0.0000",
        "bar 102.0000/104.0000/101.0000/103.0000 v=12.0000",
    };
    report_log(open_only.log, want_open_only);
    CHECK(open_only.log == want_open_only);

    // Masking a view books no different trade.
    CHECK(complete.fills == open_only.fills);
    CHECK(complete.fills.size() == 1);
    CHECK(same(complete.physical_position().signed_units,
               open_only.physical_position().signed_units));
}

// ---- 6. recalculations record no report point ------------------------------

class ReportHost final : public NativeStrategyHost {
public:
    int bars = 0;
    void on_native_recalculate(const Bar&, const NativeDecisionContext&,
                               NativeCalculationReason reason,
                               const native_order::ExecutionAppliedEvent*) override {
        if (reason == NativeCalculationReason::BarClose) {
            if (++bars == 1) submit_market({order_action::Transact{1.0}, "seed", ""});
            return;
        }
        if (std::abs(physical_position().signed_units) >= 4.0) return;
        const auto submitted = submit_market({order_action::Transact{1.0}, "refill", ""});
        if (!submitted.handle) return;
        (void)execute_current({*submitted.handle, NativeCurrentPriceRule::AsPresented});
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

struct Report {
    ReportC c{};
    explicit Report(const BacktestEngine& engine) { engine.fill_report(&c); }
    ~Report() { BacktestEngine::free_report(&c); }
    Report(const Report&) = delete;
    Report& operator=(const Report&) = delete;
};

void test_recalculations_add_no_report_points() {
    scenario = "kernel-recorded report";
    const auto bars = minute_bars(6);
    auto spec = base_spec("native-calc-report");
    spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    ReportHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.native_recalculation_count() > 6);
    const Report report(host);
    CHECK(report.c.script_bars_processed == 6);
    CHECK(report.c.equity_curve_len == 6);
    CHECK(report.c.equity_curve_len == report.c.script_bars_processed);
}

}  // namespace

int main() {
    test_bar_close_default();
    test_every_calculation_is_routed();
    test_fill_cascade();
    test_every_modeled_point_confirmed();
    test_every_modeled_point_intrabar();
    test_intrabar_without_volume();
    test_distribution_point_across_sub_bars();
    test_later_market_destination();
    test_crossings_start_at_the_cursor();
    test_priced_crossing_before_endpoint_market();
    test_marketable_at_birth_fills_at_placement_quote();
    test_sub_bar_hook_needs_a_lower_feed();
    test_every_modeled_point_stream();
    test_running_bar_with_matching_timeframes();
    test_open_bar_view();
    test_recalculations_add_no_report_points();
    std::printf("native calculation timing: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
