// The session specifies the exchange hours for both metadata settings.
// Owned synthetic bars: one trading day, Sunday 2025-06-01 18:00
// EDT (22:00Z) to Monday 2025-06-02 16:45 EDT (20:45Z).
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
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
const std::string kSession = "1800-1700";
const std::string kDayRollKey = "day_starts_before_first_trade";
const int64_t k15m = 15 * 60 * 1000;
const int64_t kMinute = 60 * 1000;

// Sunday 2025-06-01 18:00 EDT, the trading day's first bar, and Monday
// 2025-06-02 16:45 EDT, its last: 92 bars.
const int64_t kFirstBar = utc_ms(2025, 6, 1, 22, 0);
const int64_t kLastBar = kFirstBar + 91 * k15m;

// What the readers answer for one bar, inside the run that declared the fact.
struct Reading {
    bool seen = false;
    int64_t day_open = 0, day_close = 0;
    int64_t open240 = 0, end240 = 0;
    int64_t open60 = 0, end60 = 0;
};

struct DayRollHost : public source::PineStrategyHost {
    Reading first, last;

    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp != kFirstBar && bar.timestamp != kLastBar) return;
        Reading& r = bar.timestamp == kFirstBar ? first : last;
        r.seen = true;
        const auto day = ::pineforge::CalendarPeriod::DAY;
        r.day_open = ::pineforge::session_period_open_ms(bar.timestamp, kZone, kSession, day);
        r.day_close = ::pineforge::session_period_close_ms(bar.timestamp, kZone, kSession, day);
        r.open240 = ::pineforge::session_intraday_bucket_open_ms(bar.timestamp, 4 * 3600, kZone, kSession);
        r.end240 = ::pineforge::session_intraday_bucket_end_ms(bar.timestamp, 4 * 3600, kZone, kSession);
        r.open60 = ::pineforge::session_intraday_bucket_open_ms(bar.timestamp, 3600, kZone, kSession);
        r.end60 = ::pineforge::session_intraday_bucket_end_ms(bar.timestamp, 3600, kZone, kSession);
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

// One run on a host that declares `value` for the chart symbol.
void run_declared(DayRollHost& host, double value) {
    host.set_syminfo_timezone(kZone);
    host.set_syminfo_session(kSession);
    host.set_syminfo_metadata(kDayRollKey, value);
    CHECK(host.run_day());
}

void check_session_grid(const DayRollHost& host) {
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

void test_session_grid_for_both_settings() {
    DayRollHost no;
    DayRollHost yes;
    run_declared(no, 0.0);
    run_declared(yes, 1.0);
    for (const DayRollHost* host : {&no, &yes}) {
        check_session_grid(*host);
        CHECK_EQ_MS(host->first.open60, kFirstBar);                     // 18:00-19:00
        CHECK_EQ_MS(host->first.end60, utc_ms(2025, 6, 1, 23, 0));
        CHECK_EQ_MS(host->last.open60, utc_ms(2025, 6, 2, 20, 0));      // 16:00-17:00
        CHECK_EQ_MS(host->last.end60, utc_ms(2025, 6, 2, 21, 0));
    }
}

void check_exchange_day(const std::string& zone, const std::string& session,
                        int64_t open, int64_t close, int ny_open, int ny_close) {
    const auto calendar = native_calendar::parse_session(session, zone);
    const auto daily = native_calendar::parse_timeframe("D");
    CHECK(calendar && daily);
    if (!calendar || !daily) return;
    const auto interval = native_calendar::interval_containing(*calendar, *daily, open);
    CHECK(interval.has_value());
    if (!interval) return;
    CHECK_EQ_MS(interval->open_ms, open);
    CHECK_EQ_MS(interval->last_traded_close_ms, close);

    struct Clock : source::PineStrategyHost {
        std::vector<int64_t> opens, closes;
        void on_source_bar(const Bar& bar) override {
            opens.push_back(pine_time(bar.timestamp, "D", "", "", "5",
                                      syminfo_.timezone, syminfo_.session));
            closes.push_back(pine_time_close(bar.timestamp, "D", "", "", "5",
                                             syminfo_.timezone, syminfo_.session));
        }
    };
    const Bar bars[] = {{10, 11, 9, 10, 1, open}, {10, 11, 9, 10, 1, close - 5 * kMinute}};
    for (const auto& display : {kZone, std::string("UTC")}) {
        Clock host;
        host.set_syminfo_timezone(zone);
        host.set_syminfo_session(session);
        host.set_chart_timezone(display);
        host.run(bars, 2, "5", "5");
        CHECK(host.last_error().empty());
        if (host.opens.size() != 2 || host.closes.size() != 2) {
            std::fprintf(stderr, "NOT COMPARED %s: expected 2 opens and 2 closes, got %zu and %zu\n",
                         display.c_str(), host.opens.size(), host.closes.size());
            ++tests_failed;
            continue;
        }
        CHECK(host.opens == std::vector<int64_t>(2, open));
        CHECK(host.closes == std::vector<int64_t>(2, close));
        CHECK_EQ_MS(pine_hour(host.opens.front(), kZone) * 100 + pine_minute(host.opens.front(), kZone),
                    ny_open);
        CHECK_EQ_MS(pine_hour(host.closes.back(), kZone) * 100 + pine_minute(host.closes.back(), kZone),
                    ny_close);
    }
}

void chicago_session_in_march() {
    check_exchange_day("America/Chicago", "1700-1600", utc_ms(2031, 3, 6, 23), utc_ms(2031, 3, 7, 22), 1800, 1700);
    check_exchange_day("America/Chicago", "1700-1600", utc_ms(2031, 3, 9, 22), utc_ms(2031, 3, 10, 21), 1800, 1700);
}

void new_york_session_in_march() {
    check_exchange_day(kZone, kSession, utc_ms(2031, 3, 6, 23), utc_ms(2031, 3, 7, 22), 1800, 1700);
    check_exchange_day(kZone, kSession, utc_ms(2031, 3, 9, 22), utc_ms(2031, 3, 10, 21), 1800, 1700);
}

void grain_session_in_march() {
    check_exchange_day("America/Chicago", "1900-0745U0830-1320",
                       utc_ms(2031, 3, 7, 1), utc_ms(2031, 3, 7, 19, 20), 2000, 1420);
    check_exchange_day("America/Chicago", "1900-0745U0830-1320",
                       utc_ms(2031, 3, 10, 0), utc_ms(2031, 3, 10, 18, 20), 2000, 1420);
}

}  // namespace

int main() {
    std::printf("=== Issue #1526: the declared day roll ===\n\n");
    test_session_grid_for_both_settings();
    chicago_session_in_march();
    new_york_session_in_march();
    grain_session_in_march();
    std::printf("\n=== Results: %d passed, %d failed ===\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
