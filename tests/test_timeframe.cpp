#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#include <pineforge/timeframe.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

// ─── helpers ───────────────────────────────────────────────────────────────────

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                           \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);    \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

static Bar make_bar(double o, double h, double l, double c, double v,
                    int64_t ts_ms) {
    return Bar{o, h, l, c, v, ts_ms};
}

// ─── TF string parsing ────────────────────────────────────────────────────────

static void test_tf_to_seconds() {
    std::printf("test_tf_to_seconds\n");
    CHECK(tf_to_seconds("1")   == 60);
    CHECK(tf_to_seconds("5")   == 300);
    CHECK(tf_to_seconds("15")  == 900);
    CHECK(tf_to_seconds("30")  == 1800);
    CHECK(tf_to_seconds("60")  == 3600);
    CHECK(tf_to_seconds("120") == 7200);
    CHECK(tf_to_seconds("240") == 14400);
    CHECK(tf_to_seconds("D")   == 86400);
    CHECK(tf_to_seconds("1D")  == 86400);
    CHECK(tf_to_seconds("W")   == 604800);
    CHECK(tf_to_seconds("1W")  == 604800);
    CHECK(tf_to_seconds("1S")  == 1);
    const double one_month = tf_to_seconds("1M");
    CHECK(std::isfinite(one_month) && one_month > 0 && one_month == kNominalSecondsPerMonth);
    CHECK(tf_to_seconds("M")   == kNominalSecondsPerMonth);
    CHECK(tf_to_seconds("2M")  == 2 * kNominalSecondsPerMonth);
    CHECK(tf_to_seconds("12M") == 12 * kNominalSecondsPerMonth);
    CHECK(kNominalSecondsPerMonth == 2628003);  // TradingView: in_seconds("1M") = 2628003 (2026-11-28)
    CHECK(tf_to_seconds("2M")  == 5256006);
    CHECK(tf_to_seconds("12M") == 31536036);
}

static void test_tf_ratio() {
    std::printf("test_tf_ratio\n");
    // 5-min bars aggregated to 15-min => ratio 3
    CHECK(tf_ratio("5", "15") == 3);
    // 1-min to 60-min => ratio 60
    CHECK(tf_ratio("1", "60") == 60);
    // 1-min to daily => 1440
    CHECK(tf_ratio("1", "D") == 1440);
    // 5-min to daily => 288
    CHECK(tf_ratio("5", "D") == 288);
    // daily to weekly => 7 (approximate but that's the convention)
    // Actually 604800/86400 = 7
    CHECK(tf_ratio("D", "W") == 7);
    // target < input => error
    CHECK(tf_ratio("60", "5") == -2);
    // same timeframe => 1
    CHECK(tf_ratio("5", "5") == 1);
    // monthly is calendar-based
    CHECK(tf_ratio("1", "M") == -1);
    CHECK(tf_ratio("D", "M") == -1);
}

static void test_detect_timeframe_sample() {
    Bar ticks[2]{};
    ticks[1].timestamp = 500;
    CHECK(detect_timeframe(ticks, 2) == detect_timeframe(ticks, 1));

    Bar bars[4]{};
    bars[1].timestamp = 60'000;
    bars[2].timestamp = 60'000;
    bars[3].timestamp = 0;
    CHECK(detect_timeframe(bars, 4) == detect_timeframe(bars, 2));
}

static void test_detect_timeframe_extreme_timestamp_gaps() {
    const auto earliest = std::numeric_limits<int64_t>::min();
    const auto latest = std::numeric_limits<int64_t>::max();
    const Bar bars[] = {
        make_bar(1, 1, 1, 1, 1, earliest),
        make_bar(1, 1, 1, 1, 1, latest),
        make_bar(1, 1, 1, 1, 1, earliest + 300000),
        make_bar(1, 1, 1, 1, 1, earliest + 600000),
    };

    // expectation corrected: "W" -> "", "1" -> "" and "W" -> "5", because the distance itself
    // is the timeframe and no longer the nearest of ten (docs/pages/timeframes.md). The widest
    // distance is none, a step back in time is none, and of two equally frequent ones the
    // shorter is the bars' own.
    CHECK(detect_timeframe(bars, 2).empty());
    CHECK(detect_timeframe(bars + 1, 2).empty());
    CHECK(detect_timeframe(bars, 4) == "5");
}

