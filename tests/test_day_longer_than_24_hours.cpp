#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <iostream>

// A trading day can last longer than 24 hours. With the first hours below,
// Monday opens on Sunday at 17:00 and closes on Monday at 19:00, when Tuesday
// opens. They are TradingView's own hours of one market. Its minute bars of
// Monday 2 March 2026 run to 23:05 UTC and those of 9 March, behind a change of
// the clock, to 22:05 UTC. The other hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr char zone[] = "America/New_York";
constexpr char recorded[] = "1900-1900:3456|1700F-1900:2";
constexpr Stamp minute = 60'000, four_hours = 240 * minute;

constexpr Stamp date(int month, int day) { return native_calendar::native_civil_days(2026, month, day); }

// A time in UTC.
constexpr Stamp at(int month, int day, int hhmm) {
    return (date(month, day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Row {
    const char* name;
    const char* hours;
    Stamp instant, date;        // an instant that trades, and its trading date
    Stamp opens, closes, last;  // the session, and the opening of its last bar of four hours
};

bool check(const Row& row) {
    bool ok = true;
    const auto same = [&](const char* what, Stamp got, Stamp want) {
        if (got == want) return;
        std::cerr << "FAIL " << row.name << ", " << what << ": expected " << want << ", got " << got << '\n';
        ok = false;
    };
    const auto calendar = native_calendar::parse_session(row.hours, zone);
    const auto day = native_calendar::parse_timeframe("1D"), bars = native_calendar::parse_timeframe("240");
    if (!calendar || !day || !bars) {
        std::cerr << "NOT COMPARED " << row.name << ": the hours or a timeframe were refused\n";
        return false;
    }
    const auto session = native_calendar::interval_containing(*calendar, *day, row.instant);
    const auto first = native_calendar::interval_containing(*calendar, *bars, row.opens);
    const auto last = native_calendar::interval_containing(*calendar, *bars, row.closes - minute);
    if (!session || !first || !last) {
        std::cerr << "NOT COMPARED " << row.name << ": the calendar found no period\n";
        return false;
    }
    same("trades", native_calendar::in_session(*calendar, row.instant), 1);
    same("trading date", native_calendar::session_day_ordinal(*calendar, row.instant).value_or(-1), row.date);
    same("opening", session->open_ms, row.opens);
    same("close", session->last_traded_close_ms, row.closes);
    same("end of the first four hours", first->last_traded_close_ms, row.opens + four_hours);
    same("opening of the last four hours", last->open_ms, row.last);
    same("end of the last four hours", last->last_traded_close_ms, row.closes);

    // The same questions, as a script asks them.
    same("trades, script", session_trades_at(row.hours, zone, row.instant), 1);
    same("opening, script", session_period_open_ms(row.instant, zone, row.hours, CalendarPeriod::DAY), row.opens);
    same("close, script",
         session_period_last_traded_close_ms(row.instant, zone, row.hours, CalendarPeriod::DAY), row.closes);
    const auto before = row.closes - minute, width = four_hours / 1000;
    same("end of the first four hours, script",
         session_intraday_bucket_end_ms(row.opens, width, zone, row.hours), row.opens + four_hours);
    same("opening of the last four hours, script",
         session_intraday_bucket_open_ms(before, width, zone, row.hours), row.last);
    same("end of the last four hours, script",
         session_intraday_bucket_end_ms(before, width, zone, row.hours), row.closes);
    return ok;
}

// A request for the day, made from bars of one hour: they are one bar.
bool one_daily_bar() {
    TimeframeAggregator request("D", "60", zone, recorded);
    Stamp opened = 0, ended = 0;
    double hours = 0;
    for (auto time = at(3, 1, 2200); !ended && time < at(3, 3, 300); time += 60 * minute) {
        const auto result = request.feed({100, 100, 100, 100, 1, time}, time + 60 * minute);
        if (!result.is_complete) continue;
        opened = result.bar.timestamp;
        ended = time;
        hours = result.bar.volume;
    }
    if (opened == at(3, 1, 2200) && ended == at(3, 2, 2300) && hours == 26) return true;
    std::cerr << "FAIL Monday as a daily bar: expected 26 hours from " << at(3, 1, 2200) << ", the last at "
              << at(3, 2, 2300) << "; got " << hours << " from " << opened << ", the last at " << ended << '\n';
    return false;
}
}  // namespace

int main() {
    const Row rows[] = {
        {"Monday's first hours", recorded,
         at(3, 1, 2300), date(3, 2), at(3, 1, 2200), at(3, 3, 0), at(3, 2, 2200)},
        {"Monday at noon", recorded,
         at(3, 2, 1200), date(3, 2), at(3, 1, 2200), at(3, 3, 0), at(3, 2, 2200)},
        {"Monday's last hour", recorded,
         at(3, 2, 2305), date(3, 2), at(3, 1, 2200), at(3, 3, 0), at(3, 2, 2200)},
        {"Tuesday", recorded,
         at(3, 3, 0), date(3, 3), at(3, 3, 0), at(3, 4, 0), at(3, 3, 2000)},
        {"the Monday behind a change of the clock", recorded,
         at(3, 9, 2205), date(3, 9), at(3, 8, 2100), at(3, 9, 2300), at(3, 9, 2100)},
        {"a Monday of 23 hours", "1700-1600:23456",
         at(3, 2, 1200), date(3, 2), at(3, 1, 2200), at(3, 2, 2100), at(3, 2, 1800)},
        {"a Monday that opens on Saturday", "1700-1600:3456|1700F2-1600:2",
         at(3, 1, 1200), date(3, 2), at(2, 28, 2200), at(3, 2, 2100), at(3, 2, 1800)},
    };
    bool ok = one_daily_bar();
    for (const auto& row : rows) ok = check(row) && ok;
    return ok ? 0 : 1;
}
