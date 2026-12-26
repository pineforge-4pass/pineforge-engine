#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <iostream>
#include <string>

// Hours that are written by weekday can open a Monday on the Saturday before it: here with a part on Saturday, one on
// Sunday and the last one on Monday itself. So Friday's day lasts to its own close, a week opens on the Saturday
// before its Monday, and so does a month that begins with one. A stamp behind Friday's close stands for the day that
// opens on Saturday.
//
// The weeks and months are asked on a Tuesday, whose hours are within one date. Made-up hours and dates, and no list
// of a run.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

const std::string zone = "Asia/Tashkent";  // five hours ahead of UTC all year
const std::string hours = "0800-2100:3456|1100F2-1700F2,1100F1-1700F1,0800-2100:2";
constexpr Stamp before_september = native_calendar::native_civil_days(2031, 8, 31);  // the 1st is a Monday

constexpr Stamp date(int day) { return before_september + day; }
// A clock on a day of September 2031. Day -1 is 30 August, and day 31 is 1 October.
constexpr Stamp at(int day, int clock) {
    return (date(day) * 1440 + clock / 100 * 60 + clock % 100 - 300) * 60'000;
}

struct Row {
    const char* what;
    Stamp got, want;
};

Stamp opens(Stamp ms, CalendarPeriod of) { return session_period_open_ms(ms, zone, hours, of); }
Stamp next_opens(Stamp ms, CalendarPeriod of) { return session_period_close_ms(ms, zone, hours, of); }
Stamp ends(Stamp ms, CalendarPeriod of) { return session_period_last_traded_close_ms(ms, zone, hours, of); }
Stamp number(Stamp ms) { return internal::session_trading_day_index(ms, zone, hours); }
// The same for whoever keeps it up to a time.
Stamp kept_number(Stamp ms) {
    Stamp until = 0;
    return internal::session_trading_day_index(ms, zone, hours, until);
}
}  // namespace

int main() {
    constexpr auto day = CalendarPeriod::DAY, week = CalendarPeriod::WEEK, month = CalendarPeriod::MONTH;
    constexpr Stamp friday = at(12, 1200), saturday = at(13, 1200), sunday = at(14, 1000), tuesday = at(9, 1200);
    constexpr Stamp second = at(2, 1200);  // a Tuesday, too
    const Row rows[]{
        {"the date of Friday at noon", number(friday), date(12)},
        {"the same date for whoever keeps it", kept_number(friday), date(12)},
        {"the opening of its day", opens(friday, day), at(12, 800)},
        {"the end of its day", ends(friday, day), at(12, 2100)},
        {"the date of Saturday at noon", number(saturday), date(15)},
        {"the opening of its day", opens(saturday, day), at(13, 1100)},
        {"the end of its day", ends(saturday, day), at(15, 2100)},
        {"the date of Sunday between two parts", number(sunday), date(15)},
        {"the opening of its day", opens(sunday, day), at(13, 1100)},
        {"the opening of Tuesday's week", opens(tuesday, week), at(6, 1100)},
        {"the end of Tuesday's week", ends(tuesday, week), at(12, 2100)},
        {"the opening of the week behind it", next_opens(tuesday, week), at(13, 1100)},
        {"the opening of September", opens(second, month), at(-1, 1100)},
        {"the end of September", ends(second, month), at(30, 2100)},
        {"the opening of October", next_opens(second, month), at(31, 800)},
        {"what a stamp behind Friday's close stands for", session_covered_instant_ms(at(12, 2200), zone, hours),
         at(13, 1100)},
    };
    bool ok = true;
    for (const auto& row : rows) {
        if (row.got == row.want) continue;
        ok = false;
        std::cerr << "FAIL " << row.what << ": expected " << row.want << ", got " << row.got << '\n';
    }
    return ok ? 0 : 1;
}
