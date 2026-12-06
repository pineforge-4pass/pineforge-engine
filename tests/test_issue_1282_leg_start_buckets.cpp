// 240-minute buckets on a session with two legs: a night leg that crosses
// midnight (15:00-05:00), then a day leg (08:45-13:46), in Asia/Taipei
// (#1282).
//
// The rule, measured on TradingView with owned scripts (2026-12-04): with a
// 240-minute higher timeframe on an intraday chart of such a symbol, a new
// 240-minute bucket starts at the first bar of each session leg; within a
// leg, buckets follow every 240 minutes. Both sides give the same number of
// buckets; only where each bucket starts differs.
//
// The expected opens below are derived from that rule: the night leg opens
// buckets at 15:00, 19:00, 23:00 and 03:00 (the last one ends with the leg
// at 05:00), the day leg at 08:45 and 12:45 (the last one ends with the
// session at 13:46). A grid counted from the 15:00 day stamp across the
// break opens the day-leg buckets at 07:00 and 11:00 instead.
//
// Guard: a one-leg session (0845-1345, Asia/Taipei) keeps its buckets at
// 08:45 and 12:45.
//
// Three readings must agree with the rule: the bars TimeframeAggregator
// completes over a feed of 15-minute bars (open and number of inputs),
// TimeframeAggregator::bucket_open_ms of every input, and the native
// calendar's interval of every input.

#include <pineforge/bar.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

namespace nc = pineforge::native_calendar;
using pineforge::Bar;
using pineforge::TimeframeAggregator;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;
constexpr char kZone[] = "Asia/Taipei";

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
std::int64_t taipei_ms(int y, int m, int d, int h, int mi) {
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

// `count` 15-minute inputs from `first`, the first `per_bucket[0]` in the
// bucket opening at `first`, the next `per_bucket[1]` in the bucket opening
// right after them, and so on.
void append_leg(Example& example, std::int64_t first, const std::vector<int>& per_bucket) {
    std::int64_t at = first;
    for (const int n : per_bucket) {
        example.expected.push_back({at, n});
        for (int k = 0; k < n; ++k) {
            example.inputs.push_back(Bar{100.0, 100.0, 100.0, 100.0, 1.0, at + k * 15 * kMinute});
            example.expected_open.push_back(at);
        }
        at += n * 15 * kMinute;
    }
}

// One input that only opens the next bucket, so the one before it completes.
void append_closing_input(Example& example, std::int64_t at) {
    example.inputs.push_back(Bar{100.0, 100.0, 100.0, 100.0, 1.0, at});
    example.expected_open.push_back(at);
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

// The aggregator's completed bars over the feed.
void read_feed(const char* name, const Example& example, const char* session) {
    TimeframeAggregator aggregator("240", "15", kZone, session);
    std::vector<Bucket> got;
    for (const Bar& input : example.inputs) {
        const auto step = aggregator.feed(input);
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
void read_bucket_open(const char* name, const Example& example, const char* session) {
    const TimeframeAggregator aggregator("240", "15", kZone, session);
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

// The native calendar's 240-minute interval of every input.
void read_calendar(const char* name, const Example& example, const char* session) {
    const auto calendar = nc::parse_session(session, kZone);
    const auto timeframe = nc::parse_timeframe("240");
    if (!calendar || !timeframe) {
        report(name, "session and timeframe accepted", "NOT COMPARED: rejected");
        return;
    }
    for (std::size_t i = 0; i < example.inputs.size(); ++i) {
        const std::int64_t at = example.inputs[i].timestamp;
        const auto interval = nc::interval_containing(*calendar, *timeframe, at);
        if (!interval) {
            report(name, "input " + std::to_string(at) + " has an interval",
                   "NOT COMPARED: no interval");
            return;
        }
        if (interval->open_ms != example.expected_open[i]) {
            report(name, "input " + std::to_string(at) + " opens " +
                             std::to_string(example.expected_open[i]),
                   std::to_string(interval->open_ms));
            return;
        }
    }
    report(name, "every input", "every input");
}

}  // namespace

int main() {
    // Two trading days: the night legs of Mon 2025-03-03 and Tue 03-04, each
    // followed by its day leg; one closing input at Wed 15:00.
    const char* two_leg = "1500-0500,0845-1346";
    Example legs;
    for (int k = 0; k < 2; ++k) {
        // 15:00, 19:00, 23:00: 16 inputs each; 03:00: 8 inputs, to 04:45.
        append_leg(legs, taipei_ms(2025, 3, 3 + k, 15, 0), {16, 16, 16, 8});
        // 08:45: 16 inputs, to 12:30; 12:45: 4 inputs, to 13:30.
        append_leg(legs, taipei_ms(2025, 3, 4 + k, 8, 45), {16, 4});
    }
    append_closing_input(legs, taipei_ms(2025, 3, 5, 15, 0));
    read_feed("two_leg_completed_buckets_restart_at_each_leg", legs, two_leg);
    read_bucket_open("two_leg_bucket_open_restarts_at_each_leg", legs, two_leg);
    read_calendar("two_leg_calendar_interval_restarts_at_each_leg", legs, two_leg);

    // Guard: one leg, Tue 03-04 and Wed 03-05, 08:45 .. 13:30.
    const char* one_leg = "0845-1345";
    Example day;
    for (int k = 0; k < 2; ++k)
        append_leg(day, taipei_ms(2025, 3, 4 + k, 8, 45), {16, 4});
    append_closing_input(day, taipei_ms(2025, 3, 6, 8, 45));
    read_feed("guard_one_leg_completed_buckets", day, one_leg);
    read_bucket_open("guard_one_leg_bucket_open", day, one_leg);
    read_calendar("guard_one_leg_calendar_interval", day, one_leg);

    std::printf("test_issue_1282_leg_start_buckets: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
