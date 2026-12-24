// A symbol's day starts where its hours begin, whether or not anything trades
// there.
//
// The same traded bars (15-minute bars 18:00 .. 16:45 in New York) under two
// hours:
//   - 1700-1700: the D bar and the 240 grid open at 17:00, an hour before the
//     first trade, the D bar is 1440 minutes and the day's last 240 bucket is
//     13:00-17:00 (240 minutes);
//   - 1800-1700: the D bar and the 240 grid open at 18:00, with the first
//     trade, the D bar is 1380 minutes and the day's last 240 bucket is
//     14:00-17:00 (180 minutes).
// The 60 grid is the same on both (first bucket 18:00-19:00).
//
// Owned synthetic bars: one trading day, Sunday 2025-06-01 18:00 EDT (22:00Z)
// to Monday 2025-06-02 16:45 EDT (20:45Z).
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

using namespace pineforge;

namespace {

int tests_passed = 0;
int tests_failed = 0;

#define CHECK_EQ_MS(actual, expected)                                          \
    do {                                                                        \
        const int64_t _a = (actual), _e = (expected);                          \
        if (_a != _e) {                                                         \
            std::printf("  FAIL  %s:%d  %s == %s  (got %lld, want %lld)\n",     \
                        __FILE__, __LINE__, #actual, #expected,                 \
                        (long long)_a, (long long)_e);                          \
            ++tests_failed;                                                     \
        } else {                                                                \
            ++tests_passed;                                                     \
        }                                                                       \
    } while (0)

#define CHECK(expr)                                                            \
    do {                                                                        \
        if (!(expr)) {                                                          \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                     \
        } else {                                                                \
            ++tests_passed;                                                     \
        }                                                                       \
    } while (0)

// Unix ms of a UTC civil date-time (Howard Hinnant's days_from_civil).
int64_t utc_ms(int y, int m, int d, int h = 0, int mi = 0) {
    y -= (m <= 2);
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = era * 146097L + (long)doe - 719468L;
    return (static_cast<int64_t>(days) * 86400 + h * 3600 + mi * 60) * 1000;
}

const std::string kZone = "America/New_York";
const int64_t k15m = 15 * 60 * 1000;
const int64_t kMinute = 60 * 1000;

// Sunday 2025-06-01 18:00 EDT, the trading day's first bar, and Monday
// 2025-06-02 16:45 EDT, its last: 92 bars.
const int64_t kFirstBar = utc_ms(2025, 6, 1, 22, 0);
const int64_t kLastBar = kFirstBar + 91 * k15m;

// What the readers answer for one bar, inside the run.
struct Reading {
    bool seen = false;
    int64_t day_open = 0, day_close = 0;
    int64_t open240 = 0, end240 = 0;
    int64_t open60 = 0, end60 = 0;
};

struct DayRollHost : public source::PineStrategyHost {
    const std::string hours;
    Reading first, last;

    explicit DayRollHost(const char* session) : hours(session) {
        set_syminfo_timezone(kZone);
        set_syminfo_session(hours);
        CHECK(run_day());
    }

    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp != kFirstBar && bar.timestamp != kLastBar) return;
        Reading& r = bar.timestamp == kFirstBar ? first : last;
        r.seen = true;
        const auto day = ::pineforge::CalendarPeriod::DAY;
        r.day_open = ::pineforge::session_period_open_ms(bar.timestamp, kZone, hours, day);
        r.day_close = ::pineforge::session_period_close_ms(bar.timestamp, kZone, hours, day);
        r.open240 = ::pineforge::session_intraday_bucket_open_ms(bar.timestamp, 4 * 3600, kZone, hours);
        r.end240 = ::pineforge::session_intraday_bucket_end_ms(bar.timestamp, 4 * 3600, kZone, hours);
        r.open60 = ::pineforge::session_intraday_bucket_open_ms(bar.timestamp, 3600, kZone, hours);
        r.end60 = ::pineforge::session_intraday_bucket_end_ms(bar.timestamp, 3600, kZone, hours);
    }

    bool run_day() {
        std::vector<Bar> bars;
        for (int i = 0; i < 92; ++i) {
            Bar b;
            b.timestamp = kFirstBar + i * k15m;
            b.open = 100.0; b.high = 101.0; b.low = 99.0; b.close = 100.0;
            b.volume = 1.0;
            bars.push_back(b);
        }
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        return last_error().empty() && first.seen && last.seen;
    }
};

