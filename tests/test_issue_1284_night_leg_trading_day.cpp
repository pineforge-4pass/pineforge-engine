// The trading day of a night leg followed by a non-trading day, on a session
// whose night leg runs past midnight (1500-0500,0845-1346, Asia/Taipei)
// (#1284).
//
// The rule, measured on TradingView with owned scripts (2026-12-04): a night
// leg followed by a non-trading day (a weekend or a holiday) belongs to the
// next TRADING day. The new week starts at the Friday night leg and at the
// night leg before a holiday; when that night leg also opens a new month,
// the month boundary moves with it. A grid that files the night leg under
// the next CALENDAR day closes an extra daily bucket at the last bar of that
// night leg and starts the new week (month) only at the next day leg.
//
// The feed is synthetic, 15-minute bars: every trading day is the night leg
// that starts at 15:00 on the previous trading day (56 bars, to 04:45) and
// its own day leg (20 bars, 08:45 .. 13:30). Trading days, 2025:
//   Tue 05-13, Wed 05-14            ordinary weekday night legs (guard)
//   Fri 05-16                       night leg of Wed 05-14, Thu 05-15 a holiday
//   Mon 05-19                       the Friday night leg of 05-16
//   Thu 05-22                       night leg of Mon 05-19, Tue-Wed holidays
//   Fri 05-23                       ordinary (guard)
//   Mon 05-26                       the Friday night leg of 05-23
//   Tue 05-27, Wed 05-28, Thu 05-29 ordinary (guard)
//   Mon 06-02                       night leg of Thu 05-29: Fri 05-30 is a
//                                   holiday and May ends on the weekend
//   Tue 06-03                       ordinary (guard)
// Each bar's trading day is known by construction. Derived from the rule:
// between two consecutive bars the daily bucket changes exactly when their
// trading days differ, the weekly bucket when the Monday-start weeks of their
// trading days differ, the monthly bucket when the months differ. Every
// completed daily bucket holds one whole trading day: 76 bars.
//
// Readings: TimeframeAggregator::period_changes for "D", "W" and "M" on every
// pair of consecutive bars, and the daily bars TimeframeAggregator completes
// over the feed (feed with the next bar's time, as a historical run feeds).
// Both readings run under the chart's day partition, installed the way a run
// installs it: the engine prepares it from the same chart bars
// (prepare_chart_day_partition, a run without a native daily feed) and
// NativeDayPartitionScope holds it while the readings run.

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using pineforge::Bar;
using pineforge::TimeframeAggregator;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;
constexpr char kZone[] = "Asia/Taipei";
constexpr char kSession[] = "1500-0500,0845-1346";

int failures = 0;

std::int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// Asia/Taipei is UTC+8 all year.
std::int64_t taipei_ms(std::int64_t day, int h, int mi) {
    return day * kDay + (h - 8) * kHour + mi * kMinute;
}

std::int64_t week_of(std::int64_t day) {  // Monday-start (1970-01-01 was a Thursday)
    const std::int64_t shifted = day + 3;
    return shifted >= 0 ? shifted / 7 : (shifted - 6) / 7;
}

struct TradingDay {
    int month;
    int day;
    const char* night_leg;  // the case its night leg belongs to
};

// 2025; each night leg starts at 15:00 on the previous entry's date.
const TradingDay kDays[] = {
    {5, 13, "ordinary_weekday_night_leg"},  // its night leg is Mon 05-12
    {5, 14, "ordinary_weekday_night_leg"},
    {5, 16, "night_leg_before_one_day_holiday"},
    {5, 19, "friday_night_leg"},
    {5, 22, "night_leg_before_two_day_holiday"},
    {5, 23, "ordinary_weekday_night_leg"},
    {5, 26, "friday_night_leg"},
    {5, 27, "ordinary_weekday_night_leg"},
    {5, 28, "ordinary_weekday_night_leg"},
    {5, 29, "ordinary_weekday_night_leg"},
    {6, 2, "night_leg_before_month_end_holiday"},
    {6, 3, "ordinary_weekday_night_leg"},
};
constexpr std::size_t kTradingDays = sizeof(kDays) / sizeof(kDays[0]);

struct Feed {
    std::vector<Bar> bars;
    std::vector<std::int64_t> trading_day;  // per bar, days since 1970-01-01
    std::vector<int> month;                 // per bar, the trading day's month
    std::vector<const char*> case_name;     // per bar, the case of its leg
};

