#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/engine_internal.hpp"
#include "../src/native_calendar_memo.hpp"
#include "../src/timezone.hpp"
#include "calendar_answers_known.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A trading day has one date, one opening, one end and its pieces of trading. Whatever a script reads of it, and
// whichever place inside the engine is asked, has to give this day: time() and time_close(), timeframe.change(), the
// flags of the session, ta.vwap, requests with and without lookahead, and the bars of a chart that the run joins from
// shorter ones. A week, a month and several days are made of such days.
//
// So that nobody has to work out what is right, each market here is made from a list of its days. The rows and the
// exchange's own bars come from that list. The text of the hours, and what the run is told of single dates, are written
// beside it by hand. What a day off and a short day mean is in docs/pages/timeframes.md ("Holidays and dates with hours
// of their own"), and what a request shows is in docs/pages/mtf.md: without lookahead "the last period that has ended
// by the chart bar's end", with it the period that holds the chart bar's start, with its final value.
//
// Two texts can say the same hours. Then no list of days is needed to know what is right: each answer has to be the
// same, bar for bar. So it is with a live run where nobody has said what is right: it has to give what its own finished
// run gives. And a day that is over never changes: what was said of it once, live or finished, is said of it later on.
//
// calendar_answers_known.hpp lists what is still wrong. It may only get shorter: what isn't in it is red here, and so
// is a row of it that has become right.
//
// The hours, the dates and the prices are made up. A market has the clock of a zone that suits its hours. The ones
// with a night of their own have Asia/Kuala_Lumpur, which is eight hours ahead of UTC all year.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day_ms = 1440 * minute;
constexpr Stamp nothing = std::numeric_limits<Stamp>::min();  // na

// A date is a day of January 2029, whose first one is a Monday, and it counts on behind the month's end: 32 is the
// first of February, 0 the last of December. A clock reads such as 1830, and past 2400 it is one of the next day.
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);
constexpr int weekday(int date) { return ((date - 1) % 7 + 7) % 7; }  // 0 is a Monday
constexpr int first_date = -5, last_date = 75;                        // of the rows: 26 December and 16 March
constexpr int year_before = -396;                                     // 1 December 2027
constexpr int nowhere = std::numeric_limits<int>::min();              // no date

struct Zone {
    const char* name;
    int ahead;  // of UTC, in minutes, in winter
    enum Summer { none, american, european } summer;  // by whose Sundays its clocks go ahead by an hour
};
constexpr Zone new_york{"America/New_York", -300, Zone::american}, berlin{"Europe/Berlin", 60, Zone::european},
    utc{"UTC", 0, Zone::none}, kolkata{"Asia/Kolkata", 330, Zone::none}, dubai{"Asia/Dubai", 240, Zone::none},
    kuala_lumpur{"Asia/Kuala_Lumpur", 480, Zone::none}, tokyo{"Asia/Tokyo", 540, Zone::none};

// `minutes` since the midnight that began 31 December.
constexpr bool is_summer(const Zone& zone, Stamp minutes) {
    constexpr auto at_two = [](int year, int month, int day) {
        return (native_calendar::native_civil_days(year, month, day) - before_january) * 1440 + 120;
    };
    if (zone.summer == Zone::none) return false;
    const bool american = zone.summer == Zone::american;
    const Stamp begins = at_two(2028, 3, american ? 12 : 26), begins_again = at_two(2029, 3, american ? 11 : 25);
    const Stamp ends = american ? at_two(2028, 11, 5) : at_two(2028, 10, 29);
    return (begins <= minutes && minutes < ends) || begins_again <= minutes;
}

constexpr Stamp at(const Zone& zone, int date, int clock) {
    const Stamp minutes = Stamp{date} * 1440 + clock / 100 * 60 + clock % 100;
    return (before_january * 1440 + minutes - zone.ahead - (is_summer(zone, minutes) ? 60 : 0)) * minute;
}

std::string two(Stamp number) { return std::to_string(100 + number).substr(1); }

