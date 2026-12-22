// O1W fail-before: compile this unit against 583c2217d2's header closure.
// The first diagnostic must be the missing pineforge/metrics_fold.hpp.
// The supervisor records that remote diagnostic; no local build is allowed.
#include <pineforge/metrics_fold.hpp>

// metrics_fold.hpp must remain usable without the engine header.
#ifdef PINEFORGE_HAS_SCRIPT_RUN_PREPARE_V1
#error metrics_fold.hpp unexpectedly includes the engine
#endif

#include <pineforge/metrics_stream.hpp>
#include <pineforge/run_failure.hpp>

#include "../src/report_value_invalid.hpp"
#include "equity_stats_reference.hpp"
#include "metrics_streaming_stop_fixture.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <vector>

namespace {
using namespace pineforge::metrics;
int failures = 0;
int checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

std::uint64_t random_state = 0x243f6a8885a308d3ULL;
std::uint64_t random_word() {
    random_state += 0x9e3779b97f4a7c15ULL;
    auto x = random_state;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

std::vector<pineforge::TradeC> trades() {
    std::vector<pineforge::TradeC> rows(29);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto& row = rows[i];
        row.pnl = i % 3 == 0 ? -13.25 : i % 3 == 1 ? 19.5 : -0.0;
        row.pnl_pct = row.pnl * 0.03125;
        row.commission = 0.125;
        row.is_long = static_cast<int>(i % 2);
        row.entry_bar_index = static_cast<int>(i * 3);
        row.exit_bar_index = row.entry_bar_index + static_cast<int>(i % 5);
    }
    return rows;
}

void compare(std::vector<pf_equity_point_t> points, const std::string& zone,
             double capital, bool anchor, bool rewrite) {
    const auto rows = trades();
    const auto n = static_cast<std::int64_t>(points.size());
    std::int64_t exposed = 0;
    EquityMetricsFold fold;
    for (std::int64_t i = 0; i < n; ++i) {
        const bool observation = !anchor || i != 0;
        const bool in_market = observation && i % 3 == 1;
        if (in_market) ++exposed;
        auto original = points[static_cast<std::size_t>(i)];
        if (rewrite && i == n - 1) {
            // A terminal mark and then a presentation mark can change the
            // last value AND its month. Neither provisional value may leak.
            original.equity += 123456.0;
            original.time_ms += 70LL * 86400000LL;
        }
        fold.fold(original, equity_month_key(original.time_ms, zone),
                  observation, in_market);
        if (rewrite && i == n - 1) {
            // A provisional held defect must disappear with its replacement,
            // even after first_pass() has inspected it in a value copy.
            auto invalid = points.back();
            invalid.equity = std::numeric_limits<double>::quiet_NaN();
            invalid.open_profit = std::numeric_limits<double>::infinity();
            CHECK(fold.replace_last(invalid, equity_month_key(invalid.time_ms, zone)));
            CHECK(fold.first_pass().point_count == n);
            auto terminal = points.back();
            terminal.equity -= 33.0;
            fold.replace_last(terminal, equity_month_key(terminal.time_ms, zone));
            fold.replace_last(points.back(), equity_month_key(points.back().time_ms, zone));
        }
        if (i % 17 == 0) CHECK(fold.first_pass().point_count == i + 1);
    }
    const auto first = fold.first_pass();
    CHECK(first.point_count == n);
    CHECK(first.observation_count == n - (anchor && n > 0 ? 1 : 0));
    CHECK(first.bars_in_market == exposed);
    const EquityMetricInputs inputs{capital, 101.0, 97.25, -31.5};

    // R13: the production array producers in this run are the oracle.
    // Apply the same comparison even when a field will be absent.
    const pf_equity_point_t* array_points = points.empty() ? nullptr : points.data();
    pf_metrics_t array{};
    pf_metrics_t streamed{};
    struct Block {
        TradeFilter filter;
        pf_trade_stats_t pf_metrics_t::*member;
    };
    const Block blocks[] = {
        {TradeFilter::ALL, &pf_metrics_t::all},
        {TradeFilter::LONG, &pf_metrics_t::longs},
        {TradeFilter::SHORT, &pf_metrics_t::shorts},
    };
    for (const auto& block : blocks) {
        const auto array_stats = [&] {
            return compute_trade_stats(rows.data(), static_cast<int>(rows.size()),
                                       block.filter, capital);
        };
        const auto folded_stats = [&] {
            TradeStatsAccumulator accumulator(block.filter, capital);
            for (const auto& row : rows) accumulator.fold(row);
            return accumulator.finish();
        };
        array.*block.member = array_stats(); // moved: an overflow carries on and prints absent
        streamed.*block.member = folded_stats();
        CHECK(std::memcmp(&(array.*block.member), &(streamed.*block.member),
                          sizeof(pf_trade_stats_t)) == 0);
    }
    const auto array_equity = [&] {
        return compute_equity_stats(array_points, n, capital, zone,
            inputs.first_open, inputs.last_close, exposed, inputs.net_profit,
            first.observation_count);
    };
    {
        array.equity = array_equity(); // moved: an overflow carries on and prints absent
        // Mask ONLY the four pending ratios in the live array oracle.
        auto first_only = array;
        const double nan = std::numeric_limits<double>::quiet_NaN();
        first_only.equity.sharpe_monthly = first_only.equity.sortino_monthly = nan;
        first_only.equity.sharpe_bar = first_only.equity.sortino_bar = nan;
        const auto got_first = finalize_metrics(
            first, inputs, streamed.all, streamed.longs, streamed.shorts);
        CHECK(std::memcmp(&got_first, &first_only, sizeof(array)) == 0);
    }

    EquityMetricsSecondPass second(first);
    for (std::int64_t i = 0; i < n; ++i) {
        const bool observation = !anchor || i != 0;
        const bool in_market = observation && i % 3 == 1;
        auto point = points[static_cast<std::size_t>(i)];
        if (rewrite && i == n - 1) point.equity += 9999.0;
        second.fold(point, equity_month_key(point.time_ms, zone), observation, in_market);
        if (rewrite && i == n - 1) {
            auto invalid = points.back();
            invalid.equity = std::numeric_limits<double>::quiet_NaN();
            invalid.open_profit = std::numeric_limits<double>::infinity();
            CHECK(second.replace_last(invalid, equity_month_key(invalid.time_ms, zone)));
            CHECK(!second.finish().matches(first));
            second.replace_last(points.back(), equity_month_key(points.back().time_ms, zone));
        }
        if (i % 31 == 0 && i < n - 1) CHECK(!second.finish().complete);
    }
    const auto ratios = second.finish();
    CHECK(ratios.matches(first));
    static_assert(sizeof(pf_metrics_t) == 768, "raw metric contract");
    const auto again = second.finish();
    { // moved: an overflow carries on and prints absent
        const auto got = finalize_metrics(
            first, inputs, streamed.all, streamed.longs, streamed.shorts, &ratios);
        CHECK(std::memcmp(&got, &array, 768) == 0);
        const auto repeated = finalize_metrics(
            fold.first_pass(), inputs, streamed.all, streamed.longs, streamed.shorts, &again);
        CHECK(std::memcmp(&repeated, &array, 768) == 0);
    }

    if (n > 0) {
        auto different = fold;
        auto point = points.back();
        point.open_profit += 1.0;
        different.replace_last(point, equity_month_key(point.time_ms, zone));
        CHECK(!ratios.matches(different.first_pass()));
    }
    if (n > 3) {
        EquityMetricsSecondPass reordered(first);
        for (std::int64_t i = 0; i < n; ++i) {
            const std::int64_t index = i == 1 ? 2 : i == 2 ? 1 : i;
            const auto& point = points[static_cast<std::size_t>(index)];
            const bool observation = !anchor || index != 0;
            reordered.fold(point, equity_month_key(point.time_ms, zone),
                           observation, observation && index % 3 == 1);
        }
        // Count and endpoint equality alone cannot authorize a second walk.
        CHECK(!reordered.finish().matches(first));
    }
}

void runup_percent_after_revisiting_peak() {
    constexpr std::int64_t day = 86'400'000;
    const pf_equity_point_t points[] = {
        {0, 100, 0}, {day, 90, 0}, {2 * day, 100, 0},
        {3 * day, 96, 0}, {4 * day, 99, 0},
    };
    EquityMetricsFold fold;
    for (const auto& point : points) fold.fold(point, equity_month_key(point.time_ms, "UTC"));
    // Both moves of 10 use 100: the same high and peak on every visit.
    const EquityExtremes path{10, 10, 10, 10};
    const auto folded = fold.first_pass(&path);
    const auto array = compute_equity_stats(ArrayCurve(points, 5), 5, 100, "UTC", 1, 1, 0, -1, 5, &path);
    // expectation corrected: 10/90 -> 10/100, because the rise from 90 ends at 100.
    CHECK(array.max_equity_runup == 10.0);
    CHECK(array.max_equity_runup_pct == 10.0 / 100.0 * 100.0);
    CHECK(folded.max_runup == 10.0);
    CHECK(folded.max_runup_pct == 10.0 / 100.0 * 100.0);
}

void finalize_annualization_span_rule() {
    constexpr std::int64_t time = 1704067200000LL;
    constexpr std::int64_t day = 86'400'000LL; // Report schema's strict boundary.
    constexpr double capital = 10000.0;
    struct Case {
        const char* name;
        std::int64_t span;
        double final_equity;
        bool finite_compounded;
        bool proportional;
    };
    const Case cases[] = {
        {"seven_minutes_pow_overflow", 7 * 60'000, 10800.0, false, true},
        // HEAD's outcome kept; no TradingView reading (probe row :34)
        {"six_hours_finite_pow", 6 * 60 * 60'000, 10050.0, true, true},
        // HEAD's outcome kept; no TradingView reading (probe row :34)
        {"one_ms_under_day", day - 1, 10050.0, true, true},
        {"exactly_one_day", day, 10050.0, true, false},
        {"one_ms_over_day", day + 1, 10050.0, true, false},
        {"one_day_pow_overflow", day, 100000.0, false, true},
    };
    for (const auto& test : cases) {
        const int failures_before = failures;
        const pf_equity_point_t curve[] = {
            {time, capital, 0.0}, {time + 60'000, 9900.0, 0.0},
            {time + test.span, test.final_equity, 0.0},
        };
        EquityMetricsFold fold;
        for (const auto& point : curve)
            fold.fold(point, equity_month_key(point.time_ms, "UTC"));
        // Only a 100 drop from 10000 is supplied: 1%.
        const EquityExtremes path{0, 100, 0, 1};
        const auto first = fold.first_pass(&path);
        const EquityMetricInputs inputs{capital, 1.0, 1.0, test.final_equity - capital};
        CHECK(first.point_count == 3 && first.first.equity == inputs.initial_capital);
        CHECK(first.last.time_ms - first.first.time_ms == test.span);
        CHECK(first.nonfinite_field == nullptr);

        // Check the independent walk and the fold against the two formulas.
        const auto want = equity_stats_reference::compute_equity_stats(
            curve, 3, capital, "UTC", 1.0, 1.0, 0, inputs.net_profit, path);
        // Document arithmetic: 31,557,600,000 ms/year, percent = 100 * return.
        // Compute both forms even for sub-day rows to prove discrimination.
        const double periods = 1.0 / (static_cast<double>(test.span) / 31'557'600'000.0);
        const double gain = test.final_equity / capital - 1.0;
        const double simple = 100.0 * (periods * gain);
        const double power = std::pow(test.final_equity / capital, periods);
        const double compounded = 100.0 * (power - 1.0);
        CHECK(std::isfinite(simple));
        CHECK(std::isfinite(power) == test.finite_compounded);
        CHECK(std::isfinite(compounded) == test.finite_compounded);
        CHECK(simple != compounded);
        const double expected_cagr = test.proportional ? simple : compounded;
        const double drawdown_pct = (capital - curve[1].equity) / capital * 100.0;
        const double expected_calmar = expected_cagr / drawdown_pct;
        CHECK(drawdown_pct > 0.0);
        CHECK(std::isfinite(want.cagr) && std::isfinite(want.calmar));
        CHECK(std::memcmp(&want.cagr, &expected_cagr, sizeof(double)) == 0);
        CHECK(std::memcmp(&want.calmar, &expected_calmar, sizeof(double)) == 0);
        try {
            // Exercise the ordinary report's finalizer directly; no second
            // pass is needed for CAGR/Calmar. This must cover the first site
            // even when compute_equity_stats retains its correct branch.
            const auto got = finalize_equity_metrics(first, inputs);
            CHECK(std::isfinite(got.cagr) && std::isfinite(got.calmar));
            CHECK(std::memcmp(&got.cagr, &want.cagr, sizeof(double)) == 0);
            CHECK(std::memcmp(&got.calmar, &want.calmar, sizeof(double)) == 0);
        } catch (const std::exception& error) {
            std::fprintf(stderr, "annualization finalizer: %s\n", error.what());
            CHECK(false);
        }
        if (failures != failures_before)
            std::fprintf(stderr, "annualization control: %s\n", test.name);
    }
}

void failure_order() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const double max = std::numeric_limits<double>::max();
    constexpr std::int64_t time = 1704067200000LL;
    constexpr std::int64_t year = 31'557'600'000LL;
    constexpr std::int64_t day = 86'400'000LL;
    struct Case {
        std::vector<pf_equity_point_t> points;
        EquityMetricInputs inputs;
        double (*read)(const pf_report_t&);
        double expected;
        EquityExtremes path{};
    };
    const Case cases[] = {
        // Both fields survive even when their first absences occur in different rows.
        {{{time, 1, 0}, {time + 1, nan, 0}, {time + 2, 1, 0}, {time + 3, 1, inf}},
         {1, 1, 1, 0}, [](const auto& r) { return r.equity_curve[3].open_profit; }, nan},
        {{{time, 1, 0}, {time + 1, 1, nan}, {time + 2, inf, 0}, {time + 3, 1, 0}},
         {1, 1, 1, 0}, [](const auto& r) { return r.equity_curve[1].open_profit; }, nan},
        {{{time, 1, 0}, {time + 1, nan, inf}, {time + 2, 1, 0}},
         {1, 1, 1, 0}, [](const auto& r) { return r.equity_curve[1].equity; }, nan},
        {{{time, max, 0}, {time + 1, -max, 0}, {time + 2, nan, 0}},
         {1, 1, 1, 0}, [](const auto& r) { return r.metrics.equity.max_equity_drawdown; }, nan, {0, inf, 0, inf}},
        // The rebound divides by its high of 1, so the last mark is the first invalid value.
        {{{time, 2, 0}, {time + 1, 1e-307, 0}, {time + 2, 1, 0}, {time + 3, nan, 0}},
         {2, 1, 1, 0}, [](const auto& r) { return r.equity_curve[3].equity; }, nan},
        {{{time, nan, 0}, {time + 1, 1, inf}},
         {nan, 1, 1, 0}, [](const auto& r) { return r.metrics.equity.buy_hold_return; }, nan},
        {{{time, nan, 0}, {time + 1, 1, inf}},
         {1, inf, 1, 0}, [](const auto& r) { return r.metrics.equity.buy_hold_return_pct; }, -100.0},
        // A finite last price multiplied by 100 overflows the percentage alone.
        {{{time, 1, 0}, {time + 1, 1, 0}},
         {1, 1, max, 0}, [](const auto& r) { return r.metrics.equity.buy_hold_return_pct; }, nan},
        {{{time, nan, 0}, {time + 1, 1, inf}},
         {1, inf, 1, inf}, [](const auto& r) { return r.net_profit; }, nan},
        // The last four rows overflow only the variance or downside square.
        {{{time, 1, 0}, {time + year, 1e200, 0}, {time + 2 * year, 1, 0}},
         {1, 1, 1, 0}, [](const auto& r) { return r.metrics.equity.sharpe_monthly; }, 0.0},
        {{{time, 1, 0}, {time + day, 1e200, 0}, {time + 2 * day, 1, 0}},
         {1, 1, 1, 0}, [](const auto& r) { return r.metrics.equity.sharpe_bar; }, 0.0},
        {{{time, 1, 0}, {time + year, -1e200, 0},
          {time + 2 * year, 1, 0}, {time + 3 * year, -1e200, 0}},
         {1, 1, 1, 0}, [](const auto& r) { return r.metrics.equity.sortino_monthly; }, 0.0},
        {{{time, 1, 0}, {time + day, -1e200, 0},
          {time + 2 * day, 1, 0}, {time + 3 * day, -1e200, 0}},
         {1, 1, 1, 0}, [](const auto& r) { return r.metrics.equity.sortino_bar; }, 0.0},
    };
    for (const auto& test : cases) {
        EquityMetricsFold fold;
        for (const auto& point : test.points)
            fold.fold(point, equity_month_key(point.time_ms, "UTC"));
        const auto first = fold.first_pass(&test.path);
        EquityMetricsSecondPass second(first);
        for (const auto& point : test.points)
            second.fold(point, equity_month_key(point.time_ms, "UTC"));
        const auto ratios = second.finish();
        CHECK(ratios.matches(first));
        const auto n = static_cast<std::int64_t>(test.points.size());
        const auto array = compute_equity_stats(ArrayCurve(test.points.data(), n), n,
            test.inputs.initial_capital, "UTC", test.inputs.first_open, test.inputs.last_close,
            0, test.inputs.net_profit, n, &test.path);
        const auto folded = finalize_equity_metrics(first, test.inputs, &ratios);
        const auto again = second.finish();
        const auto repeated = finalize_equity_metrics(fold.first_pass(&test.path), test.inputs, &again);
        auto points = test.points;
        for (auto& point : points) pineforge::report::publish_point(point);
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto& original = test.points[i];
            CHECK(points[i].time_ms == original.time_ms);
            CHECK(std::isfinite(original.equity) ? points[i].equity == original.equity
                                                 : std::isnan(points[i].equity));
            CHECK(std::isfinite(original.open_profit) ? points[i].open_profit == original.open_profit
                                                      : std::isnan(points[i].open_profit));
        }
        const auto published = [&](pf_equity_stats_t e) {
            pf_report_t report{};
            report.net_profit = test.inputs.net_profit;
            report.equity_curve = points.data();
            report.equity_curve_len = n;
            report.metrics.equity = e;
            pineforge::report::publish_scalars(report);
            const auto value = test.read(report);
            // moved: an overflow carries on and prints absent
            CHECK(value == test.expected || (std::isnan(test.expected) && std::isnan(value)));
            return report.metrics.equity;
        };
        const auto a = published(array), b = published(folded), c = published(repeated);
        const auto last = test.points.back();
        CHECK(std::isfinite(last.open_profit) ? a.open_pl == last.open_profit : std::isnan(a.open_pl));
        CHECK(std::memcmp(&a, &b, sizeof a) == 0);
        CHECK(std::memcmp(&a, &c, sizeof a) == 0);
        CHECK(a.time_in_market_pct == 0.0);
    }
    // Only the long group overflows: the short rebate cancels one payment
    // in the combined sum. A later absent price cannot erase either result.
    std::vector<pineforge::TradeC> rows(4);
    rows[0].is_long = rows[2].is_long = 1;
    rows[0].commission = rows[2].commission = 1e308;
    rows[1].commission = -1e308;
    rows[3].entry_price = inf;
    for (auto filter : {TradeFilter::ALL, TradeFilter::LONG}) {
        const auto array = compute_trade_stats(rows.data(), 4, filter, 1);
        TradeStatsAccumulator accumulator(filter, 1);
        for (const auto& row : rows) accumulator.fold(row);
        const auto folded = accumulator.finish();
        CHECK(std::memcmp(&array, &folded, sizeof array) == 0); // moved: an overflow carries on and prints absent
        const double fee = pineforge::report::number(folded.commission_paid);
        CHECK(filter == TradeFilter::ALL ? fee == 1e308 : std::isnan(fee)); // moved: an overflow carries on and prints absent
    }
}

void cases() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const std::vector<std::vector<pf_equity_point_t>> edge{
        {},
        {{1706745600000LL, 123.0, -0.0}},
        {{1706745600000LL, 0.0, 0.0}},
        {{1706745600000LL, -7.0, -3.0}},
        {{1706745599999LL, 101.0, 0.0}, {1706745600000LL, 99.0, -2.0}},
        {{1706745599999LL, 0.0, 0.0}, {1706745600000LL, -1.0, -1.0}},
        {{1704067200000LL, 101.0, 0.0}, {1706745600000LL, -3.0, -1.0},
         {1709251200000LL, 0.0, -0.0}, {1711929600000LL, 97.0, 4.0},
         {1714521600000LL, 103.0, 3.0}},
        // Civil months differ from UTC around New York's midnight.
        {{1706751000000LL, 100.0, 0.0}, {1706763600000LL, 98.0, -2.0},
         {1709253000000LL, 104.0, 4.0}, {1709269200000LL, 101.0, 1.0},
         {1711944000000LL, 96.0, -4.0}, {1714536000000LL, 102.0, 2.0}},
        {{1704067200000LL, nan, nan}, {1706745600000LL, 1.0, -0.0},
         {1709251200000LL, inf, 1.0}, {1711929600000LL, 0.0, -2.0}},
        {{1704067200000LL, 100.0, -0.0}, {1706745600000LL, 100.0, 0.0},
         {1709251200000LL, 100.0, -0.0}, {1711929600000LL, 100.0, 0.0}},
        {{1704067200000LL, 100.0, 0.0}, {1704067200000LL, 97.0, -3.0},
         {1704067200000LL, 101.0, 1.0}},
        {{1704067200000LL, 0x1p53, 0.0}, {1706745600000LL, 1.0, -0.0},
         {1709251200000LL, 0x1p53, 0.0}, {1711929600000LL, 1.0, -0.0},
         {1714521600000LL, 0x1p53, 0.0}},
        // A nonpositive span still walks monthly returns.
        {{1711929600000LL, 100.0, 0.0}, {1709251200000LL, 97.0, -3.0},
         {1706745600000LL, 101.0, 1.0}},
    };
    for (const auto& zone : {"UTC", "Etc/UTC", "America/New_York", "Asia/Taipei"}) {
        for (const auto& curve : edge) {
            for (const auto capital : {10000.0, 0.0, -1.0, nan}) {
                compare(curve, zone, capital, false, false);
                compare(curve, zone, capital, true, true);
            }
        }
        for (int trial = 0; trial < 24; ++trial) {
            std::vector<pf_equity_point_t> points;
            const std::size_t count = 3 + random_word() % 503;
            double equity = 100.0;
            for (std::size_t i = 0; i < count; ++i) {
                if (i % 43 == 0) equity = 0.0;
                else if (i % 61 == 0) equity = -11.0;
                else equity += static_cast<double>(random_word() % 801) * 0.125 - 37.0;
                points.push_back({1577836800000LL + static_cast<std::int64_t>(i) * 86400000LL,
                                  equity, (i % 2 == 0 ? 1.0 : -1.0) * 0.25});
            }
            compare(points, zone, 10000.0, trial % 2 == 0, true);
        }
        // Main's compounded-overflow fallback inputs, compared with its live
        // array producer rather than a hard-coded expected CAGR.
        compare({{1704067200000LL, 1, 0}, {1704153600000LL, 1e300, 0}},
                zone, 1.0, false, true);
        compare({{-5'000'000'000'000'000'000LL, 1, 0}, {0, 1, 0},
                 {5'000'000'000'000'000'000LL, 1, 0}},
                zone, 1.0, false, true);
    }
}
} // namespace

// streaming-ratio extension: unlike O1W's existing two-walk fold, streaming-ratio must commit the
// return only on release and finish repeatedly without replaying the curve.
// This added row is RED on the first-stage stub, not an expected-failure test.
static void released_held_return_row() {
    namespace mt = metrics_streaming_test;
    using namespace pineforge::metrics;
    mt::HeldScript script;
    script.append({mt::epoch, 100., 0.});
    script.append({mt::epoch + mt::day, 104., 4.});
    script.amend(1, {mt::epoch + mt::day, 102., 0.});
    script.amend(1, {mt::epoch + mt::day, 101., 0.});
    script.append({mt::epoch + 2 * mt::day, 97., 0.});
    const auto points = mt::source(script.final);
    const auto want = mt::legacy(points);
    auto config = mt::config();
    config.streaming_sharpe = StreamingSharpeV1::Off;
    config.metrics_needed = kMetricsNeedSortinoBarV1;
    std::unique_ptr<StreamingEquityRatiosV1> fold;
    const auto status = make_streaming_equity_ratios_v1(config, mt::plan(points), {}, fold);
    CHECK(status == MetricsStreamingStatusV1::Ok);
    if (status != MetricsStreamingStatusV1::Ok) return;
    CHECK(fold != nullptr);
    if (!fold) return;
    for (const auto& event : script.events) {
        const int key = equity_stats_reference::month_key_utc(event.point.time_ms);
        CHECK((event.amendment ? fold->amend_held(event.index, event.point, key)
                               : fold->append(event.point, key)) == MetricsStreamingStatusV1::Ok);
    }
    MetricsStreamingResultV1 result, repeated;
    CHECK(fold->finish(result) == MetricsStreamingStatusV1::Ok);
    CHECK(fold->finish(repeated) == MetricsStreamingStatusV1::Ok);
    CHECK(result.receipt.route == MetricsRatioRouteV1::Streaming);
    CHECK(mt::same(result.sortino_bar, want.sortino));
    CHECK(mt::same(result.downside_sum, want.down));
    CHECK(mt::same(repeated.sortino_bar, want.sortino));
    CHECK(mt::same(repeated.downside_sum, want.down));
}

int main() {
    runup_percent_after_revisiting_peak();
    finalize_annualization_span_rule();
    cases();
    failure_order();
    released_held_return_row();
    std::printf("metrics fold: first=%zu bytes, second=%zu bytes; %d checks, %d failures\n",
                sizeof(EquityMetricsFold), sizeof(EquityMetricsSecondPass), checks, failures);
    return failures ? 1 : 0;
}
