// "1440" requests on a session with two legs: a night leg that crosses
// midnight (15:00-05:00), then a day leg (08:45-13:45), in Etc/GMT-8, which
// is UTC+8 all year (#1383).
//
// On a 15-minute chart, request.security(syminfo.tickerid, "1440", bar_index)
// aggregates the chart's bars in TimeframeAggregator("1440", "15", zone,
// session), the aggregator BacktestEngine::register_security_eval builds for
// it. Each bar that aggregator completes is one requested bar.
//
// Measured on TradingView with owned scripts (#1383, 2026-12-08): on a session
// with breaks, a requested intraday timeframe longer than a session leg
// closes one requested bar per leg. 1440 minutes is longer than either leg,
// so every trading day has two requested bars: the night leg's, 15:00 to
// 05:00, and the day leg's, 08:45 to 13:45. A grid counted from the 15:00 day
// stamp across the break gives one requested bar per trading day instead.
//
// Guards, which hold before and after the rule:
// - a session with no break (0845-1345) keeps one "1440" bar per day;
// - "240" on the two-leg session keeps the buckets of #1282 (2026-12-04): 15:00, 19:00,
//   23:00 and 03:00 in the night leg, 08:45 and 12:45 in the day leg;
// - "D" on the two-leg session keeps one bar per trading day, from the 15:00
//   day stamp through the day leg after it. The night leg's trading day is
//   covered by test_issue_1284_night_leg_trading_day (#1284, 2026-12-04).
//
// Built as test_issue_1282_leg_start_buckets builds its two-leg session and
// its buckets, with two of its readings: the bars TimeframeAggregator
// completes over a feed of 15-minute bars (open and number of inputs), and
// TimeframeAggregator::bucket_open_ms of every input. The feed passes each
// input with the next input's time, as a historical run feeds a request and
// as test_issue_1284_night_leg_trading_day feeds its daily bars. The native
// calendar's fixed intervals are not read: the request does not use them.

#include <pineforge/bar.hpp>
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
constexpr char kZone[] = "Etc/GMT-8";

int failures = 0;

std::int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// Etc/GMT-8 is UTC+8 all year.
std::int64_t utc8_ms(int y, int m, int d, int h, int mi) {
    return days_from_civil(y, m, d) * kDay + (h - 8) * kHour + mi * kMinute;
}

struct Bucket {
    std::int64_t open;
    int inputs;
};

struct Example {
    std::vector<Bar> inputs;
    std::vector<std::int64_t> expected_open;  // per input
    std::vector<Bucket> expected;             // completed buckets, in order
};

// `count` 15-minute inputs from `first`, each in the bucket that opens at `open`.
void append_inputs(Example& example, std::int64_t first, int count, std::int64_t open) {
    for (int k = 0; k < count; ++k) {
        example.inputs.push_back(
            Bar{100.0, 100.0, 100.0, 100.0, 1.0, first + k * 15 * kMinute});
        example.expected_open.push_back(open);
    }
}

// 15-minute inputs from `first`, the first `per_bucket[0]` in the bucket
// opening at `first`, the next `per_bucket[1]` in the bucket opening right
// after them, and so on.
void append_leg(Example& example, std::int64_t first, const std::vector<int>& per_bucket) {
    std::int64_t at = first;
    for (const int n : per_bucket) {
        example.expected.push_back({at, n});
        append_inputs(example, at, n, at);
        at += n * 15 * kMinute;
    }
}

// One input that only opens the next bucket, so the one before it completes.
void append_closing_input(Example& example, std::int64_t at) {
    append_inputs(example, at, 1, at);
}

bool report(const char* name, const std::string& expected, const std::string& got) {
    if (expected == got) {
        std::printf("ROW %s PASS\n", name);
        return true;
    }
    ++failures;
    std::printf("ROW %s FAIL \"%s\" \"%s\"\n", name, expected.c_str(), got.c_str());
    return false;
}

std::string bucket_text(const Bucket& bucket) {
    return "open " + std::to_string(bucket.open) + " with " + std::to_string(bucket.inputs)
        + " inputs";
}

// The aggregator's completed bars over the feed, each input fed with the
// next input's time.
void read_feed(const char* name, const Example& example, const char* tf, const char* session) {
    TimeframeAggregator aggregator(tf, "15", kZone, session);
    std::vector<Bucket> got;
    for (std::size_t i = 0; i < example.inputs.size(); ++i) {
        std::optional<std::int64_t> next;
        if (i + 1 < example.inputs.size()) next = example.inputs[i + 1].timestamp;
        const auto step = aggregator.feed(example.inputs[i], next);
        if (step.is_complete) got.push_back({step.bar.timestamp, step.sub_bar_count});
    }
    for (std::size_t i = 0; i < example.expected.size(); ++i) {
        if (i >= got.size()) {
            report(name, "bucket " + std::to_string(i) + " " + bucket_text(example.expected[i]),
                   "NOT COMPARED: " + std::to_string(got.size()) + " completed bars");
            return;
        }
        if (got[i].open != example.expected[i].open
            || got[i].inputs != example.expected[i].inputs) {
            report(name, "bucket " + std::to_string(i) + " " + bucket_text(example.expected[i]),
                   bucket_text(got[i]));
            return;
        }
    }
    report(name, std::to_string(example.expected.size()) + " completed bars",
           std::to_string(got.size()) + " completed bars");
}