std::string name_of(Stamp date) {
    constexpr const char* weekdays[]{"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    const auto civil = native_calendar::native_civil_date(before_january + date);
    return std::string(weekdays[weekday(static_cast<int>(date))]) + ' ' + std::to_string(civil.year) + '-'
        + two(civil.month) + '-' + two(civil.day);
}

std::string when(const Zone& zone, Stamp time) {
    Stamp minutes = time / minute - before_january * 1440 + zone.ahead;
    if (is_summer(zone, minutes)) minutes += 60;
    constexpr Stamp weeks_before = 100 * 7 * 1440;  // no time here lies further back
    const Stamp shifted = minutes + weeks_before;
    if (shifted < 0) return std::to_string(time);
    return name_of(shifted / 1440 - 700) + ' ' + two(shifted / 60 % 24) + ':' + two(shifted % 60);
}

std::int32_t yyyymmdd(int date) {
    const auto civil = native_calendar::native_civil_date(before_january + date);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

// A part of a day's trading: it begins so many days from the trading date, -1 on the one before.
struct Part {
    int day, from, to;
};
using Parts = std::vector<Part>;

// A date that isn't as usual: how it trades, and what the run is told of it.
constexpr char off[] = "a day off";
struct Special {
    enum How {
        as_a_day,
        without_a_row,   // round the clock a date without one counts for several days all the same
        in_the_evening,  // behind its hours alone: several days leave it out
    };
    int date;
    Parts parts = {};            // without any it is no trading date
    const char* told = nullptr;  // `off`, or hours of its own
    How how = as_a_day;
    std::set<std::size_t> idle = {};  // the places of those parts in which nobody trades
};

// What happens, and what the run is told. Wednesday, 24 January, is off, or it ends early. Monday, 29 January, opens
// late, behind a Friday off. Friday, 9 February, is off, and some hours of it trade for Monday, the 12th. Saturday,
// 17 February, trades. From Thursday, 8 February, to the next Wednesday all days are off, and in another form from
// Tuesday, the 6th, which has traded by night alone. Monday, 12 February, or the first day of the year is off and
// nobody says so. Each Friday ends with a bar that opens at its close and has a single price, the print there, and so
// does the day in front of Wednesday, 14 February, if this one is off. The data end on another day of their last week.
// Thursday, 25 January, opens on Tuesday's evening, for the Wednesday is off. Monday, 12 February, opens on the evening
// of a Friday off, and nobody trades then. The weekend in front of the year's first day has no trading.
enum Fact {
    plain, day_off, quiet_day, lone_evening, short_day, late_day, for_monday, quiet_saturday, saturday, all_days,
    lone_night, week_off, quiet_monday, quiet_new_year, prints, until_wednesday, until_thursday, print_ahead,
    far_evening, idle_evening, idle_weekend
};
constexpr const char* facts[]{"plain", "a day off", "a day off that nobody names",
                              "a day off that trades in its evening", "a short day", "a day that opens late",
                              "a Friday off that trades for Monday", "a Saturday that nobody names",
                              "a Saturday with hours of its own", "the list of all trading days",
                              "a night alone in front of days off", "a week of days off",
                              "a Monday off that nobody names", "a year that begins with a day off that nobody names",
                              "a print at each Friday's close", "data that end on a Wednesday",
                              "data that end on a Thursday", "a print in front of a day off",
                              "a day that opens two evenings ahead", "an evening of a day off without trading",
                              "a weekend without trading"};
struct Happens {
    Fact fact;
    std::vector<Special> dates;
};
using Facts = std::vector<Happens>;

enum Reach { on_rows, in_live_runs, on_ready_charts, in_every_way };  // in which ways hours are asked (Way)

struct Kind {
    const char *name, *hours;
    Zone zone;
    int width;  // of a row, in minutes
    Parts (*usual)(int date);
    Facts facts;  // of its own, those of `shared` come behind them
    Reach reach = on_rows;
    const char* same_hours = nullptr;  // another text that says the same
};

// What happens on all hours that have a weekend, where they don't say it for themselves.
const Facts shared{{day_off, {{24, {}, off}}},
                   {quiet_day, {{24, {}, nullptr}}},
                   {quiet_monday, {{43, {}, nullptr}}},
                   {quiet_new_year, {{1, {}, nullptr}}},
                   {all_days, {{24, {}, nullptr}}},
                   {week_off, {{39, {}, off}, {40, {}, off}, {43, {}, off}, {44, {}, off}, {45, {}, off}}}};

Parts weekdays(int date, const Parts& usual, const Parts& monday) {
    return weekday(date) > 4 ? Parts{} : weekday(date) ? usual : monday;
}
Parts weekdays(int date, const Parts& usual) { return weekdays(date, usual, usual); }

// "Hours such as `1500-0500,0845-1345` put a night in front of each date, on the evening before it, and a Monday's on
// Friday's evening."
Parts night(int date) {
    return weekdays(date, {{-1, 1500, 2900}, {0, 845, 1345}}, {{-3, 1500, 2900}, {0, 845, 1345}});
}
const Facts beside_nights{
    // "A market can trade the night in front of a day off. Then it counts for the next day that trades, and this day
    // opens there."
    {lone_evening, {{24, {}, off}, {25, {{-2, 1500, 2900}, {-1, 1500, 2900}, {0, 845, 1345}}}}},
    {short_day, {{24, {{-1, 1500, 2900}, {0, 845, 1145}}, "1500-0500,0845-1145"}}},
    {late_day, {{26, {}, off}, {29, {{0, 845, 1345}}, "0845-1345"}}},
    {for_monday, {{40, {}, off}, {43, {{-4, 1500, 2900}, {0, 845, 1345}}, "1500F4-0500F3,0845-1345"}}},
    // "With a night apart from the day, such a Saturday goes on into Monday's `D`: one bar runs from Friday's evening
    // to Monday's close, it has Monday's date, and the new week and the new month open with it" (docs/pages/mtf.md).
    {quiet_saturday, {{50, {{-3, 1500, 2900}, {-2, 845, 1345}, {0, 845, 1345}}}}},
    // "A Saturday with hours of its own is a date like the others here: Monday opens on its evening."
    {saturday, {{48, {{-1, 1500, 2900}, {0, 845, 1345}}, "1500-0500,0845-1345"},
                {50, {{-2, 1500, 2900}, {0, 845, 1345}}}}},
    {all_days, {{24, {}}, {48, {{-1, 1500, 2900}, {0, 845, 1345}}}, {50, {{-2, 1500, 2900}, {0, 845, 1345}}}}},
    {lone_night, {{37, {}, off}, {37, {{-1, 1500, 2900}}, "1500F-0500"}, {38, {}, off}, {39, {}, off}, {40, {}, off},
                  {43, {}, off}, {44, {}, off}, {45, {}, off},
                  {46, {{-1, 1500, 2900}, {0, 845, 1345}}, "1500F-0500,0845-1345"}}},
    // "Hours of the date's own can say it, too, if they name that evening with an `F`."
    {far_evening, {{24, {}, off}, {25, {{-2, 1500, 2900}, {0, 845, 1345}}, "1500F2-0500F1,0845-1345"}}},
    // "A trading day that loses its morning opens with the first of its hours, too, as recorded on TradingView."
    {idle_evening, {{39, {}, off}, {40, {}, off},
                    {43, {{-3, 1500, 2900}, {0, 845, 1345}}, "1500F3-0500F2,0845-1345", Special::as_a_day, {0}}}},
    {until_wednesday, {}},
    {until_thursday, {}}};

// "`F` and a number after a time count the days before the trading date": this Monday trades on Saturday and on
// Sunday, too.
Parts ahead(int date) {
    return weekdays(date, {{0, 700, 2200}}, {{-2, 1000, 1800}, {-1, 1000, 1800}, {0, 700, 2200}});
}
const Facts beside_weekends{
    {lone_evening, {{24, {{0, 2200, 2300}}, off, Special::in_the_evening}}},
    {short_day, {{24, {{0, 700, 2000}}, "0700-2000"}}},
    {late_day, {{26, {}, off}, {29, {{0, 1000, 2200}}, "1000-2200"}}},
    {for_monday, {{40, {}, off}, {43, {{-3, 1000, 1800}, {-2, 1000, 1800}, {-1, 1000, 1800}, {0, 700, 2200}},
                                  "1000F3-1800F3,1000F2-1800F2,1000F1-1800F1,0700-2200"}}},
    {saturday, {{48, {{0, 1000, 1800}}, "1000-1800"}, {50, {{-1, 1000, 1800}, {0, 700, 2200}}}}},
    {idle_weekend, {{1, {{-2, 1000, 1800}, {-1, 1000, 1800}, {0, 700, 2200}}, nullptr, Special::as_a_day, {0, 1}}}}};

// Round the clock from Sunday to Friday: "a day ends where the next one opens".
Parts round_the_clock(int date) { return weekdays(date, {{-1, 1700, 4100}}); }
const Facts beside_round_days{
    // "Of several days, as in `2D`, a weekday without a bar counts there, too."
    {quiet_day, {{24, {{-1, 1700, 4100}}, nullptr, Special::without_a_row}}},
    {quiet_monday, {{43, {{-1, 1700, 4100}}, nullptr, Special::without_a_row}}},
    {quiet_new_year, {{1, {{-1, 1700, 4100}}, nullptr, Special::without_a_row}}},
    {lone_evening, {{24, {}, off}, {25, {{-2, 1700, 2100}, {-1, 1700, 4100}}}}},
    {short_day, {{24, {{-1, 1700, 3900}}, "1700-1500"}}},
    {late_day, {{26, {}, off}, {29, {{-1, 2000, 4100}}, "2000-1700"}}},
    {for_monday, {{40, {}, off}, {43, {{-4, 1700, 3600}, {-1, 1700, 4100}}, "1700F4-1200F3,1700-1700"}}},
    {quiet_saturday, {{48, {{-1, 1700, 4100}}}}},
    {saturday, {{48, {{-1, 1700, 4100}}, "1700-1700"}}},
    {all_days, {{24, {}}, {48, {{-1, 1700, 4100}}}}},
    // "Round the clock, each day opens where the one before it closes. So a bar is the print only in front of a date
    // without trading, such as a Saturday" (docs/pages/mtf.md).
    {prints, {}},
    {print_ahead, {{45, {}, off}}}};

const std::vector<Kind> kinds{
    // The first ones have a night of their own: in one entry, by weekday as on TradingView, and with the day first.
    {"night", "1500-0500,0845-1345:23456", kuala_lumpur, 60, night, beside_nights, in_every_way},
    {"weekday_nights", "1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2", kuala_lumpur, 60, night, beside_nights,
     in_every_way},
    {"behind", "0845-1345,1500-0500:23456", kuala_lumpur, 60, night, beside_nights, in_every_way,
     "1500-0500,0845-1345:23456"},
    {"one", "0930-1600:23456", new_york, 60, [](int date) { return weekdays(date, {{0, 930, 1600}}); },
     {// "A date that trades behind its hours alone, such as the evening of a holiday, keeps these bars, also if the
      // run lists it as a day off. Such an evening is that date's own trading: a requested day, week or month takes it,
      // and is over with the last of its bars. For several days, such as `2D`, it is no date" (docs/pages/mtf.md).
      {lone_evening, {{24, {{0, 1600, 1700}}, off, Special::in_the_evening}}},
      {short_day, {{24, {{0, 930, 1400}}, "0930-1400"}}},
      {late_day, {{26, {}, off}, {29, {{0, 1130, 1600}}, "1130-1600"}}},
      {for_monday, {{40, {}, off}, {43, {{-3, 930, 1200}, {0, 930, 1600}}, "0930F3-1200F3,0930-1600"}}},
      // "If the run's bars hold a Saturday inside such hours, the market traded on it, and the date is a day like the
      // others" (docs/pages/mtf.md).
      {quiet_saturday, {{48, {{0, 930, 1600}}}}},
      {saturday, {{48, {{0, 930, 1600}}, "0930-1600"}}},
      {all_days, {{24, {}}, {48, {{0, 930, 1600}}}}}},
     in_every_way},
    {"clock", "24x7", utc, 60, [](int) { return Parts{{0, 0, 2400}}; },
     {{quiet_day, {{24, {{0, 0, 2400}}, nullptr, Special::without_a_row}}}}, on_ready_charts},
    {"joined", "1800-1700:23456", new_york, 60, [](int date) { return weekdays(date, {{-1, 1800, 4100}}); },
     {{lone_evening, {{24, {}, off}, {25, {{-2, 1800, 2200}, {-1, 1800, 4100}}}}},
      {short_day, {{24, {{-1, 1800, 3900}}, "1800-1500"}}},
      {late_day, {{26, {}, off}, {29, {{-1, 2200, 4100}}, "2200-1700"}}},
      {for_monday, {{40, {}, off}, {43, {{-4, 1800, 3600}, {-1, 1800, 4100}}, "1800F4-1200F3,1800-1700"}}},
      // "With `1700-1600:23456` the bars from Friday 17:00 to Saturday 16:00 are Saturday's day" (docs/pages/mtf.md).
      {quiet_saturday, {{48, {{-1, 1800, 4100}}}}},
      {saturday, {{48, {{-1, 1800, 4100}}, "1800-1700"}}},
      {all_days, {{24, {}}, {48, {{-1, 1800, 4100}}}}}},
     on_ready_charts},
    {"pause", "0900-1130,1230-1500:23456", tokyo, 30,
     [](int date) { return weekdays(date, {{0, 900, 1130}, {0, 1230, 1500}}); },
     {{lone_evening, {{24, {{0, 1500, 1600}}, off, Special::in_the_evening}}},
      {short_day, {{24, {{0, 900, 1130}, {0, 1230, 1300}}, "0900-1130,1230-1300"}}},
      {late_day, {{26, {}, off}, {29, {{0, 1230, 1500}}, "1230-1500"}}},
      {for_monday, {{40, {}, off},
                    {43, {{-3, 900, 1130}, {0, 900, 1130}, {0, 1230, 1500}}, "0900F3-1130F3,0900-1130,1230-1500"}}},
      {quiet_saturday, {{48, {{0, 900, 1130}, {0, 1230, 1500}}}}},
      {saturday, {{48, {{0, 900, 1130}, {0, 1230, 1500}}, "0900-1130,1230-1500"}}},
      {all_days, {{24, {}}, {48, {{0, 900, 1130}, {0, 1230, 1500}}}}}}},
    {"half", "0915-1530:23456", kolkata, 30, [](int date) { return weekdays(date, {{0, 915, 1530}}); },
     {{lone_evening, {{24, {{0, 1530, 1630}}, off, Special::in_the_evening}}},
      {short_day, {{24, {{0, 915, 1330}}, "0915-1330"}}},
      {late_day, {{26, {}, off}, {29, {{0, 1115, 1530}}, "1115-1530"}}},
      {for_monday, {{40, {}, off}, {43, {{-3, 915, 1200}, {0, 915, 1530}}, "0915F3-1200F3,0915-1530"}}},
      {quiet_saturday, {{48, {{0, 915, 1530}}}}},
      {saturday, {{48, {{0, 915, 1530}}, "0915-1530"}}},
      {all_days, {{24, {}}, {48, {{0, 915, 1530}}}}}}},
    // Beside several entries a Saturday that nobody names is a day like the others, too.
    {"friday", "0930-1600:2345|0930-1300:6", new_york, 60,
     [](int date) { return weekdays(date, {{0, 930, weekday(date) == 4 ? 1300 : 1600}}); },
     {{lone_evening, {{24, {{0, 1600, 1700}}, off, Special::in_the_evening}}},
      {short_day, {{24, {{0, 930, 1400}}, "0930-1400"}}},
      {late_day, {{26, {}, off}, {29, {{0, 1130, 1600}}, "1130-1600"}}},
      {for_monday, {{40, {}, off}, {43, {{-3, 930, 1100}, {0, 930, 1600}}, "0930F3-1100F3,0930-1600"}}},
      {quiet_saturday, {{48, {{0, 930, 1600}}}}},
      {saturday, {{48, {{0, 930, 1600}}, "0930-1600"}}},
      {all_days, {{24, {}}, {48, {{0, 930, 1600}}}}}}},
    {"ahead", "0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2", dubai, 60, ahead, beside_weekends,
     in_every_way},
    {"evening", "1900F-2300F,0700-1830:3456|1900F3-2300F3,1000F2-1900F2,1000F1-1900F1,0700-1830:2", dubai, 60,
     [](int date) {
         return weekdays(date, {{-1, 1900, 2300}, {0, 700, 1830}},
                         {{-3, 1900, 2300}, {-2, 1000, 1900}, {-1, 1000, 1900}, {0, 700, 1830}});
     },
     {{lone_evening, {{24, {{0, 1830, 1900}}, off, Special::in_the_evening}}},
      {short_day, {{24, {{-1, 1900, 2300}, {0, 700, 1630}}, "1900F-2300F,0700-1630"}}},
      {late_day, {{26, {}, off}, {29, {{0, 700, 1830}}, "0700-1830"}}},
      {for_monday, {{40, {}, off}, {43, {{-4, 1900, 2300}, {-2, 1000, 1900}, {-1, 1000, 1900}, {0, 700, 1830}},
                                    "1900F4-2300F4,1000F2-1900F2,1000F1-1900F1,0700-1830"}}},
      {saturday, {{48, {{-1, 1900, 2300}, {0, 1000, 1900}}, "1900F-2300F,1000-1900"},
                  {50, {{-1, 1000, 1900}, {0, 700, 1830}}}}},
      {idle_weekend, {{1, {{-3, 1900, 2300}, {-2, 1000, 1900}, {-1, 1000, 1900}, {0, 700, 1830}}, nullptr,
                       Special::as_a_day, {1, 2}}}}},
     in_every_way},
    {"round", "1700-1700:23456", new_york, 60, round_the_clock, beside_round_days, in_live_runs},
    {"entries", "1700-1700:3456|1700F-1700:2", new_york, 60, round_the_clock, beside_round_days, in_live_runs,
     "1700-1700:23456"},
    // Its Sundays open a quarter of an hour later, so only the days from Tuesday to Friday meet.
    {"late_sunday", "1700-1700:3456|1715F-1700:2", new_york, 60,
     [](int date) { return weekdays(date, {{-1, 1700, 4100}}, {{-1, 1715, 4100}}); }, {{print_ahead, {{45, {}, off}}}},
     in_live_runs},
    {"own_night", "2100F-2330F,1000-1800:3456|1000-1800:2", kuala_lumpur, 60,
     [](int date) { return weekdays(date, {{-1, 2100, 2330}, {0, 1000, 1800}}, {{0, 1000, 1800}}); },
     {{lone_evening, {{24, {{0, 1800, 1900}}, off, Special::in_the_evening}}},
      {short_day, {{24, {{-1, 2100, 2330}, {0, 1000, 1600}}, "2100F-2330F,1000-1600"}}},
      {late_day, {{26, {}, off}, {29, {{0, 1200, 1800}}, "1200-1800"}}},
      {for_monday, {{40, {}, off}, {43, {{-4, 2100, 2330}, {0, 1000, 1800}}, "2100F4-2330F4,1000-1800"}}},
      {quiet_saturday, {{48, {{-1, 2100, 2330}, {0, 1000, 1800}}}}},
      {saturday, {{48, {{-1, 2100, 2330}, {0, 1000, 1800}}, "2100F-2330F,1000-1800"}}},
      {all_days, {{24, {}}, {48, {{-1, 2100, 2330}, {0, 1000, 1800}}}}}}},
    // Other hours from a Monday on, which opens on its Saturday.
    {"changed", "0900-1700:23456#20290122/0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2", dubai, 60,
     [](int date) { return date < 22 ? weekdays(date, {{0, 900, 1700}}) : ahead(date); }, beside_weekends},
    // The close moves on a Monday, and back again on another one. An hourly row can hold the one and the other.
    {"moved", "0915-1530#20290122/0915-1515#20290226/0915-1530", berlin, 60,
     [](int date) { return weekdays(date, {{0, 915, date < 22 || date >= 57 ? 1530 : 1515}}); },
     {{short_day, {{24, {{0, 915, 1330}}, "0915-1330"}}},
      {quiet_saturday, {{48, {{0, 915, 1515}}}}},
      {saturday, {{48, {{0, 915, 1515}}, "0915-1515"}}},
      {all_days, {{24, {}}, {48, {{0, 915, 1515}}}}}},
     in_every_way},
    // A part over midnight ends on its trading date, also where it begins in the morning.
    {"morning","0845-0500:23456", kuala_lumpur, 60, [](int date) { return weekdays(date, {{-1, 845, 2900}}); }, {}},
    // Nights with a break. Their texts run in time already.
    {"broken_night", "2000-2200,2230-0100,0900-1130,1330-1500:23456", kuala_lumpur, 30,
     [](int date) {
         return weekdays(date, {{-1, 2000, 2200}, {-1, 2230, 2500}, {0, 900, 1130}, {0, 1330, 1500}},
                         {{-3, 2000, 2200}, {-3, 2230, 2500}, {0, 900, 1130}, {0, 1330, 1500}});
     }, {}},
    {"two_evenings", "1500-2000,2100-0500,0845-1345:23456", kuala_lumpur, 60,
     [](int date) {
         return weekdays(date, {{-1, 1500, 2000}, {-1, 2100, 2900}, {0, 845, 1345}},
                         {{-3, 1500, 2000}, {-3, 2100, 2900}, {0, 845, 1345}});
     }, {}},
    // An evening that ends before midnight and stands behind the day belongs to the same date.
    {"evening_behind", "0845-1345,2100-2300:23456", kuala_lumpur, 60,
     [](int date) { return weekdays(date, {{0, 845, 1345}, {0, 2100, 2300}}); }, {}},
};

// The exchange's own bars beside a chart: none, those of days, stamped where they open, or with these the weeks and
// months, stamped at midnight in UTC of their first trading dates.
enum File { no_file, by_opening, by_date };
constexpr const char* files[]{"nothing", "days by opening", "all by date"};

// How a market comes to a script. The chart is one of rows within the day, or the run joins its bars from them, with
// nothing beside it or with the exchange's own bars. Or these are the chart itself. Or the rows from 5 February on come
// one by one in a live run.
enum Way { rows_alone, days_beside, all_beside, on_file, live };
constexpr const char* ways[]{"rows", "days_beside", "all_beside", "on_file", "live"};
constexpr File beside[]{no_file, by_opening, by_date, no_file, no_file};
constexpr int live_from = 36;  // 5 February

std::string name(const Kind& kind, Way way) { return std::string(kind.name) + '/' + ways[way]; }

std::vector<Way> ways_of(const Kind& kind) {
    switch (kind.reach) {
        case on_rows: return {rows_alone};
        case in_live_runs: return {rows_alone, live};
        case on_ready_charts: return {rows_alone, on_file};
        case in_every_way: break;
    }
    return {rows_alone, days_beside, all_beside, on_file, live};
}

Facts facts_of(const Kind& kind) {
    auto all = kind.facts;
    if (all.size() > 1)
        for (const auto& one : shared)
            if (std::none_of(all.begin(), all.end(), [&](const Happens& own) { return own.fact == one.fact; }))
                all.push_back(one);
    all.insert(all.begin(), {plain, {}});
    return all;
}

constexpr bool has_prints(Fact fact) { return fact == prints || fact == print_ahead; }

// Whether a script can know what is right there. No page says what the exchange's own bars and an evening alone have to
// do with each other, nor what they do with a print. A live run knows of a date only what it is told.
bool is_asked(const Kind& kind, const Happens& happens, Way way) {
    if (way == rows_alone) return true;
    const auto is_one_of = [&](std::initializer_list<Fact> ones) {
        return std::find(ones.begin(), ones.end(), happens.fact) != ones.end();
    };
    const auto alone = [](const Special& one) { return one.how == Special::in_the_evening; };
    if (std::any_of(happens.dates.begin(), happens.dates.end(), alone)) return false;
    if (way == live) return !is_one_of({quiet_day, quiet_monday, quiet_new_year, quiet_saturday, lone_evening});
    if (has_prints(happens.fact)) return false;
    // A few are enough for a second text beside bars that don't come from it.
    return way != on_file || !kind.same_hours
        || is_one_of({plain, day_off, quiet_day, short_day, until_wednesday, until_thursday});
}

struct Piece {
    Stamp from, to;
    bool idle;  // whether nobody trades here
};
// A trading date and all that counts for it.
struct Day {
    int date;
    bool counts;       // for several days
    bool knows_parts;  // whether each of its pieces is a window of its hours, with a first and a last bar
    bool told;         // whether the run knows these hours as its own
    std::vector<Piece> pieces;
    Stamp opens() const { return pieces.front().from; }
    Stamp closes() const { return pieces.back().to; }
    // Where the exchange stamps its own bar. A part without trading opens it only if the day's own hours name it.
    Stamp stamp() const {
        const auto traded = std::find_if(pieces.begin(), pieces.end(), [](const Piece& one) { return !one.idle; });
        return told || traded == pieces.end() ? opens() : traded->from;
    }
};

enum Unit { one_day, two_days, three_days, week, month };
constexpr const char* units[]{"D", "2D", "3D", "W", "M"};
constexpr const char* charts[]{"1D", "2D", "3D", "1W", "1M"};

enum class What {
    opening, end, next_bar, date, change, first_bar, last_bar, average, kept,
    requested_time, requested_close, close_before,
    // of a chart bar of a day or longer
    bar_time, bar_end, bar_open, bar_close, bar_volume, bars
};
struct Asked {
    What what;
    Unit unit;
    bool ahead;  // with lookahead
    std::string name;
};
constexpr bool is_request(What what) {
    return what == What::requested_time || what == What::requested_close || what == What::close_before;
}
constexpr bool is_time(What what) {
    return what == What::opening || what == What::end || what == What::bar_time || what == What::bar_end;
}

std::string in(const char* before, Unit unit) { return std::string(before) + "(\"" + units[unit] + "\")"; }

std::vector<Asked> list_what_a_script_reads() {
    std::vector<Asked> asked;
    for (const Unit unit : {one_day, two_days, three_days, week, month}) {
        asked.push_back({What::opening, unit, false, in("time", unit)});
        asked.push_back({What::end, unit, false, in("time_close", unit)});
    }
    asked.push_back({What::next_bar, one_day, false, "the time of the bar to come"});
    asked.push_back({What::date, one_day, false, "time_tradingday"});
    for (const Unit unit : {one_day, week, month})
        asked.push_back({What::change, unit, false, in("timeframe.change", unit)});
    asked.push_back({What::first_bar, one_day, false, "session.isfirstbar"});
    asked.push_back({What::last_bar, one_day, false, "session.islastbar"});
    asked.push_back({What::average, one_day, false, "ta.vwap begins anew"});
    for (const Unit unit : {one_day, two_days, three_days, week, month})
        asked.push_back({What::kept, unit, false, std::string("what was said of a ") + units[unit] + " that is over"});
    for (const Unit unit : {one_day, two_days, three_days, week, month})
        for (const bool ahead : {false, true}) {
            const auto name = in("request", unit) + (ahead ? " with lookahead" : "");
            asked.push_back({What::requested_time, unit, ahead, name + ", time"});
            asked.push_back({What::requested_close, unit, ahead, name + ", close"});
            if (ahead && (unit == one_day || unit == week))
                asked.push_back({What::close_before, unit, ahead, name + ", close[1]"});
        }
    return asked;
}

std::vector<Asked> list_what_a_longer_bar_tells(Unit chart) {
    std::vector<Asked> asked{{What::bar_time, chart, false, "the bar's time"},
                             {What::bar_end, chart, false, "the bar's time_close"},
                             {What::bar_open, chart, false, "the bar's open"},
                             {What::bar_close, chart, false, "the bar's close"},
                             {What::bar_volume, chart, false, "the bar's volume"},
                             {What::bars, chart, false, "the number of bars"}};
    for (const Unit unit : {one_day, two_days, three_days, week, month}) {
        const bool several = unit == two_days || unit == three_days;
        if (several && chart != one_day) continue;
        if (unit > chart) {
            asked.push_back({What::opening, unit, false, in("time", unit)});
            asked.push_back({What::end, unit, false, in("time_close", unit)});
        }
        if (unit == three_days) continue;
        asked.push_back({What::requested_close, unit, false, in("request", unit) + ", close"});
        if (unit < chart || several) continue;
        asked.push_back({What::requested_close, unit, true, in("request", unit) + " with lookahead, close"});
        asked.push_back({What::close_before, unit, true, in("request", unit) + " with lookahead, close[1]"});
    }
    return asked;
}

// What a script reads on each bar of a chart within the day, or of one of days or longer, in this order.
const std::vector<Asked>& what_a_script_reads(std::optional<Unit> chart) {
    static const auto within_the_day = list_what_a_script_reads();
    static const std::array<std::vector<Asked>, 5> longer{
        list_what_a_longer_bar_tells(one_day), list_what_a_longer_bar_tells(two_days),
        list_what_a_longer_bar_tells(three_days), list_what_a_longer_bar_tells(week),
        list_what_a_longer_bar_tells(month)};
    return chart ? longer[*chart] : within_the_day;
}

class Market {
public:
    struct Row {
        Stamp from, to;
        std::size_t day;   // among `days`
        bool first, last;  // of its piece
        bool print;        // the single price at the close
    };
    // A day, several days, a week or a month.
    struct Period {
        std::size_t first, last;  // of its days
        std::size_t begin, end;   // of its rows
        bool whole;               // whether the data hold it from its beginning on
    };

    const Kind& kind;
    const Fact fact;
    const bool with_files;  // whether the exchange's own bars lie beside the rows or make the chart
    const int until;        // the last date with rows
    std::vector<Day> days;  // they begin well before the rows and go on behind them
    std::vector<Row> rows;
    std::vector<Bar> bars;  // the price of each one is its number
    // What the run is told: the dates that are off, those with hours of their own, or all trading days.
    std::vector<int> dates_off;
    std::vector<std::pair<int, const char*>> own_hours;
    SessionDates list;

    Market(const Kind& hours, const Happens& happens, bool beside_files)
        : kind(hours), fact(happens.fact), with_files(beside_files),
          until(last_date - (fact == until_wednesday ? 2 : fact == until_thursday ? 1 : 0)), specials_(happens.dates) {
        for (const auto& special : specials_) {
            if (special.told == off) dates_off.push_back(special.date);
            else if (special.told) own_hours.emplace_back(special.date, special.told);
        }
        // "So begin the list a year before the data, with every trading day and no day off in it."
        for (int date = fact == all_days ? year_before : -40; date <= 110; ++date) add_day(date);
        if (fact == all_days) {
            SessionDates::Values sessions;
            for (const auto& day : days) sessions.emplace_back(day.opens(), day.closes());
            list = SessionDates(std::move(sessions));
        }
        for (const Unit unit : {one_day, two_days, three_days, week, month}) find_periods(unit);
    }

    // None for a date that this unit doesn't count.
    const Period* of(Unit unit, std::size_t day) const {
        const auto place = period_of_[unit][day];
        return place == none ? nullptr : &periods_[unit][place];
    }

    // Those with trading that the data don't cut.
    std::vector<const Period*> whole_ones(Unit unit) const {
        std::vector<const Period*> found;
        for (const auto& period : periods_[unit])
            if (period.whole && period.begin < period.end && days[period.last].date <= until) found.push_back(&period);
        return found;
    }

    bool holds(const Period& period, int date) const {
        return days[period.first].date <= date && date <= days[period.last].date;
    }

    // The exchange's own bars, without the one that holds the date `lacks`.
    std::vector<Bar> file(Unit unit, bool with_dates, int lacks = nowhere) const {
        std::vector<Bar> made;
        for (const auto& period : periods_[unit]) {
            if (period.begin == period.end || holds(period, lacks)) continue;
            const Day& day = days[period.first];
            const auto first = static_cast<double>(period.begin + 1), last = static_cast<double>(period.end);
            made.push_back({first, last, first, last, last - first + 1,
                            with_dates ? (before_january + day.date) * day_ms : day.stamp()});
        }
        return made;
    }

    // How many rows a live run has before it begins.
    std::size_t history() const {
        std::size_t count = 0;
        while (days[rows[count].day].date < live_from) ++count;
        return count;
    }

    // What is right on this row. None where the data begin inside the period, for the manual doesn't promise anything
    // there, and where nobody has said yet what is right.
    std::optional<Stamp> right_on(std::size_t place, const Asked& asked, bool in_a_live_run) const {
        const Row& row = rows[place];
        const Day& day = days[row.day];
        const Period* const now = of(asked.unit, row.day);
        const bool known = now && now->whole && day.counts, begins = place == 0 || rows[place - 1].day != row.day;
        const bool ends_with_print = place + 1 < rows.size() && rows[place + 1].print;
        switch (asked.what) {
            case What::opening:
                return known && knows_opening(asked.unit, *now) ? std::optional(days[now->first].opens())
                                                                : std::nullopt;
            // On a chart within the day several days, a week and a month close where the next one opens.
            case What::end:
                if (!known) return std::nullopt;
                if (asked.unit == one_day) return day.closes();
                return knows_opening(asked.unit, now[1]) ? std::optional(days[now[1].first].opens()) : std::nullopt;
            case What::next_bar: return opens_behind(row);
            case What::change:
                if (place == 0) return 0;
                if (!day.counts) return std::nullopt;
                return begins && of(asked.unit, rows[place - 1].day) != now ? 1 : 0;
            case What::first_bar:
            case What::last_bar:
                if (!day.knows_parts || !day.counts || row.print || ends_with_print) return std::nullopt;
                return (asked.what == What::first_bar ? row.first : row.last) ? 1 : 0;
            case What::date: return day.counts ? std::optional<Stamp>(day.date) : std::nullopt;
            // It begins anew where timeframe.change("D") is true and nowhere else.
            case What::average: return day.counts ? std::optional<Stamp>(begins) : std::nullopt;
            case What::kept: return begins && place > 0 ? std::optional(nothing) : std::nullopt;
            case What::requested_time:
            case What::requested_close:
            case What::close_before:
                if (!now) return std::nullopt;
                // A live run doesn't know the final value yet.
                if (asked.ahead && in_a_live_run && asked.what == What::requested_close && now->whole)
                    return static_cast<Stamp>(place + 1);
                // Nobody says whether the price in front of a print already ends the day.
                if (!asked.ahead && ends_with_print) return std::nullopt;
                return requested(asked, asked.ahead ? now : over(asked.unit, row.day, row.to));
            default: return std::nullopt;
        }
    }

    // What is right on the last bar but `behind` of a chart of days or longer.
    std::optional<Stamp> right_on(const Period& bar, std::size_t behind, const Asked& asked) const {
        const Period* const its = of(asked.unit, bar.first);
        const bool known = its && its->whole && days[bar.first].counts;
        switch (asked.what) {
            // There each period closes with its last session.
            case What::bar_time:
            case What::opening:
                return known && knows_opening(asked.unit, *its) ? std::optional(days[its->first].opens())
                                                                : std::nullopt;
            case What::bar_end:
            case What::end: return known ? std::optional(days[its->last].closes()) : std::nullopt;
            case What::bar_open: return static_cast<Stamp>(bar.begin + 1);
            case What::bar_close: return static_cast<Stamp>(bar.end);
            case What::bar_volume: return static_cast<Stamp>(bar.end - bar.begin);
            case What::bars: return 1;
            case What::requested_close:
            case What::close_before:
                if (asked.ahead) return requested(asked, its);
                // Nothing tells whether the last chart bar goes on behind the data.
                if (!behind) return std::nullopt;
                return requested(asked, over(asked.unit, bar.last, days[bar.last].closes()));
            default: return std::nullopt;
        }
    }

    std::string text(What what, Stamp value) const {
        if (what == What::kept)
            return value == nothing ? "the same" : "another answer for the bar of " + when(kind.zone, value);
        if (value == nothing) return "nothing";
        switch (what) {
            case What::kept: break;
            case What::opening:
            case What::end:
            case What::next_bar:
            case What::bar_time:
            case What::bar_end:
            case What::requested_time: return when(kind.zone, value);
            case What::date: return name_of(value);
            case What::requested_close:
            case What::close_before:
            case What::bar_open:
            case What::bar_close: {
                const auto known = value > 0 && value <= static_cast<Stamp>(rows.size());
                return "row " + std::to_string(value)
                    + (known ? " (" + when(kind.zone, rows[static_cast<std::size_t>(value) - 1].from) + ')' : "");
            }
            case What::bar_volume:
            case What::bars: return std::to_string(value);
            case What::change:
            case What::first_bar:
            case What::last_bar:
            case What::average: return value ? "yes" : "no";
        }
        return "";
    }

private:
    static constexpr auto none = static_cast<std::size_t>(-1);

    // "A chart of weeks or months that the run joins from shorter bars opens each bar on its first weekday, also if no
    // bar came on it." Elsewhere it opens with the first day that has traded. And no page names the opening of a day
    // whose first hours went without trading, if the exchange's own bar begins behind them.
    bool knows_opening(Unit unit, const Period& period) const {
        const Day& first = days[period.first];
        return (unit == one_day || (fact != quiet_monday && fact != quiet_new_year))
            && (!with_files || first.stamp() == first.opens());
    }

    // The bar that the calendar has behind this one, with trading or without. Of hours without trading the run knows
    // only what it is told, and in front of a print nobody says it.
    std::optional<Stamp> opens_behind(const Row& row) const {
        const Day &day = days[row.day], &next = days[row.day + 1];
        if (!day.counts || !next.counts || has_prints(fact)) return std::nullopt;
        if (!row.last) return row.to;
        const auto behind = [&](const Piece& piece) { return piece.from >= row.to; };
        const auto its = std::find_if(day.pieces.begin(), day.pieces.end(), behind);
        if (its != day.pieces.end()) return its->from;
        const Piece& piece = next.pieces.front();
        return next.told || !piece.idle ? std::optional(piece.from) : std::nullopt;
    }

    // Whether no other date follows at once.
    bool pauses_behind(int date) const {
        const auto is_off = [&](const Special& one) { return one.date == date + 1 && one.told == off; };
        return weekday(date) == 4 || std::any_of(specials_.begin(), specials_.end(), is_off);
    }

    void add_day(int date) {
        const Special* special = nullptr;  // the last one of a date holds
        for (const auto& one : specials_)
            if (one.date == date) special = &one;
        const Parts parts = special ? special->parts : kind.usual(date);
        if (parts.empty()) return;
        const bool own = special && special->told && special->told != off;
        const std::string hours = own ? special->told : kind.hours;
        const auto windows = 1 + std::count(hours.begin(), hours.end(), ',');
        Day day{date, !special || special->how != Special::in_the_evening,
                static_cast<std::ptrdiff_t>(parts.size()) <= windows, own, {}};
        for (std::size_t part = 0; part < parts.size(); ++part) {
            const auto& [before, from, to] = parts[part];
            const bool idle = special && (special->how == Special::without_a_row || special->idle.count(part) > 0);
            day.pieces.push_back({at(kind.zone, date + before, from), at(kind.zone, date + before, to), idle});
        }
        days.push_back(day);
        if (date >= first_date && date <= until) add_rows(days.size() - 1);
        up_to_.push_back(rows.size());
    }

    void add_rows(std::size_t day) {
        const auto add = [&](const Row& row) {
            rows.push_back(row);
            const auto price = static_cast<double>(rows.size());
            bars.push_back({price, price, price, price, 1, row.from});
        };
        for (const auto& piece : days[day].pieces)
            for (Stamp from = piece.idle ? piece.to : piece.from; from < piece.to; from += kind.width * minute) {
                const auto to = std::min(from + kind.width * minute, piece.to);
                add({from, to, day, from == piece.from, to == piece.to, false});
            }
        const auto closes = days[day].closes();
        if (has_prints(fact) && pauses_behind(days[day].date)) add({closes, closes, day, false, false, true});
    }

    // Several days are counted from the year's first trading date on, and the year before isn't known here.
    void find_periods(Unit unit) {
        auto& periods = periods_[unit];
        period_of_[unit].assign(days.size(), none);
        Stamp counted = 0, before = 0;
        for (std::size_t day = 0; day < days.size(); ++day) {
            const int date = days[day].date;
            const auto civil = native_calendar::native_civil_date(before_january + date);
            Stamp number = date;
            if (unit == two_days || unit == three_days) {
                if (date < 1 || !days[day].counts) continue;
                number = counted++ / (unit == two_days ? 2 : 3);
            } else if (unit == week) number = (date + 699) / 7;
            else if (unit == month) number = civil.year * 12 + civil.month;
            const std::size_t begin = day ? up_to_[day - 1] : 0;
            if (periods.empty() || number != before) periods.push_back({day, day, begin, begin, date >= first_date});
            before = number;
            periods.back().last = day;
            periods.back().end = up_to_[day];
            period_of_[unit][day] = periods.size() - 1;
        }
    }

    // The one before it that has a row, or one in front of the data.
    const Period* before(Unit unit, const Period* period) const {
        while (period != periods_[unit].data()) {
            --period;
            if (period->begin < period->end || days[period->last].date < first_date) return period;
        }
        return nullptr;
    }

    // The last one that is over by `to`, a moment on this day.
    const Period* over(Unit unit, std::size_t day, Stamp to) const {
        const Period* const last = of(unit, day);
        return last && (days[last->last].closes() > to || last->begin == last->end) ? before(unit, last) : last;
    }

    std::optional<Stamp> requested(const Asked& asked, const Period* shown) const {
        if (shown && asked.what == What::close_before) {
            if (!shown->whole) return std::nullopt;
            shown = before(asked.unit, shown);
        }
        if (!shown) return std::nullopt;
        // The data begin with a whole day, and before it there is none.
        if (asked.unit == one_day && days[shown->first].date < first_date) return nothing;
        if (!shown->whole) return std::nullopt;
        if (asked.what != What::requested_time) return static_cast<Stamp>(shown->end);
        // A week and a month have the time of their first day with a bar, several days that of the first one that they
        // count. No page names the time of an evening alone.
        const bool several = asked.unit == two_days || asked.unit == three_days;
        const Day& first = days[several ? shown->first : rows[shown->begin].day];
        const bool known = first.counts && (!with_files || first.stamp() == first.opens());
        return known ? std::optional(first.opens()) : std::nullopt;
    }

    const std::vector<Special> specials_;
    std::vector<std::size_t> up_to_;  // the number of rows up to the end of each day
    std::array<std::vector<Period>, 5> periods_;
    std::array<std::vector<std::size_t>, 5> period_of_;
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::vector<Stamp>> reads;  // of each chart bar, in the order of what is asked

    Script(const Market& market, const char* hours, const std::vector<Asked>& asked) : market_(market), asked_(asked) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.kind.zone.name);
        set_syminfo_session(hours);
        for (const auto& one : asked) {
            const std::pair<Unit, bool> its{one.unit, one.ahead};
            const auto found = std::find(requests_.begin(), requests_.end(), its);
            request_of_.push_back(static_cast<std::size_t>(found - requests_.begin()));
            if (is_request(one.what) && found == requests_.end()) requests_.push_back(its);
        }
        given_.resize(requests_.size());
    }

    bool tell(const Market& market, File file, bool in_a_live_run) {
        // A live run can't see what follows a print. So it is told that they come.
        if (in_a_live_run && has_prints(market.fact)) set_syminfo_metadata("closing_prints", 1);
        bool taken = market.list.empty() || set_symbol_calendar(market.list);
        for (const int date : market.dates_off) taken = taken && add_session_holiday(yyyymmdd(date));
        for (const auto& [date, hours] : market.own_hours)
            taken = taken && add_session_correction(yyyymmdd(date), hours);
        for (const Unit unit : {one_day, week, month}) {
            if (file == no_file || (file != by_date && unit != one_day)) continue;
            const auto bars = market.file(unit, file != by_opening);
            taken = taken && set_native_security_feed(charts[unit], bars.data(), static_cast<int>(bars.size()));
        }
        return taken;
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < requests_.size(); ++id)
            register_security_eval(static_cast<int>(id), units[requests_[id].first], input_tf_, requests_[id].second,
                                   false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto request = static_cast<std::size_t>(id);
        if (!complete && !requests_[request].second) return;
        auto& given = given_[request];
        if (given.empty() || given.back().timestamp != bar.timestamp) given.push_back(bar);
        else given.back() = bar;
    }
    // On a chart within the day each bar is a row, and with the first one of a day the day before is over. Then the
    // script asks once more about the last days that are over. This is the opening of the first bar for which it gets
    // another answer than it got when its `unit` was over.
    Stamp changed(Unit unit) {
        const auto& rows = market_.rows;
        const auto* const now = market_.of(unit, rows[reads.size()].day);
        const std::string name = units[unit];
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        Stamp first = nothing;
        for (auto place = std::max<std::size_t>(ended_.size(), 8) - 8; place < ended_.size(); ++place) {
            const auto& row = rows[ended_[place]];
            const auto* const its = market_.of(unit, row.day);
            if (!its || its == now) continue;
            const std::array<Stamp, 3> answer{pine_time(row.from, name, "", "", chart, zone, hours),
                                              pine_time_close(row.from, name, "", "", chart, zone, hours),
                                              unit == one_day ? pine_time_tradingday_calendar(row.from) : 0};
            const auto [said, is_new] = said_.try_emplace({unit, ended_[place]}, answer);
            if (!is_new && said->second != answer && first == nothing) first = row.from;
        }
        return first;
    }
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        const double average = average_.compute(bar.close, bar.volume, time, zone, hours);
        const auto row = reads.size();
        const bool begins = row > 0 && row < market_.rows.size() && market_.rows[row].day != market_.rows[row - 1].day;
        if (begins) ended_.push_back(row - (market_.rows[row - 1].print ? 2 : 1));
        std::vector<Stamp> now;
        for (std::size_t place = 0; place < asked_.size(); ++place) {
            const auto& asked = asked_[place];
            const std::string unit = units[asked.unit];
            const std::vector<Bar> none;
            const auto& given = is_request(asked.what) ? given_[request_of_[place]] : none;
            const auto count = given.size();
            switch (asked.what) {
                case What::opening: now.push_back(pine_time(time, unit, "", "", chart, zone, hours)); break;
                case What::end: now.push_back(pine_time_close(time, unit, "", "", chart, zone, hours)); break;
                case What::next_bar: now.push_back(pine_time_offset(time, -1, "", "", "", 0, false)); break;
                case What::date: {
                    const auto date = pine_time_tradingday_calendar(time);
                    now.push_back(is_na(date) ? nothing : date / day_ms - before_january);
                    break;
                }
                case What::change:
                    now.push_back(!reads.empty() && tf_change(before_, time, unit, zone, hours) ? 1 : 0);
                    break;
                case What::first_bar: now.push_back(session_isfirstbar_ ? 1 : 0); break;
                case What::last_bar: now.push_back(session_islastbar_ ? 1 : 0); break;
                // Each row has a price of its own, so only the first one of a day is its own average.
                case What::average: now.push_back(average == bar.close ? 1 : 0); break;
                case What::kept: now.push_back(begins ? changed(asked.unit) : nothing); break;
                case What::requested_time: now.push_back(count ? given.back().timestamp : nothing); break;
                case What::requested_close:
                    now.push_back(count ? static_cast<Stamp>(given.back().close) : nothing);
                    break;
                case What::close_before:
                    now.push_back(count > 1 ? static_cast<Stamp>(given[count - 2].close) : nothing);
                    break;
                case What::bar_time: now.push_back(time); break;
                case What::bar_end: now.push_back(time_close()); break;
                case What::bar_open: now.push_back(static_cast<Stamp>(bar.open)); break;
                case What::bar_close: now.push_back(static_cast<Stamp>(bar.close)); break;
                case What::bar_volume: now.push_back(static_cast<Stamp>(bar.volume)); break;
                case What::bars: now.push_back(1); break;
            }
        }
        reads.push_back(now);
        before_ = time;
    }

    const Market& market_;
    const std::vector<Asked>& asked_;
    std::vector<std::pair<Unit, bool>> requests_;  // each unit, without lookahead or with it
    std::vector<std::size_t> request_of_;          // of each value that is asked
    std::vector<std::vector<Bar>> given_;          // by each request so far
    std::vector<std::size_t> ended_;               // the last row of each day that is over, a print not among them
    std::map<std::pair<Unit, std::size_t>, std::array<Stamp, 3>> said_;  // of these, as soon as each unit was over
    ta::VWAP average_;
    Stamp before_ = 0;
};

