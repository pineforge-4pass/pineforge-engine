#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <cstdio>

using namespace pineforge;

namespace {
constexpr const char* zone = "America/New_York";
constexpr const char* from_17 = "1700-1700";
constexpr const char* all_day = "24x7";

int64_t utc_ms(int year, int month, int day, int hour, int minute) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const int yoe = year - era * 400;
    const int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = static_cast<int64_t>(era) * 146097 + doe - 719468;
    return (days * 86400 + hour * 3600 + minute * 60) * 1000;
}

struct Row {
    int64_t sample;
    int64_t open;
    int64_t close;
};

bool check_value(const char* path, int64_t sample, int64_t actual, int64_t expected) {
    std::printf("%s sample=%lld actual=%lld expected=%lld\n", path,
                static_cast<long long>(sample), static_cast<long long>(actual),
                static_cast<long long>(expected));
    return actual == expected;
}

bool check_row(const Row& row, const char* session) {
    bool ok = true;
    const int64_t plain = pine_time(row.sample, "240", "", "", "60", zone, session);
    const int64_t explicit_time = pine_time(row.sample, "240", session, zone, "60");
    const int64_t explicit_close = pine_time_close(row.sample, "240", session, zone, "60");
    const TimeframeAggregator aggregator("240", "60", zone, session);
    const int64_t security = aggregator.bucket_open_ms(row.sample);
    ok = check_value("time", row.sample, plain, row.open) && ok;
    ok = check_value("explicit time", row.sample, explicit_time, row.open) && ok;
    ok = check_value("time_close", row.sample, explicit_close, row.close) && ok;
    ok = check_value("request.security", row.sample, security, row.open) && ok;
    const bool changed = tf_change(
        row.sample - 60 * 60'000, row.sample, "240", zone, session);
    std::printf("timeframe.change sample=%lld actual=%d expected=1\n",
                static_cast<long long>(row.sample), changed ? 1 : 0);
    ok = changed && ok;
    return ok;
}

bool check_non_change(const Row& row, const char* session) {
    // engine-only grid check: the sampling step equals the cell. A cell that ends within one hour
    // of its sample (the fall-back day's last cell, 21:00-22:00 UTC) has no later point inside
    // it; check_row checks its close.
    if (row.close <= row.sample + 60 * 60'000) {
        std::printf("timeframe.change inside sample=%lld skipped: cell ends within the step\n",
                    static_cast<long long>(row.sample));
        return true;
    }
    const bool changed = tf_change(
        row.sample, row.sample + 60 * 60'000, "240", zone, session);
    std::printf("timeframe.change inside sample=%lld actual=%d expected=0\n",
                static_cast<long long>(row.sample), changed ? 1 : 0);
    return !changed;
}

bool check_utc_control() {
    const int64_t sample = utc_ms(2025, 3, 9, 6, 30);
    const int64_t utc_open = pine_time(
        sample, "240", "", "", "60", "UTC", "24x7");
    const int64_t new_york_open = pine_time(
        sample, "240", from_17, zone, "60");
    bool ok = check_value("UTC time", sample, utc_open, utc_ms(2025, 3, 9, 4, 0));
    ok = check_value("explicit New York time", sample, new_york_open,
                     utc_ms(2025, 3, 9, 6, 0)) && ok;
    return ok;
}
} // namespace

int main() {
    const Row spring[] = {
        {utc_ms(2025, 3, 8, 22, 0), utc_ms(2025, 3, 8, 22, 0),
         utc_ms(2025, 3, 9, 2, 0)},
        {utc_ms(2025, 3, 9, 2, 0), utc_ms(2025, 3, 9, 2, 0),
         utc_ms(2025, 3, 9, 6, 0)},
        {utc_ms(2025, 3, 9, 6, 0), utc_ms(2025, 3, 9, 6, 0),
         utc_ms(2025, 3, 9, 10, 0)},
        {utc_ms(2025, 3, 9, 18, 0), utc_ms(2025, 3, 9, 18, 0),
         utc_ms(2025, 3, 9, 21, 0)},
    };
    const Row autumn[] = {
        {utc_ms(2025, 11, 1, 21, 0), utc_ms(2025, 11, 1, 21, 0),
         utc_ms(2025, 11, 2, 1, 0)},
        {utc_ms(2025, 11, 2, 1, 0), utc_ms(2025, 11, 2, 1, 0),
         utc_ms(2025, 11, 2, 5, 0)},
        {utc_ms(2025, 11, 2, 5, 0), utc_ms(2025, 11, 2, 5, 0),
         utc_ms(2025, 11, 2, 9, 0)},
        {utc_ms(2025, 11, 2, 21, 0), utc_ms(2025, 11, 2, 21, 0),
         utc_ms(2025, 11, 2, 22, 0)},
    };
    const Row control = {
        utc_ms(2025, 3, 15, 5, 0), utc_ms(2025, 3, 15, 5, 0),
        utc_ms(2025, 3, 15, 9, 0)};
    // The same grid around the clock: it counts from the local midnight, and the
    // Sunday's last cell is the short one.
    const Row midnights[] = {
        {utc_ms(2025, 3, 8, 21, 0), utc_ms(2025, 3, 8, 21, 0),
         utc_ms(2025, 3, 9, 1, 0)},
        {utc_ms(2025, 3, 9, 1, 0), utc_ms(2025, 3, 9, 1, 0),
         utc_ms(2025, 3, 9, 5, 0)},
        {utc_ms(2025, 3, 9, 5, 0), utc_ms(2025, 3, 9, 5, 0),
         utc_ms(2025, 3, 9, 9, 0)},
        {utc_ms(2025, 3, 10, 1, 0), utc_ms(2025, 3, 10, 1, 0),
         utc_ms(2025, 3, 10, 4, 0)},
        {utc_ms(2025, 11, 2, 0, 0), utc_ms(2025, 11, 2, 0, 0),
         utc_ms(2025, 11, 2, 4, 0)},
        {utc_ms(2025, 11, 3, 0, 0), utc_ms(2025, 11, 3, 0, 0),
         utc_ms(2025, 11, 3, 4, 0)},
        {utc_ms(2025, 11, 3, 4, 0), utc_ms(2025, 11, 3, 4, 0),
         utc_ms(2025, 11, 3, 5, 0)},
    };
    bool ok = true;
    for (const Row& row : spring) ok = check_row(row, from_17) && check_non_change(row, from_17) && ok;
    for (const Row& row : autumn) ok = check_row(row, from_17) && check_non_change(row, from_17) && ok;
    ok = check_row(control, from_17) && check_non_change(control, from_17) && ok;
    for (const Row& row : midnights) ok = check_row(row, all_day) && check_non_change(row, all_day) && ok;
    ok = check_utc_control() && ok;
    return ok ? 0 : 1;
}
