// Issue #1526: whether a symbol's day starts at a roll before its first trade
// is a fact of its data feed, declared by the host, not a property of the
// session string.
//
// One 1800-1700 New York session string, the same traded hours (15-minute
// bars 18:00 .. 16:45), two kinds of feed:
//   - a feed that starts the day at the 17:00 roll, an hour before the first
//     trade: the D bar and the 240 grid open at 17:00, the D bar is 1440
//     minutes and the day's last 240 bucket is 13:00-17:00 (240 minutes);
//   - a feed that starts the day at the first trade: the D bar and the 240
//     grid open at 18:00, the D bar is 1380 minutes and the day's last 240
//     bucket is 14:00-17:00 (180 minutes).
// The 60 grid is the same on both (first bucket 18:00-19:00).
//
// The host declares the fact with set_syminfo_metadata under
// "day_starts_before_first_trade": 1 yes, 0 no. Without that fact the day
// starts at the first trade. Owned synthetic bars: Sunday 2025-06-01 18:00
// EDT (22:00Z) to Monday 2025-06-02 16:45 EDT (20:45Z).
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
        const auto& zone = syminfo_.timezone;
        const auto& session = syminfo_.session;
        r.day_open = ::pineforge::session_period_open_ms(bar.timestamp, zone, session, day);
        r.day_close = ::pineforge::session_period_close_ms(bar.timestamp, zone, session, day);
        r.open240 = ::pineforge::session_intraday_bucket_open_ms(bar.timestamp, 4 * 3600, zone, session);
        r.end240 = ::pineforge::session_intraday_bucket_end_ms(bar.timestamp, 4 * 3600, zone, session);
        r.open60 = ::pineforge::session_intraday_bucket_open_ms(bar.timestamp, 3600, zone, session);
        r.end60 = ::pineforge::session_intraday_bucket_end_ms(bar.timestamp, 3600, zone, session);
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

// Declared no. TradingView, measured 2026-12-09: on a feed whose day starts at
// the first trade, the D bar opens at 18:00 and lasts 1380 minutes, the 240
// bucket of the first bar is 18:00-22:00 and the day's last 240 bucket is
// 14:00-17:00, 180 minutes.
void test_declared_no_starts_the_day_at_the_first_trade() {
    std::printf("declared no: the D bar and the 240 grid open at the first trade\n");
    DayRollHost host;
    run_declared(host, 0.0);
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

// Declared yes. TradingView, measured 2026-12-09: on a feed whose day starts
// at the roll before the first trade, the D bar opens at 17:00 and lasts 1440
// minutes, the 240 bucket of the first bar is 17:00-21:00 and the day's last
// 240 bucket is 13:00-17:00, 240 minutes.
void test_declared_yes_keeps_the_roll_before_the_first_trade() {
    std::printf("declared yes: the D bar and the 240 grid open an hour before the first trade\n");
    DayRollHost host;
    run_declared(host, 1.0);
    const int64_t roll = utc_ms(2025, 6, 1, 21, 0);                     // 17:00 EDT
    CHECK_EQ_MS(host.first.day_open, roll);
    CHECK_EQ_MS(host.first.day_close, utc_ms(2025, 6, 2, 21, 0));
    CHECK_EQ_MS(host.first.day_close - host.first.day_open, 1440 * kMinute);
    CHECK_EQ_MS(host.last.day_open, roll);
    CHECK_EQ_MS(host.first.open240, roll);                              // 17:00-21:00
    CHECK_EQ_MS(host.first.end240, utc_ms(2025, 6, 2, 1, 0));
    CHECK_EQ_MS(host.last.open240, utc_ms(2025, 6, 2, 17, 0));          // 13:00-17:00
    CHECK_EQ_MS(host.last.end240, utc_ms(2025, 6, 2, 21, 0));
    CHECK_EQ_MS(host.last.end240 - host.last.open240, 240 * kMinute);
}

// The 60 grid. TradingView, measured 2026-12-09: the first 60 bucket is
// 18:00-19:00 on both kinds of feed, and the day's last is 16:00-17:00.
void test_60_grid_is_the_same_either_way() {
    std::printf("the 60 grid is the same whether the day starts at the roll or at the first trade\n");
    DayRollHost no;
    DayRollHost yes;
    run_declared(no, 0.0);
    run_declared(yes, 1.0);
    for (const DayRollHost* host : {&no, &yes}) {
        CHECK_EQ_MS(host->first.open60, kFirstBar);                     // 18:00-19:00
        CHECK_EQ_MS(host->first.end60, utc_ms(2025, 6, 1, 23, 0));
        CHECK_EQ_MS(host->last.open60, utc_ms(2025, 6, 2, 20, 0));      // 16:00-17:00
        CHECK_EQ_MS(host->last.end60, utc_ms(2025, 6, 2, 21, 0));
    }
}

// A fresh handle with no metadata entry: the same first-trade day as the
// measured non-rolling feeds. The hourly cell still starts at the first bar.
void test_no_fact_starts_at_the_first_trade() {
    DayRollHost host;
    host.set_syminfo_timezone(kZone);
    host.set_syminfo_session(kSession);
    CHECK(host.run_day());
    CHECK_EQ_MS(host.first.day_open, kFirstBar);
    CHECK_EQ_MS(host.first.day_close - host.first.day_open, 23 * 60 * kMinute);
    CHECK_EQ_MS(host.first.open240, kFirstBar);
    CHECK_EQ_MS(host.first.open60, kFirstBar);
    CHECK_EQ_MS(host.first.end60, kFirstBar + 60 * kMinute);
}

// The same instants on a different clock: first trade at 17:00 Chicago,
// previous close at 16:00. This is a synthetic application of the roll rule.
void test_declared_roll_uses_the_previous_close() {
    DayRollHost host;
    host.set_syminfo_timezone("America/Chicago");
    host.set_syminfo_session("1700-1600");
    host.set_syminfo_metadata(kDayRollKey, 1.0);
    CHECK(host.run_day());
    const auto roll = utc_ms(2025, 6, 1, 21);
    CHECK_EQ_MS(host.first.day_open, roll);
    CHECK_EQ_MS(host.last.day_close - host.first.day_open, 24 * 60 * kMinute);
    CHECK_EQ_MS(host.first.open240, roll);
}

}  // namespace

int main() {
    std::printf("=== Issue #1526: the declared day roll ===\n\n");
    test_declared_no_starts_the_day_at_the_first_trade();
    test_declared_yes_keeps_the_roll_before_the_first_trade();
    test_60_grid_is_the_same_either_way();
    test_no_fact_starts_at_the_first_trade();
    test_declared_roll_uses_the_previous_close();
    std::printf("\n=== Results: %d passed, %d failed ===\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