// A chart that a run makes from these bars, with the exchange's own ones beside it.
struct Chart {
    std::string name;
    std::optional<Unit> unit;  // none within the day
    std::vector<Bar> bars;
    std::string from, timeframe;
    File file;
    bool with_dates = false;  // whether these stamps are dates
    int lacks = nowhere;      // the chart has no bar for this date
};

// What a script has read on it, for a symbol with these hours.
struct Played {
    std::vector<std::vector<Stamp>> reads;
    std::string error;
};
Played play(const Market& market, const char* hours, const Chart& chart, bool in_a_live_run) {
    Script script(market, hours, what_a_script_reads(chart.unit));
    if (!script.tell(market, chart.file, in_a_live_run)) return {{}, "the run doesn't take what it is told"};
    const auto count = static_cast<int>(chart.bars.size());
    if (in_a_live_run) {
        auto next = market.history();
        bool goes_on = script.stream_begin(chart.bars.data(), static_cast<int>(next), chart.from, chart.timeframe);
        for (; goes_on && next < chart.bars.size(); ++next) goes_on = script.stream_push_bar(chart.bars[next]);
        if (!goes_on || !script.stream_end(false))
            return {{}, "the run stops in front of row " + std::to_string(next + 1) + " with '" + script.last_error()
                            + "'"};
    } else {
        script.run(chart.bars.data(), count, chart.from, chart.timeframe);
    }
    if (script.last_run_status() || !script.last_error().empty() || script.reads.empty())
        return {{}, "the run ends with '" + script.last_error() + "'"};
    return {std::move(script.reads), ""};
}

