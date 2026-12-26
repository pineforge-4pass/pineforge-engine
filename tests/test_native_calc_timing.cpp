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
//   3. EveryModeledPoint: one Tick recalculation per modeled point in batch
//      (each confirmed waypoint, each intrabar sample) and one per observed
//      print in a stream, in order, with current_partial_bar() folding the
//      bar so far up to that cursor;
//   4. on_native_sub_bar fires once per retained lower-timeframe sub-bar and
//      never for a plain confirmed or synthesized path;
//   5. OpenOnly hands the bar-open callback H = L = C = open and volume 0
//      while the applied and close callbacks keep the complete bar, and the
//      fills are exactly the ones Complete books;
//   6. recalculations record no report point: under KernelRecorded the curve
//      still has one point per script bar;
//   7. a default spec hashes to the pre-L5 continuation constant;
//   8. at a fill between two modeled points current_partial_bar() ends where
//      that way began, in the notice and in the calculation;
//   9. a price mark of a stream does what the host's native_stream_marks says.
//
// This TU is source-free and runs in the kernel-only profile.

#include "native_calc_timing_fixture.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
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
    stated.walk_still_sub_bars = false;
    stated.series_on_chart_grid = false;
    stated.series_wait_for_close = false;
    stated.closing_prints = false;
    stated.prints_at_breaks = false;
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

    // "Only true affects run identity." (native_run_spec.hpp, walk_still_sub_bars)
    auto still = base;
    still.walk_still_sub_bars = true;
    CHECK(native_run_spec_digest(still) != kDefaultSpecDigest);
    CHECK(native_run_spec_digest(still) != native_run_spec_digest(exact));
    DefaultHost walks_still;
    CHECK(walks_still.configure_native(still).status == NativeSetupStatus::Applied);
    CHECK(walks_still.native_continuation_hash() != ready_identity);

    // "Run identity takes in a word that is given." (native_run_spec.hpp, session_kind) The
    // three words differ.
    for (const bool ten_digits : {false, true}) {
        auto none = base;
        none.ten_digit_money = ten_digits;
        auto regular = none;
        regular.session_kind = "regular";
        auto extended = none;
        extended.session_kind = "extended";
        CHECK(native_run_spec_digest(none) != native_run_spec_digest(regular));
        CHECK(native_run_spec_digest(none) != native_run_spec_digest(extended));
        CHECK(native_run_spec_digest(regular) != native_run_spec_digest(extended));
        DefaultHost every_bar, in_hours;
        CHECK(every_bar.configure_native(none).status == NativeSetupStatus::Applied);
        CHECK(in_hours.configure_native(regular).status == NativeSetupStatus::Applied);
        CHECK(every_bar.native_continuation_hash() != in_hours.native_continuation_hash());
    }

    // "Only true affects run identity" (native_run_spec.hpp, series_on_chart_grid).
    auto grid = base;
    grid.series_on_chart_grid = true;
    CHECK(native_run_spec_digest(grid) != kDefaultSpecDigest);
    CHECK(native_run_spec_digest(grid) != native_run_spec_digest(still));

    // "Only true affects run identity." (native_run_spec.hpp, series_wait_for_close)
    auto waits = base;
    waits.series_wait_for_close = true;
    CHECK(native_run_spec_digest(waits) != kDefaultSpecDigest);
    CHECK(native_run_spec_digest(waits) != native_run_spec_digest(grid));
    DefaultHost waits_for_close;
    CHECK(waits_for_close.configure_native(waits).status == NativeSetupStatus::Applied);
    CHECK(waits_for_close.native_continuation_hash() != ready_identity);

    // "Only true affects run identity." (native_run_spec.hpp, closing_prints)
    auto prints = base;
    prints.closing_prints = true;
    CHECK(native_run_spec_digest(prints) != kDefaultSpecDigest);
    CHECK(native_run_spec_digest(prints) != native_run_spec_digest(waits));
    DefaultHost takes_prints;
    CHECK(takes_prints.configure_native(prints).status == NativeSetupStatus::Applied);
    CHECK(takes_prints.native_continuation_hash() != ready_identity);
    // The same words stand at prints_at_breaks.
    auto at_breaks = prints;
    at_breaks.prints_at_breaks = true;
    CHECK(native_run_spec_digest(at_breaks) != native_run_spec_digest(prints));

    // "Part of run identity only in a batch that ends so"
    // (native_run_spec.hpp, calculate_unfinished_period).
    auto unfinished = base;
    unfinished.calculate_unfinished_period = true;
    CHECK(native_run_spec_digest(unfinished) == kDefaultSpecDigest);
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

    // Four modeled points per confirmed bar (opening, low leg, high leg,
    // close leg) and then the bar's own calculation, whose partial is gone
    // because the host already holds the complete bar.
    // expectation corrected: 6 ticks -> 8, because the point where the bar ends
    // is a modeled point like the others; both lines and both numbers are this
    // test's own in version 1.16.0.
    const std::vector<std::string> want = {
        "tick t=0 bar.c=101.0000 partial=100.0000/100.0000/100.0000/100.0000 v=0.0000",
        "tick t=0 bar.c=101.0000 partial=100.0000/100.0000/99.0000/99.0000 v=0.0000",
        "tick t=0 bar.c=101.0000 partial=100.0000/102.0000/99.0000/102.0000 v=0.0000",
        "tick t=60000 bar.c=101.0000 partial=100.0000/102.0000/99.0000/101.0000 v=0.0000",
        "close t=60000 bar.c=101.0000 partial=none",
        "tick t=60000 bar.c=102.0000 partial=101.0000/101.0000/101.0000/101.0000 v=0.0000",
        "tick t=60000 bar.c=102.0000 partial=101.0000/101.0000/100.0000/100.0000 v=0.0000",
        "tick t=60000 bar.c=102.0000 partial=101.0000/103.0000/100.0000/103.0000 v=0.0000",
        "tick t=120000 bar.c=102.0000 partial=101.0000/103.0000/100.0000/102.0000 v=0.0000",
        "close t=120000 bar.c=102.0000 partial=none",
    };
    report_log(host.log, want);
    CHECK(host.log == want);
    CHECK(host.ticks == 8);
    CHECK(host.native_recalculation_count() == 8);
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

    // Two three-minute script bars, three retained sub-bars each, four
    // sampled points per sub-bar: 24 Tick recalculations and 6 sub-bar hooks.
    // expectation corrected: 22 -> 24, because the last sub-bar's own end is a
    // sampled point too; version 1.16.0's text of this test.
    CHECK(host.ticks == 24);
    CHECK(host.native_recalculation_count() == 24);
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
    // expectation corrected: 30 -> 32 calls and the places 13, 14 and 29 -> 14, 15
    // and 31, because each script bar has one Tick more: 24 ticks + 6 sub-bars
    // + 2 closes, version 1.16.0's text of this test.
    CHECK(host.log.size() == 32);
    if (host.log.size() != 32) return;
    std::vector<std::string> got(host.log.begin(),
                                 host.log.begin() + static_cast<long>(head.size()));
    report_log(got, head);
    CHECK(got == head);
    // Each script bar's calculation still happens exactly once, after its
    // last sub-bar, with no partial of its own.
    CHECK(host.log[14] == "sub t=120000 idx=2 partial=100.0000/104.0000/99.0000/103.0000 v=33.0000");
    CHECK(host.log[15] == "close t=180000 bar.c=103.0000 partial=none");
    CHECK(host.log[31] == "close t=360000 bar.c=106.0000 partial=none");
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

