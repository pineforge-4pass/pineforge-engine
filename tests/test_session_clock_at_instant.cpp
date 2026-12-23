#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <iostream>

namespace {
using namespace pineforge;
constexpr auto zone = "America/New_York";
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t hour = 60 * minute;

constexpr std::int64_t utc(int month, int day, int h, int m = 0) {
    return (native_calendar::native_civil_days(2025, month, day) * 24 + h) * hour + m * minute;
}

Bar input(std::int64_t ms) {
    return {1, 1, 1, 1, 1, ms};
}

bool window_close(std::int64_t open) {
    const TimeframeAggregator agg("240", "60", zone, "2130-2330,0000-1600", native_calendar::as_written);
    FixedPeriodClock clock;
    clock.cursor_ms = open;
    agg.observe_fixed(clock, input(open));
    if (agg.next_fixed_completion(clock, open + hour)) return false;
    agg.observe_fixed(clock, input(open + hour));
    const auto done = agg.next_fixed_completion(clock, open + 2 * hour);
    return done && done->bar.timestamp == open && done->sub_bar_count == 2
        && clock.cursor_ms == open + 2 * hour;
}

bool break_reopen(std::int64_t close) {
    const TimeframeAggregator agg("60", "15", zone, "1700-2100,2200-1600", native_calendar::as_written);
    FixedPeriodClock clock;
    clock.cursor_ms = close - hour;
    agg.observe_fixed(clock, input(close - 15 * minute));
    if (!agg.next_fixed_completion(clock, close) || clock.cursor_ms != close) return false;
    const auto reopen = close + hour;
    if (agg.next_fixed_completion(clock, reopen) || clock.cursor_ms != reopen) return false;
    agg.observe_fixed(clock, input(reopen));
    const auto done = agg.next_fixed_completion(clock, reopen + hour);
    return done && done->bar.timestamp == reopen && done->sub_bar_count == 1;
}

bool daily_close(std::int64_t close) {
    TimeframeAggregator agg("D", "15", zone, "0930-2100");
    // No successor hint: the last input's own end must reach 21:00.
    for (auto t = close - 90 * minute; t < close; t += 15 * minute) {
        if (agg.feed(input(t)).is_complete != (t + 15 * minute == close)) return false;
    }
    return true;
}
}  // namespace

int main() {
    // derived: a bar is placed by the offset in force at its own instant; only the trading date reads the UTC date's offset.
    const struct {
        const char* name;
        bool passed;
    } rows[] = {
        {"21:30 EDT window", window_close(utc(11, 2, 1, 30))},
        {"21:30 EST control", window_close(utc(11, 9, 2, 30))},
        {"21:00 EDT break", break_reopen(utc(11, 2, 1))},
        {"21:00 EST control", break_reopen(utc(11, 9, 2))},
        {"21:00 EST daily close", daily_close(utc(3, 9, 2))},
        {"21:00 EDT control", daily_close(utc(3, 16, 1))},
    };
    int failures = 0;
    for (const auto& row : rows) {
        if (!row.passed) {
            std::cerr << "Failed: " << row.name << '\n';
            ++failures;
        }
    }
    return failures;
}
