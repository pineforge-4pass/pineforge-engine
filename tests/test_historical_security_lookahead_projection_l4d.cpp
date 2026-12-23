// A29 CHECK-parity native-route twin. Base body copied from ab9714be;
// rewrite only owner-private drives/reads while retaining literal checks.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost
#define PendingOrder L4dPendingOrder
#define pending_orders_ l4d_pending_rows()
#define OrderType L4dOrderType
#define ShortSeedCollisionRole L4dShortSeedRole
#define is_first_tick_ is_first_tick()
#define coof_fill_recalc_active_ l4d_coof_fill_recalc_active()
#define coof_cursor_is_bar_close_ l4d_coof_cursor_is_bar_close()

// Pins what request.security(..., lookahead_on) of a longer timeframe reads in
// history: each period to its end, from the first chart bar that opens in it.
// docs/order-machine.md says it: "Lookahead on gives its final value throughout."
// Only the live bars of a run read a period as far as it has come.

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/na.hpp>

#include <cmath>
#include <cstdio>
#include <vector>

using namespace pineforge;

namespace {

int failures = 0;

#define CHECK(cond, tag) do { \
    if (!(cond)) { \
        std::printf("FAIL: %s (line %d)\n", (tag), __LINE__); \
        ++failures; \
    } \
} while (0)

bool same(double lhs, double rhs) {
    if (is_na(lhs) && is_na(rhs)) return true;
    if (is_na(lhs) || is_na(rhs)) return false;
    return lhs == rhs;
}

struct Dispatch {
    Bar bar;
    bool complete;
};

class ProjectionHarness final : public pineforge::source::PineStrategyHost {
public:
    explicit ProjectionHarness(bool lookahead_on = true, bool gaps_on = false,
                               const char* requested_tf = "60",
                               bool heikinashi = false) {
        register_security_eval(0, requested_tf, "15", lookahead_on, gaps_on,
                               heikinashi);
    }

    void evaluate_security(int sec_id, const Bar& bar,
                           bool is_complete) override {
        CHECK(sec_id == 0, "security id");
        dispatches.push_back(Dispatch{bar, is_complete});
        visible_close = bar.close;
    }

    void clear_security(int) override { visible_close = na<double>(); }

    void on_source_bar(const Bar&) override {
        chart_values.push_back(visible_close);
    }

    std::vector<Dispatch> dispatches;
    std::vector<double> chart_values;
    double visible_close = na<double>();
};

std::vector<Bar> make_feed() {
    // One complete 60m bucket (01:00..01:45) and one incomplete tail
    // (02:00..02:15), both composed from 15m chart bars.
    return {
        Bar{10.0, 11.0,  9.0, 10.0, 1.0,  3'600'000},
        Bar{10.0, 22.0,  8.0, 20.0, 2.0,  4'500'000},
        Bar{20.0, 33.0,  7.0, 30.0, 3.0,  5'400'000},
        Bar{30.0, 44.0,  6.0, 40.0, 4.0,  6'300'000},
        Bar{40.0, 55.0, 35.0, 50.0, 5.0,  7'200'000},
        Bar{50.0, 66.0, 34.0, 60.0, 6.0,  8'100'000},
    };
}

std::vector<Bar> make_5m_feed() {
    std::vector<Bar> bars;
    bars.reserve(12);
    for (int i = 0; i < 12; ++i) {
        const double close = static_cast<double>(i + 1);
        const int64_t timestamp = 3'600'000
            + static_cast<int64_t>(i) * 300'000;
        bars.push_back(Bar{close, close, close, close, 1.0, timestamp});
    }
    return bars;
}

void test_projects_full_bucket_then_holds() {
    ProjectionHarness harness;
    const auto bars = make_feed();
    harness.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    CHECK(harness.last_error().empty(), "projected run succeeds");
    CHECK(harness.dispatches.size() == 2,
          "one projected dispatch per HTF bucket");
    CHECK(harness.dispatches[0].complete,
          "full historical bucket is committed");
    CHECK(same(harness.dispatches[0].bar.open, 10.0), "projected full open");
    CHECK(same(harness.dispatches[0].bar.high, 44.0), "projected full high");
    CHECK(same(harness.dispatches[0].bar.low, 6.0), "projected full low");
    CHECK(same(harness.dispatches[0].bar.close, 40.0), "projected full close");
    CHECK(same(harness.dispatches[0].bar.volume, 10.0), "projected full volume");

    const double expected_chart[] = {40, 40, 40, 40, 60, 60};
    CHECK(harness.chart_values.size() == 6, "all chart children dispatched");
    for (std::size_t i = 0; i < harness.chart_values.size() && i < 6; ++i) {
        CHECK(same(harness.chart_values[i], expected_chart[i]),
              "projection is visible on first child and held");
    }
}