// TimeframeAggregator::bucket_open_ms of every input.
void read_bucket_open(const char* name, const Example& example, const char* tf,
                      const char* session) {
    const TimeframeAggregator aggregator(tf, "15", kZone, session);
    for (std::size_t i = 0; i < example.inputs.size(); ++i) {
        const std::int64_t at = example.inputs[i].timestamp;
        const std::int64_t got = aggregator.bucket_open_ms(at);
        if (got != example.expected_open[i]) {
            report(name, "input " + std::to_string(at) + " opens " +
                             std::to_string(example.expected_open[i]),
                   std::to_string(got));
            return;
        }
    }
    report(name, "every input", "every input");
}

}  // namespace

int main() {
    // Two trading days: the night legs that open at 15:00 on a Monday and on
    // the Tuesday after it, each followed by its day leg; one closing input
    // at 15:00 on the Wednesday.
    const char* two_leg = "1500-0500,0845-1345";

    // Measured on TradingView with owned scripts (#1383, 2026-12-08): "1440" is longer
    // than either leg, so the night leg and the day leg each close their own
    // requested bar, two requested bars per trading day.
    Example per_leg;
    for (int k = 0; k < 2; ++k) {
        // The night leg: 56 inputs, 15:00 .. 04:45, one bucket.
        append_leg(per_leg, utc8_ms(2025, 6, 2 + k, 15, 0), {56});
        // The day leg: 20 inputs, 08:45 .. 13:30, one bucket.
        append_leg(per_leg, utc8_ms(2025, 6, 3 + k, 8, 45), {20});
    }
    append_closing_input(per_leg, utc8_ms(2025, 6, 4, 15, 0));
    read_feed("two_leg_1440_completed_buckets_per_leg", per_leg, "1440", two_leg);
    read_bucket_open("two_leg_1440_bucket_open_per_leg", per_leg, "1440", two_leg);

    // Guard, the control #1383 names (not a TradingView measurement of its
    // own): a session with no break keeps one "1440" requested bar per day.
    // A Tuesday and a Wednesday, 08:45 .. 13:30; one closing input on the
    // Thursday.
    const char* one_leg = "0845-1345";
    Example day;
    for (int k = 0; k < 2; ++k)
        append_leg(day, utc8_ms(2025, 6, 3 + k, 8, 45), {20});
    append_closing_input(day, utc8_ms(2025, 6, 5, 8, 45));
    read_feed("guard_one_leg_1440_completed_buckets", day, "1440", one_leg);
    read_bucket_open("guard_one_leg_1440_bucket_open", day, "1440", one_leg);

    // Guard, measured on TradingView with owned scripts (#1282, 2026-12-04): "240" on the
    // two-leg session starts a bucket at each leg's first bar, then every 240
    // minutes within the leg.
    Example hours;
    for (int k = 0; k < 2; ++k) {
        // 15:00, 19:00, 23:00: 16 inputs each; 03:00: 8 inputs, to 04:45.
        append_leg(hours, utc8_ms(2025, 6, 2 + k, 15, 0), {16, 16, 16, 8});
        // 08:45: 16 inputs, to 12:30; 12:45: 4 inputs, to 13:30.
        append_leg(hours, utc8_ms(2025, 6, 3 + k, 8, 45), {16, 4});
    }
    append_closing_input(hours, utc8_ms(2025, 6, 4, 15, 0));
    read_feed("guard_two_leg_240_completed_buckets", hours, "240", two_leg);
    read_bucket_open("guard_two_leg_240_bucket_open", hours, "240", two_leg);

    // Guard, measured on TradingView with owned scripts (#1284, 2026-12-04): "D" on the
    // two-leg session is one bar per trading day, a night leg and the day leg
    // after it, opening at the 15:00 day stamp: 56 + 20 = 76 inputs.
    Example daily;
    for (int k = 0; k < 2; ++k) {
        const std::int64_t stamp = utc8_ms(2025, 6, 2 + k, 15, 0);
        daily.expected.push_back({stamp, 76});
        append_inputs(daily, stamp, 56, stamp);
        append_inputs(daily, utc8_ms(2025, 6, 3 + k, 8, 45), 20, stamp);
    }
    append_closing_input(daily, utc8_ms(2025, 6, 4, 15, 0));
    read_feed("guard_two_leg_daily_completed_buckets", daily, "D", two_leg);
    read_bucket_open("guard_two_leg_daily_bucket_open", daily, "D", two_leg);

    std::printf("test_issue_1383_long_intraday_request_per_leg: %s\n",
                failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
