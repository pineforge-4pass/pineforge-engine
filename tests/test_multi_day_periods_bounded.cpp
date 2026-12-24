/*
 * test_multi_day_periods_bounded.cpp -- bounded multi-day periods.
 *
 * An N-day request.security ("2D" .. "13D") buckets the symbol's trading
 * dates N at a time from each year's first. The partition used to be a stored
 * table (one stamp per N trading dates per site, built from a map with one
 * node per held session day); it is now generated from the feeds as the run
 * asks for it (src/source/multi_day_periods.hpp) and the aggregator keeps a
 * window of it, not the table.
 *
 * The reference here is that table's builder, kept verbatim as
 * reference_multi_day_stamps and installed with set_native_periods exactly as
 * the host installed it. Every row builds a feed (a 24x7 crypto day tape, an
 * OANDA weekday tape with holidays that have no bar, a NYSE daily tape with
 * holidays and week-long outages, an NSE tape with weekend sessions and
 * Muhurat-late opens, intraday charts, a chart plus an auxiliary feed that
 * each hold days the other lacks, an auxiliary feed that starts before the
 * chart and ends after it, a chart starting mid-year) and, for each N
 * in {2, 3, 5, 7, 10} and both calendar rules, compares the generated
 * partition with the stored one on:
 *   - bucket_open_ms, bar_label_ms and period_changes at every bar, one
 *     millisecond either side of it, at every period's open, between opens,
 *     before the first, and up to 400 days after the last one planned.
 *     expectation corrected: there a plain day -> the period of the year's
 *     count, because a live run goes on after the years it was planned with;
 *   - the same questions asked from the last instant back, and in a fixed
 *     shuffle: a source that only worked forward would fail them;
 *   - the bucket in progress, the completed bucket and the sub-bar count of
 *     feed() over the whole feed, with the next input bar known.
 * The retained state is then measured: after a full sweep the generated
 * partition holds at most kMultiDayWindow opens whether the feed has two
 * years or forty, where the stored one grows with them.
 *
 * The table was built at prepare, before the run's bar loop installs the
 * chart's native day partition; the generator is asked during the loop. A
 * partition on the chart's own clock, whose stamps move the calendar, is
 * installed around the questions and around a second planning: the answers
 * stay the nominal calendar's.
 *
 * Last, a host run on a 3300-day 24x7 tape registers "2D".."10D" sites,
 * and the aggregator the host installed answers each chart bar with the open
 * the closed form of the rule gives (a day count from the year's first), the
 * reference's, and within the window.
 *
 * F16/F17: two gap stamps beside New York's November 2025 offset change cover
 * the same session: the trading date does not go back. The chart and auxiliary
 * witnesses require the same differential even when planning returns null (the
 * host then keeps nominal aggregation). A feed whose dates do go back is
 * planned by rescans. No run takes one, so those witnesses hand the planner
 * bars that are out of order, and compare it with the same reference.
 */

#include <pineforge/pineforge.h>
#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/source/multi_day_periods.hpp"

// Reuse the byte/peak probe of test_magnifier_path_source_l16.cpp.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;
static int failures_printed = 0;