void test_incomplete_tail_projects_available_aggregate() {
    ProjectionHarness harness;
    const auto bars = make_feed();
    harness.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    CHECK(harness.dispatches.size() == 2, "tail projection exists");
    if (harness.dispatches.size() == 2) {
        const Dispatch& tail = harness.dispatches[1];
        CHECK(!tail.complete, "incomplete tail does not commit history");
        CHECK(same(tail.bar.open, 40.0), "tail available open");
        CHECK(same(tail.bar.high, 66.0), "tail available high");
        CHECK(same(tail.bar.low, 34.0), "tail available low");
        CHECK(same(tail.bar.close, 60.0), "tail available close");
        CHECK(same(tail.bar.volume, 11.0), "tail available volume");
    }
}

void test_lookahead_off_is_not_projected() {
    ProjectionHarness harness(/*lookahead_on=*/false, /*gaps_on=*/false);
    const auto bars = make_feed();
    harness.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    CHECK(harness.dispatches.size() == 1,
          "lookahead_off keeps completion-only behavior");
    CHECK(harness.dispatches.empty() || harness.dispatches[0].complete,
          "lookahead_off dispatch is committed");
    CHECK(harness.dispatches.empty()
              || same(harness.dispatches[0].bar.close, 40.0),
          "lookahead_off completed close unchanged");
    const double expected_chart[] = {
        na<double>(), na<double>(), na<double>(), 40.0, 40.0, 40.0,
    };
    for (std::size_t i = 0; i < harness.chart_values.size() && i < 6; ++i) {
        CHECK(same(harness.chart_values[i], expected_chart[i]),
              "lookahead_off chart sequence unchanged");
    }
}

void test_gaps_on_reads_a_period_where_it_opens() {
    ProjectionHarness harness(/*lookahead_on=*/true, /*gaps_on=*/true);
    const auto bars = make_feed();
    harness.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    // expectation corrected: closes 10, 20, 30, 40, 50, 60 -> 40 and 60, because the
    // page's sentence at the top of this file holds with gaps on too. Then only the
    // chart bar that takes a period first has its value (PineSecurityEvalState::gaps_on).
    CHECK(harness.dispatches.size() == 2, "gaps_on reads each period once");
    const double expected[] = {40, 60};
    for (std::size_t i = 0; i < harness.dispatches.size() && i < 2; ++i) {
        CHECK(same(harness.dispatches[i].bar.close, expected[i]),
              "gaps_on reads the period to its end");
    }
    const double expected_chart[] = {
        40.0, na<double>(), na<double>(), na<double>(), 60.0, na<double>(),
    };
    CHECK(harness.chart_values.size() == 6, "gaps_on run has every chart child");
    for (std::size_t i = 0; i < harness.chart_values.size() && i < 6; ++i) {
        CHECK(same(harness.chart_values[i], expected_chart[i]),
              "gaps_on leaves the later children empty");
    }
}

void test_equal_timeframe_is_not_projected() {
    ProjectionHarness harness(/*lookahead_on=*/true, /*gaps_on=*/false,
                              /*requested_tf=*/"15");
    const auto bars = make_feed();
    harness.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    CHECK(harness.dispatches.size() == 6,
          "equal timeframe remains passthrough");
    for (std::size_t i = 0; i < harness.dispatches.size() && i < bars.size(); ++i) {
        CHECK(same(harness.dispatches[i].bar.close, bars[i].close),
              "equal timeframe close unchanged");
        CHECK(harness.dispatches[i].complete,
              "equal timeframe dispatch stays complete");
    }
}