// Each list of requests is placed in one post-match Tick, in order. Observe
// the book both on entry to the body and immediately after submission.
class WaypointHost : public NativeStrategyHost {
public:
    std::vector<std::vector<native_order::Request>> placements;
    std::vector<NativeCoordinate> ticks;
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
        const auto i = ticks.size();
        ticks.push_back(ctx.coordinate);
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
                if (i != 5)
                    host.placements[i].push_back({order_action::Transact{1}, std::to_string(i), ""});
            }
            host.walk(spec, bars);
            std::vector<NativeDriverPoint> drivers;
            for (const auto& row : host.native_events(0))
                if (row.driver) drivers.push_back(*row.driver);
            // Four driver points per bar, including the final return, and one
            // Tick at each of them. The smaller bar that traded nothing at one
            // price has just its open.
            // expectation corrected: the closing calculations no longer stand in
            // for the last Tick of a bar (12 or 14 ticks -> 16), because version
            // 1.16.0's text of this test has one Tick for every driver point.
            // expectation corrected: 16 -> 13 with smaller bars, because one that
            // traded nothing at one price "is one point, walked once, also with
            // exact_waypoint_execution" (native-engine.md, "The intrabar path");
            // version 1.16.0's text of this test has 13 as well.
            const std::size_t count = lower ? 13 : 16;
            CHECK(drivers.size() == count);
            CHECK(host.ticks.size() == count);
            CHECK(host.fills.size() == 8);
            // native_run_spec.hpp: EveryModeledPoint also calculates once behind
            // each fill, so the eight fills add eight: 12 or 14 -> 24, and 21
            // with smaller bars.
            CHECK(host.native_recalculation_count() == count + 8);
            if (drivers.size() != count || host.ticks.size() != count || host.fills.size() != 8)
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
                CHECK(driver.coordinate.ordinal == host.ticks[i].ordinal);
                CHECK(host.positions[i] == static_cast<double>(i));
                CHECK(host.visible_fills[i] == i);
                if (i == 0) continue;
                const auto& fill = host.fills[i - 1];
                CHECK(fill.request().label == std::to_string(i - 1));
                CHECK(fill.cursor.point.ordinal == driver.coordinate.ordinal);
                CHECK(fill.birth().acceptance_ordinal > host.ticks[i - 1].ordinal);
                CHECK(fill.birth().acceptance_ordinal < driver.coordinate.ordinal);
                CHECK(fill.cursor.t == (open ? 0.0 : 1.0));
                CHECK(fill.raw_price == quotes[i]);
                CHECK(fill.resolved_price == std::round(quotes[i]) + 1);
            }
            CHECK(host.ticks[1].effective_time_ms == host.ticks[2].effective_time_ms);
            CHECK(host.ticks[7].interval_index + 1 == host.ticks[8].interval_index);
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
        host.walk(spec, bars);
        CHECK(host.endpoint_admissions == 1);
        // expectation corrected: six ticks -> eight, because each bar's last point
        // has its own; both lists are version 1.16.0's text of this test.
        CHECK((host.positions == std::vector<double>{0, 0, 2, 2, 3, 3, 3, 3}));
        CHECK((host.visible_fills == std::vector<std::size_t>{0, 0, 2, 2, 3, 3, 3, 3}));
        CHECK(host.fills.size() == 3);
        if (host.fills.size() != 3 || host.ticks.size() != 8) continue;
        const auto& priced = host.fills[0];
        const auto& market = host.fills[1];
        const auto& gap = host.fills[2];
        CHECK(priced.request().label == "cross" && priced.resolved_price == 102 && priced.opened_units == 4);
        CHECK(priced.cursor.point.ordinal == host.ticks[2].ordinal && priced.cursor.t == 0.5);
        CHECK(market.request().label == "half" && market.closed_units == 2);
        CHECK(market.resolved_price == (high_first ? 96 : 108));
        CHECK(market.cursor.point.ordinal == host.ticks[2].ordinal && market.cursor.t == 1);
        CHECK(gap.request().label == "gap" && gap.resolved_price == next_open);
        CHECK(gap.cursor.point.ordinal == host.ticks[4].ordinal && gap.cursor.t == 0);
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
        host.walk(spec, bars);
        // expectation corrected: six ticks -> eight, because each bar's last point
        // has its own; both lists are version 1.16.0's text of this test.
        CHECK((host.positions == std::vector<double>{0, 0, 2, 2, 2, 2, 2, 2}));
        CHECK((host.visible_fills == std::vector<std::size_t>{0, 0, 2, 2, 2, 2, 2, 2}));
        CHECK(host.fills.size() == 2);
        if (host.fills.size() != 2 || host.ticks.size() != 8) continue;
        const auto& priced = host.fills[0];
        const auto& market = host.fills[1];
        CHECK(priced.request().label == "priced" && priced.resolved_price == 102);
        CHECK(priced.cursor.point.ordinal == host.ticks[2].ordinal && priced.cursor.t == 0);
        CHECK(priced.birth().acceptance_ordinal > host.ticks[1].ordinal);
        CHECK(priced.birth().acceptance_ordinal < priced.cursor.point.ordinal);
        CHECK(market.request().label == "market" && market.resolved_price == 96);
        CHECK(market.cursor.point.ordinal == host.ticks[2].ordinal && market.cursor.t == 1);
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