// A place inside the engine that answers one question about an instant.
struct Place {
    enum Question {
        its_date, trades, day_opens, day_ends, week_opens, week_ends, month_opens, month_ends,
        next_day, next_week, next_month
    };
    Question question;
    std::string name;
    std::function<Stamp(Stamp)> ask;
    bool may_be_silent = false;  // it answers for special dates alone
};
constexpr const char* questions[]{"the date", "whether it trades", "the day's opening", "the day's end",
                                  "the week's opening", "the week's end", "the month's opening", "the month's end",
                                  "the next day's opening", "the next week's opening", "the next month's opening"};

Stamp date_or_nothing(std::optional<std::int64_t> date) { return date ? *date - before_january : nothing; }

// These go by the text of the hours and know nothing of what the run is told.
std::vector<Place> places_of_the_text(const Zone& its_zone, const std::string& text,
                                      const native_calendar::SessionCalendar& hours,
                                      native_calendar::SessionDayMemo& memo) {
    static const auto day = *native_calendar::parse_timeframe("1D"),
                      week_long = *native_calendar::parse_timeframe("1W"),
                      month_long = *native_calendar::parse_timeframe("1M");
    const std::string zone = its_zone.name;
    const auto bar = [&hours](const native_calendar::Timeframe& tf, auto field) {
        return [&hours, tf, field](Stamp ms) {
            const auto found = native_calendar::interval_containing(hours, tf, ms);
            return found ? Stamp{(*found).*field} : nothing;
        };
    };
    using Interval = native_calendar::NativeInterval;
    const auto session_day = [&hours](auto of) {
        return [&hours, of](Stamp ms) {
            const auto found = native_calendar::session_day_at(hours, ms);
            return found ? of(*found) : nothing;
        };
    };
    using Session = native_calendar::NativeSessionDay;
    std::vector<Place> places{
        {Place::its_date, "session_day_ordinal()",
         [&hours](Stamp ms) { return date_or_nothing(native_calendar::session_day_ordinal(hours, ms)); }},
        {Place::its_date, "session_day_at()",
         session_day([](const Session& found) { return Stamp{found.ordinal} - before_january; })},
        {Place::its_date, "session_trading_day_index()",
         [zone, text](Stamp ms) {
             return internal::session_trading_day_index(ms, zone, text)
                 + internal::session_trading_date_shift_days(text) - before_january;
         }},
        {Place::its_date, "session_period_key()",
         [zone, text](Stamp ms) {
             return internal::session_period_key(ms, zone, text, CalendarPeriod::DAY) - before_january;
         }},
        {Place::trades, "in_session()",
         [&hours](Stamp ms) { return Stamp{native_calendar::in_session(hours, ms) ? 1 : 0}; }},
        {Place::trades, "session_trades_at()",
         [zone, text](Stamp ms) { return Stamp{session_trades_at(text, zone, ms) ? 1 : 0}; }},
        {Place::trades, "in_session_by_clock()",
         [&hours, &memo](Stamp ms) { return Stamp{native_calendar::in_session_by_clock(hours, ms, memo) ? 1 : 0}; }},
        {Place::day_opens, "interval_containing()", bar(day, &Interval::open_ms)},
        {Place::day_opens, "session_day_at()",
         session_day([](const Session& found) { return Stamp{found.origin_ms}; })},
        {Place::day_opens, "session_period_open_ms()",
         [zone, text](Stamp ms) { return session_period_open_ms(ms, zone, text, CalendarPeriod::DAY); }},
        {Place::day_ends, "interval_containing()", bar(day, &Interval::last_traded_close_ms)},
        {Place::day_ends, "session_day_at()", session_day([](const Session& found) {
             return found.spans.empty() ? nothing : Stamp{found.spans.back().second};
         })},
        {Place::day_ends, "session_period_last_traded_close_ms()",
         [zone, text](Stamp ms) {
             return session_period_last_traded_close_ms(ms, zone, text, CalendarPeriod::DAY);
         }},
        {Place::week_opens, "interval_containing()", bar(week_long, &Interval::open_ms)},
        {Place::week_opens, "session_period_open_ms()",
         [zone, text](Stamp ms) { return session_period_open_ms(ms, zone, text, CalendarPeriod::WEEK); }},
        {Place::month_opens, "interval_containing()", bar(month_long, &Interval::open_ms)},
        {Place::month_opens, "session_period_open_ms()",
         [zone, text](Stamp ms) { return session_period_open_ms(ms, zone, text, CalendarPeriod::MONTH); }},
        {Place::next_day, "interval_containing()", bar(day, &Interval::next_period_open_ms)},
        {Place::next_week, "interval_containing()", bar(week_long, &Interval::next_period_open_ms)},
        {Place::next_month, "interval_containing()", bar(month_long, &Interval::next_period_open_ms)},
    };
    // Only a text of several entries lists its dates.
    if (hours.dated()) {
        const auto by_clock = [its_zone](Stamp minutes) {
            return at(its_zone, static_cast<int>(minutes / 1440 - before_january),
                      static_cast<int>(minutes % 1440 / 60 * 100 + minutes % 60));
        };
        places.push_back({Place::its_date, "opened_day()", [&hours](Stamp ms) {
                              return native_calendar::opened_day(hours, ms).date - before_january;
                          }});
        places.push_back({Place::day_opens, "opened_day()", [&hours, by_clock](Stamp ms) {
                              return by_clock(native_calendar::opened_day(hours, ms).opens);
                          }});
        places.push_back({Place::day_ends, "opened_day()", [&hours, by_clock](Stamp ms) {
                              return by_clock(native_calendar::opened_day(hours, ms).closes);
                          }});
    }
    return places;
}