// docs/pages/timeframes.md, "Auto-detection": the distance between the bars is the timeframe.
static void test_detect_timeframe_is_the_distance() {
    std::printf("test_detect_timeframe_is_the_distance\n");
    constexpr int64_t second = 1000, minute = 60 * second, hour = 60 * minute, day = 24 * hour;
    struct Row {
        const char* bars;
        std::vector<int64_t> distances;
        const char* timeframe;  // Empty where the caller has to state it.
    };
    // Bars at the opening and four hours later, over two weeks.
    std::vector<int64_t> four_hours;
    for (int bar = 0; bar < 20; ++bar)
        four_hours.push_back(bar % 2 == 0 ? 4 * hour : bar % 10 == 9 ? 68 * hour : 20 * hour);
    const Row rows[] = {
        {"a second", {second, second}, "1S"},
        {"30 seconds", {30 * second, 30 * second}, "30S"},
        {"a minute, with bars missing", {minute, 2 * minute, minute, 5 * minute, minute}, "1"},
        {"10 minutes", {10 * minute, 10 * minute}, "10"},
        {"45 minutes", {45 * minute, 45 * minute}, "45"},
        {"4 hours, two bars a day", four_hours, "240"},
        {"12 hours", {12 * hour, 12 * hour}, "720"},
        {"a day, over a weekend", {day, day, 3 * day, day}, "D"},
        {"2 days, without a day off", std::vector<int64_t>(6, 2 * day), "2D"},
        {"a week", {7 * day, 7 * day}, "W"},
        {"2 weeks", {14 * day, 14 * day}, "2W"},
        {"a month", {31 * day, 28 * day, 31 * day, 30 * day}, "M"},
        {"half a second", {second / 2, second / 2}, ""},
        {"90 seconds", {90 * second, 90 * second}, ""},
        {"13 hours, around the clock", {13 * hour, 11 * hour, 13 * hour, 11 * hour}, ""},
        {"13 hours, from the second bar", {11 * hour, 13 * hour, 11 * hour}, ""},
        {"two bars over a weekend", {3 * day}, ""},
        {"3 days, with weekends", {3 * day, 5 * day, 3 * day, 5 * day, 5 * day}, ""},
        {"3 months", {90 * day, 91 * day, 92 * day, 92 * day}, ""},
    };
    for (const Row& row : rows) {
        std::vector<Bar> bars(1);
        for (const int64_t distance : row.distances)
            bars.push_back(make_bar(1, 1, 1, 1, 1, bars.back().timestamp + distance));
        const std::string got = detect_timeframe(bars.data(), static_cast<int>(bars.size()));
        if (got != row.timeframe)
            std::printf("  %s: expected \"%s\", got \"%s\"\n", row.bars, row.timeframe, got.c_str());
        CHECK(got == row.timeframe);
    }
}

// True when `call` throws the refusal a timeframe count past int already
// gets: std::out_of_range coded pine_invalid_argument (timeframe, unparseable).
template <class Call>
static bool refused_like_count_past_int(Call call) {
    try {
        (void)call();
    } catch (const std::out_of_range& error) {
        const RunFailureValue failure = classify_run_failure(error);
        return failure.code == RunFailureCode::pine_invalid_argument && failure.args
            && *failure.args == "{\"argument\":\"timeframe\",\"rule\":\"unparseable\"}";
    } catch (...) {
    }
    return false;
}

static bool seconds_refused(const char* tf) {
    return refused_like_count_past_int([tf] { return tf_to_seconds(tf); });
}

// True when `tf` is refused as a text that names no timeframe.
static bool names_none(const std::string& tf) {
    try {
        (void)tf_to_seconds(tf);
    } catch (const std::invalid_argument& error) {
        const RunFailureValue failure = classify_run_failure(error);
        return failure.code == RunFailureCode::pine_invalid_argument && failure.args
            && *failure.args == "{\"argument\":\"timeframe\",\"rule\":\"unparseable\"}"
            && error.what() == "Cannot parse resolution '" + tf + "'. - Invalid format";
    } catch (...) {
    }
    return false;
}