// A mark on the running bar, by the program's answer (NativeStreamMarks, native_host.hpp).
// "Ignored: nothing, the default of a program." "Price: on_native_recalculate comes with the
// reason Tick ... and it doesn't count as a calculation." "Calculation: the same call, and it
// counts as one." finish_stream_prices has "the bar that a stream leaves open, once in
// stream_end. Only a host that takes marks gets it".
void test_running_bar_with_matching_timeframes() {
    struct Answer {
        const char* name;
        std::optional<NativeStreamMarks> marks; // nothing: the program doesn't say
        std::uint64_t counted;
    };
    const Answer answers[] = {
        {"running bar, a mark for a program that says nothing", {}, 0},
        {"running bar, a mark as a price", NativeStreamMarks::Price, 0},
        {"running bar, a mark as a calculation", NativeStreamMarks::Calculation, 1},
    };
    struct Host final : NativeStrategyHost {
        std::optional<NativeStreamMarks> marks;
        std::vector<Bar> at_mark, left_open;
        NativeStreamMarks native_stream_marks() override {
            return marks ? *marks : NativeStrategyHost::native_stream_marks();
        }
        void finish_stream_prices(const Bar& bar) override { left_open.push_back(bar); }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
        void on_native_recalculate(const Bar& bar, const NativeDecisionContext&,
                                   NativeCalculationReason reason,
                                   const native_order::ExecutionAppliedEvent*) override {
            if (reason == NativeCalculationReason::Tick) at_mark.push_back(bar);
        }
    };
    for (const auto& answer : answers) {
        scenario = answer.name;
        Host host;
        host.marks = answer.marks;
        auto spec = base_spec("running-bar");
        spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
        CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
        const Bar warmup{40, 40, 40, 40, 1, 0};
        CHECK(host.stream_begin(&warmup, 1, "1", "1"));
        const TradeTick trades[] = {{61000, 1, 41, 2}, {63000, 2, 56, 3}, {66000, 3, 47, 4}};
        CHECK(host.stream_push_ticks(trades, 3));
        CHECK(host.stream_push_calculation(47, 66000));
        CHECK(host.native_recalculation_count() == answer.counted);
        CHECK(host.stream_end(false));
        for (const auto* bars : {&host.at_mark, &host.left_open}) {
            CHECK(bars->size() == (answer.marks ? 1u : 0u));
            for (const auto& bar : *bars)
                CHECK(bar.timestamp == 60000 && bar.open == 41 && bar.high == 56
                      && bar.low == 41 && bar.close == 47 && bar.volume == 9);
        }
    }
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

// ---- 8. the bar so far at a fill between two points --------------------------

// One stop on each way of the bar 100, 108, 92, 102, or of its mirror image at
// 100. The second and the third are sent where the one before has filled.
class WaysHost final : public NativeStrategyHost {
public:
    explicit WaysHost(double side) : side_(side) {}
    std::vector<std::string> log;

    void on_native_applied(const native_order::ExecutionAppliedEvent& applied,
                           const NativeDecisionContext&) override {
        note("applied ", applied);
        if (++fills_ == 1) send(-2, 96);
        if (fills_ == 2) send(2, 98);
    }
    void on_native_recalculate(const Bar&, const NativeDecisionContext&,
                               NativeCalculationReason reason,
                               const native_order::ExecutionAppliedEvent* cause) override {
        if (reason == NativeCalculationReason::BarClose) {
            if (++bars_ == 1) send(1, 104);
            return;
        }
        CHECK(reason == NativeCalculationReason::OrderFill && cause != nullptr);
        if (cause) note("recalc ", *cause);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

private:
    void note(const char* hook, const native_order::ExecutionAppliedEvent& fill) {
        log.push_back(hook + fmt(fill.resolved_price) + " partial=" + partial_of(*this));
    }
    void send(double units, double level) {
        const auto sent = submit({order_action::Transact{side_ * units}, "", "",
                                  native_order::Stop{100 + side_ * (level - 100)}});
        CHECK(sent.handle.has_value());
    }

    double side_;
    int fills_ = 0;
    int bars_ = 0;
};

// native_host.hpp: a fill inside a segment reads "a bar that still ends at the
// segment's origin, without the fill price. It never runs ahead of the cursor."
void test_bar_so_far_at_a_fill() {
    scenario = "bar so far at a fill";
    struct Side {
        double side;
        Bar bar;
        NativePathOrder order;
        std::vector<std::string> rows;
    };
    const Side sides[] = {
        {1, {100, 108, 92, 102, 1, 60000}, NativePathOrder::HighFirst,
         {"104.0000 partial=100.0000/100.0000/100.0000/100.0000 v=0.0000",
          "96.0000 partial=100.0000/108.0000/100.0000/108.0000 v=0.0000",
          "98.0000 partial=100.0000/108.0000/92.0000/92.0000 v=0.0000"}},
        {-1, {100, 108, 92, 98, 1, 60000}, NativePathOrder::LowFirst,
         {"96.0000 partial=100.0000/100.0000/100.0000/100.0000 v=0.0000",
          "104.0000 partial=100.0000/100.0000/92.0000/92.0000 v=0.0000",
          "102.0000 partial=100.0000/108.0000/92.0000/108.0000 v=0.0000"}},
    };
    for (const auto& side : sides) {
        auto spec = base_spec("bar-so-far");
        spec.calculation = NativeCalculationTrigger::BarCloseAndFills;
        spec.path_order = side.order;
        WaysHost host(side.side);
        CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
        const Bar bars[] = {{100, 100, 100, 100, 1, 0}, side.bar};
        host.run(bars, 2, "1", "1", false, 4, MagnifierDistribution::ENDPOINTS);
        CHECK(host.last_error().empty());
        std::vector<std::string> want;
        for (const auto& row : side.rows) {
            want.push_back("applied " + row);
            want.push_back("recalc " + row);
        }
        report_log(host.log, want);
        CHECK(host.log == want);
    }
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
    test_bar_so_far_at_a_fill();
    std::printf("native calculation timing: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