// The kernel's calendar knows the dates with hours of their own, by its memo, and none of the others.
std::vector<Place> places_of_the_kernel(const native_calendar::SessionCalendar& hours,
                                        native_calendar::SessionDayMemo& memo) {
    return {{Place::its_date, "session_day_ordinal() of the kernel",
             [&hours, &memo](Stamp ms) {
                 return date_or_nothing(native_calendar::session_day_ordinal(hours, ms, memo));
             }},
            {Place::trades, "in_session() of the kernel", [&hours, &memo](Stamp ms) {
                 return Stamp{native_calendar::in_session(hours, ms, memo) ? 1 : 0};
             }}};
}

// These know what the run is told, by the scope in force.
std::vector<Place> places_of_the_run(const Zone& its_zone, const std::string& text,
                                     const native_calendar::SessionCalendar& hours,
                                     const internal::TradingCalendarScope& scope) {
    using Scope = internal::TradingCalendarScope;
    const std::string zone = its_zone.name;
    const auto opening = [zone, text](CalendarPeriod period) {
        return [zone, text, period](Stamp ms) { return session_period_open_ms(ms, zone, text, period); };
    };
    const auto end = [zone, text](CalendarPeriod period) {
        return [zone, text, period](Stamp ms) { return session_period_last_traded_close_ms(ms, zone, text, period); };
    };
    return {
        {Place::its_date, "session_day_ordinal()",
         [&hours](Stamp ms) { return date_or_nothing(native_calendar::session_day_ordinal(hours, ms)); }},
        {Place::its_date, "session_period_key()",
         [zone, text](Stamp ms) {
             return internal::session_period_key(ms, zone, text, CalendarPeriod::DAY) - before_january;
         }},
        {Place::its_date, "corrected_day()",
         [zone, text](Stamp ms) {
             const auto found = Scope::corrected_day(ms, zone, text);
             return found ? Stamp{found->date} - before_january : nothing;
         },
         true},
        {Place::its_date, "date_in_force()",
         [zone, text](Stamp ms) { return Scope::date_in_force(ms, zone, text) - before_january; }},
        {Place::its_date, "held_trading_date()",
         [&scope](Stamp ms) { return date_or_nothing(scope.held_trading_date(ms)); }, true},
        {Place::trades, "session_trades_at()",
         [zone, text](Stamp ms) { return Stamp{session_trades_at(text, zone, ms) ? 1 : 0}; }},
        {Place::trades, "holds_chart_open()",
         [zone, text](Stamp ms) { return Stamp{Scope::holds_chart_open(ms, zone, text) ? 1 : 0}; }},
        {Place::day_opens, "session_period_open_ms()", opening(CalendarPeriod::DAY)},
        {Place::day_ends, "session_period_last_traded_close_ms()", end(CalendarPeriod::DAY)},
        {Place::week_opens, "session_period_open_ms()", opening(CalendarPeriod::WEEK)},
        {Place::week_ends, "session_period_last_traded_close_ms()", end(CalendarPeriod::WEEK)},
        {Place::month_opens, "session_period_open_ms()", opening(CalendarPeriod::MONTH)},
        {Place::month_ends, "session_period_last_traded_close_ms()", end(CalendarPeriod::MONTH)},
    };
}

