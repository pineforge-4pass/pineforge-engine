// tests/test_time_tradingday_calendar.cpp
// Unit tests for PineStrategyHost::pine_time_tradingday_calendar(): with the
// symbol's session calendar installed, time_tradingday is 00:00 UTC of the
// exchange-local date on which the calendar's session day holding the bar
// closes, so a night session that opens the evening before exchange holidays
// names the next open day. Without a calendar, or for a bar outside its days,
// it is the free function pine_time_tradingday() of the symbol's session and
// timezone, unchanged.
//
// Evidence: tests/fixtures/time_tradingday_tv/tv_trades.csv, TradingView's
// TAIFEX 15-minute bars (Asia/Taipei, UTC+8; day session 08:45-13:45, night
// session 15:00-05:00). Each entry's Signal is
// "R|<chart bar open>|<1440 open>|<1440 close>|<D open>|<time_tradingday>|<n>",
// times in Asia/Taipei, and every time_tradingday is 08:00 Asia/Taipei, 00:00
// UTC of a date. Every open day's D bar opens with the night session (15:00) of
// the open day before it, across weekends and exchange holidays alike: the
// 2026-09-29 08:45 row's D open is 2026-09-24 15:00. The export has no T row
// (time_tradingday changing between two R rows), so a night's 03:00 bar reads
// the value of that night's 15:00 row.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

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

#ifdef PINEFORGE_HAS_TIME_TRADINGDAY_CALENDAR_V1