Feed make_feed() {
    Feed feed;
    std::int64_t night_date = days_from_civil(2025, 5, 12);
    for (std::size_t k = 0; k < kTradingDays; ++k) {
        const std::int64_t date = days_from_civil(2025, kDays[k].month, kDays[k].day);
        const auto push = [&](std::int64_t first, int count) {
            for (int i = 0; i < count; ++i) {
                feed.bars.push_back(Bar{100.0, 100.0, 100.0, 100.0, 1.0,
                                        first + i * 15 * kMinute});
                feed.trading_day.push_back(date);
                feed.month.push_back(kDays[k].month);
                feed.case_name.push_back(kDays[k].night_leg);
            }
        };
        push(taipei_ms(night_date, 15, 0), 56);
        push(taipei_ms(date, 8, 45), 20);
        night_date = date;
    }
    return feed;
}

// The chart's day partition, prepared from the chart bars as a run prepares
// it (no native daily feed).
class ChartPartition : public pineforge::source::PineStrategyHost {
public:
    ChartPartition() {
        set_syminfo_timezone(kZone);
        set_syminfo_session(kSession);
    }
    void on_source_bar(const Bar&) override {}
    const pineforge::NativeDayPartition& prepare(const std::vector<Bar>& bars) {
        prepare_chart_day_partition(bars.data(), static_cast<int>(bars.size()));
        return chart_day_partition_;
    }
};

// The first pair of a case whose expected change differs from the reading,
// per case name, for one timeframe.
void read_changes(const Feed& feed, const char* tf, std::vector<std::string>& first_miss,
                  const std::vector<std::string>& cases) {
    const TimeframeAggregator aggregator(tf, "15", kZone, kSession, pineforge::native_calendar::as_written);
    for (std::size_t i = 1; i < feed.bars.size(); ++i) {
        bool expected = false;
        if (tf[0] == 'D') expected = feed.trading_day[i] != feed.trading_day[i - 1];
        else if (tf[0] == 'W')
            expected = week_of(feed.trading_day[i]) != week_of(feed.trading_day[i - 1]);
        else expected = feed.month[i] != feed.month[i - 1];
        const bool got = aggregator.period_changes(feed.bars[i - 1].timestamp,
                                                   feed.bars[i].timestamp);
        if (got == expected) continue;
        for (std::size_t c = 0; c < cases.size(); ++c) {
            if (cases[c] != feed.case_name[i] || !first_miss[c].empty()) continue;
            first_miss[c] = std::string(tf) + " between " +
                std::to_string(feed.bars[i - 1].timestamp) + " and " +
                std::to_string(feed.bars[i].timestamp) + ": expected " +
                (expected ? "a new bucket" : "the same bucket") + ", got " +
                (got ? "a new bucket" : "the same bucket");
        }
    }
}

}  // namespace

int main() {
    const Feed feed = make_feed();
    const std::vector<std::string> cases = {
        "ordinary_weekday_night_leg", "friday_night_leg", "night_leg_before_one_day_holiday",
        "night_leg_before_two_day_holiday", "night_leg_before_month_end_holiday"};
    std::vector<std::string> first_miss(cases.size());
    {
        ChartPartition chart;
        const pineforge::NativeDayPartitionScope partition(&chart.prepare(feed.bars));
        read_changes(feed, "D", first_miss, cases);
        read_changes(feed, "W", first_miss, cases);
        read_changes(feed, "M", first_miss, cases);
    }
    for (std::size_t c = 0; c < cases.size(); ++c) {
        if (first_miss[c].empty()) {
            std::printf("ROW %s PASS\n", cases[c].c_str());
        } else {
            ++failures;
            std::printf("ROW %s FAIL \"%s\"\n", cases[c].c_str(), first_miss[c].c_str());
        }
    }

    // The daily bars the aggregator completes: one per trading day, 76 bars
    // each, the last one closed by the next night leg's first bar.
    {
        std::vector<Bar> bars = feed.bars;
        bars.push_back(Bar{100.0, 100.0, 100.0, 100.0, 1.0,
                           taipei_ms(days_from_civil(2025, 6, 3), 15, 0)});
        ChartPartition chart;
        const pineforge::NativeDayPartitionScope partition(&chart.prepare(bars));
        TimeframeAggregator aggregator("D", "15", kZone, kSession, pineforge::native_calendar::as_written);
        std::vector<int> sizes;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            std::optional<std::int64_t> next;
            if (i + 1 < bars.size()) next = bars[i + 1].timestamp;
            const auto step = aggregator.feed(bars[i], next);
            if (step.is_complete) sizes.push_back(step.sub_bar_count);
        }
        std::string got;
        for (const int n : sizes) got += (got.empty() ? "" : ",") + std::to_string(n);
        std::string expected;
        for (std::size_t k = 0; k < kTradingDays; ++k) expected += (k ? ",76" : "76");
        if (got == expected) {
            std::printf("ROW daily_buckets_hold_whole_trading_days PASS\n");
        } else {
            ++failures;
            std::printf("ROW daily_buckets_hold_whole_trading_days FAIL \"%s\" \"%s\"\n",
                        expected.c_str(), got.c_str());
        }
    }

    std::printf("test_issue_1284_night_leg_trading_day: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