using namespace calendar_answers;  // `known`, what is still wrong by its causes, and `counts`

struct Where {
    std::string market;  // as in `counts`
    const char* fact;
    std::string chart;
};

class Report {
public:
    // One value that is wrong on some bars, with the places of the text alone that have the same wrong answer.
    struct Wrong {
        std::size_t bars = 0, of = 0;
        std::string first;
        std::size_t looked_at = 0;                     // of these bars, by the places
        std::map<std::string, std::size_t> witnesses;  // on how many of those
    };

    explicit Report(bool each) : each_(each) {}

    void plays(const std::string& market) { played_.insert(market); }
    void compared() { ++compared_; }

    void tell(const Where& where, const std::string& asked, const Wrong& wrong) {
        if (!wrong.bars) return;
        ++values_;
        std::string by;
        for (const auto& [name, bars] : wrong.witnesses) {
            const bool on_all = bars == wrong.looked_at;
            ++(on_all ? witnesses_[name].first : witnesses_[name].second);
            by += (by.empty() ? "; the text alone gives it: " : ", ") + name
                + (on_all ? "" : " (" + std::to_string(bars) + " of " + std::to_string(wrong.looked_at) + ')');
        }
        const auto chart = std::string(where.fact) + ", " + where.chart;
        std::size_t place = 0;
        while (place < known.size() && !covers(known[place], where, asked)) ++place;
        if (place < known.size()) {
            auto& found = found_[{place, where.market}];
            for (auto* const sum : {&found.all, &found.charts[chart]}) {
                sum->first += 1;
                sum->second += wrong.bars;
            }
            for (const auto& [name, bars] : wrong.witnesses) found.witnesses[name] += bars == wrong.looked_at;
            if (!each_) return;
        } else {
            ok_ = false;
        }
        std::cerr << (place < known.size() ? "row " + std::to_string(known[place].number) + ' ' : "FAIL ")
                  << where.market << ", " << chart << ": " << asked << " is wrong on " << wrong.bars << " of "
                  << wrong.of << ", " << wrong.first << by << '\n';
    }