// Hours from 18:00. TradingView, measured 2026-12-09: on a feed whose day starts
// at the first trade, the D bar opens at 18:00 and lasts 1380 minutes, the 240
// bucket of the first bar is 18:00-22:00 and the day's last 240 bucket is
// 14:00-17:00, 180 minutes.
void test_hours_from_1800_start_the_day_at_the_first_trade() {
    std::printf("hours from 18:00: the D bar and the 240 grid open at the first trade\n");
    const DayRollHost host("1800-1700");
    CHECK_EQ_MS(host.first.day_open, kFirstBar);                        // 18:00 EDT
    CHECK_EQ_MS(host.first.day_close, utc_ms(2025, 6, 2, 21, 0));       // 17:00 EDT
    CHECK_EQ_MS(host.first.day_close - host.first.day_open, 1380 * kMinute);
    CHECK_EQ_MS(host.last.day_open, kFirstBar);
    CHECK_EQ_MS(host.first.open240, kFirstBar);                         // 18:00-22:00
    CHECK_EQ_MS(host.first.end240, utc_ms(2025, 6, 2, 2, 0));
    CHECK_EQ_MS(host.last.open240, utc_ms(2025, 6, 2, 18, 0));          // 14:00-17:00
    CHECK_EQ_MS(host.last.end240, utc_ms(2025, 6, 2, 21, 0));
    CHECK_EQ_MS(host.last.end240 - host.last.open240, 180 * kMinute);
}

// Hours from 17:00. TradingView, measured 2026-12-09: on a feed whose day starts
// an hour before the first trade, the D bar opens at 17:00 and lasts 1440
// minutes, the 240 bucket of the first bar is 17:00-21:00 and the day's last
// 240 bucket is 13:00-17:00, 240 minutes.
void test_hours_from_1700_start_the_day_before_the_first_trade() {
    std::printf("hours from 17:00: the D bar and the 240 grid open an hour before the first trade\n");
    const DayRollHost host("1700-1700");
    const int64_t opening = utc_ms(2025, 6, 1, 21, 0);                  // 17:00 EDT
    CHECK_EQ_MS(host.first.day_open, opening);
    CHECK_EQ_MS(host.first.day_close, utc_ms(2025, 6, 2, 21, 0));
    CHECK_EQ_MS(host.first.day_close - host.first.day_open, 1440 * kMinute);
    CHECK_EQ_MS(host.last.day_open, opening);
    CHECK_EQ_MS(host.first.open240, opening);                           // 17:00-21:00
    CHECK_EQ_MS(host.first.end240, utc_ms(2025, 6, 2, 1, 0));
    CHECK_EQ_MS(host.last.open240, utc_ms(2025, 6, 2, 17, 0));          // 13:00-17:00
    CHECK_EQ_MS(host.last.end240, utc_ms(2025, 6, 2, 21, 0));
    CHECK_EQ_MS(host.last.end240 - host.last.open240, 240 * kMinute);
}

// The 60 grid. TradingView, measured 2026-12-09: the first 60 bucket is
// 18:00-19:00 on both kinds of feed, and the day's last is 16:00-17:00.
void test_60_grid_is_the_same_either_way() {
    std::printf("the 60 grid is the same whether the hours begin at 17:00 or at 18:00\n");
    const DayRollHost from_1800("1800-1700");
    const DayRollHost from_1700("1700-1700");
    for (const DayRollHost* host : {&from_1800, &from_1700}) {
        CHECK_EQ_MS(host->first.open60, kFirstBar);                     // 18:00-19:00
        CHECK_EQ_MS(host->first.end60, utc_ms(2025, 6, 1, 23, 0));
        CHECK_EQ_MS(host->last.open60, utc_ms(2025, 6, 2, 20, 0));      // 16:00-17:00
        CHECK_EQ_MS(host->last.end60, utc_ms(2025, 6, 2, 21, 0));
    }
}

}  // namespace

int main() {
    std::printf("=== The day starts where the hours begin ===\n\n");
    test_hours_from_1800_start_the_day_at_the_first_trade();
    test_hours_from_1700_start_the_day_before_the_first_trade();
    test_60_grid_is_the_same_either_way();
    std::printf("\n=== Results: %d passed, %d failed ===\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