#define CHECK_CTX(expr, ctx)                                                   \
    do {                                                                       \
        if (!(expr)) {                                                         \
            if (failures_printed++ < 40)                                       \
                std::printf("  FAIL  %s:%d  %s  [%s]\n", __FILE__, __LINE__,   \
                            #expr, std::string(ctx).c_str());                  \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

#define CHECK(expr) CHECK_CTX(expr, "")

namespace {

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;

[[noreturn]] void die(const char* what) {
    std::printf("  FATAL  %s\n", what);
    std::exit(2);
}

// ─── The reference: the stored table's builder, as the host had it ───────────
//
// Count trading dates from the year's start. The first held observation
// supplies each date's stamp; a projected date uses its own session.
// The table ended with the year after the last held date, as the plan does.
// For the questions after that it takes `years_after` years.
std::vector<std::int64_t> reference_multi_day_stamps(
        int days, const Bar* chart, int n_chart, bool daily_chart, const std::vector<Bar>& aux,
        const std::string& tz, const std::string& session, bool exchange_calendar, int years_after) {
    namespace cal = native_calendar;
    const auto calendar = cal::parse_session(session, tz);
    if (!calendar || days < 2) return {};
    // Trading date (days since 1970-01-01) -> its bar's open.
    std::map<std::int64_t, std::int64_t> held;
    std::optional<cal::NativeSessionDay> cycle;
    const auto hold = [&](std::int64_t ts, bool own_open) {
        cycle = cal::session_day_at(*calendar, session_covered_instant_ms(ts, tz, session));
        if (cycle && held.find(cycle->ordinal) == held.end()) {
            held.emplace(cycle->ordinal,
                         own_open ? ts : session_period_open_ms(ts, tz, session, CalendarPeriod::DAY));
        }
    };
    // An intraday bar trades inside its session day: one inside the day the
    // bar before it resolved is not resolved again.
    for (int i = 0; i < n_chart; ++i) {
        if (daily_chart || !cycle || !cycle->holds(chart[i].timestamp))
            hold(chart[i].timestamp, daily_chart);
    }
    cycle.reset();
    for (const Bar& bar : aux) {
        if (!cycle || !cycle->holds(bar.timestamp)) hold(bar.timestamp, false);
    }
    if (held.empty()) return {};
    const std::int64_t first = held.begin()->first;
    const std::int64_t last = held.rbegin()->first;
    const bool every_day = session.empty() || session == "24x7";
    const auto trades = [&](std::int64_t d) {
        if (exchange_calendar && d >= first && d <= last) return held.count(d) > 0;
        // expectation corrected: skip weekends -> count a held weekend,
        // because the weekday default fills gaps only. These feeds name no days.
        if (held.count(d)) return true;
        const std::int64_t weekday = ((d % 7) + 7 + 4) % 7;  // 0 Sunday; 1970-01-01 a Thursday
        return every_day || (weekday >= 1 && weekday <= 5);
    };
    // The bar-opening dates of every year from the first held date's through
    // the years after the last's, whose first trading dates open a bar.
    std::vector<std::int64_t> opens;
    const std::int64_t first_year = cal::native_civil_date(first).year;
    const std::int64_t last_year = cal::native_civil_date(last).year + years_after;
    for (std::int64_t year = first_year; year <= last_year; ++year) {
        const std::int64_t end = cal::native_civil_days(year + 1, 1, 1);
        std::int64_t count = 0;
        for (std::int64_t d = cal::native_civil_days(year, 1, 1); d < end; ++d) {
            if (!trades(d)) continue;
            if (count++ % days == 0) opens.push_back(d);
        }
    }
    auto begin = std::upper_bound(opens.begin(), opens.end(), first);
    if (begin == opens.begin()) return {};
    --begin;
    // Through the next years' bars too, on the weekday rule: a stream's bars
    // after the held ones.
    std::vector<std::int64_t> stamps;
    for (auto it = begin; it != opens.end(); ++it) {
        const auto found = held.find(*it);
        if (found != held.end()) {
            stamps.push_back(found->second);
            continue;
        }
        // A trading date no bar holds: the stamp of its own session day. At
        // local noon a session that opens later is still in the day before.
        const cal::NativeCivilDate date = cal::native_civil_date(*it);
        const auto noon = cal::resolve_civil(tz.empty() ? "UTC" : tz, static_cast<int>(date.year),
                                             date.month, date.day, 12, 0);
        if (!noon) return {};
        const auto day = cal::session_day_at(*calendar, noon->epoch_ms);
        stamps.push_back(session_period_open_ms(
            day && day->ordinal < *it ? day->next_origin_ms : noon->epoch_ms,
            tz, session, CalendarPeriod::DAY));
    }
    for (std::size_t k = 1; k < stamps.size(); ++k) {
        if (stamps[k] <= stamps[k - 1]) return {};
    }
    return stamps;
}

// ─── Feeds ───────────────────────────────────────────────────────────────────

std::int64_t civil(int year, int month, int day) {
    return native_calendar::native_civil_days(year, month, day);
}

std::int64_t weekday_of(std::int64_t day) { return ((day % 7) + 7 + 4) % 7; }  // 0 Sunday

// Epoch ms of hour:minute on civil day `day` (days since 1970-01-01) in `tz`.
std::int64_t at_local(const std::string& tz, std::int64_t day, int hour, int minute) {
    const native_calendar::NativeCivilDate date = native_calendar::native_civil_date(day);
    const auto at = native_calendar::resolve_civil(tz, static_cast<int>(date.year), date.month,
                                                   date.day, hour, minute);
    if (!at) die("a civil time of the fixtures does not resolve");
    return at->epoch_ms;
}

// A fixed pseudo-random word of a day: the same holidays on every machine.
std::uint32_t mix(std::int64_t v) {
    std::uint64_t x = static_cast<std::uint64_t>(v) * 0x9E3779B97F4A7C15ULL;
    x ^= x >> 29;
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 32;
    return static_cast<std::uint32_t>(x);
}

Bar bar_at(std::int64_t ts, std::size_t i) {
    const double v = 100.0 + static_cast<double>(i % 17);
    return Bar{v, v + 1.0, v - 1.0, v + 0.5, 1.0 + static_cast<double>(i % 5), ts};
}

bool us_closed(std::int64_t d) {
    const native_calendar::NativeCivilDate date = native_calendar::native_civil_date(d);
    if (date.month == 1 && date.day == 1) return true;
    if (date.month == 12 && date.day == 25) return true;
    if (mix(d) % 29 == 0) return true;  // a holiday somewhere in the year
    return (d >= civil(2016, 3, 7) && d <= civil(2016, 3, 13))     // a week-long outage
        || (d >= civil(2017, 9, 4) && d <= civil(2017, 9, 13));    // and a longer one
}

bool fx_closed(std::int64_t d) {
    const native_calendar::NativeCivilDate date = native_calendar::native_civil_date(d);
    return (date.month == 1 && date.day == 1) || (date.month == 12 && date.day == 25)
        || mix(d) % 53 == 0;
}

bool index_closed(std::int64_t d) { return mix(d) % 31 == 0; }

bool aux_closed(std::int64_t d) {
    const native_calendar::NativeCivilDate date = native_calendar::native_civil_date(d);
    return (date.month == 1 && date.day == 1) || mix(d) % 37 == 0;
}

template <class Closed>
std::vector<std::int64_t> weekdays(std::int64_t from, std::int64_t to, Closed closed) {
    std::vector<std::int64_t> out;
    for (std::int64_t d = from; d < to; ++d) {
        const std::int64_t wd = weekday_of(d);
        if (wd >= 1 && wd <= 5 && !closed(d)) out.push_back(d);
    }
    return out;
}

struct Scenario {
    std::string name;
    std::string tz;
    std::string session;
    std::string input_tf;  // the chart's timeframe
    std::string aux_tf;    // the auxiliary feed's, when it has bars
    bool daily_chart = false;
    std::vector<Bar> chart;
    std::vector<Bar> aux;
};

Scenario crypto_daily(const char* name, std::int64_t first_day, int n) {
    Scenario sc;
    sc.name = name;
    sc.tz = "UTC";
    sc.session = "24x7";
    sc.input_tf = "1D";
    sc.daily_chart = true;
    for (int i = 0; i < n; ++i)
        sc.chart.push_back(bar_at((first_day + i) * kDay, static_cast<std::size_t>(i)));
    return sc;
}

Scenario crypto_intraday(const char* name, std::int64_t first_day, int n_days) {
    Scenario sc;
    sc.name = name;
    sc.tz = "UTC";
    sc.session = "24x7";
    sc.input_tf = "240";
    sc.daily_chart = false;
    std::size_t i = 0;
    for (int d = 0; d < n_days; ++d)
        for (int h = 0; h < 24; h += 4)
            sc.chart.push_back(bar_at((first_day + d) * kDay + h * kHour, i++));
    return sc;
}

// OANDA: a weekday session 1700-1700 ET; Monday's bar is stamped Sunday 17:00.
Scenario fx_daily(const char* name, std::int64_t from, std::int64_t to) {
    Scenario sc;
    sc.name = name;
    sc.tz = "America/New_York";
    sc.session = "1700-1700";
    sc.input_tf = "1D";
    sc.daily_chart = true;
    std::size_t i = 0;
    for (const std::int64_t d : weekdays(from, to, fx_closed))
        sc.chart.push_back(bar_at(at_local(sc.tz, d - 1, 17, 0), i++));
    return sc;
}

Scenario stock_daily(const char* name, std::int64_t from, std::int64_t to) {
    Scenario sc;
    sc.name = name;
    sc.tz = "America/New_York";
    sc.session = "0930-1600";
    sc.input_tf = "1D";
    sc.daily_chart = true;
    std::size_t i = 0;
    for (const std::int64_t d : weekdays(from, to, us_closed))
        sc.chart.push_back(bar_at(at_local(sc.tz, d, 9, 30), i++));
    return sc;
}

Scenario stock_intraday(const char* name, std::int64_t from, std::int64_t to) {
    Scenario sc;
    sc.name = name;
    sc.tz = "America/New_York";
    sc.session = "0930-1600";
    sc.input_tf = "60";
    sc.daily_chart = false;
    std::size_t i = 0;
    for (const std::int64_t d : weekdays(from, to, us_closed))
        for (int k = 0; k < 7; ++k)
            sc.chart.push_back(bar_at(at_local(sc.tz, d, 9, 30) + k * kHour, i++));
    return sc;
}

// NSE: weekdays, a few weekend sessions, and days whose daily bar opens late
// (the Muhurat session's 13:45).
Scenario index_daily(const char* name, std::int64_t from, std::int64_t to) {
    Scenario sc;
    sc.name = name;
    sc.tz = "Asia/Kolkata";
    sc.session = "0915-1530";
    sc.input_tf = "1D";
    sc.daily_chart = true;
    std::size_t i = 0;
    for (std::int64_t d = from; d < to; ++d) {
        const std::int64_t wd = weekday_of(d);
        const bool weekend = wd == 0 || wd == 6;
        if (weekend ? mix(d) % 97 != 1 : index_closed(d)) continue;
        const bool late = mix(d) % 61 == 7;
        sc.chart.push_back(bar_at(late ? at_local(sc.tz, d, 13, 45) : at_local(sc.tz, d, 9, 15), i++));
    }
    return sc;
}

// A daily chart and an hourly auxiliary feed that each hold days the other
// lacks; on days both hold the chart's bar opens late, so the chart's stamp is
// the one that must win.
Scenario chart_with_aux(const char* name) {
    Scenario sc;
    sc.name = name;
    sc.tz = "America/New_York";
    sc.session = "0930-1600";
    sc.input_tf = "1D";
    sc.aux_tf = "60";
    sc.daily_chart = true;
    std::size_t i = 0;
    for (const std::int64_t d : weekdays(civil(2013, 1, 2), civil(2019, 1, 1), us_closed)) {
        const bool late = mix(d) % 43 == 3;
        sc.chart.push_back(bar_at(late ? at_local(sc.tz, d, 13, 45) : at_local(sc.tz, d, 9, 30), i++));
    }
    std::size_t j = 0;
    for (const std::int64_t d : weekdays(civil(2015, 6, 1), civil(2018, 12, 31), aux_closed))
        for (int k = 0; k < 7; ++k)
            sc.aux.push_back(bar_at(at_local(sc.tz, d, 9, 30) + k * kHour, j++));
    return sc;
}

// An auxiliary feed that starts before the chart's first bar and ends after
// its last: the feed alone sets the first and last held day and the years the
// partition runs through, and the chart's late stamps still win where both
// hold a day.
Scenario aux_around_chart(const char* name) {
    Scenario sc;
    sc.name = name;
    sc.tz = "America/New_York";
    sc.session = "0930-1600";
    sc.input_tf = "1D";
    sc.aux_tf = "60";
    sc.daily_chart = true;
    std::size_t i = 0;
    for (const std::int64_t d : weekdays(civil(2014, 3, 3), civil(2016, 9, 1), us_closed)) {
        const bool late = mix(d) % 43 == 3;
        sc.chart.push_back(bar_at(late ? at_local(sc.tz, d, 13, 45) : at_local(sc.tz, d, 9, 30), i++));
    }
    std::size_t j = 0;
    for (const std::int64_t d : weekdays(civil(2013, 11, 4), civil(2017, 2, 1), aux_closed))
        for (int k = 0; k < 7; ++k)
            sc.aux.push_back(bar_at(at_local(sc.tz, d, 9, 30) + k * kHour, j++));
    return sc;
}

// ─── The two installs under comparison ───────────────────────────────────────

using Partition = std::shared_ptr<TimeframeAggregator::PeriodSource>;

// The aggregator of one "<N>D" site, as the host builds it: fed the auxiliary
// feed when the run has one, the chart otherwise.
TimeframeAggregator make_aggregator(const Scenario& sc, int days) {
    return TimeframeAggregator(std::to_string(days) + "D", sc.aux.empty() ? sc.input_tf : sc.aux_tf,
                               sc.tz, sc.session);
}

const std::vector<Bar>& input_of(const Scenario& sc) { return sc.aux.empty() ? sc.chart : sc.aux; }

source::MultiDayFeeds feeds_of(const Scenario& sc, int days, bool exchange) {
    source::MultiDayFeeds feeds;
    feeds.days = days;
    feeds.chart = sc.chart.data();
    feeds.n_chart = static_cast<int>(sc.chart.size());
    feeds.daily_chart = sc.daily_chart;
    feeds.aux = sc.aux.data();
    feeds.n_aux = sc.aux.size();
    feeds.tz = sc.tz;
    feeds.session = sc.session;
    feeds.exchange_calendar = exchange;
    return feeds;
}

Partition make_partition(const Scenario& sc, int days, bool exchange) {
    return source::make_multi_day_period_source(feeds_of(sc, days, exchange));
}

// probe_points asks up to 400 days after the last stamp planned: the third year
// after the last held date.
constexpr int kYearsAfter = 3;

std::vector<std::int64_t> reference_of(const Scenario& sc, int days, bool exchange,
                                       int years_after = 1) {
    return reference_multi_day_stamps(days, sc.chart.data(), static_cast<int>(sc.chart.size()),
                                      sc.daily_chart, sc.aux, sc.tz, sc.session, exchange,
                                      years_after);
}

// The stored table, installed the way the host installed it.
TimeframeAggregator stored_partition(const Scenario& sc, int days,
                                     const std::vector<std::int64_t>& stamps) {
    TimeframeAggregator agg = make_aggregator(sc, days);
    if (!stamps.empty()) agg.set_native_periods(stamps, stamps, CalendarPeriod::DAY);
    return agg;
}

TimeframeAggregator generated_partition(const Scenario& sc, int days, const Partition& partition) {
    TimeframeAggregator agg = make_aggregator(sc, days);
    agg.set_native_period_source(partition);
    return agg;
}

// ─── The questions ───────────────────────────────────────────────────────────

std::vector<std::int64_t> probe_points(const Scenario& sc, const std::vector<std::int64_t>& stamps,
                                       std::int64_t last_bound) {
    std::vector<std::int64_t> p;
    const auto around = [&](std::int64_t t) {
        p.push_back(t - 1);
        p.push_back(t);
        p.push_back(t + 1);
    };
    const std::size_t chart_step = sc.daily_chart ? 1 : 3;
    for (std::size_t i = 0; i < sc.chart.size(); i += chart_step) around(sc.chart[i].timestamp);
    for (std::size_t i = 0; i < sc.aux.size(); i += 5) around(sc.aux[i].timestamp);
    for (std::size_t k = 0; k < stamps.size(); ++k) {
        around(stamps[k]);
        if (k + 1 < stamps.size()) p.push_back(stamps[k] + (stamps[k + 1] - stamps[k]) / 2);
    }
    if (!stamps.empty()) {
        p.push_back(stamps.front() - 40 * kDay);
        p.push_back(stamps.back() + 2 * kDay);
        p.push_back(stamps.back() + 400 * kDay);
        around(last_bound - kDay);
        around(last_bound);
    }
    std::sort(p.begin(), p.end());
    p.erase(std::unique(p.begin(), p.end()), p.end());
    return p;
}

std::vector<std::int64_t> every_nth(const std::vector<std::int64_t>& points, std::size_t at_most) {
    const std::size_t step = std::max<std::size_t>(1, points.size() / at_most);
    std::vector<std::int64_t> out;
    for (std::size_t i = 0; i < points.size(); i += step) out.push_back(points[i]);
    return out;
}

// Both aggregators are asked the same things in the same order.
void compare_in_order(const TimeframeAggregator& ref, const TimeframeAggregator& made,
                      const std::vector<std::int64_t>& order, const std::string& ctx) {
    std::int64_t previous = 0;
    bool have_previous = false;
    for (const std::int64_t p : order) {
        CHECK_CTX(made.bucket_open_ms(p) == ref.bucket_open_ms(p),
                  ctx + " bucket_open_ms at " + std::to_string(p));
        CHECK_CTX(made.bar_label_ms(p) == ref.bar_label_ms(p),
                  ctx + " bar_label_ms at " + std::to_string(p));
        if (have_previous) {
            CHECK_CTX(made.period_changes(previous, p) == ref.period_changes(previous, p),
                      ctx + " period_changes at " + std::to_string(p));
        }
        previous = p;
        have_previous = true;
    }
}

bool same_bar(const Bar& a, const Bar& b) {
    return a.open == b.open && a.high == b.high && a.low == b.low && a.close == b.close
        && a.volume == b.volume && a.timestamp == b.timestamp;
}

// feed() over the whole input with the next input bar known; returns the most
// opens the generated partition held at any bar.
std::size_t compare_feed(const Scenario& sc, int days, const std::vector<std::int64_t>& stamps,
                         const Partition& partition, const std::string& ctx, bool trace = false) {
    const std::vector<Bar>& input = input_of(sc);
    TimeframeAggregator ref = stored_partition(sc, days, stamps);
    TimeframeAggregator made = generated_partition(sc, days, partition);
    std::size_t most = made.native_period_stamps_held();
    for (std::size_t i = 0; i < input.size(); ++i) {
        std::optional<std::int64_t> next_ms;
        if (i + 1 < input.size()) next_ms = input[i + 1].timestamp;
        const AggregatedBar a = ref.feed(input[i], next_ms);
        const AggregatedBar b = made.feed(input[i], next_ms);
        if (trace) {
            std::printf("  %s feed[%zu] at %lld:"
                        " reference={time=%lld complete=%d subs=%d OHLCV=%.17g/%.17g/%.17g/%.17g/%.17g}"
                        " line={time=%lld complete=%d subs=%d OHLCV=%.17g/%.17g/%.17g/%.17g/%.17g}\n",
                        ctx.c_str(), i, static_cast<long long>(input[i].timestamp),
                        static_cast<long long>(a.bar.timestamp), a.is_complete ? 1 : 0,
                        a.sub_bar_count, a.bar.open, a.bar.high, a.bar.low, a.bar.close, a.bar.volume,
                        static_cast<long long>(b.bar.timestamp), b.is_complete ? 1 : 0,
                        b.sub_bar_count, b.bar.open, b.bar.high, b.bar.low, b.bar.close, b.bar.volume);
        }
        const bool same = same_bar(a.bar, b.bar) && a.is_complete == b.is_complete
            && a.sub_bar_count == b.sub_bar_count;
        CHECK_CTX(same, ctx + " feed " + std::to_string(i));
        most = std::max(most, made.native_period_stamps_held());
    }
    CHECK_CTX(same_bar(ref.current(), made.current()), ctx + " current bar");
    CHECK_CTX(same_bar(ref.last_completed(), made.last_completed()), ctx + " last completed bar");
    return most;
}

// One feed, one N, one calendar rule: the generated partition against the
// stored one.
void run_scenario(const Scenario& sc, int days, bool exchange, bool expect_partition,
                  bool trace = false) {
    const std::string ctx = sc.name + " " + std::to_string(days) + "D"
        + (exchange ? " exchange" : " weekday");
    const std::vector<std::int64_t> stamps = reference_of(sc, days, exchange);
    if (expect_partition) CHECK_CTX(!stamps.empty(), ctx + " has a reference partition");

    // One partition serves every aggregator below, one after the other: what
    // each question is answered with must not depend on what was asked before.
    const Partition partition = make_partition(sc, days, exchange);
    const std::string results = " reference={stamps=" + std::to_string(stamps.size())
        + (stamps.empty() ? "}" : " first=" + std::to_string(stamps.front())
                                    + " last=" + std::to_string(stamps.back()) + "}")
        + " line={" + (partition ? "generated partition}" : "nullptr; nominal aggregation}");
    if (trace) std::printf("  %s%s\n", ctx.c_str(), results.c_str());
    CHECK_CTX((partition != nullptr) == !stamps.empty(), ctx + " plans a partition;" + results);
    // A refused source is the host's nominal fallback, which still has to
    // answer the differential. Returning on null would hide the wrong bars.
    if (stamps.empty()) return;
    {
        TimeframeAggregator installed = make_aggregator(sc, days);
        CHECK_CTX(installed.set_native_period_source(partition), ctx + " installs");
        CHECK_CTX(installed.has_native_periods(), ctx + " has native periods");
    }

    const TimeframeAggregator ref =
        stored_partition(sc, days, reference_of(sc, days, exchange, kYearsAfter));
    const std::int64_t last_bound = session_period_close_ms(
        stamps.back(), sc.tz, sc.session, CalendarPeriod::DAY);
    std::vector<std::int64_t> points = probe_points(sc, stamps, last_bound);
    if (trace) {
        const TimeframeAggregator made = generated_partition(sc, days, partition);
        const auto show = [&](const std::vector<Bar>& bars, const char* feed) {
            for (std::size_t i = 0; i < bars.size(); ++i) {
                const std::int64_t ms = bars[i].timestamp;
                std::printf("  %s %s[%zu] at %lld:"
                            " reference={open=%lld label=%lld} line={open=%lld label=%lld}\n",
                            ctx.c_str(), feed, i, static_cast<long long>(ms),
                            static_cast<long long>(ref.bucket_open_ms(ms)),
                            static_cast<long long>(ref.bar_label_ms(ms)),
                            static_cast<long long>(made.bucket_open_ms(ms)),
                            static_cast<long long>(made.bar_label_ms(ms)));
                // The general battery samples intraday/aux bars. These tiny
                // witnesses ask about every bar and both sides of it.
                points.push_back(ms - 1);
                points.push_back(ms);
                points.push_back(ms + 1);
            }
        };
        show(sc.chart, "chart");
        show(sc.aux, "aux");
        std::sort(points.begin(), points.end());
        points.erase(std::unique(points.begin(), points.end()), points.end());
    }
    CHECK_CTX(points.size() > 10, ctx + " has probes");

    // Forward, as a run asks.
    compare_in_order(ref, generated_partition(sc, days, partition), points, ctx + " ascending");

    // The feed's pattern: the next input bar's period, then this bar's.
    {
        const TimeframeAggregator made = generated_partition(sc, days, partition);
        const std::vector<Bar>& input = input_of(sc);
        const std::size_t step = std::max<std::size_t>(1, input.size() / 4000);
        for (std::size_t i = 0; i + 1 < input.size(); i += step) {
            const std::int64_t next_ms = input[i + 1].timestamp;
            const std::int64_t ms = input[i].timestamp;
            CHECK_CTX(made.bucket_open_ms(next_ms) == ref.bucket_open_ms(next_ms), ctx + " next");
            CHECK_CTX(made.bucket_open_ms(ms) == ref.bucket_open_ms(ms), ctx + " current");
        }
    }

    // Backwards and shuffled: the answers do not depend on the order. A
    // question that far back restarts the generator, so a dozen of them.
    const std::vector<std::int64_t> some = every_nth(points, 12);
    {
        const std::vector<std::int64_t> back(some.rbegin(), some.rend());
        compare_in_order(ref, generated_partition(sc, days, partition), back, ctx + " descending");
    }
    {
        std::vector<std::int64_t> shuffled = some;
        std::uint64_t state = 0x2545F4914F6CDD1DULL + static_cast<std::uint64_t>(days);
        for (std::size_t i = shuffled.size(); i > 1; --i) {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            std::swap(shuffled[i - 1], shuffled[(state >> 33) % i]);
        }
        compare_in_order(ref, generated_partition(sc, days, partition), shuffled, ctx + " shuffled");
    }

    const std::size_t most = compare_feed(sc, days, stamps, partition, ctx, trace);
    CHECK_CTX(most <= source::kMultiDayWindow, ctx + " holds a bounded window");
}

// ─── F16/F17: two stamps beside a clock change ───────────────────────────────

// The UTC midnight is derived from test_native_calendar.cpp's independent
// 2025-11-02 00:00 EDT oracle (1762056000000), less its four-hour UTC offset.
// The raw instants are 2025-11-01 23:59Z and 2025-11-02 00:00Z, one minute
// apart. In New York both are November 1, 19:59/20:00 EDT, in the gap after
// 1930-1945. The offset at the UTC day's noon changes from +4h to +5h
// at this UTC midnight, before the actual 06:00Z fall-back.
//
// Both stamps cover November 2's 19:30 EST session open (November 3 00:30Z),
// ordinal 20394: the noon offset must not send the second one a day back.
// The opens are unique civil times; no historical same-isdst fold is used.
Scenario date_order_fixture(const char* name, bool clock_change, bool auxiliary) {
    constexpr std::int64_t midnight = 1762056000000LL - 4 * kHour;
    Scenario sc;
    sc.name = name;
    sc.tz = clock_change ? "America/New_York" : "UTC";
    sc.session = clock_change ? "1930-1945" : "24x7";
    sc.input_tf = "1";
    sc.chart.push_back(bar_at(midnight - kMinute, 0));
    sc.chart.push_back(bar_at(midnight, 1));
    if (auxiliary) {
        sc.aux = std::move(sc.chart);
        sc.chart.clear();
        sc.input_tf = "5";
        sc.aux_tf = "1";
        // One chart bar is sufficient; the pair is wholly inside the aux lane.
        sc.chart.push_back(bar_at(midnight - 5 * kMinute, 0));
    }
    return sc;
}

void run_date_order_case(const Scenario& sc, bool clock_change) {
    constexpr int days = 2;
    NativeDayPartitionScope nominal(nullptr);

    // Validity witness FIRST: this calls the old map builder, including its
    // noon-resolution and strictly-increasing-output checks, unchanged.
    for (const bool exchange : {false, true}) {
        const std::string ctx = sc.name + (exchange ? " exchange" : " weekday");
        const std::vector<std::int64_t> stamps = reference_of(sc, days, exchange);
        CHECK_CTX(!stamps.empty(), ctx + " old reference must have a valid non-empty partition");
        for (std::size_t i = 1; i < stamps.size(); ++i)
            CHECK_CTX(stamps[i - 1] < stamps[i], ctx + " reference output is strictly increasing");
    }

    for (const auto* bars : {&sc.chart, &sc.aux}) {
        for (std::size_t i = 1; i < bars->size(); ++i)
            CHECK_CTX((*bars)[i - 1].timestamp < (*bars)[i].timestamp,
                      sc.name + " each feed is strictly increasing in UTC");
    }
    const auto calendar = native_calendar::parse_session(sc.session, sc.tz);
    CHECK_CTX(calendar.has_value(), sc.name + " calendar is supported");
    if (!calendar) return;  // A failed prerequisite, never a skipped pass.
    const std::vector<Bar>& input = input_of(sc);
    CHECK_CTX(input.size() == 2, sc.name + " smallest input: one pair");
    if (input.size() != 2) return;
    const std::int64_t covered_first =
        session_covered_instant_ms(input[0].timestamp, sc.tz, sc.session);
    const std::int64_t covered_second =
        session_covered_instant_ms(input[1].timestamp, sc.tz, sc.session);
    const auto first = native_calendar::session_day_at(*calendar, covered_first);
    const auto second = native_calendar::session_day_at(*calendar, covered_second);
    CHECK_CTX(first.has_value() && second.has_value(), sc.name + " both covered instants resolve");
    if (first && second) {
        std::printf("  %s covered=%lld/%lld ordinals=%lld/%lld first-cycle=[%lld,%lld)\n",
                    sc.name.c_str(), static_cast<long long>(covered_first),
                    static_cast<long long>(covered_second), static_cast<long long>(first->ordinal),
                    static_cast<long long>(second->ordinal), static_cast<long long>(first->origin_ms),
                    static_cast<long long>(first->next_origin_ms));
        CHECK_CTX(!first->holds(input[1].timestamp),
                  sc.name + " intraday/aux cycle shortcut must resolve the second bar too");
        if (clock_change) {
            CHECK_CTX(covered_first == civil(2025, 11, 3) * kDay + 30 * kMinute,
                      sc.name + " first covers Nov 2 19:30 EST = Nov 3 00:30Z");
            // expectation corrected: Nov 1 19:30 EDT and trading date Nov 1 -> those of the first
            // stamp, because "A stamp in the inter-session gap rolls forward to the next session
            // open" (session_covered_instant_ms, timeframe.hpp). Nov 1 opened before the stamp.
            CHECK_CTX(covered_second == covered_first, sc.name + " second covers the same open");
            CHECK_CTX(first->ordinal == civil(2025, 11, 2), sc.name + " first trading date");
            CHECK_CTX(second->ordinal == first->ordinal, sc.name + " trading date does not go back");
        } else {
            CHECK_CTX(covered_first == input[0].timestamp && covered_second == input[1].timestamp,
                      sc.name + " UTC 24x7 coverage is identity");
            CHECK_CTX(first->ordinal < second->ordinal, sc.name + " control dates increase");
        }
    }

    // Same reference, source factory, installs and comparisons as the general
    // battery. Null MUST reach the comparisons: it is the host's nominal path.
    for (const bool exchange : {false, true}) run_scenario(sc, days, exchange, true, true);
}

void test_f16_f17_chart_beside_a_clock_change() {
    std::printf("test_f16_f17_chart_beside_a_clock_change\n");
    run_date_order_case(date_order_fixture("f16-f17-chart-clock-change", true, false), true);
}

void test_f16_f17_aux_beside_a_clock_change() {
    std::printf("test_f16_f17_aux_beside_a_clock_change\n");
    run_date_order_case(date_order_fixture("f16-f17-aux-clock-change", true, true), true);
}

void test_f16_f17_monotone_control() {
    std::printf("test_f16_f17_monotone_control\n");
    run_date_order_case(date_order_fixture("f16-f17-UTC-monotone-control", false, false), false);
}

// ─── F16/F17 repair: late/repeated decreases and a bounded unordered walk ────

// Mirrors the production rescan window; the static_assert ties the two so the
// memory row's tape lengths and budget cannot drift from production.
constexpr int kWindowDays = 366;
static_assert(kWindowDays == static_cast<int>(source::kUnorderedRescanDays),
              "the memory row describes the production rescan window");

Scenario extended_date_order_fixture(const char* name, std::int64_t from, std::int64_t to,
                                     const std::vector<std::int64_t>& fall_backs) {
    Scenario sc;
    sc.name = name;
    sc.tz = "America/New_York";
    sc.session = "1930-1945";
    sc.input_tf = "1";
    // Weekday session opens leave the Saturday gap pair outside the previous
    // resolved cycle. A preceding Saturday session-open bar would hide it
    // behind the intraday shortcut. These are intraday, not own-open D bars.
    for (std::int64_t d = from; d < to; ++d) {
        if (weekday_of(d) >= 1 && weekday_of(d) <= 5)
            sc.chart.push_back(bar_at(at_local(sc.tz, d, 19, 30), 0));
    }
    for (const std::int64_t d : fall_backs) {
        sc.chart.push_back(bar_at(d * kDay - kMinute, 0));
        sc.chart.push_back(bar_at(d * kDay, 0));
    }
    std::sort(sc.chart.begin(), sc.chart.end(), [](const Bar& a, const Bar& b) {
        return a.timestamp < b.timestamp;
    });
    for (std::size_t i = 0; i < sc.chart.size(); ++i)
        sc.chart[i] = bar_at(sc.chart[i].timestamp, i);
    return sc;
}

// A feed whose dates go back: the bar of each weekday in `late` stands behind
// the next weekday's.
Scenario unordered_fixture(const char* name, std::int64_t from, std::int64_t to,
                           const std::vector<std::int64_t>& late) {
    Scenario sc = extended_date_order_fixture(name, from, to, {});
    for (const std::int64_t d : late) {
        const auto open = at_local(sc.tz, d, 19, 30), next = at_local(sc.tz, d + 1, 19, 30);
        const auto bar = std::find_if(sc.chart.begin(), sc.chart.end(),
                                      [&](const Bar& at) { return at.timestamp == open; });
        if (bar == sc.chart.end() || bar + 1 == sc.chart.end() || (bar + 1)->timestamp != next)
            die("a late date of the fixtures has no next weekday");
        std::swap(*bar, *(bar + 1));
    }
    return sc;
}

// The same bars, in order.
Scenario date_order_control(const Scenario& unordered) {
    Scenario sc = unordered;
    sc.name += "-UTC-control";
    sc.tz = "UTC";
    sc.session = "24x7";
    std::sort(sc.chart.begin(), sc.chart.end(), [](const Bar& a, const Bar& b) {
        return a.timestamp < b.timestamp;
    });
    return sc;
}

bool check_date_order_references(const Scenario& sc) {
    bool valid = true;
    for (const bool exchange : {false, true}) {
        const auto stamps = reference_of(sc, 2, exchange);
        CHECK_CTX(!stamps.empty(), sc.name + (exchange ? " exchange" : " weekday")
                  + " old reference must be non-empty FIRST");
        valid = valid && !stamps.empty();
    }
    return valid;
}

// Reachability only, not an alternative stamp oracle: replay the reference's
// intraday shortcut and pin every date that goes back to the two bars that the
// fixture swapped. In particular, a long prefix must not skip either of them.
std::size_t check_date_order_walk(const Scenario& sc, const std::vector<std::int64_t>& late) {
    const auto calendar = native_calendar::parse_session(sc.session, sc.tz);
    CHECK_CTX(calendar.has_value(), sc.name + " supported calendar");
    if (!calendar) return 0;
    std::optional<native_calendar::NativeSessionDay> cycle;
    std::optional<std::int64_t> previous;
    std::int64_t previous_ms = 0;
    std::size_t decreases = 0;
    std::size_t distinct_after = 0;
    for (std::size_t i = 0; i < sc.chart.size(); ++i) {
        const std::int64_t ms = sc.chart[i].timestamp;
        if (i > 0 && late.empty())
            CHECK_CTX(sc.chart[i - 1].timestamp < ms, sc.name + " strict UTC order");
        if (cycle && cycle->holds(ms)) continue;
        const std::int64_t covered = session_covered_instant_ms(ms, sc.tz, sc.session);
        cycle = native_calendar::session_day_at(*calendar, covered);
        CHECK_CTX(cycle.has_value(), sc.name + " covered instant resolves");
        if (!cycle) continue;
        if (previous && cycle->ordinal < *previous) {
            CHECK_CTX(decreases < late.size(), sc.name + " no extra decrease");
            if (decreases < late.size()) {
                const std::int64_t d = late[decreases];
                CHECK_CTX(previous_ms == at_local(sc.tz, d + 1, 19, 30)
                              && ms == at_local(sc.tz, d, 19, 30),
                          sc.name + " both swapped bars were resolved");
                CHECK_CTX(*previous == d + 1 && cycle->ordinal == d,
                          sc.name + " trading dates decrease by one");
            }
            ++decreases;
        }
        // The dates behind the last swapped pair.
        if (!late.empty() && cycle->ordinal > late.back() + 1
            && (!previous || cycle->ordinal != *previous)) {
            ++distinct_after;
        }
        previous = cycle->ordinal;
        previous_ms = ms;
    }
    CHECK_CTX(decreases == late.size(), sc.name + " exact number of resolved decreases");
    return distinct_after;
}

void compare_extended_date_order(const Scenario& sc) {
    constexpr int days = 2;
    for (const bool exchange : {false, true}) {
        const std::string ctx = sc.name + (exchange ? " exchange" : " weekday");
        const auto stamps = reference_of(sc, days, exchange);
        CHECK_CTX(!stamps.empty(), ctx + " old reference must be non-empty FIRST");
        if (stamps.empty()) continue;
        const Partition partition = make_partition(sc, days, exchange);
        CHECK_CTX(partition != nullptr, ctx + " unordered feed must plan a partition");
        if (partition) {
            CHECK_CTX(partition->last_stamp() == stamps.back(), ctx + " final reference stamp");
            // Every reference stamp, including all periods before and after
            // each decrease, must actually be emitted by the source.
            // expectation corrected: the final flag of the table's last stamp,
            // set -> not set, because the source goes on after the plan's end.
            for (std::size_t i = 0; i < stamps.size(); ++i) {
                std::int64_t actual = 0;
                bool last = false;
                CHECK_CTX(partition->stamp_at(stamps[i], actual, last), ctx + " stamp exists");
                CHECK_CTX(actual == stamps[i], ctx + " exact reference stamp " + std::to_string(i));
                CHECK_CTX(!last, ctx + " final-stamp flag");
            }
        }
        const TimeframeAggregator ref =
            stored_partition(sc, days, reference_of(sc, days, exchange, kYearsAfter));
        const TimeframeAggregator made = generated_partition(sc, days, partition);
        CHECK_CTX(made.has_native_periods(), ctx + " host-style source install");
        const std::int64_t bound = session_period_close_ms(
            stamps.back(), sc.tz, sc.session, CalendarPeriod::DAY);
        auto points = probe_points(sc, stamps, bound);
        // Unlike the general battery's intraday sampling, visit EVERY bar.
        for (const Bar& bar : sc.chart) {
            points.push_back(bar.timestamp - 1);
            points.push_back(bar.timestamp);
            points.push_back(bar.timestamp + 1);
        }
        std::sort(points.begin(), points.end());
        points.erase(std::unique(points.begin(), points.end()), points.end());
        compare_in_order(ref, made, points, ctx + " every bar/stamp ascending");
        auto some = every_nth(points, 12);
        std::reverse(some.begin(), some.end());
        compare_in_order(ref, made, some, ctx + " descending");
        std::uint64_t state = 0x2545F4914F6CDD1DULL;
        for (std::size_t i = some.size(); i > 1; --i) {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            std::swap(some[i - 1], some[(state >> 33) % i]);
        }
        compare_in_order(ref, made, some, ctx + " shuffled");
        // Do not return on null: compare the host's nominal fallback too.
        const auto most = compare_feed(sc, days, stamps, partition, ctx);
        CHECK_CTX(most > 0, ctx + " source actually retained opens");
        CHECK_CTX(most <= source::kMultiDayWindow, ctx + " bounded stamp window");
    }
}

void run_extended_date_order(const Scenario& sc, const std::vector<std::int64_t>& late) {
    NativeDayPartitionScope nominal(nullptr);
    const Scenario control = date_order_control(sc);
    if (!check_date_order_references(sc) || !check_date_order_references(control)) return;
    check_date_order_walk(control, {});
    compare_extended_date_order(control);  // Same timestamps, same N, ordered dates.
    check_date_order_walk(sc, late);
    compare_extended_date_order(sc);
}

void test_f16_f17_regression_far_from_start() {
    std::printf("test_f16_f17_regression_far_from_start\n");
    NativeDayPartitionScope nominal(nullptr);
    const auto late = civil(2025, 11, 4);  // a Tuesday
    const Scenario sc = unordered_fixture("f16-f17-late-regression",
        civil(2025, 1, 1), civil(2026, 2, 1), {late});
    if (!check_date_order_references(sc)) return;
    const auto open = at_local(sc.tz, late, 19, 30);
    const auto bar = std::find_if(sc.chart.begin(), sc.chart.end(),
                                  [&](const Bar& at) { return at.timestamp == open; });
    CHECK_CTX(bar - sc.chart.begin() > 200, sc.name + " months before the regression");
    CHECK_CTX(sc.chart.end() - bar > 50, sc.name + " bars after the regression");
    run_extended_date_order(sc, {late});
}

void test_f16_f17_two_regressions() {
    std::printf("test_f16_f17_two_regressions\n");
    const auto first = civil(2025, 11, 4);  // two Tuesdays, a year apart
    const auto second = civil(2026, 11, 3);
    const Scenario sc = unordered_fixture("f16-f17-two-regressions",
        civil(2025, 1, 1), civil(2027, 2, 1), {first, second});
    run_extended_date_order(sc, {first, second});
}

std::size_t unordered_peak_bytes = 0;
void unordered_allocation_peak(std::size_t) {
    unordered_peak_bytes = std::max(unordered_peak_bytes, global_allocation::live_bytes);
}

struct UnorderedHeap {
    bool planned = false;
    bool installed = false;
    bool equal = true;
    std::size_t peak = 0;
    std::size_t retained = 0;
    std::size_t after_release = 0;
    std::size_t most_stamps = 0;
};

UnorderedHeap date_order_heap(const Scenario& sc, bool exchange,
                              const std::vector<std::int64_t>& stamps) {
    // Same recording idiom as test_magnifier_path_source_l16.cpp:path_heap:
    // borrowed input and oracle/output allocations are outside the window.
    struct Expected {
        AggregatedBar fed;
        Bar current;
        Bar completed;
        std::int64_t open;
        std::int64_t label;
    };
    std::vector<Expected> expected;
    TimeframeAggregator ref = stored_partition(sc, 2, stamps);
    for (std::size_t i = 0; i < sc.chart.size(); ++i) {
        const auto ms = sc.chart[i].timestamp;
        std::optional<std::int64_t> next;
        if (i + 1 < sc.chart.size()) next = sc.chart[i + 1].timestamp;
        const auto fed = ref.feed(sc.chart[i], next);
        expected.push_back({fed, ref.current(), ref.last_completed(),
                            ref.bucket_open_ms(ms), ref.bar_label_ms(ms)});
    }
    const auto feeds = feeds_of(sc, 2, exchange);
    CHECK(!global_allocation::recording);
    CHECK(global_allocation::live_bytes == 0);
    unordered_peak_bytes = 0;
    global_allocation::on_recorded = unordered_allocation_peak;
    global_allocation::recording = true;
    UnorderedHeap out;
    {
        const Partition partition = source::make_multi_day_period_source(feeds);
        out.planned = partition != nullptr;
        TimeframeAggregator made = make_aggregator(sc, 2);
        out.installed = made.set_native_period_source(partition);
        for (std::size_t i = 0; i < sc.chart.size(); ++i) {
            const auto ms = sc.chart[i].timestamp;
            std::optional<std::int64_t> next;
            if (i + 1 < sc.chart.size()) next = sc.chart[i + 1].timestamp;
            const auto fed = made.feed(sc.chart[i], next);
            const Expected& a = expected[i];
            const bool equal = same_bar(fed.bar, a.fed.bar)
                && fed.is_complete == a.fed.is_complete && fed.sub_bar_count == a.fed.sub_bar_count
                && same_bar(made.current(), a.current) && same_bar(made.last_completed(), a.completed)
                && made.bucket_open_ms(ms) == a.open && made.bar_label_ms(ms) == a.label;
            out.equal = equal && out.equal;
            out.most_stamps = std::max(out.most_stamps, made.native_period_stamps_held());
        }
        out.retained = global_allocation::live_bytes;
    }  // Destroy measured owners while recording still accounts for frees.
    out.after_release = global_allocation::live_bytes;
    global_allocation::recording = false;
    global_allocation::on_recorded = nullptr;
    out.peak = unordered_peak_bytes;
    return out;
}

void test_f16_f17_long_unordered_feed_memory() {
    std::printf("test_f16_f17_long_unordered_feed_memory\n");
    NativeDayPartitionScope nominal(nullptr);
    const auto late = civil(2025, 11, 4);  // a Tuesday
    const Scenario shorter = unordered_fixture("f16-f17-unordered-short",
        late - 1, late + 2 * kWindowDays, {late});
    const Scenario longer = unordered_fixture("f16-f17-unordered-long",
        late - 1, late + 10 * kWindowDays, {late});
    // Count actual held weekday dates after the pair, independently of a
    // source's reported size. Both tapes exceed the entire 366-day window.
    const auto pair = at_local(shorter.tz, late + 1, 19, 30);
    const auto held_after = [&](const Scenario& sc) {
        std::size_t count = 0;
        for (const Bar& bar : sc.chart)
            if (bar.timestamp > pair) ++count;
        return count;  // One session-open bar per distinct weekday date.
    };
    for (const bool ordered : {true, false}) {
        const Scenario small = ordered ? date_order_control(shorter) : shorter;
        const Scenario large = ordered ? date_order_control(longer) : longer;
        if (!check_date_order_references(small) || !check_date_order_references(large)) continue;
        const auto small_dates = check_date_order_walk(small, ordered ? std::vector<std::int64_t>{}
            : std::vector<std::int64_t>{late});
        const auto large_dates = check_date_order_walk(large, ordered ? std::vector<std::int64_t>{}
            : std::vector<std::int64_t>{late});
        CHECK(held_after(small) > static_cast<std::size_t>(kWindowDays));
        CHECK(held_after(large) > 4 * held_after(small));
        if (!ordered) {
            CHECK(small_dates == held_after(small));
            CHECK(large_dates == held_after(large));
            CHECK(small_dates > static_cast<std::size_t>(kWindowDays));
            CHECK(large_dates > 4 * small_dates);
        }
        for (const bool exchange : {false, true}) {
            const std::string ctx = std::string(ordered ? "ordered" : "unordered")
                + (exchange ? " exchange" : " weekday");
            const auto small_stamps = reference_of(small, 2, exchange);
            const auto large_stamps = reference_of(large, 2, exchange);
            CHECK_CTX(!small_stamps.empty() && !large_stamps.empty(), ctx + " non-empty references");
            if (small_stamps.empty() || large_stamps.empty()) continue;
            const auto a = date_order_heap(small, exchange, small_stamps);
            const auto b = date_order_heap(large, exchange, large_stamps);
            // A fixed allowance for owners/calendar scratch plus four
            // windows of (ordinal, value, occupancy). Never a tape-size term.
            constexpr std::size_t budget = 16 * 1024
                + 4 * kWindowDays * (2 * sizeof(std::int64_t) + sizeof(bool));
            std::printf("  %s: dates=%zu/%zu peak=%zu/%zu retained=%zu/%zu bound=%zu\n",
                        ctx.c_str(), held_after(small), held_after(large), a.peak, b.peak,
                        a.retained, b.retained, budget);
            CHECK_CTX(a.planned && b.planned && a.installed && b.installed,
                      ctx + " actually exercises installed sources");
            CHECK_CTX(a.equal && b.equal, ctx + " every bar equals the old reference");
            CHECK_CTX(a.peak > 0 && b.peak > 0, ctx + " allocation probe observed the source");
            CHECK_CTX(a.peak <= budget && b.peak <= budget, ctx + " O(window) peak bytes");
            CHECK_CTX(b.peak <= a.peak, ctx + " flat peak, no population allowance");
            CHECK_CTX(b.retained <= a.retained, ctx + " flat retained bytes");
            CHECK_CTX(a.after_release == 0 && b.after_release == 0, ctx + " owners released");
            CHECK_CTX(a.most_stamps > 0 && b.most_stamps > 0, ctx + " stamps were generated");
            CHECK_CTX(a.most_stamps <= source::kMultiDayWindow
                      && b.most_stamps <= source::kMultiDayWindow, ctx + " bounded stamp window");
            // Positive control: the old retained table really grows with
            // these tapes; excluding it from the recording window matters.
            CHECK_CTX(large_stamps.size() > 3 * small_stamps.size(), ctx + " stored table grows");
        }
    }
}

bool test_equals_the_stored_table(std::string_view group) {
    const bool all = group == "table";
    const bool regular = all || group == "table_regular";
    const bool daily = all || group == "table_daily";
    const bool sessions = all || group == "table_sessions";
    const bool aux = all || group == "table_aux";
    const bool around = all || group == "table_around";
    if (!(regular || daily || sessions || aux || around)) return false;

    std::printf("test_equals_the_stored_table\n");
    std::vector<Scenario> scenarios;
    if (regular) {
        scenarios.push_back(crypto_daily("crypto-1d", civil(2012, 1, 1), 3300));
        scenarios.push_back(crypto_intraday("crypto-4h", civil(2020, 2, 10), 500));
        scenarios.push_back(fx_daily("oanda-1d", civil(2011, 1, 3), civil(2017, 6, 1)));
    }
    const auto first_daily = scenarios.size();
    if (daily) {
        scenarios.push_back(stock_daily("nyse-1d", civil(2012, 1, 3), civil(2018, 6, 1)));
        scenarios.push_back(stock_daily("nyse-1d-midyear", civil(2014, 7, 15), civil(2017, 3, 22)));
    }
    if (sessions) {
        scenarios.push_back(stock_intraday("nyse-60", civil(2018, 1, 2), civil(2019, 7, 1)));
        scenarios.push_back(index_daily("nse-1d", civil(2012, 1, 2), civil(2018, 6, 1)));
    }
    if (aux) scenarios.push_back(chart_with_aux("nyse-1d-aux"));
    if (around) scenarios.push_back(aux_around_chart("nyse-1d-aux-around"));
    for (const Scenario& sc : scenarios) {
        CHECK_CTX(sc.chart.size() > 100, sc.name + " has a chart");
        // The held sessions are the trading dates only on an exchange's
        // calendar; the 24x7 and OANDA tapes hold every date their rule counts.
        const bool exchange_tape = sc.tz != "UTC" && sc.session != "1700-1700";
        for (const int days : {2, 3, 5, 7, 10}) {
            run_scenario(sc, days, false, true);
            if (exchange_tape || days == 3) run_scenario(sc, days, true, true);
        }
    }
    if (daily) {
        // Two longer N on the same daily chart, and a chart of one bar.
        run_scenario(scenarios[first_daily], 8, true, true);
        run_scenario(scenarios[first_daily], 13, true, true);
        run_scenario(crypto_daily("one-bar", civil(2020, 6, 15), 1), 3, false, true);
    }
    return true;
}

void test_all_day_session_spellings() {
    Scenario sc;
    sc.tz = "UTC";
    sc.daily_chart = true;
    const auto first = civil(2025, 1, 1) * kDay;
    for (int i = 0; i < 13; ++i)
        sc.chart.push_back(bar_at(first + i * kDay, sc.chart.size()));

    const auto next_open = [&](const char* session) {
        sc.session = session;
        const Partition partition = make_partition(sc, 8, false);
        std::int64_t open = 0, next = 0;
        if (!partition || !partition->period_bounds(first, open, next))
            die("NOT COMPARED: expected the first 8D interval, got no bounds");
        CHECK_CTX(open == first, session);
        return next;
    };

    // Recorded on TradingView (multi-day reading).
    const auto second = civil(2025, 1, 9) * kDay;
    // Derived from the recorded full day: equal endpoints span the day
    // and surrounding spaces do not change the parsed session.
    CHECK(next_open("0000-0000") == second);
    CHECK(next_open(" 24x7 ") == second);
    // Derived from the same full day: the two spans meet at noon and
    // merge into one midnight-to-midnight span. No separate reading.
    CHECK(next_open("0000-1200,1200-2400") == second);

    // Derived from the same recorded boundary. On hourly input the
    // calendar supplies the stamp as well as the date being counted.
    sc.daily_chart = false;
    sc.input_tf = "60";
    sc.chart.clear();
    for (int h = 0; h < 13 * 24; ++h)
        sc.chart.push_back(bar_at(first + h * kHour, sc.chart.size()));
    CHECK(next_open(" 24x7 ") == second);

    // January 8 first prints at noon. A join at noon is not a close.
    sc.chart.erase(sc.chart.begin() + 7 * 24, sc.chart.begin() + 7 * 24 + 12);
    CHECK(next_open("0000-1200, 1200-2400") == second);
}

void test_held_days_advance_one_observation() {
    namespace md = source::multi_day_detail;
    const auto date = civil(2025, 1, 2);
    const auto open = date * kDay + 9 * kHour;
    // A stamp after the previous close covers the next opening date too.
    const Bar chart[] = {bar_at(open - 15 * kHour, 0), bar_at(open + kHour, 1)};
    const Bar aux = bar_at(open, 2);
    auto params = md::make_owned<md::Params>();
    params->tz = "UTC";
    params->session = "0900-1600";
    const auto calendar = native_calendar::parse_session(params->session, params->tz);
    if (!calendar) die("NOT COMPARED: expected a daily session, got no calendar");
    params->calendar = *calendar;
    params->chart = chart;
    params->n_chart = 2;
    params->daily_chart = true;
    params->aux = &aux;
    params->n_aux = 1;

    md::HeldDays held(*params);
    md::HeldDay day;
    // Derived from the general path (no special case); no TradingView reading; internal: no visible output
    CHECK(held.next(day) && day.ordinal == date && day.value == chart[0].timestamp);
    CHECK(held.next(day) && day.ordinal == date && day.value == chart[1].timestamp);
    CHECK(held.next(day) && day.ordinal == date && day.value == aux.timestamp);
    CHECK(!held.next(day) && held.ordered());
}

// ─── Where the rule yields no partition ──────────────────────────────────────

void test_no_partition_where_the_table_was_empty() {
    std::printf("test_no_partition_where_the_table_was_empty\n");
    // One day is not an N-day request.
    {
        const Scenario sc = crypto_daily("one-day", civil(2020, 1, 1), 400);
        CHECK(reference_of(sc, 1, false).empty());
        CHECK(make_partition(sc, 1, false) == nullptr);
    }
    // Nothing held.
    {
        const Scenario sc = crypto_daily("empty", civil(2020, 1, 1), 0);
        CHECK(reference_of(sc, 3, false).empty());
        CHECK(make_partition(sc, 3, false) == nullptr);
    }
    // A session that does not parse has no plan. A Saturday at the start
    // of the year now opens a period when the feed has that day.
    {
        Scenario sc = crypto_daily("no-session", civil(2020, 1, 1), 400);
        sc.session = "not a session";
        CHECK(reference_of(sc, 3, false).empty() == (make_partition(sc, 3, false) == nullptr));
    }
    {
        Scenario sc;
        sc.name = "saturday-first";
        sc.tz = "UTC";
        sc.session = "0930-1600";
        sc.input_tf = "1D";
        sc.daily_chart = true;
        const std::int64_t saturday = civil(2011, 1, 1);  // 2011-01-01 was a Saturday
        CHECK(weekday_of(saturday) == 6);
        for (int i = 0; i < 20; ++i)
            sc.chart.push_back(bar_at((saturday + i) * kDay + 9 * kHour + 30 * kMinute,
                                      static_cast<std::size_t>(i)));
        for (const bool exchange : {false, true}) {
            const bool stored = !reference_of(sc, 3, exchange).empty();
            const bool made = make_partition(sc, 3, exchange) != nullptr;
            CHECK_CTX(stored == made, exchange ? "exchange" : "weekday");
        }
    }
}

// The source goes on after the plan, but not after the last trading date there is:
// the hours end with January, whose 21st date opens the final period of two.
void test_hours_that_end_leave_a_final_period() {
    std::printf("test_hours_that_end_leave_a_final_period\n");
    Scenario sc;
    sc.name = "hours-end";
    sc.tz = "UTC";
    sc.session = "0930-1600:23456#20110201/x";
    sc.input_tf = "1D";
    sc.daily_chart = true;
    for (std::int64_t day = civil(2011, 1, 3); day < civil(2011, 2, 1); ++day) {
        if (weekday_of(day) % 6 == 0) continue;  // a Sunday or a Saturday
        sc.chart.push_back(bar_at(day * kDay + 9 * kHour + 30 * kMinute, sc.chart.size()));
    }
    const Partition partition = make_partition(sc, 2, false);
    CHECK(sc.chart.size() == 21 && partition != nullptr);
    if (!partition) return;
    std::int64_t stamp = 0;
    bool last = false;
    CHECK(partition->stamp_at(civil(2040, 1, 1) * kDay, stamp, last));
    CHECK(last && stamp == sc.chart.back().timestamp);
}

// The calendar names the years 1 to 9999. The smallest and the largest time lie in
// no period, and a source says so at once: it has not begun to walk.
void test_no_period_outside_the_calendar() {
    std::printf("test_no_period_outside_the_calendar\n");
    for (const Scenario& sc : {crypto_daily("ordered", civil(2020, 1, 1), 40),
                               unordered_fixture("rescanned", civil(2025, 11, 3), civil(2025, 11, 8),
                                                 {civil(2025, 11, 4)})}) {
        const Partition partition = make_partition(sc, 2, false);
        CHECK_CTX(partition != nullptr, sc.name);
        if (!partition) return;
        for (const std::int64_t ms : {std::numeric_limits<std::int64_t>::min(),
                                      std::numeric_limits<std::int64_t>::max()}) {
            std::int64_t open = 0, next = 0;
            bool last = false;
            const bool none = !partition->stamp_at(ms, open, last)
                && !partition->period_bounds(ms, open, next) && partition->stamps_held() == 0;
            CHECK_CTX(none, sc.name + (ms < 0 ? ", the smallest time" : ", the largest time"));
            if (!none) return;  // Each further question could walk eight thousand years.
        }
    }
}

// ─── The aggregator's side of the contract ───────────────────────────────────

void test_installs_replace_each_other() {
    std::printf("test_installs_replace_each_other\n");
    const Scenario sc = crypto_daily("replace", civil(2015, 1, 1), 800);
    const std::vector<std::int64_t> stamps = reference_of(sc, 3, false);
    const Partition partition = make_partition(sc, 3, false);
    CHECK(!stamps.empty());
    CHECK(partition != nullptr);
    if (stamps.empty() || !partition) return;

    TimeframeAggregator agg = make_aggregator(sc, 3);
    CHECK(!agg.has_native_periods());
    CHECK(agg.native_period_stamps_held() == 0);
    agg.set_native_periods(stamps, stamps, CalendarPeriod::DAY);
    CHECK(agg.native_period_stamps_held() == 2 * stamps.size());
    CHECK(agg.set_native_period_source(partition));
    CHECK(agg.has_native_periods());
    CHECK(agg.native_period_stamps_held() <= source::kMultiDayWindow);
    const TimeframeAggregator ref =
        stored_partition(sc, 3, reference_of(sc, 3, false, kYearsAfter));
    const std::int64_t last_bound =
        session_period_close_ms(stamps.back(), sc.tz, sc.session, CalendarPeriod::DAY);
    for (const std::int64_t p : every_nth(probe_points(sc, stamps, last_bound), 400))
        CHECK(agg.bucket_open_ms(p) == ref.bucket_open_ms(p));
    agg.set_native_periods(stamps, stamps, CalendarPeriod::DAY);
    CHECK(agg.native_period_stamps_held() == 2 * stamps.size());

    // Only a CALENDAR aggregator on DAY takes a source; a null source and a
    // refused install leave no partition behind.
    TimeframeAggregator ratio("60", "15", "UTC", "24x7");
    CHECK(!ratio.set_native_period_source(partition));
    CHECK(!ratio.has_native_periods());
    TimeframeAggregator weekly("W", "1D", "UTC", "24x7");
    CHECK(!weekly.set_native_period_source(partition));
    CHECK(!weekly.has_native_periods());
    CHECK(!agg.set_native_period_source(nullptr));
    CHECK(!agg.has_native_periods());
    CHECK(agg.native_period_stamps_held() == 0);
}

// ─── Retained state: flat in the days ────────────────────────────────────────

void test_state_does_not_grow_with_days() {
    std::printf("test_state_does_not_grow_with_days\n");
    const Scenario shorter = crypto_daily("two-years", civil(2010, 1, 1), 2 * 365);
    const Scenario longer = crypto_daily("forty-years", civil(1990, 1, 1), 40 * 365);
    for (const int days : {2, 3, 5, 7, 10}) {
        const std::string ctx = std::to_string(days) + "D";
        const std::vector<std::int64_t> stamps_short = reference_of(shorter, days, false);
        const std::vector<std::int64_t> stamps_long = reference_of(longer, days, false);
        const Partition partition_short = make_partition(shorter, days, false);
        const Partition partition_long = make_partition(longer, days, false);
        CHECK_CTX(!stamps_short.empty() && !stamps_long.empty(), ctx);
        CHECK_CTX(partition_short != nullptr && partition_long != nullptr, ctx + " plans");
        if (!partition_short || !partition_long) continue;
        const std::size_t most_short =
            compare_feed(shorter, days, stamps_short, partition_short, ctx + " short");
        const std::size_t most_long =
            compare_feed(longer, days, stamps_long, partition_long, ctx + " long");
        CHECK_CTX(most_short > 0 && most_long > 0, ctx + " generated");
        CHECK_CTX(most_short <= source::kMultiDayWindow, ctx + " short window");
        CHECK_CTX(most_long <= source::kMultiDayWindow, ctx + " long window");
        CHECK_CTX(most_long <= most_short, ctx + " does not grow with days");
        // The control: the stored form does grow with them.
        const std::size_t stored_short =
            stored_partition(shorter, days, stamps_short).native_period_stamps_held();
        const std::size_t stored_long =
            stored_partition(longer, days, stamps_long).native_period_stamps_held();
        CHECK_CTX(stored_long > source::kMultiDayWindow, ctx + " stored form is larger");
        CHECK_CTX(stored_long > 5 * stored_short, ctx + " stored form grows with days");
    }
}

// ─── The nominal calendar, however late the run asks ─────────────────────────

// The stored table was built at prepare, before the run's bar loop installs
// the chart's native day partition. The generator is asked during that loop,
// and must read the calendar the table read.
void test_generation_ignores_the_chart_partition() {
    std::printf("test_generation_ignores_the_chart_partition\n");
    const Scenario sc = stock_intraday("nyse-60-partition", civil(2018, 1, 2), civil(2019, 1, 2));
    // A native daily feed on the chart's own clock whose stamps are not the
    // nominal day stamps (09:31, not 09:30).
    std::vector<std::int64_t> native;
    for (const std::int64_t d : weekdays(civil(2018, 1, 2), civil(2019, 1, 2), us_closed))
        native.push_back(at_local(sc.tz, d, 9, 31));
    NativeDayPartition chart_partition;
    CHECK(build_native_day_partition(chart_partition, sc.tz, sc.session, native, sc.chart.data(),
                                     static_cast<int>(sc.chart.size())));
    // The control: the partition does move the calendar the generator reads.
    const std::int64_t second_bar = sc.chart[1].timestamp;
    const std::int64_t nominal_open =
        session_period_open_ms(second_bar, sc.tz, sc.session, CalendarPeriod::DAY);
    std::int64_t partitioned_open = 0;
    {
        NativeDayPartitionScope scope(&chart_partition);
        partitioned_open = session_period_open_ms(second_bar, sc.tz, sc.session, CalendarPeriod::DAY);
    }
    CHECK(partitioned_open != nominal_open);

    for (const int days : {3, 8}) {
        const std::string ctx = sc.name + " " + std::to_string(days) + "D";
        const std::vector<std::int64_t> stamps = reference_of(sc, days, true);
        CHECK_CTX(!stamps.empty(), ctx + " has a reference partition");
        if (stamps.empty()) continue;
        const TimeframeAggregator ref = stored_partition(sc, days, stamps);
        const std::int64_t last_bound =
            session_period_close_ms(stamps.back(), sc.tz, sc.session, CalendarPeriod::DAY);
        std::vector<std::int64_t> inside;
        for (const std::int64_t p : every_nth(probe_points(sc, stamps, last_bound), 600))
            if (p >= stamps.front() && p < last_bound) inside.push_back(p);
        CHECK_CTX(inside.size() > 50, ctx + " has probes");
        std::vector<std::int64_t> expected;
        for (const std::int64_t p : inside) expected.push_back(ref.bucket_open_ms(p));

        // One partition planned before the loop, one planned inside it; both
        // are asked inside it.
        const Partition before = make_partition(sc, days, true);
        Partition during;
        {
            NativeDayPartitionScope scope(&chart_partition);
            during = make_partition(sc, days, true);
        }
        CHECK_CTX(before != nullptr && during != nullptr, ctx + " plans");
        if (!before || !during) continue;
        const TimeframeAggregator planned_before = generated_partition(sc, days, before);
        const TimeframeAggregator planned_during = generated_partition(sc, days, during);
        NativeDayPartitionScope scope(&chart_partition);
        for (std::size_t i = 0; i < inside.size(); ++i) {
            CHECK_CTX(planned_before.bucket_open_ms(inside[i]) == expected[i],
                      ctx + " planned before at " + std::to_string(inside[i]));
            CHECK_CTX(planned_during.bucket_open_ms(inside[i]) == expected[i],
                      ctx + " planned during at " + std::to_string(inside[i]));
        }
    }
}

// ─── The host's own run ──────────────────────────────────────────────────────

constexpr int kSites = 5;
const char* const kTimeframes[kSites] = {"2D", "3D", "5D", "7D", "10D"};
const int kDays[kSites] = {2, 3, 5, 7, 10};

// Registers one N-day request.security site per N, as the generated
// constructor does, and records what each site's aggregator answers for the
// chart bar being calculated.
class MultiDayProbe final : public source::PineStrategyHost {
public:
    struct Row {
        std::int64_t time;
        std::int64_t open[kSites];
    };
    std::vector<Row> rows;
    std::size_t most_held[kSites] = {};
    bool installed[kSites] = {};

    MultiDayProbe() { attach_pine_execution_adapter(); }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int i = 0; i < kSites; ++i)
            register_security_eval(i, kTimeframes[i], input_tf_, true, false);
    }

    void evaluate_security(int, const Bar&, bool) override {}

    void on_source_bar(const Bar&) override {
        Row row{current_bar_.timestamp, {}};
        for (int i = 0; i < kSites && i < static_cast<int>(security_eval_states_.size()); ++i) {
            const TimeframeAggregator& agg =
                security_eval_states_[static_cast<std::size_t>(i)].aggregator;
            row.open[i] = agg.bucket_open_ms(current_bar_.timestamp);
            installed[i] = agg.has_native_periods();
            most_held[i] = std::max(most_held[i], agg.native_period_stamps_held());
        }
        rows.push_back(row);
    }
};

void test_host_installs_the_generated_partition() {
    std::printf("test_host_installs_the_generated_partition\n");
    const Scenario sc = crypto_daily("host-crypto", civil(2012, 1, 1), 3300);
    MultiDayProbe probe;
    const auto handle = static_cast<pf_strategy_t>(&probe);
    strategy_set_syminfo_timezone(handle, "UTC");
    strategy_set_syminfo_session(handle, "24x7");
    strategy_set_syminfo_type(handle, "crypto");
    probe.run(sc.chart.data(), static_cast<int>(sc.chart.size()), "1D", "1D", false, 4,
              MagnifierDistribution::ENDPOINTS);
    CHECK(probe.last_error().empty());
    CHECK(probe.rows.size() == sc.chart.size());
    if (probe.rows.size() != sc.chart.size()) return;

    for (int site = 0; site < kSites; ++site) {
        const int days = kDays[site];
        const std::string ctx = std::string(kTimeframes[site]) + " site";
        CHECK_CTX(probe.installed[site], ctx + " is installed");
        CHECK_CTX(probe.most_held[site] > 0, ctx + " holds opens");
        CHECK_CTX(probe.most_held[site] <= source::kMultiDayWindow, ctx + " holds a bounded window");
        const std::vector<std::int64_t> stamps = reference_of(sc, days, false);
        CHECK_CTX(!stamps.empty(), ctx + " has a reference partition");
        for (const auto& row : probe.rows) {
            // The closed form of the rule on a 24x7 tape: N days at a time
            // from the year's first, the year's last period cut at its end.
            const std::int64_t day = row.time / kDay;
            const std::int64_t year_start =
                civil(static_cast<int>(native_calendar::native_civil_date(day).year), 1, 1);
            const std::int64_t closed_form = (year_start + ((day - year_start) / days) * days) * kDay;
            const auto after = std::upper_bound(stamps.begin(), stamps.end(), row.time);
            const std::int64_t stored = after == stamps.begin() ? -1 : *(after - 1);
            CHECK_CTX(row.open[site] == closed_form, ctx + " closed form at " + std::to_string(row.time));
            CHECK_CTX(row.open[site] == stored, ctx + " stored table at " + std::to_string(row.time));
        }
    }
}

// A real host install, not a second direct factory call. Lookahead off keeps
// each state's current_bar/sub-bar count equal to the aggregator's feed result
// (no historical lookahead projection or boundary-peek count adjustment).
class DateOrderHostProbe final : public source::PineStrategyHost {
public:
    struct Row {
        std::int64_t time;
        Bar fed;
        int sub_bars;
        std::int64_t feeds;
        std::int64_t completions;
        Bar current;
        Bar completed;
        std::int64_t open;
        std::int64_t label;
        bool installed;
        std::size_t held;
    };
    std::vector<Row> rows;

    DateOrderHostProbe() { attach_pine_execution_adapter(); }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2D", input_tf_, false, false);
    }

    void evaluate_security(int, const Bar&, bool) override {}

    void on_source_bar(const Bar& bar) override {
        CHECK(security_eval_states_.size() == 1);
        if (security_eval_states_.size() != 1) return;
        const auto& state = security_eval_states_.front();
        const auto& agg = state.aggregator;
        rows.push_back({bar.timestamp, state.current_bar, state.current_sub_bar_count,
                        state.feed_count, state.eval_complete_count, agg.current(),
                        agg.last_completed(), agg.bucket_open_ms(bar.timestamp),
                        agg.bar_label_ms(bar.timestamp), agg.has_native_periods(),
                        agg.native_period_stamps_held()});
    }
};

void compare_date_order_host(const Scenario& sc) {
    NativeDayPartitionScope nominal(nullptr);
    // Only an open inside the declared hours contributes. The host sees
    // the complete input; the reference walks only those local minutes.
    Scenario held = sc;
    held.chart.clear();
    for (const auto& bar : sc.chart) {
        const auto minute = local_hour(bar.timestamp, sc.tz) * 60 + local_minute(bar.timestamp, sc.tz);
        if (sc.session == "24x7" || (sc.session == "1930-1945" && minute >= 1170 && minute < 1185))
            held.chart.push_back(bar);
    }
    // Without a list the type of the symbol says whether the held dates count and whether an early
    // end completes a pair. With one neither does. This one names a date after the bars.
    struct Kind {
        const char* name;
        const char* type;
        bool listed, exchange;
    };
    for (const Kind& kind : {Kind{" crypto host", "crypto", false, false},
                             Kind{" stock host", "stock", false, true},
                             Kind{" stock host with a list", "stock", true, false}}) {
        const std::string ctx = sc.name + kind.name;
        const auto stamps = reference_of(held, 2, kind.exchange);
        CHECK_CTX(!stamps.empty(), ctx + " expected held dates");
        if (stamps.empty()) continue;
        TimeframeAggregator ref = stored_partition(sc, 2, stamps);
        ref.set_early_close_completes(kind.exchange);  // Same host symbol-class rule.
        DateOrderHostProbe probe;
        const auto handle = static_cast<pf_strategy_t>(&probe);
        strategy_set_syminfo_timezone(handle, sc.tz.c_str());
        strategy_set_syminfo_session(handle, sc.session.c_str());
        strategy_set_syminfo_type(handle, kind.type);
        if (kind.listed) {
            CHECK_CTX(strategy_add_syminfo_session_holiday(handle, 20290102) == 0, ctx + " takes the list");
        }
        probe.run(sc.chart.data(), static_cast<int>(sc.chart.size()), sc.input_tf, sc.input_tf,
                  false, 4, MagnifierDistribution::ENDPOINTS);
        CHECK_CTX(probe.last_error().empty(), ctx + " host run succeeds");
        CHECK_CTX(probe.rows.size() == sc.chart.size(), ctx + " one result per input bar");
        if (probe.rows.size() != sc.chart.size()) continue;
        const auto start = sc.chart.front().timestamp / kDay * kDay;
        std::int64_t feeds = 0, completions = 0;
        std::size_t child = 0;
        AggregatedBar expected{};
        for (std::size_t i = 0; i < sc.chart.size(); ++i) {
            const auto ms = sc.chart[i].timestamp;
            if (child < held.chart.size() && held.chart[child].timestamp == ms) {
                ++child;
                // One bar a day doesn't reach the usual close of a pair. Where the hours end it, the
                // first bar of the next pair completes it. Derived from the rule for single days:
                // no recording has a pair without a list.
                std::optional<std::int64_t> next;
                if (kind.exchange && child < held.chart.size()) next = held.chart[child].timestamp;
                if (ref.bucket_open_ms(ms) >= start) {
                    expected = ref.feed(sc.chart[i], next);
                    ++feeds;
                    if (expected.is_complete) ++completions;
                }
            }
            const auto& row = probe.rows[i];
            const std::string at = ctx + " bar " + std::to_string(i);
            CHECK_CTX(row.installed, at + " host must install the repaired source");
            CHECK_CTX(row.time == ms, at + " input time");
            CHECK_CTX(row.feeds == feeds, at + " each eligible input fed exactly once");
            CHECK_CTX(same_bar(row.fed, expected.bar), at + " feed timestamp and OHLCV");
            CHECK_CTX(row.sub_bars == expected.sub_bar_count, at + " exact sub-bar count");
            CHECK_CTX(row.completions == completions, at + " exact completion count");
            CHECK_CTX(same_bar(row.current, ref.current()), at + " current timestamp and OHLCV");
            CHECK_CTX(same_bar(row.completed, ref.last_completed()),
                      at + " completed timestamp and OHLCV");
            CHECK_CTX(row.open == ref.bucket_open_ms(ms), at + " reference bucket open");
            CHECK_CTX(row.label == ref.bar_label_ms(ms), at + " reference bar label");
            CHECK_CTX(row.held > 0 && row.held <= source::kMultiDayWindow, at + " bounded source");
        }
    }
}

void test_f16_f17_host_path() {
    std::printf("test_f16_f17_host_path\n");
    const auto fall_back = civil(2025, 11, 2);
    // More than a year of weekdays with the pair beside the clock change, through
    // scheduler_prepare_security_sequence's factory and conditional install.
    // A host takes no unordered feed.
    const Scenario sc = extended_date_order_fixture("f16-f17-host-clock-change",
        civil(2025, 1, 1), civil(2026, 2, 1), {fall_back});
    const Scenario control = date_order_control(sc);
    NativeDayPartitionScope nominal(nullptr);
    if (!check_date_order_references(sc) || !check_date_order_references(control)) return;
    check_date_order_walk(control, {});
    compare_date_order_host(control);
    // expectation corrected: one date that goes back -> none (run_date_order_case).
    check_date_order_walk(sc, {});
    compare_date_order_host(sc);
}

}  // namespace