    // A run that ends too soon is a difference of its own.
    void stops(const Where& where, const std::string& why) { tell(where, "the whole run", {1, 1, why, 0, {}}); }

    void not_compared(const Where& where, const std::string& why) {
        ok_ = false;
        std::cerr << "NOT COMPARED " << where.market << ", " << where.fact << ", " << where.chart << ": " << why
                  << '\n';
    }

    // Prints for each row of `known` what it has covered, chart by chart, so that a mend shows where it helps.
    bool finish() {
        std::size_t rows = 0;
        for (std::size_t place = 0; place < known.size(); ++place)
            for (const auto& count : counts)
                if (count.row == known[place].number && played_.count(count.market)) {
                    ++rows;
                    hold_against(place, count);
                }
        std::cerr << compared_ << " charts compared, " << values_ << " values wrong, " << rows << " rows in the list\n";
        for (const auto& [name, tally] : witnesses_)
            std::cerr << "  the text alone, " << name << ": the same wrong answer on every bar of " << tally.first
                      << " values, on some bars of " << tally.second << '\n';
        return ok_;
    }

private:
    using Sum = std::pair<std::size_t, std::size_t>;  // values and bars
    struct Found {
        Sum all;
        std::map<std::string, Sum> charts;
        std::map<std::string, std::size_t> witnesses;  // of how many values on all of their bars
    };

    static bool covers(const Known& row, const Where& where, const std::string& asked) {
        const auto fits = [](std::string_view ones, const std::string& text) {
            for (std::size_t from = 0;; ++from) {
                const auto to = std::min(ones.find('|', from), ones.size());
                if (text.rfind(ones.substr(from, to - from), 0) == 0) return true;
                if (to == ones.size()) return false;
                from = to;
            }
        };
        const auto here = [&](const Count& one) { return one.row == row.number && one.market == where.market; };
        return std::any_of(counts.begin(), counts.end(), here) && fits(row.fact, where.fact)
            && fits(row.chart, where.chart) && fits(row.asked, asked);
    }

    void hold_against(std::size_t place, const Count& count) {
        const auto& found = found_[{place, count.market}];
        const auto [values, bars] = found.all;
        const bool same = values == count.values && bars == count.bars;
        ok_ = ok_ && same;
        const char* const todo = same                      ? ""
            : !values                                      ? ": take these hours out of `counts`"
            : values <= count.values && bars <= count.bars ? ": write the smaller numbers"
                                                           : ": something is worse than it was";
        std::cerr << (same ? "known, row " : "FAIL the list of what is known, row ") << known[place].number << ", "
                  << count.market << ": expected " << count.values << " values on " << count.bars << " bars, got "
                  << values << " on " << bars << todo << " (" << roots[known[place].root] << ": "
                  << known[place].reason << ")\n";
        for (const auto& [chart, sum] : found.charts)
            std::cerr << "    " << chart << ": " << sum.first << " on " << sum.second << '\n';
        for (const auto& [name, times] : found.witnesses)
            if (times) std::cerr << "    the text alone, " << name << ": the same in " << times << " values\n";
    }

    const bool each_;  // whether each value of a row of `known` is printed as well
    bool ok_ = true;
    std::set<std::string> played_;
    std::size_t compared_ = 0, values_ = 0;
    std::map<std::string, Sum> witnesses_;                          // on all bars of so many values, and on some
    std::map<std::pair<std::size_t, std::string>, Found> found_;  // by the row of `known` and the market
};

// The places that go by the text alone, asked where a script has got something wrong.
class Witnesses {
public:
    Witnesses(const Market& market, std::vector<Place> places)
        : market_(market), places_(std::move(places)),
          answers_(places_.size(), std::vector<std::optional<Stamp>>(market.rows.size())) {}

    // Counts those that give the same wrong answer on this row. The first bars are enough to know the place.
    void count(const Asked& asked, std::size_t row, Stamp right, Stamp got, Report::Wrong& wrong) {
        if (wrong.looked_at == 40) return;
        ++wrong.looked_at;
        if (got == nothing) return;
        for (std::size_t place = 0; place < places_.size(); ++place)
            if (says_so(place, asked, row, right, got))
                ++wrong.witnesses[places_[place].name + ", " + questions[places_[place].question]];
    }

private:
    Stamp answer(std::size_t place, std::size_t row) {
        auto& kept = answers_[place][row];
        if (!kept) kept = places_[place].ask(market_.rows[row].from);
        return *kept;
    }

    bool says_so(std::size_t place, const Asked& asked, std::size_t row, Stamp right, Stamp got) {
        const auto& rows = market_.rows;
        const auto question = places_[place].question;
        const auto closes = [&](std::size_t at) { return market_.days[rows[at].day].closes(); };
        switch (asked.what) {
            case What::opening:
            case What::requested_time:
            case What::bar_time:
                return (question == Place::day_opens || question == Place::week_opens || question == Place::month_opens)
                    && answer(place, row) == got;
            case What::end:
            case What::bar_end:
                return (question == Place::day_ends || question == Place::next_day || question == Place::next_week
                        || question == Place::next_month) && answer(place, row) == got;
            case What::date: return question == Place::its_date && answer(place, row) == got;
            case What::change:
                return asked.unit == one_day && row > 0 && question == Place::its_date
                    && (answer(place, row) != answer(place, row - 1)) == (got != 0);
            case What::requested_close: break;
            default: return false;
        }
        if (question != Place::day_ends || got < 1 || got > static_cast<Stamp>(rows.size())) return false;
        // A price names the row with which the day ends that is shown.
        const auto shown = static_cast<std::size_t>(got) - 1;
        if (asked.ahead) return answer(place, row) == rows[shown].to;
        if (got > right) return answer(place, shown) == rows[shown].to && closes(shown) > rows[shown].to;
        return answer(place, row) > rows[row].to && closes(row) <= rows[row].to;
    }

    const Market& market_;
    std::vector<Place> places_;
    std::vector<std::vector<std::optional<Stamp>>> answers_;  // of each place, for each row
};

// Compares what a script has got with what is right, value by value. `right` is empty where nobody has said it, and
// `row` is the one that stands for the bar.
template <class Right, class Got, class Row>
void compare(const Market& market, const Where& where, const std::vector<Asked>& asked, std::size_t bars,
             const Right& right, const Got& got, const Row& row, Witnesses& witnesses, Report& report) {
    for (std::size_t value = 0; value < asked.size(); ++value) {
        Report::Wrong wrong;
        for (std::size_t bar = 0; bar < bars; ++bar) {
            const std::optional<Stamp> expected = right(bar, value);
            if (!expected) continue;
            ++wrong.of;
            const Stamp found = got(bar, value);
            if (found == *expected) continue;
            if (!wrong.bars++)
                wrong.first = "first at " + when(market.kind.zone, market.rows[row(bar)].from) + ": expected "
                    + market.text(asked[value].what, *expected) + ", got " + market.text(asked[value].what, found);
            witnesses.count(asked[value], row(bar), *expected, found, wrong);
        }
        report.tell(where, asked[value].name, wrong);
    }
}

// The chart of the rows themselves. `twin`: the same for the other text of these hours. `finished`: the finished run of
// a live one.
void compare_rows(const Market& market, const Where& where, bool in_a_live_run, const Played& played,
                  const Played* twin, const Played* finished, Witnesses& witnesses, Report& report) {
    const auto& asked = what_a_script_reads(std::nullopt);
    const auto count = market.rows.size(), from = in_a_live_run ? market.history() : 0;
    for (const auto* const run : {&played, twin, finished})
        if (run && run->reads.size() != count)
            return report.stops(where, "expected " + std::to_string(count) + " bars, got "
                                           + std::to_string(run->reads.size()) + "; " + run->error);
    report.compared();
    const auto right = [&](std::size_t bar, std::size_t value) {
        if (bar < from) return std::optional<Stamp>();
        if (twin) return std::optional(twin->reads[bar][value]);
        const auto& [what, unit, ahead, name] = asked[value];
        const auto said = market.right_on(bar, asked[value], in_a_live_run);
        // Only a finished run knows whether a print follows, and by that which bar is the last one of its hours.
        const bool as_finished = finished && !ahead && (is_request(what) || is_time(what) || what == What::next_bar);
        return said || !as_finished ? said : std::optional(finished->reads[bar][value]);
    };
    const auto got = [&](std::size_t bar, std::size_t value) { return played.reads[bar][value]; };
    compare(market, where, asked, count, right, got, [](std::size_t bar) { return bar; }, witnesses, report);
}

// A chart of days or longer. Each bar that is expected is compared with the chart bar that holds its first row. Where
// the stamps are dates, nobody says here which times such a bar has. A daily bar that the run joins takes the stamp
// that the exchange's file has for it.
void compare_longer(const Market& market, const Where& where, const Chart& chart, const Played& played,
                    const Played* twin, Witnesses& witnesses, Report& report) {
    for (const auto* const run : {&played, twin})
        if (run && run->reads.empty()) return report.stops(where, "expected a chart, got none; " + run->error);
    report.compared();
    const auto& asked = what_a_script_reads(chart.unit);
    constexpr std::size_t open = 2, close = 3;  // among these values
    const auto first_row = [](const std::vector<Stamp>& bar) { return static_cast<std::size_t>(bar[open]) - 1; };

    struct Expected {
        std::size_t begin, end;  // of its rows
    };
    std::vector<Expected> bars;
    auto whole = market.whole_ones(*chart.unit);
    const auto missing = [&](const Market::Period* bar) { return market.holds(*bar, chart.lacks); };
    whole.erase(std::remove_if(whole.begin(), whole.end(), missing), whole.end());
    if (twin)
        for (const auto& bar : twin->reads) bars.push_back({first_row(bar), static_cast<std::size_t>(bar[close])});
    else
        for (const auto* const bar : whole) bars.push_back({bar->begin, bar->end});
    std::vector<std::size_t> found, begin_there;  // the chart bar of each one, and how many begin inside it
    std::size_t next = 0;
    for (const auto& bar : bars) {
        while (next < played.reads.size() && first_row(played.reads[next]) <= bar.begin) ++next;
        found.push_back(next ? next - 1 : 0);
        std::size_t behind = next;
        while (behind < played.reads.size() && first_row(played.reads[behind]) < bar.end) ++behind;
        begin_there.push_back(behind - next + (first_row(played.reads[found.back()]) == bar.begin ? 1 : 0));
    }
    const bool joined = chart.from != chart.timeframe;
    const auto right = [&](std::size_t bar, std::size_t value) {
        const auto& [what, unit, ahead, name] = asked[value];
        if (twin) return std::optional(twin->reads[bar][value]);
        if (chart.with_dates && is_time(what)) return std::optional<Stamp>();
        if (joined && what == What::bar_time && unit == one_day && chart.file == by_date) return std::optional<Stamp>();
        // On ready bars of a month a request can make no weeks from the days.
        if (!joined && unit == week && unit < *chart.unit && chart.file != by_date) return std::optional<Stamp>();
        return market.right_on(*whole[bar], whole.size() - 1 - bar, asked[value]);
    };
    const auto got = [&](std::size_t bar, std::size_t value) {
        return asked[value].what == What::bars ? static_cast<Stamp>(begin_there[bar]) : played.reads[found[bar]][value];
    };
    const auto row = [&](std::size_t bar) { return bars[bar].begin; };
    compare(market, where, asked, bars.size(), right, got, row, witnesses, report);
}