// A count the parser admits whose seconds do not fit the int this API
// returns. Minutes take the refusal of a count past int; a positive calendar
// count whose seconds exceed int returns -1. The last count that fits keeps
// its exact seconds. A count below 0 names no timeframe, whatever its size.
static void test_tf_to_seconds_int_overflow() {
    std::printf("test_tf_to_seconds_int_overflow\n");
    static_assert(std::numeric_limits<int>::max() / 60 == 35791394, "int is 32-bit");
    static_assert(std::numeric_limits<int>::max() / 604800 == 3550, "int is 32-bit");
    static_assert(std::numeric_limits<int>::max() / 86400 == 24855, "int is 32-bit");
    // The refusal itself: a count past int, refused before any multiply.
    CHECK(seconds_refused("2147483648"));
    // Minutes.
    CHECK(tf_to_seconds("35791394") == 2147483640);
    CHECK(seconds_refused("35791395"));
    CHECK(seconds_refused("71582789"));  // its product wraps to 44
    CHECK(seconds_refused("2147483647"));
    // Weeks.
    CHECK(tf_to_seconds("3550W") == 2147040000);
    CHECK(internal::tf_to_clock_seconds("3551W") == -1);
    // Days: the existing guard.
    CHECK(tf_to_seconds("24855D") == 2147472000);
    CHECK(internal::tf_to_clock_seconds("24856D") == -1);
    // expectation corrected: -2147483640, -2147040000, -2147472000 and three times out of
    // int range -> names no timeframe, because the count is a whole number without a sign
    // (timeframe.hpp, names_timeframe).
    for (const char* tf : {"-35791394", "-3550W", "-24855D", "-35791395", "-3551W", "-24856D"})
        CHECK(names_none(tf));
    // tf_ratio: a minute target past the int is refused, never read as a
    // calendar period; equal calendar-only literals pass their bars through.
    CHECK(tf_ratio("1", "35791394") == 35791394);
    CHECK(refused_like_count_past_int([] { return tf_ratio("1", "35791395"); }));
    CHECK(tf_ratio("24856D", "24856D") == 1);
    CHECK(tf_ratio("3551W", "3551W") == 1);
    CHECK(tf_ratio("W", "3551W") == -1);
}

// ─── Ratio-based aggregation ──────────────────────────────────────────────────

static void test_ratio_aggregation() {
    std::printf("test_ratio_aggregation (3 bars -> 1)\n");

    TimeframeAggregator agg(3);
    CHECK(agg.is_active());

    // Bar 1 of 3
    auto r1 = agg.feed(make_bar(100, 105, 98, 102, 10, 1000));
    CHECK(!r1.is_complete);
    CHECK(r1.sub_bar_count == 1);
    CHECK(r1.bar.open == 100.0);
    CHECK(r1.bar.high == 105.0);
    CHECK(r1.bar.low == 98.0);
    CHECK(r1.bar.close == 102.0);

    // Bar 2 of 3
    auto r2 = agg.feed(make_bar(102, 110, 97, 108, 20, 2000));
    CHECK(!r2.is_complete);
    CHECK(r2.sub_bar_count == 2);
    CHECK(r2.bar.open == 100.0);   // open stays from first bar
    CHECK(r2.bar.high == 110.0);   // max of highs
    CHECK(r2.bar.low == 97.0);     // min of lows
    CHECK(r2.bar.close == 108.0);  // close updates

    // Bar 3 of 3 — completes
    auto r3 = agg.feed(make_bar(108, 112, 100, 106, 30, 3000));
    CHECK(r3.is_complete);
    CHECK(r3.sub_bar_count == 3);
    CHECK(r3.bar.open == 100.0);
    CHECK(r3.bar.high == 112.0);
    CHECK(r3.bar.low == 97.0);
    CHECK(r3.bar.close == 106.0);
    CHECK(r3.bar.volume == 60.0);  // 10+20+30
    CHECK(r3.bar.timestamp == 1000); // timestamp of the first bar

    // Verify last_completed
    Bar lc = agg.last_completed();
    CHECK(lc.open == 100.0);
    CHECK(lc.close == 106.0);

    // Next bar starts a new cycle
    auto r4 = agg.feed(make_bar(106, 107, 104, 105, 5, 4000));
    CHECK(!r4.is_complete);
    CHECK(r4.sub_bar_count == 1);
    CHECK(r4.bar.open == 106.0);
}

static void test_count_only_cycle() {
    TimeframeAggregator counted(0);
    const Bar first = make_bar(1, 1, 1, 1, 1, 1000);
    const Bar second = make_bar(2, 2, 2, 2, 1, 2000);
    const auto a = counted.feed(first);
    const auto b = counted.feed(second);
    CHECK(a.is_complete && b.is_complete && b.sub_bar_count == 1 && b.bar.open == second.open);
}

// ─── Passthrough (default constructor) ────────────────────────────────────────

static void test_passthrough() {
    std::printf("test_passthrough (no aggregation)\n");

    TimeframeAggregator agg;  // default: passthrough
    CHECK(!agg.is_active());

    auto r = agg.feed(make_bar(100, 105, 98, 102, 10, 1000));
    CHECK(r.is_complete);
    CHECK(r.sub_bar_count == 1);
    CHECK(r.bar.open == 100.0);
}