void test_heikinashi_reads_the_whole_period() {
    ProjectionHarness harness(/*lookahead_on=*/true, /*gaps_on=*/false,
                              /*requested_tf=*/"60", /*heikinashi=*/true);
    const auto bars = make_feed();
    harness.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    // expectation corrected: 6 dispatches of a growing hour -> one for each hour,
    // because the same sentence of the page holds for Heikin-Ashi bars.
    CHECK(harness.dispatches.size() == 2, "Heikin-Ashi reads each period once");
    if (harness.dispatches.size() != 2) return;
    // The first hour's open is (10 + 40) / 2 and its close (10 + 44 + 6 + 40) / 4. The
    // second one opens at the middle of that body and closes at (40 + 66 + 34 + 60) / 4.
    CHECK(harness.dispatches[0].complete, "first Heikin-Ashi hour is complete");
    CHECK(same(harness.dispatches[0].bar.open, 25.0), "first Heikin-Ashi open");
    CHECK(same(harness.dispatches[0].bar.close, 25.0), "first Heikin-Ashi close");
    CHECK(!harness.dispatches[1].complete, "Heikin-Ashi tail stays incomplete");
    CHECK(same(harness.dispatches[1].bar.open, 25.0), "second Heikin-Ashi open");
    CHECK(same(harness.dispatches[1].bar.close, 50.0), "second Heikin-Ashi close");
}

void test_finer_input_reads_the_whole_period() {
    ProjectionHarness harness;
    const auto bars = make_5m_feed();
    harness.run(bars.data(), static_cast<int>(bars.size()), "5", "15");

    CHECK(harness.last_error().empty(), "5m-to-15m run succeeds");
    // expectation corrected: 12 dispatches with the closes 1 to 12, read as 3, 6, 9
    // and 12 -> the hour's final close on each chart bar, because the page's sentence
    // does not ask how the bars came in.
    CHECK(harness.dispatches.size() == 1, "finer input reads the period once");
    if (harness.dispatches.size() == 1) {
        CHECK(harness.dispatches[0].complete, "the hour is complete");
        CHECK(same(harness.dispatches[0].bar.close, 12.0), "the hour's final close");
    }

    const double expected_chart[] = {12.0, 12.0, 12.0, 12.0};
    CHECK(harness.chart_values.size() == 4,
          "5m input produces four 15m script bars");
    for (std::size_t i = 0;
         i < harness.chart_values.size() && i < 4; ++i) {
        CHECK(same(harness.chart_values[i], expected_chart[i]),
              "15m script reads the hour's final close");
    }
}

void test_range_start_warmup_composes_with_projection() {
    ProjectionHarness harness;
    // Range start on the 60m grid (the 01:00 bucket open): nothing precedes
    // it, so the finite projection aggregates the same feed as the plain
    // projection — the four-child historical 60m bucket, then the available
    // two-child tail — through the shared range-start suffix logic.
    harness.set_syminfo_metadata(
        "security_range_start_ms", 3'600'000.0);
    const auto bars = make_feed();
    harness.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    CHECK(harness.last_error().empty(), "range-start composition run succeeds");
    CHECK(harness.dispatches.size() == 2,
          "range-start feed projects once per retained HTF bucket");
    if (harness.dispatches.size() == 2) {
        const Dispatch& historical = harness.dispatches[0];
        CHECK(historical.complete, "grid-aligned historical bucket is complete");
        CHECK(same(historical.bar.open, 10.0), "grid-aligned projection open");
        CHECK(same(historical.bar.high, 44.0), "grid-aligned projection high");
        CHECK(same(historical.bar.low, 6.0), "grid-aligned projection low");
        CHECK(same(historical.bar.close, 40.0), "grid-aligned projection close");
        CHECK(same(historical.bar.volume, 10.0), "grid-aligned projection volume");

        const Dispatch& tail = harness.dispatches[1];
        CHECK(!tail.complete, "grid-aligned tail remains incomplete");
        CHECK(same(tail.bar.close, 60.0), "grid-aligned tail available close");
    }

    const double expected_chart[] = {40.0, 40.0, 40.0, 40.0, 60.0, 60.0};
    CHECK(harness.chart_values.size() == 6,
          "range-start composition preserves every chart child");
    for (std::size_t i = 0;
         i < harness.chart_values.size() && i < 6; ++i) {
        CHECK(same(harness.chart_values[i], expected_chart[i]),
              "range-start projected chart sequence");
    }
}