// Asks the places themselves: at the opening of each row and in the last moment of each piece. In between nobody
// trades, and there each place has a rule of its own.
struct Instant {
    Stamp ms;
    std::size_t day;
};

void compare_places(const Market& market, const Where& where, const std::vector<Instant>& instants,
                    const std::vector<Place>& places, const std::vector<Place>& twins, const char* knows,
                    Report& report) {
    const auto right_for = [&](Place::Question question, std::size_t day) -> Stamp {
        const auto &its_week = *market.of(week, day), &its_month = *market.of(month, day);
        switch (question) {
            case Place::its_date: return market.days[day].date;
            case Place::trades: return 1;
            case Place::day_opens: return market.days[day].opens();
            case Place::day_ends: return market.days[day].closes();
            case Place::week_opens: return market.days[its_week.first].opens();
            case Place::week_ends: return market.days[its_week.last].closes();
            case Place::month_opens: return market.days[its_month.first].opens();
            case Place::month_ends: return market.days[its_month.last].closes();
            default: return nothing;
        }
    };
    for (const auto& place : places) {
        // The next period opens with the next date of the hours, also with one on which nobody trades. And nobody has
        // told these places of a day off with which a week or a month begins.
        const bool quiet = market.fact == quiet_monday || market.fact == quiet_new_year;
        if (place.question >= Place::next_day) continue;
        if (quiet && (place.question == Place::week_opens || place.question == Place::month_opens)) continue;
        const auto same = std::find_if(twins.begin(), twins.end(), [&place](const Place& other) {
            return other.question == place.question && other.name == place.name;
        });
        // The other text of these hours has no such place.
        if (!twins.empty() && same == twins.end()) continue;
        const auto what = place.question == Place::its_date ? What::date
            : place.question == Place::trades               ? What::first_bar
                                                            : What::opening;
        Report::Wrong wrong;
        for (const auto& instant : instants) {
            const auto got = place.ask(instant.ms);
            if (got == nothing && place.may_be_silent && twins.empty()) continue;
            ++wrong.of;
            const Stamp right = twins.empty() ? right_for(place.question, instant.day) : same->ask(instant.ms);
            if (got == right || wrong.bars++) continue;
            wrong.first = "first at " + when(market.kind.zone, instant.ms) + ": expected " + market.text(what, right)
                + ", got " + market.text(what, got);
        }
        report.tell(where, std::string("inside: ") + place.name + knows + ", " + questions[place.question], wrong);
    }
}

// The kernel's places know the hours that a date has of its own, and those of the run what it is told as well. Only the
// rows of a run show a Saturday that nobody names, and no place is told of these here.
void ask_inside(const Market& market, const Where& where, const std::vector<Instant>& instants,
                const native_calendar::SessionCalendar& hours, const native_calendar::SessionCalendar* others,
                Report& report) {
    const auto& kind = market.kind;
    if (market.fact == quiet_saturday) return;
    const bool kernel_knows = market.fact != all_days && market.fact != lone_evening;
    // Two texts are asked one behind the other, each with a scope of its own, so their answers are kept.
    const auto ask = [&](const native_calendar::SessionCalendar& calendar, const char* text) {
        native_calendar::SessionDayMemo memo;
        SymInfo symbol;
        symbol.timezone = kind.zone.name;
        symbol.session = text;
        for (const int date : market.dates_off) symbol.session_holidays.push_back(yyyymmdd(date));
        for (const auto& [date, own] : market.own_hours) symbol.session_corrections.emplace_back(yyyymmdd(date), own);
        memo.own_hours(calendar, symbol.session_corrections);
        internal::EarlyOpenings openings;
        openings.hours = &calendar;
        openings.width_ms = kind.width * minute;
        internal::TradingCalendarScope::find_early_openings(symbol, market.bars.data(), market.bars.size(), openings);
        const internal::TradingCalendarScope scope(nullptr, market.list.empty() ? nullptr : &market.list, &symbol,
                                                   &openings);
        auto places = places_of_the_run(kind.zone, text, calendar, scope);
        if (kernel_knows)
            for (const auto& place : places_of_the_kernel(calendar, memo)) places.push_back(place);
        for (auto& place : places) {
            const auto answers = std::make_shared<std::map<Stamp, Stamp>>();
            for (const auto& instant : instants) answers->emplace(instant.ms, place.ask(instant.ms));
            place.ask = [answers](Stamp ms) { return answers->at(ms); };
        }
        return places;
    };
    compare_places(market, where, instants, ask(hours, kind.hours),
                   others ? ask(*others, kind.same_hours) : std::vector<Place>{}, "", report);
}

std::vector<Chart> charts_of(const Market& market, Way way) {
    const auto width = std::to_string(market.kind.width);
    std::vector<Chart> made;
    if (way != on_file)
        made.push_back({"a chart of hours", std::nullopt, market.bars, width, width, beside[way], false});
    if (way == live) return made;
    // On a chart of days or longer several days have an evening alone with the next date, and nobody asks that here.
    const bool alone = std::any_of(market.days.begin(), market.days.end(), [](const Day& day) { return !day.counts; });
    for (const Unit unit : {one_day, two_days, three_days, week, month}) {
        const std::string timeframe = charts[unit];
        if (way != on_file) {
            if (!alone || (unit != two_days && unit != three_days))
                made.push_back({timeframe, unit, market.bars, width, timeframe, beside[way], false});
            continue;
        }
        // Bars of several days tell nothing of the days in them without the file of these.
        const auto add = [&](bool with_dates, File file, int lacks = nowhere) {
            made.push_back({timeframe + (with_dates ? " by date" : " by opening") + ", beside it " + files[file]
                                + (lacks == nowhere ? "" : ", without the bar of " + name_of(lacks)),
                            unit, market.file(unit, with_dates, lacks), timeframe, timeframe, file, with_dates, lacks});
        };
        add(false, unit == one_day ? no_file : by_opening);
        add(true, by_date);
        if (unit == one_day) add(true, no_file);
        if (unit < week) add(false, by_date);
        // A chart can lack the bar in which a week or a month ends.
        if (market.fact == plain && (unit == two_days || unit == three_days))
            for (const int lacks : {26, 31}) add(false, by_date, lacks);
    }
    return made;
}

void check(const Kind& kind, Way way, const Happens& happens, Report& report) {
    const Market market(kind, happens, way == on_file || beside[way] != no_file);
    const auto parsed = [&kind](const char* text) {
        return native_calendar::parse_session(text, kind.zone.name, native_calendar::as_written);
    };
    const auto place = [&](const std::string& chart) { return Where{name(kind, way), facts[market.fact], chart}; };
    const auto hours = parsed(kind.hours), others = parsed(kind.same_hours ? kind.same_hours : kind.hours);
    if (!hours || !others) return report.not_compared(place("each chart"), "the hours can't be read");

    struct Runs {
        Chart chart;
        Played its;
        std::optional<Played> other, finished;  // for the other text of these hours, and the finished run of a live one
    };
    std::vector<Runs> runs;
    for (const auto& chart : charts_of(market, way)) {
        runs.push_back({chart, play(market, kind.hours, chart, way == live), std::nullopt, std::nullopt});
        if (kind.same_hours) runs.back().other = play(market, kind.same_hours, chart, way == live);
        else if (way == live) runs.back().finished = play(market, kind.hours, chart, false);
    }

    // One scope of a run holds what the calendar keeps for these questions.
    const tz_util::ZoneRestoreScope call;
    std::vector<Instant> instants;
    for (const auto& row : market.rows) {
        if (!market.days[row.day].counts || row.print) continue;
        instants.push_back({row.from, row.day});
        if (row.last) instants.push_back({row.to - 1, row.day});
    }
    {
        const internal::TradingCalendarScope untold(nullptr, nullptr, nullptr);
        native_calendar::SessionDayMemo memo, other_memo;
        const auto by_text = places_of_the_text(kind.zone, kind.hours, *hours, memo);
        Witnesses witnesses(market, by_text);
        const auto if_any = [](const std::optional<Played>& run) { return run ? &*run : nullptr; };
        for (const auto& [chart, its, other, finished] : runs) {
            const auto where = place(chart.name);
            if (chart.unit) compare_longer(market, where, chart, its, if_any(other), witnesses, report);
            else compare_rows(market, where, way == live, its, if_any(other), if_any(finished), witnesses, report);
        }
        // What goes by the text alone can't know that a date was special.
        if (way == rows_alone && market.fact == plain)
            compare_places(market, place("no chart"), instants, by_text,
                           kind.same_hours ? places_of_the_text(kind.zone, kind.same_hours, *others, other_memo)
                                           : std::vector<Place>{},
                           " by the text", report);
    }
    if (way == rows_alone)
        ask_inside(market, place("no chart"), instants, *hours, kind.same_hours ? &*others : nullptr, report);
}
}  // namespace

// Takes the name of a kind of hours, with a slash and the way in which it is asked. Without one everything is asked.
// The word `each` behind it prints every value that is wrong, also those of `known`.
int main(int count, char** words) {
    const std::string only = count > 1 ? words[1] : "";
    Report report(count > 2 && std::string_view(words[2]) == "each");
    bool found = false;
    for (const auto& kind : kinds)
        for (const Way way : ways_of(kind)) {
            if (!only.empty() && only != name(kind, way)) continue;
            found = true;
            report.plays(name(kind, way));
            for (const auto& happens : facts_of(kind))
                if (is_asked(kind, happens, way)) check(kind, way, happens, report);
        }
    if (!found) std::cerr << "FAIL no kind of hours and no way has this name\n";
    return report.finish() && found ? 0 : 1;
}
