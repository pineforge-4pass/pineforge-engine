// tests/test_time_tradingday.cpp
// Unit tests for pine_time_tradingday(): 00:00 UTC of the date of the bar's
// trading day, the session day the session's windows and day list give it.
//
// Covers:
//   1. UTC + 24/7 session (empty string) — falls back to UTC midnight
//   2. UTC + "0000-2400" (explicit 24/7) — same fallback
//   3. America/New_York + "0930-1600" (NYSE RTH)
//      a. Bar at 14:00 ET (inside session day)
//      b. Bar at 08:00 ET (before the session — its own date)
//   4. America/Havana + "0900-1700" (DST spring-forward edge case)
//   5. Pacific/Lord_Howe + "1000-1600" (half-hour DST edge case)
//   6. Empty session string — falls back to UTC midnight (with warning)
//   7. Asia/Taipei + "1500-0500,0845-1345" (a night session is the next
//      day's, and Friday's night session is Monday's)
//   8. America/New_York, open all day (the day begins at midnight there)

#include <cstdio>
#include <string>

#include <pineforge/session_time.hpp>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                         \
    do {                                                                    \
        if (!(expr)) {                                                      \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr); \
            ++tests_failed;                                                 \
        } else {                                                            \
            ++tests_passed;                                                 \
        }                                                                   \
    } while (0)

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// Build a Unix-ms for YYYY-MM-DD HH:MM:SS in UTC.
static int64_t utc_ms(int y, int m, int d, int hh, int mm, int ss) {
    struct tm t {};
    t.tm_year = y - 1900;
    t.tm_mon  = m - 1;
    t.tm_mday = d;
    t.tm_hour = hh;
    t.tm_min  = mm;
    t.tm_sec  = ss;
    t.tm_isdst = 0;
    // timegm is POSIX (available on macOS and Linux)
    time_t epoch = timegm(&t);
    return static_cast<int64_t>(epoch) * 1000LL;
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

static void test_utc_allday_empty_session() {
    std::printf("test_utc_allday_empty_session\n");
    // 2024-03-15 14:35 UTC
    int64_t bar = utc_ms(2024, 3, 15, 14, 35, 0);
    int64_t td  = pine_time_tradingday(bar, "", "UTC");
    // Expected: UTC midnight of 2024-03-15
    int64_t expected = utc_ms(2024, 3, 15, 0, 0, 0);
    CHECK(td == expected);
}

static void test_utc_allday_explicit_session() {
    std::printf("test_utc_allday_explicit_session\n");
    // "0000-2400" is treated as 24/7 — fall back to UTC midnight
    int64_t bar = utc_ms(2024, 6, 10, 22, 0, 0);
    int64_t td  = pine_time_tradingday(bar, "0000-2400", "UTC");
    int64_t expected = utc_ms(2024, 6, 10, 0, 0, 0);
    CHECK(td == expected);
}

static void test_nyse_rth_bar_inside_session() {
    std::printf("test_nyse_rth_bar_inside_session (bar after open)\n");
    // 2024-03-15 is a Friday (no DST transition), EDT = UTC-4
    // Bar at 14:00 ET = 18:00 UTC.
    int64_t bar = utc_ms(2024, 3, 15, 18, 0, 0);
    int64_t td  = pine_time_tradingday(bar, "0930-1600", "America/New_York");
    // Expected: 00:00 UTC of the trading day's date, 2024-03-15 (not the 09:30 ET open)
    int64_t expected = utc_ms(2024, 3, 15, 0, 0, 0);
    CHECK(td == expected);
}

static void test_nyse_rth_bar_before_session_own_date() {
    std::printf("test_nyse_rth_bar_before_session_own_date (bar before the session keeps its date)\n");
    // 2024-03-15 Friday, bar at 08:00 ET = 12:00 UTC (before 09:30 open). No window
    // holds it, so it keeps its own local date, as the pre-market predicate reads it.
    int64_t bar = utc_ms(2024, 3, 15, 12, 0, 0);
    int64_t td  = pine_time_tradingday(bar, "0930-1600", "America/New_York");
    // Expected: 2024-03-15 00:00 UTC (Friday), not Thursday's trading day
    int64_t expected = utc_ms(2024, 3, 15, 0, 0, 0);
    CHECK(td == expected);
}

static void test_nyse_rth_dst_transition_bar() {
    std::printf("test_nyse_rth_dst_transition (spring forward: 2024-03-10 EDT)\n");
    // 2024-03-10: US clocks spring forward at 02:00 EST → 03:00 EDT.
    // After transition, ET = UTC-4.
    // Bar at 15:00 EDT (19:00 UTC) — inside session.
    int64_t bar = utc_ms(2024, 3, 10, 19, 0, 0);
    int64_t td  = pine_time_tradingday(bar, "0930-1600", "America/New_York");
    // Expected: 00:00 UTC of the switch date, 2024-03-10 (not the 09:30 EDT open)
    int64_t expected = utc_ms(2024, 3, 10, 0, 0, 0);
    CHECK(td == expected);
    // A window that opens at 00:30, still on EST, holds the 15:00 EDT bar on
    // the same date.
    CHECK(session_trading_day_open_ms(bar, "0030-1600", "America/New_York") == expected);
    // Monday 00:30 EDT (04:30 UTC) is before the session and keeps its own
    // date, Monday, read at the EDT offset. At the EST offset it would read
    // Sunday 23:30 and name Sunday.
    CHECK(session_trading_day_open_ms(utc_ms(2024, 3, 11, 4, 30, 0),
                                      "0930-1600", "America/New_York") == utc_ms(2024, 3, 11, 0, 0, 0));
}

static void test_havana_dst_spring_forward() {
    std::printf("test_havana_dst_spring_forward (America/Havana 2024-03-10)\n");
    // Cuba: clocks spring forward at 00:00 → 01:00 on 2024-03-10.
    // Midnight 2024-03-10 is non-existent in America/Havana.
    // Bar at 10:00 local = well after session open. Engine should not crash.
    // Cuba is typically UTC-5 (EST) / UTC-4 (EDT after spring-forward).
    // After spring-forward on 2024-03-10, Cuba is at UTC-4 (CDT).
    // Bar at 14:30 UTC = 10:30 CDT on 2024-03-10.
    int64_t bar = utc_ms(2024, 3, 10, 14, 30, 0);
    int64_t td  = pine_time_tradingday(bar, "0900-1700", "America/Havana");
    // The trading day is the date whose local midnight does not exist: the
    // value is its 00:00 UTC, with no local midnight to resolve.
    CHECK(td == utc_ms(2024, 3, 10, 0, 0, 0));
}

static void test_lord_howe_dst() {
    std::printf("test_lord_howe_dst (Australia/Lord_Howe half-hour DST offset)\n");
    // Lord Howe Island (Australia/Lord_Howe) uses a 30-minute DST offset.
    // During standard time (winter): UTC+10:30; during DST (summer): UTC+11.
    // DST ends in April (fall back).
    // 2024-06-15 (winter, UTC+10:30): bar at 00:00 UTC = 10:30 local.
    int64_t bar = utc_ms(2024, 6, 15, 0, 0, 0);  // 10:30 local LHI
    int64_t td  = pine_time_tradingday(bar, "1000-1600", "Australia/Lord_Howe");
    // Bar local time = 10:30 → inside the 10:00-16:00 session of 2024-06-15.
    int64_t expected = utc_ms(2024, 6, 15, 0, 0, 0);
    CHECK(td == expected);
    // 2024-06-14 13:45 UTC = 00:15 local on 2024-06-15 at UTC+10:30, before the
    // session: its own date. A whole-hour UTC+10 would read 23:45 on 2024-06-14.
    CHECK(pine_time_tradingday(utc_ms(2024, 6, 14, 13, 45, 0), "1000-1600", "Australia/Lord_Howe")
          == expected);
}

static void test_empty_session_fallback() {
    std::printf("test_empty_session_fallback\n");
    // Empty session → warning + UTC midnight
    int64_t bar = utc_ms(2024, 9, 5, 16, 0, 0);
    int64_t td  = pine_time_tradingday(bar, "", "America/New_York");
    int64_t expected = utc_ms(2024, 9, 5, 0, 0, 0);
    CHECK(td == expected);
}

// TradingView's time_tradingday on TAIFEX 15-minute bars (Asia/Taipei, UTC+8;
// day session 08:45-13:45, night session 15:00-05:00), from
// tests/fixtures/time_tradingday_tv/tv_trades.csv: each entry's Signal is
// "R|<chart bar open>|<1440 open>|<1440 close>|<D open>|<time_tradingday>|<n>",
// times in Asia/Taipei, and every time_tradingday is 08:00 Asia/Taipei, 00:00
// UTC of a date. The night session belongs to the day it ends on, and a session
// of two windows trades Monday to Friday, so Friday's night session is Monday's.
// The export has no T row (time_tradingday changing between two R rows), so a
// night's 03:00 bar reads the value of that night's 15:00 row.
static void test_taifex_night_session_trading_day() {
    std::printf("test_taifex_night_session_trading_day\n");
    for (const char* session : {"1500-0500,0845-1345", "1500-0500,0845-1345:23456"}) {
        // Row R|2026-09-21 08:45|...|2026-09-21 08:00: Monday's day session.
        CHECK(pine_time_tradingday(utc_ms(2026, 9, 21, 0, 45, 0), session, "Asia/Taipei")
              == utc_ms(2026, 9, 21, 0, 0, 0));
        // Row R|2026-09-21 15:00|...|2026-09-22 08:00: Monday's night session is Tuesday's.
        CHECK(pine_time_tradingday(utc_ms(2026, 9, 21, 7, 0, 0), session, "Asia/Taipei")
              == utc_ms(2026, 9, 22, 0, 0, 0));
        // Tuesday 2026-09-22 03:00, the same night past midnight.
        CHECK(pine_time_tradingday(utc_ms(2026, 9, 21, 19, 0, 0), session, "Asia/Taipei")
              == utc_ms(2026, 9, 22, 0, 0, 0));
        // Row R|2026-10-02 15:00|...|2026-10-05 08:00: Friday's night session is Monday's.
        CHECK(pine_time_tradingday(utc_ms(2026, 10, 2, 7, 0, 0), session, "Asia/Taipei")
              == utc_ms(2026, 10, 5, 0, 0, 0));
        // Saturday 2026-10-03 03:00, the same night past midnight.
        CHECK(pine_time_tradingday(utc_ms(2026, 10, 2, 19, 0, 0), session, "Asia/Taipei")
              == utc_ms(2026, 10, 5, 0, 0, 0));
    }
}

static void test_allday_session_of_another_zone() {
    std::printf("test_allday_session_of_another_zone\n");
    // Monday, 2024-06-10, in New York lasts from 04:00 UTC to 04:00 UTC of the 11th. Its last four
    // hours have the date of the 11th in UTC and still belong to the trading day of the 10th.
    const int64_t monday = utc_ms(2024, 6, 10, 0, 0, 0);
    for (const char* hours : {"24x7", "0000-2400"}) {
        CHECK(pine_time_tradingday(utc_ms(2024, 6, 10, 4, 0, 0), hours, "America/New_York") == monday);
        CHECK(pine_time_tradingday(utc_ms(2024, 6, 11, 2, 0, 0), hours, "America/New_York") == monday);
    }
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

int main() {
    test_utc_allday_empty_session();
    test_utc_allday_explicit_session();
    test_nyse_rth_bar_inside_session();
    test_nyse_rth_bar_before_session_own_date();
    test_nyse_rth_dst_transition_bar();
    test_havana_dst_spring_forward();
    test_lord_howe_dst();
    test_empty_session_fallback();
    test_taifex_night_session_trading_day();
    test_allday_session_of_another_zone();

    std::printf("time_tradingday: %d passed, %d failed\n",
                tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