void test_stated_hour_keeps_same_date_projection() {
    ProjectionHarness harness;
    // A stated 01:15 start resolves to 00:00. All four children of
    // the 01:00 hour see its close, then the two children of the tail.
    harness.set_syminfo_metadata(
        "security_range_start_ms", 4'500'000.0);
    const auto bars = make_feed();
    harness.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    CHECK(harness.last_error().empty(), "mid-bucket composition run succeeds");
    // Derived, not measured. expectation corrected: 1 -> 2 projections,
    // first four reads na -> 40, because both hours open on that UTC date.
    CHECK(harness.dispatches.size() == 2, "both requested hours are present");
    if (harness.dispatches.size() == 2) {
        CHECK(harness.dispatches[0].complete, "first hour is complete");
        CHECK(same(harness.dispatches[0].bar.close, 40.0), "first hour close");
        const Dispatch& tail = harness.dispatches[1];
        CHECK(!tail.complete, "retained tail remains incomplete");
        CHECK(same(tail.bar.open, 40.0), "retained tail open is the 02:00 child");
        CHECK(same(tail.bar.high, 66.0), "retained tail high");
        CHECK(same(tail.bar.low, 34.0), "retained tail low");
        CHECK(same(tail.bar.close, 60.0), "retained tail available close");
        CHECK(same(tail.bar.volume, 11.0), "retained tail volume");
    }

    const double expected_chart[] = {
        40.0, 40.0, 40.0, 40.0, 60.0, 60.0,
    };
    CHECK(harness.chart_values.size() == 6,
          "mid-bucket composition preserves every chart child");
    for (std::size_t i = 0;
         i < harness.chart_values.size() && i < 6; ++i) {
        CHECK(same(harness.chart_values[i], expected_chart[i]),
              "mid-bucket projected chart sequence");
    }
}

void test_stream_warmup_is_history_and_live_bars_grow() {
    ProjectionHarness harness;
    const auto bars = make_feed();

    CHECK(harness.stream_begin(bars.data(), 4, "15", "15"),
          "stream begin succeeds");
    // expectation corrected: closes 10, 20, 30, 40 -> 40 once, because the bars before
    // the live ones are history, for which the page's sentence holds.
    CHECK(harness.dispatches.size() == 1, "stream warmup reads the period once");
    if (harness.dispatches.size() == 1) {
        CHECK(harness.dispatches[0].complete, "the warmup's hour is complete");
        CHECK(same(harness.dispatches[0].bar.close, 40.0),
              "stream warmup reads the hour's final close");
    }

    CHECK(harness.stream_push_tick(
              TradeTick{7'200'000, 1, 50.0, 5.0}),
          "first realtime tick accepted");
    CHECK(harness.stream_advance_time(8'100'000),
          "first realtime input bar finalized");
    CHECK(harness.dispatches.size() == 2,
          "realtime continuation dispatches next partial");
    CHECK(same(harness.dispatches.back().bar.close, 50.0),
          "realtime continuation exposes available close");
    CHECK(!harness.dispatches.back().complete,
          "realtime continuation remains partial");

    CHECK(harness.stream_push_tick(
              TradeTick{8'100'000, 2, 60.0, 6.0}),
          "second realtime tick accepted");
    CHECK(harness.stream_advance_time(9'000'000),
          "second realtime input bar finalized");
    CHECK(harness.dispatches.size() == 3,
          "second realtime partial dispatched");
    CHECK(same(harness.dispatches.back().bar.close, 60.0),
          "realtime aggregation advances progressively");
    CHECK(!harness.dispatches.back().complete,
          "second realtime bar is still partial");
    CHECK(harness.stream_end(), "stream ends cleanly");
}

}  // namespace

int main() {
    test_projects_full_bucket_then_holds();
    test_incomplete_tail_projects_available_aggregate();
    test_lookahead_off_is_not_projected();
    test_gaps_on_reads_a_period_where_it_opens();
    test_equal_timeframe_is_not_projected();
    test_heikinashi_reads_the_whole_period();
    test_finer_input_reads_the_whole_period();
    test_range_start_warmup_composes_with_projection();
    test_stated_hour_keeps_same_date_projection();
    test_stream_warmup_is_history_and_live_bars_grow();
    if (failures != 0) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_historical_security_lookahead_projection passed.\n");
    return 0;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef pending_orders_
#undef PendingOrder
#undef PineStrategyHost