// ─── Calendar-based aggregation (daily from 1-min bars) ──────────────────────

static void test_calendar_daily_aggregation() {
    std::printf("test_calendar_daily_aggregation\n");

    // Aggregate 1-min bars into daily bars.
    // We'll use "D" target with "1" input.
    TimeframeAggregator agg("D", "1");
    CHECK(agg.is_active());

    // Create bars on 2024-01-15 (Monday).
    // 2024-01-15 00:00 UTC = 1705276800 seconds = 1705276800000 ms
    int64_t day1_start_ms = 1705276800LL * 1000;

    // Feed a bar at 00:00
    auto r1 = agg.feed(make_bar(100, 105, 98, 102, 10, day1_start_ms));
    CHECK(!r1.is_complete);
    CHECK(r1.sub_bar_count == 1);

    // Feed a bar at 00:01
    auto r2 = agg.feed(make_bar(102, 106, 101, 104, 15,
                                 day1_start_ms + 60 * 1000));
    CHECK(!r2.is_complete);
    CHECK(r2.sub_bar_count == 2);
    CHECK(r2.bar.open == 100.0);
    CHECK(r2.bar.high == 106.0);

    // Feed a bar at 23:59 same day — with 1m input, the daily aggregate is *complete*
    // once the last minute of the session is merged (TV-style; see TimeframeAggregator).
    auto r3 = agg.feed(make_bar(104, 107, 99, 103, 20,
                                 day1_start_ms + 1439 * 60 * 1000));
    CHECK(r3.is_complete);
    CHECK(r3.bar.high == 107.0);
    CHECK(r3.bar.low == 98.0);
    CHECK(r3.bar.close == 103.0);
    CHECK(r3.sub_bar_count == 3);

    Bar lc_after_r3 = agg.last_completed();
    CHECK(lc_after_r3.open == 100.0);
    CHECK(lc_after_r3.volume == 45.0);  // 10+15+20

    // First bar of the next calendar day: start a new in-progress aggregate (the
    // previous day was already finalized on the 23:59 feed).
    int64_t day2_start_ms = day1_start_ms + 86400LL * 1000;
    auto r4 = agg.feed(make_bar(103, 108, 102, 105, 25, day2_start_ms));
    CHECK(!r4.is_complete);
    Bar lc = agg.last_completed();
    CHECK(lc.open == 100.0);
    CHECK(lc.high == 107.0);
    CHECK(lc.low == 98.0);
    CHECK(lc.close == 103.0);
    CHECK(lc.volume == 45.0);

    Bar cur = agg.current();
    CHECK(cur.open == 103.0);
    CHECK(cur.close == 105.0);
}

// ─── Calendar-based weekly aggregation ───────────────────────────────────────

static void test_calendar_weekly_aggregation() {
    std::printf("test_calendar_weekly_aggregation\n");

    TimeframeAggregator agg("W", "D");
    CHECK(agg.is_active());

    // 2024-01-15 is Monday. Feed daily bars Mon-Fri.
    int64_t mon_ms = 1705276800LL * 1000;  // 2024-01-15 00:00 UTC

    agg.feed(make_bar(100, 105, 98, 102, 100, mon_ms));
    agg.feed(make_bar(102, 106, 100, 104, 110, mon_ms + 86400LL * 1000));
    agg.feed(make_bar(104, 108, 101, 106, 120, mon_ms + 2 * 86400LL * 1000));
    agg.feed(make_bar(106, 110, 103, 107, 130, mon_ms + 3 * 86400LL * 1000));
    auto r_fri = agg.feed(make_bar(107, 112, 105, 109, 140,
                                    mon_ms + 4 * 86400LL * 1000));
    CHECK(!r_fri.is_complete); // Friday is still same week

    // Next Monday starts a new week => completes previous
    int64_t next_mon_ms = mon_ms + 7 * 86400LL * 1000;
    auto r_next = agg.feed(make_bar(109, 111, 107, 110, 150, next_mon_ms));
    CHECK(r_next.is_complete);

    Bar lc = agg.last_completed();
    CHECK(lc.open == 100.0);
    CHECK(lc.high == 112.0);
    CHECK(lc.low == 98.0);
    CHECK(lc.close == 109.0);
    CHECK(lc.volume == 600.0); // 100+110+120+130+140
}

// ─── script_tf finer than input_tf must throw ─────────────────────────────────

class NoopStrategy : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {}
};