namespace {

const char* const kSession = "1500-0500,0845-1345";
const char* const kZone = "Asia/Taipei";

// Unix ms of YYYY-MM-DD HH:MM in UTC.
std::int64_t utc_at(int y, int m, int d, int hh, int mm) {
    struct tm t {};
    t.tm_year = y - 1900;
    t.tm_mon = m - 1;
    t.tm_mday = d;
    t.tm_hour = hh;
    t.tm_min = mm;
    t.tm_isdst = 0;
    // timegm is POSIX (available on macOS and Linux)
    return static_cast<std::int64_t>(timegm(&t)) * 1000;
}

// Unix ms of YYYY-MM-DD HH:MM in Asia/Taipei (UTC+8, no daylight saving).
std::int64_t taipei_at(int y, int m, int d, int hh, int mm) {
    return utc_at(y, m, d, hh, mm) - std::int64_t{8} * 3600 * 1000;
}

// The fixture's session days that close from 2026-09-21 to 2026-10-29, each
// [D open, D close): from the night session (15:00) of the open day before it
// to its own day session's close (13:45). The fixture's open days leave out the
// weekends and 2026-09-25, 2026-09-28, 2026-10-09, 2026-10-23 and 2026-10-26.
std::vector<std::pair<std::int64_t, std::int64_t>> fixture_calendar() {
    struct Date {
        int y;
        int m;
        int d;
    };
    const std::vector<Date> open_days = {
        {2026, 9, 18},  {2026, 9, 21},  {2026, 9, 22},  {2026, 9, 23},  {2026, 9, 24},
        {2026, 9, 29},  {2026, 9, 30},  {2026, 10, 1},  {2026, 10, 2},  {2026, 10, 5},
        {2026, 10, 6},  {2026, 10, 7},  {2026, 10, 8},  {2026, 10, 12}, {2026, 10, 13},
        {2026, 10, 14}, {2026, 10, 15}, {2026, 10, 16}, {2026, 10, 19}, {2026, 10, 20},
        {2026, 10, 21}, {2026, 10, 22}, {2026, 10, 27}, {2026, 10, 28}, {2026, 10, 29}};
    std::vector<std::pair<std::int64_t, std::int64_t>> days;
    for (std::size_t i = 1; i < open_days.size(); ++i) {
        const Date& before = open_days[i - 1];
        const Date& day = open_days[i];
        days.emplace_back(taipei_at(before.y, before.m, before.d, 15, 0), taipei_at(day.y, day.m, day.d, 13, 45));
    }
    return days;
}

// A source host carrying the symbol's session and timezone, set as the
// registered source-host tests set them. The member reads no run state, so no
// run is made.
class TradingDayHost final : public pineforge::source::PineStrategyHost {
public:
    explicit TradingDayHost(const char* session = kSession, const char* zone = kZone) {
        set_syminfo_timezone(zone);
        set_syminfo_session(session);
    }
    void on_source_bar(const pineforge::Bar&) override {}
};

// A night session that opens the evening before exchange holidays belongs to
// the next open day's session day: its 15:00 bar and its 03:00 bar name that day.
void test_holiday_eve_names_next_open_day() {
    std::printf("test_holiday_eve_names_next_open_day\n");
    TradingDayHost host;
    CHECK(host.set_symbol_calendar(fixture_calendar()));
    // Row R|2026-09-24 15:00|...|2026-09-24 15:00|2026-09-29 08:00|20: Thursday night, closed Friday and Monday.
    CHECK(host.pine_time_tradingday_calendar(taipei_at(2026, 9, 24, 15, 0)) == utc_at(2026, 9, 29, 0, 0));
    // Friday 2026-09-25 03:00, the same night past midnight.
    CHECK(host.pine_time_tradingday_calendar(taipei_at(2026, 9, 25, 3, 0)) == utc_at(2026, 9, 29, 0, 0));
    // Row R|2026-10-08 15:00|...|2026-10-08 15:00|2026-10-12 08:00|20: Thursday night, closed Friday.
    CHECK(host.pine_time_tradingday_calendar(taipei_at(2026, 10, 8, 15, 0)) == utc_at(2026, 10, 12, 0, 0));
    // Friday 2026-10-09 03:00, the same night past midnight.
    CHECK(host.pine_time_tradingday_calendar(taipei_at(2026, 10, 9, 3, 0)) == utc_at(2026, 10, 12, 0, 0));
    // Row R|2026-10-22 15:00|...|2026-10-22 15:00|2026-10-27 08:00|20: Thursday night, closed Friday and Monday.
    CHECK(host.pine_time_tradingday_calendar(taipei_at(2026, 10, 22, 15, 0)) == utc_at(2026, 10, 27, 0, 0));
    // Friday 2026-10-23 03:00, the same night past midnight.
    CHECK(host.pine_time_tradingday_calendar(taipei_at(2026, 10, 23, 3, 0)) == utc_at(2026, 10, 27, 0, 0));
}

// Session days with no exchange holiday in them: the calendar day's date is the
// trading day the session string alone gives.
void test_ordinary_days_name_their_date() {
    std::printf("test_ordinary_days_name_their_date\n");
    TradingDayHost host;
    CHECK(host.set_symbol_calendar(fixture_calendar()));
    // Row R|2026-09-21 08:45|...|2026-09-18 15:00|2026-09-21 08:00|56: Monday's day session.
    CHECK(host.pine_time_tradingday_calendar(taipei_at(2026, 9, 21, 8, 45)) == utc_at(2026, 9, 21, 0, 0));
    // Row R|2026-09-21 15:00|...|2026-09-21 15:00|2026-09-22 08:00|20: Monday's night session is Tuesday's.
    CHECK(host.pine_time_tradingday_calendar(taipei_at(2026, 9, 21, 15, 0)) == utc_at(2026, 9, 22, 0, 0));
    // Row R|2026-10-02 15:00|...|2026-10-02 15:00|2026-10-05 08:00|20: Friday's night session is Monday's.
    CHECK(host.pine_time_tradingday_calendar(taipei_at(2026, 10, 2, 15, 0)) == utc_at(2026, 10, 5, 0, 0));
}

// No calendar, or a bar outside the calendar's days: exactly the free
// function's value for the symbol's session and timezone.
void test_outside_calendar_is_free_function() {
    std::printf("test_outside_calendar_is_free_function\n");
    TradingDayHost plain;
    for (const std::int64_t bar : {taipei_at(2026, 9, 24, 15, 0), taipei_at(2026, 9, 25, 3, 0),
                                   taipei_at(2026, 9, 21, 8, 45), taipei_at(2026, 10, 2, 15, 0)}) {
        CHECK(plain.pine_time_tradingday_calendar(bar) == pineforge::pine_time_tradingday(bar, kSession, kZone));
    }
    TradingDayHost calendar_host;
    CHECK(calendar_host.set_symbol_calendar(fixture_calendar()));
    // Before the first day opens (2026-09-18 15:00), after the last day closes
    // (2026-10-29 13:45), and between a day session's close and the next night
    // session's open.
    for (const std::int64_t bar : {taipei_at(2026, 9, 18, 8, 45), taipei_at(2026, 10, 29, 15, 0),
                                   taipei_at(2026, 9, 22, 14, 0)}) {
        CHECK(calendar_host.pine_time_tradingday_calendar(bar)
              == pineforge::pine_time_tradingday(bar, kSession, kZone));
    }
}

// A day off on which the exchange trades at hours of its own names itself, as
// on TradingView: a Saturday, a Friday that has only its evening, a Sunday
// afternoon. The dates and hours are made up.
void test_a_day_off_with_its_own_hours_names_itself() {
    std::printf("test_a_day_off_with_its_own_hours_names_itself\n");
    TradingDayHost host("0915-1530:23456", "Asia/Kolkata");
    CHECK(host.add_session_correction(20010113, "0915-1530"));
    CHECK(host.add_session_correction(20010119, "1800-1900"));
    CHECK(host.add_session_correction(20010121, "1420-1515"));
    // Asia/Kolkata is UTC+5:30 all year.
    const auto kolkata = [](int d, int hh, int mm) {
        return utc_at(2001, 1, d, hh, mm) - std::int64_t{330} * 60 * 1000;
    };
    for (const auto& [day, hour, minute] : {std::array{13, 9, 15}, std::array{13, 15, 15},
                                            std::array{19, 18, 0}, std::array{19, 18, 45},
                                            std::array{21, 14, 20}, std::array{21, 15, 0}}) {
        CHECK(host.pine_time_tradingday_calendar(kolkata(day, hour, minute)) == utc_at(2001, 1, day, 0, 0));
    }
    // The days around them keep their dates.
    CHECK(host.pine_time_tradingday_calendar(kolkata(12, 9, 15)) == utc_at(2001, 1, 12, 0, 0));
    CHECK(host.pine_time_tradingday_calendar(kolkata(22, 9, 15)) == utc_at(2001, 1, 22, 0, 0));
}

}  // namespace

#endif  // PINEFORGE_HAS_TIME_TRADINGDAY_CALENDAR_V1

int main() {
#ifdef PINEFORGE_HAS_TIME_TRADINGDAY_CALENDAR_V1
    test_holiday_eve_names_next_open_day();
    test_ordinary_days_name_their_date();
    test_outside_calendar_is_free_function();
    test_a_day_off_with_its_own_hours_names_itself();
#else
    // The host header does not declare the member yet.
    std::printf("FAIL time_tradingday calendar member absent\n");
    ++tests_failed;
#endif

    std::printf("time_tradingday_calendar: %d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
