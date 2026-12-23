// The week of the year is that of ISO 8601: weeks begin on Monday, and the one that
// holds the year's first Thursday is week 1. So a year's first days can belong to
// the last week of the year before, and its last days to week 1 of the next year.
// The date is the one in the zone asked for; a bar's own fields read it in UTC.
#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>

#include <cstdint>
#include <cstdio>
#include <ctime>

namespace {

struct Row {
    int year, month, day;
    int week;        // of this date
    int day_before;  // the week of the date before it
};

constexpr Row rows[] = {
    {2020, 12, 31, 53, 53},  // a Thursday
    {2021, 1, 1, 53, 53},
    {2021, 1, 3, 53, 53},
    {2021, 1, 4, 1, 53},     // a Monday
    {2022, 1, 1, 52, 52},
    {2024, 12, 31, 1, 1},
    {2025, 1, 1, 1, 1},
    {2025, 8, 25, 35, 34},
    {2025, 12, 29, 1, 52},
};

struct Bars : pineforge::BacktestEngine {
    using BacktestEngine::BarTime;
};

int failures = 0;

void check(const Row& row, const char* where, int got, int want) {
    if (got == want) return;
    ++failures;
    std::printf("FAIL %d-%02d-%02d, %s: week %d, expected %d\n", row.year, row.month, row.day, where,
                got, want);
}

}  // namespace

int main() {
    for (const Row& row : rows) {
        // 02:00 UTC is still the evening before in New York.
        const std::int64_t day = pineforge::native_calendar::native_civil_days(row.year, row.month, row.day);
        const std::time_t seconds = static_cast<std::time_t>(day * 86400 + 2 * 3600);
        const std::int64_t stamp = static_cast<std::int64_t>(seconds) * 1000;
        check(row, "UTC", pineforge::local_weekofyear(stamp, "UTC"), row.week);
        check(row, "New York", pineforge::local_weekofyear(stamp, "America/New_York"), row.day_before);
        std::tm fields{};
        gmtime_r(&seconds, &fields);
        check(row, "a bar's fields", Bars::BarTime::from_tm(fields).weekofyear, row.week);
    }
    return failures == 0 ? 0 : 1;
}
