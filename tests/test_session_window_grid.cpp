#include <pineforge/bar.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/native_calendar_memo.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

namespace nc = pineforge::native_calendar;
using pineforge::Bar;
using pineforge::FixedPeriodClock;
using pineforge::TimeframeAggregator;

constexpr char kZone[] = "Etc/GMT-8";
constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kTuesday = 1704153600000LL;  // 2024-01-02 at midnight UTC
constexpr char kSessionA[] = "1725-0500,0845-1345";
constexpr char kSessionAMasked[] = "1725-0500,0845-1345:23456";
constexpr char kSessionB[] = "1500-0500,0845-1345";
constexpr char kSessionBMasked[] = "1500-0500,0845-1345:23456";

// Wall times in HHMM form, with hours 24 and up on the following date.
constexpr int kNightClose = 2900;
constexpr int kDayOpen = 3245;
constexpr int kDayClose = 3745;
constexpr int kA15[] = {
    1725, 1740, 1755, 1810, 1825, 1840, 1855, 1910, 1925, 1940, 1955,
    2010, 2025, 2040, 2055, 2110, 2125, 2140, 2155, 2210, 2225, 2240, 2255,
    2310, 2325, 2340, 2355, 2410, 2425, 2440, 2455, 2510, 2525, 2540, 2555,
    2610, 2625, 2640, 2655, 2710, 2725, 2740, 2755, 2810, 2825, 2840, 2855,
    3245, 3300, 3315, 3330, 3345, 3400, 3415, 3430, 3445, 3500,
    3515, 3530, 3545, 3600, 3615, 3630, 3645, 3700, 3715, 3730,
};
constexpr int kA60[] = {
    1725, 1825, 1925, 2025, 2125, 2225, 2325, 2425, 2525, 2625, 2725, 2825,
    3245, 3345, 3445, 3545, 3645,
};
constexpr int kB60[] = {
    1500, 1600, 1700, 1800, 1900, 2000, 2100, 2200, 2300, 2400, 2500, 2600, 2700, 2800,
    3245, 3345, 3445, 3545, 3645,
};
constexpr int kB15[] = {
    1500, 1515, 1530, 1545, 1600, 1615, 1630, 1645, 1700, 1715, 1730, 1745,
    1800, 1815, 1830, 1845, 1900, 1915, 1930, 1945, 2000, 2015, 2030, 2045,
    2100, 2115, 2130, 2145, 2200, 2215, 2230, 2245, 2300, 2315, 2330, 2345,
    2400, 2415, 2430, 2445, 2500, 2515, 2530, 2545, 2600, 2615, 2630, 2645,
    2700, 2715, 2730, 2745, 2800, 2815, 2830, 2845,
    3245, 3300, 3315, 3330, 3345, 3400, 3415, 3430, 3445, 3500,
    3515, 3530, 3545, 3600, 3615, 3630, 3645, 3700, 3715, 3730,
};

std::int64_t stamp(int date, int hhmm) {
    return kTuesday + (date * 1440 + hhmm / 100 * 60 + hhmm % 100 - 480) * kMinute;
}

struct Interval {
    std::int64_t open;
    std::int64_t end;
};

struct Example {
    std::vector<Bar> inputs;
    std::vector<Interval> expected;
};

template <std::size_t N>
Example make_example(int night_open, int stride, const int (&opens)[N]) {
    Example example;
    for (int date = 0; date < 3; ++date) {
        const auto append_window = [&](int open, int close) {
            for (auto t = stamp(date, open); t < stamp(date, close); t += stride * kMinute)
                example.inputs.push_back(Bar{100, 100, 100, 100, 1, t});
        };
        append_window(night_open, kNightClose);
        append_window(kDayOpen, kDayClose);
        for (std::size_t i = 0; i < N; ++i) {
            const int close = opens[i] < kNightClose ? kNightClose : kDayClose;
            const int next = i + 1 < N ? std::min(opens[i + 1], close) : close;
            example.expected.push_back({stamp(date, opens[i]), stamp(date, next)});
        }
    }
    return example;
}

struct Result {
    std::string expected;
    std::string observed;
};

struct Delivery {
    std::int64_t open;
    std::size_t end_row;
    int count;
};

Result compare_delivery(const Example& example, const std::vector<Delivery>& delivered,
                        const char* reader) {
    std::size_t first = 0;
    for (std::size_t i = 0; i < std::min(example.expected.size(), delivered.size()); ++i) {
        const auto& want = example.expected[i];
        const auto& got = delivered[i];
        if (got.open != want.open)
            return {std::string(reader) + " open " + std::to_string(want.open),
                    std::to_string(got.open)};
        std::size_t end = first;
        while (end < example.inputs.size() && example.inputs[end].timestamp < want.end) ++end;
        if (got.end_row != end || got.count <= 0
            || static_cast<std::size_t>(got.count) != end - first)
            return {std::string(reader) + " open " + std::to_string(want.open) + " ends at row "
                        + std::to_string(end) + " with " + std::to_string(end - first) + " inputs",
                    "row " + std::to_string(got.end_row) + " with " + std::to_string(got.count)
                        + " inputs"};
        first = end;
    }
    if (delivered.size() != example.expected.size())
        return {std::string(reader) + " completed bars " + std::to_string(example.expected.size()),
                "NOT COMPARED: completed bars " + std::to_string(delivered.size())};
    if (first != example.inputs.size())
        return {std::string(reader) + " assigned inputs " + std::to_string(example.inputs.size()),
                "NOT COMPARED: assigned inputs " + std::to_string(first)};
    return {};
}