static void test_run_rejects_script_tf_finer_than_input_tf() {
    std::printf("test_run_rejects_script_tf_finer_than_input_tf\n");
    NoopStrategy strat;
    std::vector<Bar> bars = {
        make_bar(10, 10, 10, 10, 100, 0),
        make_bar(11, 11, 11, 11, 100, 3600000),
        make_bar(12, 12, 12, 12, 100, 7200000),
    };
    // Engine must NOT throw across its public API — exceptions get
    // captured into last_error() so the C ABI can never unwind a C++
    // exception across the extern "C" boundary.
    bool threw = false;
    try {
        strat.run(bars.data(), static_cast<int>(bars.size()),
                  "60", "5", false, 0, MagnifierDistribution::ENDPOINTS);
    } catch (...) {
        threw = true;
    }
    CHECK(!threw);
    CHECK(!strat.last_error().empty());
    CHECK(strat.last_error().find("script timeframe must be coarser")
          != std::string::npos);

    // Subsequent successful run must clear the captured error.
    strat.run(bars.data(), static_cast<int>(bars.size()),
              "60", "60", false, 0, MagnifierDistribution::ENDPOINTS);
    CHECK(strat.last_error().empty());
}

// ─── a day asked for in minutes ───────────────────────────────────────────────

class ChartBar : public NoopStrategy {
public:
    int64_t close_of(int64_t open, const std::string& tf, const std::string& session,
                     const std::string& zone) {
        script_tf_ = tf;
        syminfo_.session = session;
        syminfo_.timezone = zone;
        current_bar_.timestamp = open;
        return time_close();
    }
};

// TradingView calls "1440" intraday and gives its bar the times of the daily bar, on a chart of
// its own and on a finer one. Recorded on a market that never closes, with stock hours and with
// an evening joined to its day. In a session argument the bar is cut to those hours, and na
// outside.
static void test_day_in_minutes() {
    std::printf("test_day_in_minutes\n");
    CHECK(tf_is_intraday("1440"));
    CHECK(!tf_is_daily("1440"));
    CHECK(!tf_is_intraday("1D"));
    CHECK(tf_is_daily("1D"));
    CHECK(internal::tf_is_shorter_than_day("720"));
    CHECK(!internal::tf_is_shorter_than_day("1440"));
    struct Day {
        std::string session;
        std::string timezone;
        int64_t open;
        int64_t close;
    };
    const Day days[] = {
        {"24x7", "UTC", 1765152000000LL, 1765238400000LL},
        {"0930-1600", "America/New_York", 1765204200000LL, 1765227600000LL},
        {"1900-0745U0830-1320", "America/Chicago", 1765155600000LL, 1765221600000LL},
    };
    constexpr int64_t hour = 3600000;
    for (const Day& day : days) {
        ChartBar chart;
        CHECK(chart.close_of(day.open, "1440", day.session, day.timezone) == day.close);
        const int64_t bar = day.open + 2 * hour;  // on a chart of 60 minutes
        CHECK(pine_time(bar, "1440", "", "", "60", day.timezone, day.session) == day.open);
        CHECK(pine_time_close(bar, "1440", "", "", "60", day.timezone, day.session) == day.close);
    }
    const std::string hours = "1000-1200", zone = days[2].timezone, session = days[2].session;
    const int64_t ten = 1765209600000LL;  // 10:00 in Chicago
    CHECK(pine_time(ten + hour, "1440", hours, "", "60", zone, session) == ten);
    CHECK(pine_time_close(ten + hour, "1440", hours, "", "60", zone, session) == ten + 2 * hour);
    CHECK(is_na(pine_time(ten - hour, "1440", hours, "", "60", zone, session)));
    CHECK(is_na(pine_time_close(ten - hour, "1440", hours, "", "60", zone, session)));
}

// ─── main ─────────────────────────────────────────────────────────────────────

int main() {
    std::printf("=== TimeframeAggregator Tests ===\n\n");

    test_tf_to_seconds();
    test_tf_ratio();
    test_detect_timeframe_sample();
    test_detect_timeframe_extreme_timestamp_gaps();
    test_detect_timeframe_is_the_distance();
    test_tf_to_seconds_int_overflow();
    test_ratio_aggregation();
    test_count_only_cycle();
    test_passthrough();
    test_calendar_daily_aggregation();
    test_calendar_weekly_aggregation();
    test_run_rejects_script_tf_finer_than_input_tf();
    test_day_in_minutes();

    std::printf("\n=== Results: %d passed, %d failed ===\n",
                tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