int main(int argc, char** argv) {
    std::printf("[l19k] N-day request.security partition, generated and bounded\n");
    // Keep the original order and the individual F16/F17 witness names.
    struct Case {
        std::string_view group;
        void (*run)();
        std::string_view witness = {};
    };
    constexpr Case cases[] = {
        {"partition", test_all_day_session_spellings},
        {"partition", test_held_days_advance_one_observation},
        {"partition", test_no_partition_where_the_table_was_empty},
        {"partition", test_hours_that_end_leave_a_final_period},
        {"partition", test_no_period_outside_the_calendar},
        {"partition", test_installs_replace_each_other},
        {"partition", test_state_does_not_grow_with_days},
        {"partition", test_generation_ignores_the_chart_partition},
        {"partition", test_host_installs_the_generated_partition},
        {"date_order", test_f16_f17_monotone_control, "f16_f17_monotone_control"},
        {"date_order", test_f16_f17_chart_beside_a_clock_change, "f16_f17_chart_beside_a_clock_change"},
        {"date_order", test_f16_f17_aux_beside_a_clock_change, "f16_f17_aux_beside_a_clock_change"},
        {"date_order", test_f16_f17_regression_far_from_start, "f16_f17_regression_far_from_start"},
        {"date_order", test_f16_f17_two_regressions, "f16_f17_two_regressions"},
        {"f16_f17_long_unordered_feed_memory", test_f16_f17_long_unordered_feed_memory},
        {"date_order", test_f16_f17_host_path, "f16_f17_host_path"},
    };
    if (argc > 2) die("expected zero arguments or one group or F16/F17 case name");
    const std::string_view name = argc == 2 ? argv[1] : "";
    bool selected = test_equals_the_stored_table(argc == 1 ? "table" : name);
    for (const auto& item : cases) {
        if (argc == 2 && name != item.group && (item.witness.empty() || name != item.witness))
            continue;
        item.run();
        selected = true;
    }
    if (!selected) die("unknown group or F16/F17 case name");
    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