Result read_feed(const Example& example, const char* tf, const char* input_tf,
                 const char* session) {
    TimeframeAggregator agg(tf, input_tf, kZone, session);
    std::vector<Delivery> delivered;
    for (std::size_t i = 0; i < example.inputs.size(); ++i) {
        const auto result = agg.feed(example.inputs[i]);
        if (!result.is_complete) continue;
        const bool includes_current = agg.current().timestamp == result.bar.timestamp;
        delivered.push_back({result.bar.timestamp, i + includes_current, result.sub_bar_count});
    }
    return compare_delivery(example, delivered, "feed");
}

Result read_clock(const Example& example, const char* tf, const char* session) {
    const TimeframeAggregator agg(tf, "1", kZone, session);
    if (!agg.supports_fixed_completion())
        return {"fixed completion supported", "NOT COMPARED: fixed completion unavailable"};
    FixedPeriodClock clock;
    std::vector<Delivery> delivered;
    const auto complete_through = [&](std::int64_t horizon, std::size_t end_row) {
        while (const auto result = agg.next_fixed_completion(clock, horizon)) {
            if (result->sub_bar_count > 0)
                delivered.push_back({result->bar.timestamp, end_row, result->sub_bar_count});
        }
    };
    for (std::size_t i = 0; i < example.inputs.size(); ++i) {
        const Bar& bar = example.inputs[i];
        if (!clock.cursor_ms) clock.cursor_ms = bar.timestamp;
        complete_through(bar.timestamp, i);
        const int want_count = clock.observed_count + 1;
        agg.observe_fixed(clock, bar);
        if (clock.observed_count != want_count)
            return {"fixed clock input " + std::to_string(bar.timestamp) + " count "
                        + std::to_string(want_count),
                    "NOT COMPARED: count " + std::to_string(clock.observed_count)};
        complete_through(bar.timestamp + kMinute, i + 1);
    }
    return compare_delivery(example, delivered, "fixed clock");
}

Result read_calendar(const Example& example, const char* tf, const char* session, bool memoized) {
    const auto calendar = nc::parse_session(session, kZone);
    const auto timeframe = nc::parse_timeframe(tf);
    const char* reader = memoized ? "calendar memo" : "calendar";
    if (!calendar || !timeframe)
        return {std::string(reader) + " accepts the session and timeframe",
                "NOT COMPARED: session or timeframe rejected"};
    nc::SessionDayMemo memo;
    std::size_t which = 0;
    for (const auto& bar : example.inputs) {
        const auto at = bar.timestamp;
        while (which + 1 < example.expected.size() && example.expected[which + 1].open <= at)
            ++which;
        const auto& want = example.expected[which];
        const std::string expected = std::string(reader) + " input " + std::to_string(at)
            + " in [" + std::to_string(want.open) + ", " + std::to_string(want.end) + ")";
        const auto interval = memoized ? nc::interval_containing(*calendar, *timeframe, at, memo)
                                       : nc::interval_containing(*calendar, *timeframe, at);
        if (!interval) return {expected, "NOT COMPARED: no interval"};
        if (interval->open_ms != want.open || interval->eligible_open_ms != want.open
            || interval->last_traded_close_ms != want.end || interval->next_period_open_ms != want.end)
            return {expected, "[" + std::to_string(interval->open_ms) + ", "
                        + std::to_string(interval->next_period_open_ms) + ") trades ["
                        + std::to_string(interval->eligible_open_ms) + ", "
                        + std::to_string(interval->last_traded_close_ms) + ")"};
    }
    return {};
}

template <std::size_t N>
Result read_minutes(const char* session, const char* masked, const char* tf,
                    int night_open, const int (&opens)[N]) {
    const auto example = make_example(night_open, 1, opens);
    for (const char* text : {session, masked}) {
        const Result results[] = {read_feed(example, tf, "1", text),
                                  read_clock(example, tf, text),
                                  read_calendar(example, tf, text, false),
                                  read_calendar(example, tf, text, true)};
        for (const auto& result : results) {
            if (!result.expected.empty()) return result;
        }
    }
    return {};
}

bool print_row(const char* name, const Result& result) {
    if (result.expected.empty()) {
        std::printf("ROW %s PASS\n", name);
        return true;
    }
    std::printf("ROW %s FAIL \"%s\" \"%s\"\n",
                name, result.expected.c_str(), result.observed.c_str());
    return false;
}

}  // namespace

int main() {
    bool ok = true;
    ok &= print_row("session_a_15m", read_minutes(kSessionA, kSessionAMasked, "15", 1725, kA15));
    ok &= print_row("session_a_60m", read_minutes(kSessionA, kSessionAMasked, "60", 1725, kA60));
    ok &= print_row("session_b_60m", read_minutes(kSessionB, kSessionBMasked, "60", 1500, kB60));
    ok &= print_row("session_b_15m", read_minutes(kSessionB, kSessionBMasked, "15", 1500, kB15));
    ok &= print_row("session_a_15m_to_60m", read_feed(make_example(1725, 15, kA60),
                                                   "60", "15", kSessionAMasked));
    return ok ? 0 : 1;
}
