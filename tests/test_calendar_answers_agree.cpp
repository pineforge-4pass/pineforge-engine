#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/engine_internal.hpp"
#include "../src/native_calendar_memo.hpp"
#include "../src/timezone.hpp"
#include "../src/trading_day.hpp"
#include "calendar_answers_known.hpp"

#include <algorithm>
#include <array>
#include <cmath>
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
#include <tuple>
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

// The price of a row is its number. A script's answer has it in ticks, a quarter each, so that a price of the
// exchange's own can lie one tick beside it.
constexpr Stamp ticks = 4;
Stamp in_ticks(double price) { return static_cast<Stamp>(std::llround(price * static_cast<double>(ticks))); }
constexpr double tick = 1.0 / static_cast<double>(ticks);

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
constexpr Zone new_york{"America/New_York", -300, Zone::american}, chicago{"America/Chicago", -360, Zone::american},
    berlin{"Europe/Berlin", 60, Zone::european},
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

// By this zone's clock, since the midnight that began 700 days before 31 December. No time here lies further back.
Stamp minutes_on(const Zone& zone, Stamp time) {
    const Stamp minutes = time / minute - before_january * 1440 + zone.ahead;
    return minutes + (is_summer(zone, minutes) ? 60 : 0) + 700 * 1440;
}
int date_at(const Zone& zone, Stamp time) { return static_cast<int>(minutes_on(zone, time) / 1440 - 700); }

std::string when(const Zone& zone, Stamp time) {
    const Stamp minutes = minutes_on(zone, time);
    if (minutes < 0) return std::to_string(time);
    return name_of(date_at(zone, time)) + ' ' + two(minutes / 60 % 24) + ':' + two(minutes % 60);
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
        without_a_row,   // several days count it all the same; without parts of its own it has the usual ones
        in_the_evening,  // behind its hours alone: several days leave it out
        on_file_alone,   // it is no trading date, but the exchange's file has a bar for it
    };
    int date;
    Parts parts = {};            // without any it is no trading date
    const char* told = nullptr;  // `off`, or hours of its own
    How how = as_a_day;
    std::set<std::size_t> idle = {};  // the places of those parts in which nobody trades
    // The exchange's own bar of this date, where it isn't as usual.
    enum Filed {
        as_it_trades,
        behind_its_first_part,  // stamped at the usual opening, on an evening on which nobody trades
        without_its_first_day,  // the file has lost the bar of the day before, whose trading comes first here
        flat,                   // the price of the day before, for a date without trading
        twice,                  // a flat one behind it, stamped at the usual opening: there the exchange settled
    };
    Filed filed = as_it_trades;
    bool open_times = false;  // nothing tells the run when this day opens and when it is over
};

// What happens, and what the run is told. Wednesday, 24 January, is off, or it ends early. Monday, 29 January, opens
// late, behind a Friday off. Friday, 9 February, is off, and some hours of it trade for Monday, the 12th. Saturday,
// 17 February, trades. From Thursday, 8 February, to the next Wednesday all days are off, and in another form from
// Tuesday, the 6th, which has traded by night alone. Monday, 12 February, or the first day of the year is off and
// nobody says so. Each Friday ends with a bar that opens at its close and has a single price, the print there, and so
// does the day in front of Wednesday, 14 February, if this one is off. The data end on another day of their last week.
// Thursday, 25 January, opens on Tuesday's evening, for the Wednesday is off. Monday, 12 February, opens on the evening
// of a Friday off, and nobody trades then. The weekend in front of the year's first day has no trading. The week from
// 12 February on is off as a whole, or the year's first day. Nobody trades on Tuesday, 6 February, and nobody names it,
// though the run is told of another day off. Nobody names Friday, 9 February, whose evening counts for Monday, and in
// another form nobody names the Friday before it either. That one lies behind a day that ends two days and three, so a
// bar on file that goes to the wrong ones shows. Each day ends with a print, or each part of it does, and the run is
// told that they come. The night of Monday, 12 February, lies on Friday's evening, where all others lie on the evening
// right before the day.
//
// The others are of the exchange's own days, and the run is told nothing. "A date that the exchange's file passes over
// has no day: what trades on it belongs to the next one that the file has." So it is with Monday, 12 February, with
// Thursday and Friday before it, and with the evening of a day off. A date that the file has is a day if somebody
// trades on it, and also without trading if the hours name it and nobody has told that it is off.
enum Fact {
    plain, day_off, quiet_day, lone_evening, short_day, late_day, for_monday, quiet_saturday, saturday, all_days,
    lone_night, week_off, quiet_monday, quiet_new_year, prints, until_wednesday, until_thursday, print_ahead,
    far_evening, idle_evening, idle_weekend, empty_week, new_year_off, lost_day, quiet_friday, quiet_fridays,
    day_prints, part_prints, friday_evening,
    monday_for_tuesday, two_for_monday, night_for_tuesday, evening_ahead, night_and_day_ahead, night_passed_over,
    lost_bar, lost_bar_at_openings, saturday_on_file, hour_on_sunday, day_off_on_file, evening_on_file,
    flat_day_off, flat_day, flat_saturday,
    two_bars,    // a day behind a day off that TradingView didn't know has two of them on its own file
    own_closes,  // such as those of an auction: each bar on file closes a tick beside the day's last row
    own_prices,  // all prices of a bar on file lie beside those of its rows, and it has ten times their volume
    named_evening_ahead, named_night_for_tuesday  // the same as above, but the run is told of the day off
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
                              "a weekend without trading", "a week without any trading",
                              "a year that begins with a named day off", "a date without a bar beside a named day off",
                              "a Friday off that nobody names, behind an evening for Monday",
                              "two Fridays off that nobody names, each behind an evening for Monday",
                              "a print at each close, also of half days", "a print at each close and each break",
                              "a Monday whose night lies on Friday's evening",
                              "a Monday off that trades for Tuesday", "two days off in a row that trade for Monday",
                              "a Monday off whose night trades for Tuesday", "a day off behind an evening of trading",
                              "a day off that trades by night and by day for the next one",
                              "a night alone that the file passes over", "a bar that the file has lost",
                              "a bar that a file of openings has lost", "a Saturday with a bar on file",
                              "an hour on a Sunday with a bar on file", "a day off that trades and has a bar on file",
                              "an evening of a day off that has a bar on file", "a flat bar on file for a day off",
                              "a flat bar on file for a weekday without trading",
                              "a flat bar on file for a Saturday without trading",
                              "two bars on file for one date", "closes of the exchange's own",
                              "prices and volumes of the exchange's own",
                              "a named day off behind an evening of trading",
                              "a named Monday off whose night trades for Tuesday"};
struct Happens {
    Fact fact;
    std::vector<Special> dates;
    int passed_over = nowhere;  // the first date on which somebody trades and that the exchange's days pass over
};
using Facts = std::vector<Happens>;

// In which ways hours are asked (Way).
enum Reach { on_rows, in_live_runs, on_ready_charts, in_every_way, with_prints_alone, by_a_text_alone };

struct Kind {
    const char *name, *hours;
    Zone zone;
    int width;  // of a row, in minutes
    Parts (*usual)(int date);
    Facts facts;  // of its own, those of `shared` come behind them
    Reach reach = on_rows;
    const char* same_hours = nullptr;  // another text that says the same
    Facts of_files = {};               // what only the exchange's own days tell
    Facts of_others = {};              // what happens where it is another symbol than the chart's
};

// What happens on all hours that have a weekend, where they don't say it for themselves.
const Facts shared{{day_off, {{24, {}, off}}},
                   {quiet_day, {{24, {}, nullptr}}},
                   {quiet_monday, {{43, {}, nullptr}}},
                   {quiet_new_year, {{1, {}, nullptr}}},
                   {all_days, {{24, {}, nullptr}}},
                   {week_off, {{39, {}, off}, {40, {}, off}, {43, {}, off}, {44, {}, off}, {45, {}, off}}},
                   {empty_week, {{43, {}, off}, {44, {}, off}, {45, {}, off}, {46, {}, off}, {47, {}, off}}},
                   {new_year_off, {{1, {}, off}}},
                   // "Name the days off, and a weekday that is missing and isn't among them, such as one lost to a
                   // storm, counts, as on TradingView" (docs/pages/timeframes.md, on `2D` and `3D`).
                   {lost_day, {{24, {}, off}, {37, {}, nullptr, Special::without_a_row}}}};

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
    {quiet_friday, {{40}, {43, {{-4, 1500, 2900}, {0, 845, 1345}}}}},
    {quiet_fridays, {{33}, {36, {{-4, 1500, 2900}, {0, 845, 1345}}}, {40}, {43, {{-4, 1500, 2900}, {0, 845, 1345}}}}},
    {until_wednesday, {}},
    {until_thursday, {}}};
const Facts nights_on_file{
    {night_for_tuesday, {{43}, {44, {{-4, 1500, 2900}, {0, 845, 1345}}}}, 43},
    {evening_ahead, {{24}, {25, {{-2, 1500, 2900}, {0, 845, 1345}}}}, 24},
    {night_and_day_ahead, {{24}, {25, {{-2, 1500, 2900}, {-1, 845, 1345}, {-1, 1500, 2900}, {0, 845, 1345}}}}, 24},
    {two_for_monday, {{39}, {40}, {43, {{-5, 1500, 2900}, {-4, 845, 1345}, {-4, 1500, 2900}, {-3, 845, 1345},
                                        {-3, 1500, 2900}, {0, 845, 1345}}}}, 39},
    {night_passed_over, {{39}, {40}, {43}, {44}, {45},
                         {46, {{-8, 1500, 2900}, {0, 845, 1345}}, nullptr, Special::as_a_day, {},
                          Special::behind_its_first_part}}, 39},
    {lost_bar, {{43}, {44, {{-4, 1500, 2900}, {-1, 845, 1345}, {-1, 1500, 2900}, {0, 845, 1345}}, nullptr,
                       Special::as_a_day, {}, Special::without_its_first_day}}, 43},
    {lost_bar_at_openings, {}, 43},
    {saturday_on_file, {{48, {{-1, 1500, 2900}, {0, 845, 1345}}}, {50, {{-2, 1500, 2900}, {0, 845, 1345}}}}},
    {day_off_on_file, {{24, {{-1, 1500, 2900}, {0, 845, 1145}}, off, Special::as_a_day, {}, Special::as_it_trades,
                        true}}},
    {evening_on_file, {{37, {{-1, 1500, 2900}}, off, Special::as_a_day, {}, Special::as_it_trades, true}, {38, {}, off},
                       {39, {}, off}, {40, {}, off}, {43, {}, off}, {44, {}, off}, {45, {}, off}}},
    {flat_day_off, {{24, {{-1, 1500, 2900}, {0, 845, 1345}}, off, Special::on_file_alone, {}, Special::flat}}},
    {flat_day, {{24, {{-1, 1500, 2900}, {0, 845, 1345}}, nullptr, Special::without_a_row, {}, Special::flat}}},
    {flat_saturday, {{48, {{0, 845, 1345}}, nullptr, Special::on_file_alone, {}, Special::flat}}},
    {two_bars, {{24}, {25, {{-2, 1500, 2900}, {0, 845, 1345}}, nullptr, Special::as_a_day, {}, Special::twice}}},
    {own_closes, {{24, {}, off}}},
    {own_prices, {{24, {}, off}}}};
const Facts nights_of_others{
    {plain, {}},
    {evening_ahead, {{24}, {25, {{-2, 1500, 2900}, {0, 845, 1345}}}}, 24},
    {named_evening_ahead, {{24, {}, off}, {25, {{-2, 1500, 2900}, {0, 845, 1345}}}}},
    {night_for_tuesday, {{43}, {44, {{-4, 1500, 2900}, {0, 845, 1345}}}}, 43},
    {named_night_for_tuesday, {{43, {}, off}, {44, {{-4, 1500, 2900}, {0, 845, 1345}}}}}};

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
// The same where these hours begin on 22 January: the weekend without trading is the next one.
Facts beside_later_weekends() {
    auto facts = beside_weekends;
    for (auto& special : facts.back().dates) special.date = 29;
    return facts;
}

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

Parts united(int date) {
    return weekdays(date, {{-1, 1500, 2900}, {0, 900, 1400}}, {{-3, 1500, 2900}, {0, 900, 1400}});
}
Parts with_a_noon(int date) { return weekdays(date, {{0, 930, 1200}, {0, 1300, 1600}}); }
Parts every_hour(int) { return {{0, 0, 2400}}; }

const std::vector<Kind> kinds{
    // The first ones have a night of their own: in one entry, by weekday as on TradingView, and with the day first.
    {"night", "1500-0500,0845-1345:23456", kuala_lumpur, 60, night, beside_nights, in_every_way, nullptr,
     nights_on_file, nights_of_others},
    {"weekday_nights", "1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2", kuala_lumpur, 60, night, beside_nights,
     in_every_way, nullptr, nights_on_file, nights_of_others},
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
     in_every_way, nullptr,
     {{monday_for_tuesday, {{43}, {44, {{-1, 930, 1200}, {0, 930, 1600}}}}, 43},
      {two_for_monday, {{39}, {40}, {43, {{-4, 930, 1200}, {-3, 930, 1200}, {0, 930, 1600}}}}, 39},
      {lost_bar, {{43}, {44, {{-1, 930, 1600}, {0, 930, 1600}}, nullptr, Special::as_a_day, {},
                         Special::without_its_first_day}}, 43},
      {lost_bar_at_openings, {}, 43},
      {hour_on_sunday, {{49, {{0, 1330, 1430}}, nullptr, Special::as_a_day, {}, Special::as_it_trades, true}}},
      {day_off_on_file, {{24, {{0, 930, 1300}}, off, Special::as_a_day, {}, Special::as_it_trades, true}}},
      {evening_on_file, {{24, {{0, 1800, 1900}}, off, Special::as_a_day, {}, Special::as_it_trades, true}}},
      {flat_day_off, {{24, {{0, 930, 1600}}, off, Special::on_file_alone, {}, Special::flat}}},
      {flat_day, {{24, {{0, 930, 1600}}, nullptr, Special::without_a_row, {}, Special::flat}}},
      {flat_saturday, {{48, {{0, 930, 1600}}, nullptr, Special::on_file_alone, {}, Special::flat}}},
      {own_closes, {{24, {}, off}}},
      {own_prices, {{24, {}, off}}}}},
    {"clock", "24x7", utc, 60, every_hour, {{quiet_day, {{24, {{0, 0, 2400}}, nullptr, Special::without_a_row}}}},
     on_ready_charts},
    {"joined", "1800-1700:23456", new_york, 60, [](int date) { return weekdays(date, {{-1, 1800, 4100}}); },
     {{lone_evening, {{24, {}, off}, {25, {{-2, 1800, 2200}, {-1, 1800, 4100}}}}},
      {short_day, {{24, {{-1, 1800, 3900}}, "1800-1500"}}},
      {late_day, {{26, {}, off}, {29, {{-1, 2200, 4100}}, "2200-1700"}}},
      {for_monday, {{40, {}, off}, {43, {{-4, 1800, 3600}, {-1, 1800, 4100}}, "1800F4-1200F3,1800-1700"}}},
      // "With `1700-1600:23456` the bars from Friday 17:00 to Saturday 16:00 are Saturday's day" (docs/pages/mtf.md).
      {quiet_saturday, {{48, {{-1, 1800, 4100}}}}},
      {saturday, {{48, {{-1, 1800, 4100}}, "1800-1700"}}},
      {all_days, {{24, {}}, {48, {{-1, 1800, 4100}}}}}},
     on_ready_charts, nullptr,
     {{monday_for_tuesday, {{43}, {44, {{-2, 1800, 3600}, {-1, 1800, 4100}}}}, 43},
      {two_for_monday, {{39}, {40}, {43, {{-5, 1800, 3600}, {-4, 1800, 3600}, {-1, 1800, 4100}}}}, 39},
      {lost_bar, {{43}, {44, {{-2, 1800, 4100}, {-1, 1800, 4100}}, nullptr, Special::as_a_day, {},
                         Special::without_its_first_day}}, 43},
      {lost_bar_at_openings, {}, 43},
      {day_off_on_file, {{24, {{-1, 1800, 3600}}, off, Special::as_a_day, {}, Special::as_it_trades, true}}},
      {flat_day_off, {{24, {{-1, 1800, 4100}}, off, Special::on_file_alone, {}, Special::flat}}},
      {flat_day, {{24, {{-1, 1800, 4100}}, nullptr, Special::without_a_row, {}, Special::flat}}},
      {flat_saturday, {{48, {{-1, 1800, 4100}}, nullptr, Special::on_file_alone, {}, Special::flat}}},
      {own_closes, {{24, {}, off}}},
      {own_prices, {{24, {}, off}}}},
     // "Where each day is stamped at its opening, a day off moves nothing, and nothing warns" (docs/pages/mtf.md).
     {{plain, {}}, {quiet_day, {{24}}}, {day_off, {{24, {}, off}}}}},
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
                  {50, {{-2, 1900, 2300}, {-1, 1000, 1900}, {0, 700, 1830}}}}},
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
     [](int date) { return date < 22 ? weekdays(date, {{0, 900, 1700}}) : ahead(date); }, beside_later_weekends()},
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
    // A `U` joins the night to the day behind it: the count of the bars goes on over the break. A Monday's night is on
    // Friday's evening here, too. And the same with the day written first.
    {"united", "1500-0500U0900-1400:23456", kuala_lumpur, 60, united, {{day_off, {{24, {}, off}}}}, in_live_runs},
    {"united_behind", "0900-1400U1500-0500:23456", kuala_lumpur, 60, united, {{day_off, {{24, {}, off}}}},
     in_live_runs, "1500-0500U0900-1400:23456"},
    // An evening that ends before midnight and stands behind the day belongs to the same date.
    {"evening_behind", "0845-1345,2100-2300:23456", kuala_lumpur, 60,
     [](int date) { return weekdays(date, {{0, 845, 1345}, {0, 2100, 2300}}); }, {}},
    // A night in front of each day, and no days are named, in one entry and in two: "Friday's evening and Sunday's are
    // then both open" (docs/pages/report-schema.md). A Monday's night lies on Sunday's here, but for one of them.
    {"unnamed", "1500-0500,0845-1345", kuala_lumpur, 60,
     [](int date) { return weekdays(date, {{-1, 1500, 2900}, {0, 845, 1345}}); },
     {{friday_evening, {{43, {{-3, 1500, 2900}, {0, 845, 1345}}}}}}},
    {"unnamed_entries", "1500-0500,0845-1345#20290122/1500-0500,0845-1245", kuala_lumpur, 60,
     [](int date) { return weekdays(date, {{-1, 1500, 2900}, {0, 845, date < 22 ? 1345 : 1245}}); },
     {{friday_evening, {{43, {{-3, 1500, 2900}, {0, 845, 1245}}}}}}},
    // With prints. The last one has a Monday's night on Sunday's evening, which only its rows show.
    {"noon", "0930-1200,1300-1600:23456", kuala_lumpur, 15, with_a_noon,
     {{day_prints, {{24, {{0, 930, 1200}}, "0930-1200"}, {44, {{0, 930, 1200}}, "0930-1200"}}}}, with_prints_alone},
    {"united_noon", "0930-1200U1300-1600:23456", kuala_lumpur, 15, with_a_noon, {{part_prints, {}}}, with_prints_alone},
    {"sunday_night", "1900-0745,0830-1320:23456", chicago, 5,
     [](int date) { return weekdays(date, {{-1, 1900, 3145}, {0, 830, 1320}}); }, {{part_prints, {}}},
     with_prints_alone},
    // Hours that a script names itself, on a chart round the clock and on one with a night.
    {"own_hours", "24x7", utc, 60, every_hour, {{plain, {}}}, by_a_text_alone},
    {"own_hours_by_night", "1500-0500,0900-1400:23456", kuala_lumpur, 60, united, {{plain, {}}}, by_a_text_alone},
};

// Whether hours with a night in front of the day name no days, so that a Monday's can lie on Friday's evening or on
// Sunday's. 2 January is a Tuesday.
bool leaves_evenings_open(const Kind& kind) {
    return kind.usual(2).front().day < 0 && std::string_view(kind.hours).find(':') == std::string_view::npos;
}

// The exchange's own bars beside a chart: none, or those of days, stamped where they open or where they close, at times
// with the weeks and months beside them, stamped at midnight in UTC of their first trading dates. Or all are so.
enum File { no_file, by_opening, by_date, by_close, days_by_opening };
constexpr const char* files[]{"nothing", "days by opening", "all by date", "days by close",
                              "days by opening and the others by date"};
constexpr bool has_weeks(File file) { return file == by_date || file == days_by_opening; }
// How the bars of a unit are stamped there: one of the first three.
constexpr File stamps(File file, bool days) {
    return file == days_by_opening ? (days ? by_opening : by_date) : file;
}

// How a market comes to a script. The chart is one of rows within the day, or the run joins its bars from them, with
// nothing beside it or with the exchange's own bars. Or these are the chart itself. Or the rows from 5 February on come
// one by one in a live run. Then come the facts that only the exchange's own days tell, with all of their files. Then
// the market is another symbol than the chart's. Then it has prints at its closes, and three and four hours are
// requested, finished and live. In the last way the script asks by hours of its own.
enum Way { rows_alone, days_beside, all_beside, on_file, live, told_by_file, other_symbol, with_prints, by_a_text };
constexpr const char* ways[]{"rows", "days_beside", "all_beside", "on_file", "live", "told_by_file", "other_symbol",
                             "prints", "text"};
constexpr File beside[]{no_file, by_opening, by_date, no_file, no_file, no_file, by_opening, no_file, no_file};
constexpr int live_from = 36;  // 5 February

std::string name(const Kind& kind, Way way) { return std::string(kind.name) + '/' + ways[way]; }

std::vector<Way> ways_of(const Kind& kind) {
    if (kind.reach == with_prints_alone) return {with_prints};
    if (kind.reach == by_a_text_alone) return {by_a_text};
    std::vector<Way> its{rows_alone};
    if (kind.reach == in_every_way) its.insert(its.end(), {days_beside, all_beside});
    if (kind.reach == on_ready_charts || kind.reach == in_every_way) its.push_back(on_file);
    if (kind.reach == in_live_runs || kind.reach == in_every_way) its.push_back(live);
    if (!kind.of_files.empty()) its.push_back(told_by_file);
    if (!kind.of_others.empty()) its.push_back(other_symbol);
    return its;
}

Facts facts_of(const Kind& kind, Way way) {
    if (way == told_by_file) return kind.of_files;
    if (way == other_symbol) return kind.of_others;
    if (way == with_prints || way == by_a_text) return kind.facts;
    auto all = kind.facts;
    if (all.size() > 1)
        for (const auto& one : shared)
            if (std::none_of(all.begin(), all.end(), [&](const Happens& own) { return own.fact == one.fact; }))
                all.push_back(one);
    all.insert(all.begin(), {plain, {}});
    return all;
}

constexpr bool prints_each_day(Fact fact) { return fact == day_prints || fact == part_prints; }
constexpr bool has_prints(Fact fact) { return fact == prints || fact == print_ahead || prints_each_day(fact); }

// Whether a script can know what is right there. No page says what the exchange's own bars and an evening alone have to
// do with each other, nor what they do with a print. A live run knows of a date only what it is told.
bool is_asked(const Kind& kind, const Happens& happens, Way way) {
    if (way == rows_alone || way >= told_by_file) return true;
    const auto is_one_of = [&](std::initializer_list<Fact> ones) {
        return std::find(ones.begin(), ones.end(), happens.fact) != ones.end();
    };
    const auto alone = [](const Special& one) { return one.how == Special::in_the_evening; };
    if (std::any_of(happens.dates.begin(), happens.dates.end(), alone)) return false;
    if (way == live)
        return !is_one_of({quiet_day, quiet_monday, quiet_new_year, quiet_friday, quiet_fridays, quiet_saturday,
                           lone_evening, lost_day});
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
    bool usual = true;       // whether it is a day like all others of its weekday
    bool goes_on = false;    // whether a chart of days or longer counts it for the next one (DaysBy)
    bool open_times = false, flat = false;  // as in Special
    std::size_t rows = 0;    // how many there are in front of what the exchange's own bar of it holds
    Stamp stamp = 0;         // where the exchange stamps this bar
    std::optional<Stamp> second = std::nullopt;  // and a flat one behind it, if it has two
    Stamp opens() const { return pieces.front().from; }
    Stamp closes() const { return pieces.back().to; }
};

enum Unit { one_day, two_days, three_days, week, two_weeks, month, one_hour, three_hours, four_hours };
constexpr Unit all_units[]{one_day, two_days, three_days, week, two_weeks, month};  // of a day or longer
constexpr const char* units[]{"D", "2D", "3D", "W", "2W", "M", "60", "180", "240"};
constexpr const char* charts[]{"1D", "2D", "3D", "1W", "2W", "1M"};
constexpr std::size_t count_of_units = std::size(all_units);

enum class What {
    opening, end, next_bar, date, change, first_bar, last_bar, average, kept,
    requested_time, requested_close, close_before, requested_open, requested_high, requested_low, requested_volume,
    // of a chart bar of a day or longer
    bar_time, bar_end, bar_open, bar_close, bar_volume, bars
};
struct Asked {
    What what;
    Unit unit;
    bool ahead;  // with lookahead
    std::string name;
    std::string hours = {};  // those that the script names itself
};
constexpr bool is_request(What what) { return What::requested_time <= what && what <= What::requested_volume; }
constexpr bool is_time(What what) {
    return what == What::opening || what == What::end || what == What::bar_time || what == What::bar_end;
}

std::string in(const char* before, Unit unit) { return std::string(before) + "(\"" + units[unit] + "\")"; }

std::vector<Asked> list_what_a_script_reads() {
    std::vector<Asked> asked;
    for (const Unit unit : all_units) {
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
    for (const Unit unit : all_units)
        asked.push_back({What::kept, unit, false, std::string("what was said of a ") + units[unit] + " that is over"});
    for (const Unit unit : all_units)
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
    for (const Unit unit : all_units) {
        const bool several = unit == two_days || unit == three_days;
        if (several && chart != one_day) continue;
        if (unit == two_weeks && chart == month) continue;
        if (unit > chart) {
            asked.push_back({What::opening, unit, false, in("time", unit)});
            asked.push_back({What::end, unit, false, in("time_close", unit)});
        }
        asked.push_back({What::requested_close, unit, false, in("request", unit) + ", close"});
        if (unit < chart) continue;
        asked.push_back({What::requested_close, unit, true, in("request", unit) + " with lookahead, close"});
        asked.push_back({What::close_before, unit, true, in("request", unit) + " with lookahead, close[1]"});
    }
    return asked;
}

// What a script reads on each bar of a chart within the day, or of one of days or longer, in this order.
const std::vector<Asked>& what_a_script_reads(std::optional<Unit> chart) {
    static const auto within_the_day = list_what_a_script_reads();
    static const auto longer = [] {
        std::array<std::vector<Asked>, count_of_units> lists;
        for (const Unit unit : all_units) lists[unit] = list_what_a_longer_bar_tells(unit);
        return lists;
    }();
    return chart ? longer[*chart] : within_the_day;
}

// Where hours have a night in front of the day, a Saturday with a bar of its own on file counts in two ways.
// By the file, for the requests: "The exchange's own daily bars [...] say it for the requests beside them: [...] with
// one the date is a day of its own."
// By a chart of days or longer it is Monday's. If the run joins the chart, "one bar runs from Friday's evening to
// Monday's close, it has Monday's date, and the new week and the new month open with it". The file changes this only
// "on hours that name no days", and the ones here name theirs. A ready chart of days has a bar for each of the two
// dates, and "each of the two closes on its own date". "But the date is still Monday's: `time_tradingday`, `2D`, the
// week and the month count the Saturday's bar with Monday" (docs/pages/mtf.md).
// So does the evening of a day off that the run was told of. "A market can trade the night in front of a day off. Then
// it counts for the next day that trades, and this day opens there. The run's own bars show it, those shorter than a
// day by where they lie and longer ones by their stamps." But "the exchange's own daily bars" beside the chart "can say
// it as well: a day off that trades is a trading date like the others if it has a bar of its own there"
// (docs/pages/timeframes.md).
enum DaysBy { by_file, by_chart };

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
    const int passed_over;  // as in Happens
    std::vector<Day> days;  // they begin well before the rows and go on behind them
    std::vector<Row> rows;
    std::vector<Bar> bars;  // the price of each one is its number
    // What the run is told: the dates that are off, those with hours of their own, or all trading days.
    std::vector<int> dates_off;
    std::vector<std::pair<int, const char*>> own_hours;
    SessionDates list;

    Market(const Kind& hours, const Happens& happens, bool beside_files)
        : kind(hours), fact(happens.fact), with_files(beside_files),
          until(fact == until_wednesday   ? last_date - 2
                    : fact == until_thursday ? last_date - 1
                    : fact == part_prints    ? live_from + 11  // rows of five minutes are many
                                             : last_date),
          passed_over(happens.passed_over), specials_(happens.dates) {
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
        for (const DaysBy by : {by_file, by_chart})
            for (const Unit unit : all_units) find_periods(unit, by);
    }

    // None for a date that this unit doesn't count.
    const Period* of(Unit unit, std::size_t day, DaysBy by = by_file) const {
        const auto place = period_of_[by][unit][day];
        return place == none ? nullptr : &periods_[by][unit][place];
    }

    // Those with trading that the data don't cut.
    std::vector<const Period*> whole_ones(Unit unit, DaysBy by = by_file) const {
        std::vector<const Period*> found;
        for (const auto& period : periods_[by][unit])
            if (period.whole && period.begin < period.end && days[period.last].date <= until) found.push_back(&period);
        return found;
    }

    bool holds(const Period& period, int date) const {
        return days[period.first].date <= date && date <= days[period.last].date;
    }

    // The exchange's own bars, stamped so, without the one that holds the date `lacks`.
    std::vector<Bar> file(Unit unit, File stamped, int lacks = nowhere) const {
        std::vector<Bar> made;
        // One without rows is flat: it has the last price in front of it and no volume.
        const auto add = [&](const Day& day, int date, std::size_t begin, std::size_t end, Stamp closes) {
            const auto first = static_cast<double>(std::min(begin + 1, end));
            const auto last = static_cast<double>(end) + (fact == own_closes ? tick : 0);
            made.push_back({first, last, first, last, static_cast<double>(end - begin),
                            stamped == by_date ? (before_january + date) * day_ms
                                : stamped == by_close ? closes : day.stamp});
        };
        auto alone = on_file_alone_.begin();
        for (const auto& period : periods_[by_file][unit]) {
            const Day& day = days[period.first];
            for (; unit == one_day && alone != on_file_alone_.end() && alone->date < day.date; ++alone)
                add(*alone, alone->date, alone->rows, alone->rows, alone->closes());
            const bool flat = unit == one_day && day.flat, lost = day.rows > period.begin;
            if ((period.begin == period.end && !flat) || holds(period, lacks)) continue;
            // A week and a month still have the date whose own bar the file has lost.
            if (unit == one_day) add(day, day.date, day.rows, period.end, day.closes());
            else add(day, day.date - (lost ? 1 : 0), period.begin, period.end, days[period.last].closes());
            if (fact == own_prices) {
                const auto stamp = made.back().timestamp;
                made.back() = of_the_exchange(period);
                made.back().timestamp = stamp;
            }
            const auto beside_it = made.back().close + tick;
            if (unit == one_day && day.second)
                made.push_back({beside_it, beside_it, beside_it, beside_it, 0, *day.second});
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
        const bool ends = place + 1 == rows.size() || rows[place + 1].day != row.day;
        // Beside a file of openings that has lost a bar a requested close alone says something (compare_rows). And
        // nobody says what the script's own words make of a night alone that the file gives to a day behind many days
        // off.
        if (fact == lost_bar_at_openings && (asked.what != What::requested_close || asked.ahead)) return std::nullopt;
        if (fact == night_passed_over && !day.usual && !is_request(asked.what)) return std::nullopt;
        if (fact == two_bars) return beside_two_bars(row, ends, asked);
        switch (asked.what) {
            case What::opening:
                return known && knows_opening(asked.unit, *now) ? std::optional(days[now->first].opens())
                                                                : std::nullopt;
            // On a chart within the day several days, a week and a month close where the next one opens.
            case What::end:
                if (!known || (asked.unit == one_day && day.open_times)) return std::nullopt;
                if (asked.unit == one_day) return day.closes();
                return knows_opening(asked.unit, now[1]) ? std::optional(days[now[1].first].opens()) : std::nullopt;
            case What::next_bar: return opens_behind(row);
            case What::change:
                if (place == 0) return 0;
                if (!day.counts) return std::nullopt;
                return begins && of(asked.unit, rows[place - 1].day) != now ? 1 : 0;
            case What::first_bar:
            case What::last_bar:
                if (!day.knows_parts || !day.counts || day.open_times || row.print || ends_with_print)
                    return std::nullopt;
                return (asked.what == What::first_bar ? row.first : row.last) ? 1 : 0;
            case What::date: return day.counts ? std::optional<Stamp>(day.date) : std::nullopt;
            // It begins anew where timeframe.change("D") is true and nowhere else.
            case What::average: return day.counts ? std::optional<Stamp>(begins) : std::nullopt;
            case What::kept: return begins && place > 0 ? std::optional(nothing) : std::nullopt;
            case What::requested_time:
            case What::requested_close:
            case What::close_before:
            case What::requested_open:
            case What::requested_high:
            case What::requested_low:
            case What::requested_volume:
                if (!now) return std::nullopt;
                // A live run doesn't know the final value yet.
                if (asked.ahead && in_a_live_run && asked.what == What::requested_close && now->whole)
                    return static_cast<Stamp>(place + 1) * ticks;
                // Nobody says whether the price in front of a print already ends the day, nor whether the last one does
                // of a day whose end the run doesn't know. And a day whose bar on file has a later stamp than its first
                // row may show from there on.
                if (asked.ahead ? row.from < day.stamp : ends_with_print || (ends && day.open_times))
                    return std::nullopt;
                return requested(asked, asked.ahead ? now : over(asked.unit, row.day, row.to));
            default: return std::nullopt;
        }
    }

    // A chart of days or longer.
    struct Longer {
        Unit unit;
        bool is_ready;   // whether its bars came in ready-made
        File file;       // what lies beside it
    };
    DaysBy counted_by(const Longer& chart) const {
        return fact == evening_on_file && chart.file != no_file ? by_file : by_chart;
    }
    // What is right on its last bar but `behind`.
    std::optional<Stamp> right_on(const Period& bar, std::size_t behind, const Asked& asked,
                                  const Longer& chart) const {
        const bool of_its_date = chart.is_ready && asked.unit == one_day;
        const Period* const its = of(asked.unit, bar.first, of_its_date ? by_file : counted_by(chart));
        const bool known = its && its->whole && days[bar.first].counts;
        switch (asked.what) {
            // There each period closes with its last session.
            case What::bar_time:
            case What::opening:
                return known && knows_opening(asked.unit, *its) ? std::optional(days[its->first].opens())
                                                                : std::nullopt;
            case What::bar_end:
            case What::end:
                // No page says where it closes if nobody has traded on its last date.
                if (fact == lost_day && its && std::all_of(days[its->last].pieces.begin(), days[its->last].pieces.end(),
                                                           [](const Piece& one) { return one.idle; }))
                    return std::nullopt;
                return known && !days[its->last].open_times ? std::optional(days[its->last].closes()) : std::nullopt;
            case What::bar_open: return static_cast<Stamp>(bar.begin + 1) * ticks;
            case What::bar_close: return static_cast<Stamp>(bar.end) * ticks;
            case What::bar_volume: return static_cast<Stamp>(bar.end - bar.begin);
            case What::bars: return 1;
            case What::requested_close:
            case What::close_before: {
                // "Several days, such as `2D`, are made of the chart's own bars", and a request "of the chart's own
                // symbol and timeframe [...] gives the chart's own bars". "Bars installed for this timeframe [...] go
                // first" (docs/pages/mtf.md). A ready chart makes its weeks and months by its dates.
                const bool several = asked.unit == two_days || asked.unit == three_days;
                const bool has_file = asked.unit == one_day
                    || (has_weeks(chart.file) && (asked.unit == week || asked.unit == month));
                const bool of_the_chart = several || (!has_file && (chart.is_ready || asked.unit == chart.unit));
                const DaysBy by = of_the_chart ? counted_by(chart) : by_file;
                // The exchange's week here ends with the Saturday. "A chart of weeks that the run joins still ends with
                // Friday then, and a request for that week shows it with the next chart bar." With lookahead the
                // Saturday's ready bar has the week of its date, and that is Monday's.
                const auto day = its && chart.is_ready ? its->last : bar.first;
                if (asked.ahead) return requested(asked, of(asked.unit, day, by), by);
                // Nothing tells whether the last chart bar goes on behind the data.
                if (!behind) return std::nullopt;
                return requested(asked, over(asked.unit, bar.last, days[bar.last].closes(), by), by);
            }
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
            case What::requested_open:
            case What::requested_high:
            case What::requested_low:
            case What::bar_open:
            case What::bar_close: {
                const auto number = value / ticks;
                const auto known = number > 0 && number <= static_cast<Stamp>(rows.size());
                return "row " + std::to_string(number) + (value % ticks ? " and a tick" : "")
                    + (known ? " (" + when(kind.zone, rows[static_cast<std::size_t>(number) - 1].from) + ')' : "");
            }
            case What::requested_volume:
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
    // whose first hours went without trading, if the exchange's own bar begins behind them, nor that of several days
    // whose first one has only a flat bar.
    bool knows_opening(Unit unit, const Period& period) const {
        const Day& first = days[period.first];
        return !first.open_times && (unit == one_day || (!first.flat && fact != quiet_monday && fact != quiet_new_year))
            && (!with_files || first.stamp == first.opens());
    }

    // The bar that the calendar has behind this one, with trading or without. Of hours without trading the run knows
    // only what it is told, and in front of a print nobody says it.
    std::optional<Stamp> opens_behind(const Row& row) const {
        const Day &day = days[row.day], &next = days[row.day + 1];
        if (!day.counts || !next.counts || has_prints(fact)) return std::nullopt;
        // Nor does it know beforehand what only the exchange's days tell.
        if (tells_by_file() && !(day.usual && next.usual)) return std::nullopt;
        if (!row.last) return row.to;
        const auto behind = [&](const Piece& piece) { return piece.from >= row.to; };
        const auto its = std::find_if(day.pieces.begin(), day.pieces.end(), behind);
        if (its != day.pieces.end()) return its->from;
        const Piece& piece = next.pieces.front();
        return next.told || !piece.idle ? std::optional(piece.from) : std::nullopt;
    }

    bool tells_by_file() const { return fact >= monday_for_tuesday; }

    // As on TradingView: from the day part on `D` shows the first of the two bars, with the day's last price,
    // and with the day's last bar the second one. With lookahead the night has the first and the day part the second.
    // Nothing else is asked beside them.
    std::optional<Stamp> beside_two_bars(const Row& row, bool ends, const Asked& asked) const {
        if (asked.what != What::requested_close || asked.unit == two_days || asked.unit == three_days)
            return std::nullopt;
        const auto* const now = of(asked.unit, row.day);
        const auto* const shown = asked.ahead ? now : over(asked.unit, row.day, row.to);
        const auto usual = requested(asked, shown);
        if (asked.unit != one_day || !usual) return usual;
        const Day& day = days[row.day];
        if (!day.second) return *usual + (shown && days[shown->first].second ? 1 : 0);
        const bool by_day = row.from >= day.pieces.back().from;
        if (!asked.ahead && !by_day) return usual;
        return static_cast<Stamp>(now->end) * ticks + (asked.ahead ? by_day : ends);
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
        const bool as_usual = !special || (special->how == Special::without_a_row && special->parts.empty());
        const Parts usual = kind.usual(date), parts = as_usual ? usual : special->parts;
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
        const auto filed = special ? special->filed : Special::as_it_trades;
        day.usual = !special;
        day.goes_on = (fact == saturday_on_file && weekday(date) > 4)
            || (fact == evening_on_file && special && usual.front().day < 0);
        day.open_times = special && special->open_times;
        day.flat = filed == Special::flat;
        day.rows = rows.size();
        // A part without trading opens the exchange's own bar only if the day's own hours name it.
        const auto& all = day.pieces;
        const auto traded = std::find_if(all.begin(), all.end(), [](const Piece& one) { return !one.idle; });
        day.stamp = own || traded == all.end() ? day.opens() : traded->from;
        if (filed == Special::behind_its_first_part || filed == Special::twice) {
            const auto usually = at(kind.zone, date + usual.front().day, usual.front().from);
            if (filed == Special::twice) day.second = usually;
            else day.stamp = usually;
        }
        if (special && special->how == Special::on_file_alone) {
            on_file_alone_.push_back(day);
            return;
        }
        days.push_back(day);
        if (date >= first_date && date <= until) add_rows(days.size() - 1);
        up_to_.push_back(rows.size());
        if (filed != Special::without_its_first_day) return;
        const auto its = day.pieces[day.pieces.size() - usual.size()].from;
        while (rows[days.back().rows].from < its) ++days.back().rows;
    }

    void add_rows(std::size_t day) {
        const auto add = [&](const Row& row) {
            rows.push_back(row);
            const auto price = static_cast<double>(rows.size());
            bars.push_back({price, price, price, price, 1, row.from});
        };
        const auto& pieces = days[day].pieces;
        const bool prints_at_close = prints_each_day(fact) || (has_prints(fact) && pauses_behind(days[day].date));
        for (const auto& piece : pieces) {
            for (Stamp from = piece.idle ? piece.to : piece.from; from < piece.to; from += kind.width * minute) {
                const auto to = std::min(from + kind.width * minute, piece.to);
                add({from, to, day, from == piece.from, to == piece.to, false});
            }
            if (fact == part_prints || (prints_at_close && &piece == &pieces.back()))
                add({piece.to, piece.to, day, false, false, true});
        }
    }

    // As on TradingView for `2W`: pairs of calendar weeks, whether somebody trades in them or not, counted
    // anew from each year's first Monday. A week belongs to the year of its Monday.
    static Stamp pair_of_weeks(int monday) {
        const Stamp its = before_january + monday, year = native_calendar::native_civil_date(its).year;
        const Stamp first = native_calendar::native_civil_days(static_cast<int>(year), 1, 1);
        const Stamp first_monday = first + (its - first) % 7;
        return year * 100 + (its - first_monday) / 14;
    }

    // Several days are counted from the year's first trading date on, and the year before isn't known here.
    void find_periods(Unit unit, DaysBy by) {
        auto& periods = periods_[by][unit];
        period_of_[by][unit].assign(days.size(), none);
        Stamp counted = 0, before = 0;
        for (std::size_t day = 0; day < days.size(); ++day) {
            const bool goes_on = by == by_chart && days[day].goes_on;
            const int date = days[goes_on ? day + 1 : day].date;
            const auto civil = native_calendar::native_civil_date(before_january + date);
            Stamp number = date;
            if (unit == two_days || unit == three_days) {
                if (date < 1 || !days[day].counts) continue;
                number = counted / (unit == two_days ? 2 : 3);
                counted += !goes_on;
            } else if (unit == week) number = (date + 699) / 7;
            else if (unit == two_weeks) number = pair_of_weeks(date - weekday(date));
            else if (unit == month) number = civil.year * 12 + civil.month;
            const std::size_t begin = day ? up_to_[day - 1] : 0;
            if (periods.empty() || number != before) periods.push_back({day, day, begin, begin, date >= first_date});
            before = number;
            periods.back().last = day;
            periods.back().end = up_to_[day];
            period_of_[by][unit][day] = periods.size() - 1;
        }
    }

    // The exchange's own bar (own_prices): the first day's open, the highest high, the lowest low, the last day's close
    // and the volume of all. Each lies beside the prices of the rows, the high of a Wednesday and the low of a Thursday
    // so far that three days have them from no other one.
    Bar of_the_exchange(const Period& period) const {
        Bar made{};
        for (std::size_t day = period.first; day <= period.last; ++day) {
            const std::size_t before_it = day ? up_to_[day - 1] : 0, count = up_to_[day] - before_it;
            if (!count) continue;
            const double first = static_cast<double>(before_it + 1), last = static_cast<double>(up_to_[day]);
            const double far = 3 * static_cast<double>(count);
            const int its = weekday(days[day].date);
            const double high = last + 2 * tick + (its == 2 ? far : 0);
            const double low = std::max(first - 2 * tick - (its == 3 ? far : 0), tick);
            if (!made.volume) made = {first - tick, high, low, 0, 0, 0};
            made.high = std::max(made.high, high);
            made.low = std::min(made.low, low);
            made.close = last + tick;
            made.volume += 10 * static_cast<double>(count);
        }
        return made;
    }

    // The one before it that has a row, or one in front of the data.
    const Period* before(Unit unit, const Period* period, DaysBy by) const {
        while (period != periods_[by][unit].data()) {
            --period;
            const Day& last = days[period->last];
            if (period->begin < period->end || last.flat || last.date < first_date) return period;
        }
        return nullptr;
    }

    // The last one that is over by `to`, a moment on this day.
    const Period* over(Unit unit, std::size_t day, Stamp to, DaysBy by = by_file) const {
        const Period* const last = of(unit, day, by);
        return last && (days[last->last].closes() > to || last->begin == last->end) ? before(unit, last, by) : last;
    }

    std::optional<Stamp> requested(const Asked& asked, const Period* shown, DaysBy by = by_file) const {
        if (shown && asked.what == What::close_before) {
            if (!shown->whole) return std::nullopt;
            shown = before(asked.unit, shown, by);
        }
        if (!shown) return std::nullopt;
        // The data begin with a whole day, and before it there is none.
        if (asked.unit == one_day && days[shown->first].date < first_date) return nothing;
        if (!shown->whole) return std::nullopt;
        // Beside the exchange's own days each requested bar of a day or longer has their prices, several days as well.
        const Bar its = fact == own_prices ? of_the_exchange(*shown) : Bar{};
        switch (asked.what) {
            case What::requested_time: break;
            case What::requested_open: return in_ticks(its.open);
            case What::requested_high: return in_ticks(its.high);
            case What::requested_low: return in_ticks(its.low);
            case What::requested_volume: return static_cast<Stamp>(its.volume);
            default:
                return fact == own_prices ? in_ticks(its.close)
                                          : static_cast<Stamp>(shown->end) * ticks + (fact == own_closes);
        }
        // A week and a month have the time of their first day with a bar, several days that of the first one that they
        // count. No page names the time of an evening alone.
        const bool several = asked.unit == two_days || asked.unit == three_days || shown->begin == shown->end;
        const Day& first = days[several ? shown->first : rows[shown->begin].day];
        const bool known = first.counts && !first.open_times && (!with_files || first.stamp == first.opens());
        return known ? std::optional(first.opens()) : std::nullopt;
    }

    const std::vector<Special> specials_;
    std::vector<Day> on_file_alone_;  // the dates that are no days, but have a bar on file
    std::vector<std::size_t> up_to_;  // the number of rows up to the end of each day
    std::array<std::array<std::vector<Period>, count_of_units>, 2> periods_;  // by DaysBy
    std::array<std::array<std::vector<std::size_t>, count_of_units>, 2> period_of_;
};

// Whether a `U` joins the parts of a day, so that the count of its bars goes on over a break.
bool is_joined(const Kind& kind) { return std::string_view(kind.hours).find('U') != std::string_view::npos; }

// The days of which a market is made, lent to the engine in place of those that it works out itself. What is still
// wrong with them has another cause than the days.
class DaysOfMarket final : public internal::TradingDaySource {
public:
    using TradingDay = internal::TradingDay;

    explicit DaysOfMarket(const Market& market) {
        using Begins = TradingDay::Part::Begins;
        for (const auto& day : market.days) {
            TradingDay made;
            made.date = before_january + day.date;
            made.opens = day.opens();
            made.closes = day.closes();
            if (day.told) made.by = TradingDay::By::own_hours;
            made.counts = day.counts;
            for (const auto& piece : day.pieces) {
                const bool goes_on = is_joined(market.kind) && !made.parts.empty();
                made.parts.push_back({piece.from, piece.to, piece.to, goes_on ? made.opens : piece.from,
                                      goes_on ? Begins::counting : Begins::anew});
            }
            days_.push_back(std::move(made));
        }
    }

    std::optional<TradingDay> at(Stamp ms) const override {
        const auto next = std::partition_point(days_.begin(), days_.end(),
                                               [ms](const TradingDay& day) { return day.opens <= ms; });
        return next != days_.begin() ? std::optional(next[-1]) : std::nullopt;
    }
    std::optional<TradingDay> of(Stamp date) const override {
        const auto day = from(date);
        return day != days_.end() && day->date == date ? std::optional(*day) : std::nullopt;
    }
    std::optional<TradingDay> behind(Stamp date) const override {
        const auto day = from(date + 1);
        return day != days_.end() ? std::optional(*day) : std::nullopt;
    }
    std::optional<TradingDay> before(Stamp date) const override {
        const auto day = from(date);
        return day != days_.begin() ? std::optional(day[-1]) : std::nullopt;
    }
    int number(const TradingDay& day) const override {
        const auto year = native_calendar::native_civil_date(day.date).year;
        const auto counted = std::count_if(from(native_calendar::native_civil_days(year, 1, 1)), from(day.date + 1),
                                           [](const TradingDay& one) { return one.counts; });
        return day.counts ? static_cast<int>(counted) : 0;
    }

private:
    std::vector<TradingDay>::const_iterator from(Stamp date) const {
        return std::partition_point(days_.begin(), days_.end(),
                                    [date](const TradingDay& day) { return day.date < date; });
    }

    std::vector<TradingDay> days_;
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
        // A live run can't see what follows a print. So it is told that they come, one at each close or at each break
        // as well.
        if (prints_each_day(market.fact) || (in_a_live_run && has_prints(market.fact)))
            set_syminfo_metadata("closing_prints", market.fact == part_prints ? 2 : 1);
        bool taken = market.list.empty() || set_symbol_calendar(market.list);
        for (const int date : market.dates_off) taken = taken && add_session_holiday(yyyymmdd(date));
        for (const auto& [date, hours] : market.own_hours)
            taken = taken && add_session_correction(yyyymmdd(date), hours);
        for (const Unit unit : {one_day, week, month}) {
            const bool days = unit == one_day;
            if (file == no_file || (!days && !has_weeks(file))) continue;
            const bool lacks = days && market.fact == lost_bar_at_openings;
            const auto bars = market.file(unit, stamps(file, days), lacks ? market.passed_over : nowhere);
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
                case What::opening: now.push_back(pine_time(time, unit, asked.hours, "", chart, zone, hours)); break;
                case What::end: now.push_back(pine_time_close(time, unit, asked.hours, "", chart, zone, hours)); break;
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
                    now.push_back(count ? in_ticks(given.back().close) : nothing);
                    break;
                case What::close_before:
                    now.push_back(count > 1 ? in_ticks(given[count - 2].close) : nothing);
                    break;
                case What::requested_open: now.push_back(count ? in_ticks(given.back().open) : nothing); break;
                case What::requested_high: now.push_back(count ? in_ticks(given.back().high) : nothing); break;
                case What::requested_low: now.push_back(count ? in_ticks(given.back().low) : nothing); break;
                case What::requested_volume:
                    now.push_back(count ? static_cast<Stamp>(given.back().volume) : nothing);
                    break;
                case What::bar_time: now.push_back(time); break;
                case What::bar_end: now.push_back(time_close()); break;
                case What::bar_open: now.push_back(in_ticks(bar.open)); break;
                case What::bar_close: now.push_back(in_ticks(bar.close)); break;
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
    bool with_dates = false;  // whether these stamps are dates, or closes
    int lacks = nowhere;      // the chart has no bar for this date

    bool is_ready() const { return unit && from == timeframe; }
};

// What a script has read on it, for a symbol with these hours.
struct Played {
    std::vector<std::vector<Stamp>> reads;
    std::string error, warnings = "";
};
Played play(const Market& market, const char* hours, const Chart& chart, const std::vector<Asked>& asked,
            bool in_a_live_run) {
    Script script(market, hours, asked);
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
    return {std::move(script.reads), "", strategy_get_run_warnings(static_cast<BacktestEngine*>(&script))};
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
    // By one entry whose night stands apart from its day session_day_at() promises the session, "the cycle [origin_ms,
    // next_origin_ms) that holds it" (include/pineforge/native_calendar.hpp), and of the trading day only the date.
    if (!hours.dated() && native_calendar::splits_overnight(hours))
        places.erase(std::remove_if(places.begin(), places.end(), [](const Place& place) {
            return place.name == "session_day_at()" && place.question != Place::its_date;
        }), places.end());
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

// The words that can stand behind the test's first argument.
struct Words {
    bool each;    // it prints each value of a row of `known` as well
    bool counts;  // it prints `counts` as it should be
    bool lent;    // the engine gets the market's own days
};

class Report {
public:
    // One value that is wrong on some bars, with the places of the text alone that have the same wrong answer.
    struct Wrong {
        std::size_t bars = 0, of = 0;
        std::string first;
        std::size_t looked_at = 0;                     // of these bars, by the places
        std::map<std::string, std::size_t> witnesses;  // on how many of those
        std::size_t ahead = 0;                         // on how many bars it is a price from the future
    };

    explicit Report(const Words& words) : words_(words) {}

    void plays(const std::string& market) { played_.insert(market); }
    void compared() { ++compared_; }

    void tell(const Where& where, const std::string& asked, const Wrong& wrong) {
        if (!wrong.bars) return;
        ++values_;
        bars_ += wrong.bars;
        ahead_ += wrong.ahead;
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
            found.ahead += wrong.ahead;
            if (!words_.each) return;
        } else {
            ok_ = false;
        }
        std::cerr << (place < known.size() ? "row " + std::to_string(known[place].number) + ' ' : "FAIL ")
                  << where.market << ", " << chart << ": " << asked << " is wrong on " << wrong.bars << " of "
                  << wrong.of << from_the_future(wrong.ahead) << ", " << wrong.first << by << '\n';
    }

    // A run that stops too soon has no values to count, and that is worse than a wrong one. No row takes it.
    void stops(const Where& where, const std::string& why) {
        ok_ = false;
        std::cerr << "FAIL " << where.market << ", " << where.fact << ", " << where.chart << ": STOPPED: " << why
                  << '\n';
    }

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
                    const auto& found = found_[{place, count.market}];
                    if (words_.counts && found.all.first)
                        std::cout << '{' << count.row << ", \"" << count.market << "\", " << found.all.first << ", "
                                  << found.all.second
                                  << (found.ahead ? ", " + std::to_string(found.ahead) : std::string()) << "},\n";
                }
        std::cerr << compared_ << " charts compared, " << rows << " rows in the list\n";
        for (const auto& [name, tally] : witnesses_)
            std::cerr << "  the text alone, " << name << ": the same wrong answer on every bar of " << tally.first
                      << " values, on some bars of " << tally.second << '\n';
        // The last line, in a form that several prints can be added up by.
        std::cerr << "SUM" << (words_.lent ? " with the market's own days" : "") << ": " << values_
                  << " values wrong on " << bars_ << " bars, " << ahead_ << " of these a price from the future\n";
        return ok_;
    }

private:
    using Sum = std::pair<std::size_t, std::size_t>;  // values and bars
    struct Found {
        Sum all;
        std::map<std::string, Sum> charts;
        std::map<std::string, std::size_t> witnesses;  // of how many values on all of their bars
        std::size_t ahead = 0;                         // on how many bars a price from the future
    };

    static std::string from_the_future(std::size_t bars) {
        return bars ? ", ! a price from the future on " + std::to_string(bars) : "";
    }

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
        const bool less = values <= count.values && bars <= count.bars && found.ahead <= count.ahead;
        const bool same = less && values == count.values && bars == count.bars && found.ahead == count.ahead;
        const bool marked = !found.ahead || known[place].reason[0] == '!';
        // With the market's own days a row shows whether it needs more than these. The list is of runs without them.
        const bool holds = words_.lent || (same && marked);
        ok_ = ok_ && holds;
        const char* const todo = words_.lent && values ? ": stays with the market's own days"
            : words_.lent                              ? ": gone with the market's own days"
            : !values                                  ? ": take these hours out of `counts`"
            : !less                                    ? ": something is worse than it was"
            : !same                                    ? ": write the smaller numbers"
            : !marked                                  ? ": let its reason begin with `!`"
                                                       : "";
        std::cerr << (holds ? "known, row " : "FAIL the list of what is known, row ") << known[place].number << ", "
                  << count.market << ": expected " << count.values << " values on " << count.bars << " bars"
                  << from_the_future(count.ahead) << ", got " << values << " on " << bars
                  << from_the_future(found.ahead) << todo << " (" << roots[known[place].root] << ": "
                  << known[place].reason << ")\n";
        for (const auto& [chart, sum] : found.charts)
            std::cerr << "    " << chart << ": " << sum.first << " on " << sum.second << '\n';
        for (const auto& [name, times] : found.witnesses)
            if (times) std::cerr << "    the text alone, " << name << ": the same in " << times << " values\n";
    }

    const Words words_;
    bool ok_ = true;
    std::set<std::string> played_;
    std::size_t compared_ = 0, values_ = 0, bars_ = 0, ahead_ = 0;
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
        const auto number = got / ticks;
        if (question != Place::day_ends || number < 1 || number > static_cast<Stamp>(rows.size())) return false;
        // A price names the row with which the day ends that is shown.
        const auto shown = static_cast<std::size_t>(number) - 1;
        if (asked.ahead) return answer(place, row) == rows[shown].to;
        if (got > right) return answer(place, shown) == rows[shown].to && closes(shown) > rows[shown].to;
        return answer(place, row) > rows[row].to && closes(row) <= rows[row].to;
    }

    const Market& market_;
    std::vector<Place> places_;
    std::vector<std::vector<std::optional<Stamp>>> answers_;  // of each place, for each row
};

// Compares what a script has got with what is right, value by value. `right` is empty where nobody has said it, `row`
// is the one that stands for the bar, and `last` is the number of the last one that the bar has. A price is its row's
// number, so one behind `last` comes from the future: without lookahead nobody may see it, nor with it at `close[1]`.
// Where `is_latest` says so, an older value is as good as the right one.
template <class Right, class Got, class Row, class Last>
void compare(const Market& market, const Where& where, const std::vector<Asked>& asked, std::size_t bars,
             const Right& right, const Got& got, const Row& row, const Last& last, Witnesses& witnesses, Report& report,
             const std::function<bool(const Asked&)>& is_latest = {}) {
    for (std::size_t value = 0; value < asked.size(); ++value) {
        const bool latest = is_latest && is_latest(asked[value]);
        const bool is_past = asked[value].what == What::close_before
            || (asked[value].what == What::requested_close && !asked[value].ahead);
        Report::Wrong wrong;
        for (std::size_t bar = 0; bar < bars; ++bar) {
            const std::optional<Stamp> expected = right(bar, value);
            if (!expected) continue;
            ++wrong.of;
            const Stamp found = got(bar, value);
            if (found == *expected || (latest && found < *expected)) continue;
            if (!wrong.bars++)
                wrong.first = "first at " + when(market.kind.zone, market.rows[row(bar)].from) + ": expected "
                    + market.text(asked[value].what, *expected) + (latest ? " at the latest" : "") + ", got "
                    + market.text(asked[value].what, found);
            if (is_past && found / ticks > static_cast<Stamp>(last(bar))) ++wrong.ahead;
            witnesses.count(asked[value], row(bar), *expected, found, wrong);
        }
        report.tell(where, asked[value].name, wrong);
    }
}

// The same for a scene of its own, in which no place of the text is asked.
template <class Right, class Row>
void compare_alone(const Market& market, const Where& where, const std::vector<Asked>& asked, const Played& played,
                   std::size_t bars, const Right& right, const Row& row, Report& report) {
    if (played.reads.size() != bars)
        return report.stops(where, "expected " + std::to_string(bars) + " bars, got "
                                       + std::to_string(played.reads.size()) + "; " + played.error);
    report.compared();
    Witnesses nobody(market, {});
    const auto got = [&played](std::size_t bar, std::size_t value) { return played.reads[bar][value]; };
    const auto last = [&row](std::size_t bar) { return row(bar) + 1; };
    compare(market, where, asked, bars, right, got, row, last, nobody, report);
}

// The chart of the rows themselves. `twin`: the same for the other text of these hours. `finished`: the finished run of
// a live one.
void compare_rows(const Market& market, const Where& where, const Chart& chart, bool in_a_live_run,
                  const Played& played, const Played* twin, const Played* finished, Witnesses& witnesses,
                  Report& report) {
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
        const auto [what, unit, ahead] = std::tuple(asked[value].what, asked[value].unit, asked[value].ahead);
        const auto said = market.right_on(bar, asked[value], in_a_live_run);
        // Only a finished run knows whether a print follows, and by that which bar is the last one of its hours.
        const bool as_finished = finished && !ahead && (is_request(what) || is_time(what) || what == What::next_bar);
        return said || !as_finished ? said : std::optional(finished->reads[bar][value]);
    };
    const auto got = [&](std::size_t bar, std::size_t value) { return played.reads[bar][value]; };
    // Nobody can say for which day the trading counts whose bar a file of openings has lost. But no price may show
    // early for it, and a week and a month on file end as they say.
    const auto is_latest = [&](const Asked& one) {
        const bool on_file = has_weeks(chart.file) && (one.unit == week || one.unit == month);
        return market.fact == lost_bar_at_openings && !on_file;
    };
    const auto row = [](std::size_t bar) { return bar; };
    const auto last = [](std::size_t bar) { return bar + 1; };
    compare(market, where, asked, count, right, got, row, last, witnesses, report, is_latest);
}

// The run has to say so once if somebody trades on a date that the exchange's days pass over: a row that is simply lost
// looks to it just like a day off.
void compare_warnings(const Market& market, const Where& where, const Chart& chart, const Played& played,
                      Report& report) {
    if (chart.is_ready() || !played.error.empty()) return;
    const auto expect = [&](const char* what, const std::string& word) {
        if (played.warnings.find(word) == std::string::npos)
            report.tell(where, what, {1, 1, "expected a warning with " + word + ", got none", 0, {}});
    };
    if (market.passed_over != nowhere)
        expect("the run's word on the date that is passed over", name_of(market.passed_over).substr(4));
    if (leaves_evenings_open(market.kind)) expect("the run's word on hours without days", "session_days_not_named");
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
    const auto row_of = [](Stamp price) { return static_cast<std::size_t>(price / ticks); };
    const auto first_row = [&](const std::vector<Stamp>& bar) { return row_of(bar[open]) - 1; };

    struct Expected {
        std::size_t begin, end;  // of its rows
    };
    std::vector<Expected> bars;
    const Market::Longer kind{*chart.unit, chart.is_ready(), chart.file};
    auto whole = market.whole_ones(kind.unit, kind.is_ready ? by_file : market.counted_by(kind));
    const auto missing = [&](const Market::Period* bar) { return market.holds(*bar, chart.lacks); };
    whole.erase(std::remove_if(whole.begin(), whole.end(), missing), whole.end());
    if (twin)
        for (const auto& bar : twin->reads) bars.push_back({first_row(bar), row_of(bar[close])});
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
    const bool joined = !chart.is_ready();
    const auto right = [&](std::size_t bar, std::size_t value) {
        const auto [what, unit, ahead] = std::tuple(asked[value].what, asked[value].unit, asked[value].ahead);
        if (twin) return std::optional(twin->reads[bar][value]);
        if (chart.with_dates && is_time(what)) return std::optional<Stamp>();
        if (joined && what == What::bar_time && unit == one_day && (chart.file == by_date || chart.file == by_close))
            return std::optional<Stamp>();
        // On ready bars of a month a request can make no weeks from the days.
        if (!joined && unit == week && unit < *chart.unit && !has_weeks(chart.file)) return std::optional<Stamp>();
        return market.right_on(*whole[bar], whole.size() - 1 - bar, asked[value], kind);
    };
    const auto got = [&](std::size_t bar, std::size_t value) {
        return asked[value].what == What::bars ? static_cast<Stamp>(begin_there[bar]) : played.reads[found[bar]][value];
    };
    const auto row = [&](std::size_t bar) { return bars[bar].begin; };
    // The chart's bar can hold more rows than it should.
    const auto last = [&](std::size_t bar) { return std::max(bars[bar].end, row_of(played.reads[found[bar]][close])); };
    compare(market, where, asked, bars.size(), right, got, row, last, witnesses, report);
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
        const bool longer_opens = place.question == Place::week_opens || place.question == Place::month_opens;
        if (place.question >= Place::next_day || (quiet && longer_opens)) continue;
        // Nor does a text without days say on which evening a Monday opens.
        const bool opens = longer_opens || place.question == Place::day_opens;
        if (opens && *knows && leaves_evenings_open(market.kind)) continue;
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

// With the files of the exchange's days beside them, in each way in which they can be stamped, or made of these days.
std::vector<Chart> charts_told_by_file(const Market& market) {
    const auto width = std::to_string(market.kind.width);
    const auto fact = market.fact;
    std::vector<File> beside_them{by_opening, by_date, by_close};
    // What trades on the lost bar's date belongs to the next bar by dates and at closes. At openings the bar in front
    // of it goes on. And no page says where a Saturday without trading would open.
    if (fact == lost_bar) beside_them = {by_date, by_close};
    if (fact == lost_bar_at_openings) beside_them = {by_opening, days_by_opening};
    if (fact == flat_saturday) beside_them = {by_date};
    if (fact == two_bars) beside_them = {by_opening};
    if (fact == own_closes) beside_them = {by_opening, by_date};
    const bool within_the_day_alone = fact == lost_bar_at_openings || fact == two_bars || fact == own_closes;
    std::vector<Chart> made;
    for (const File file : beside_them) {
        const auto its = std::string(", beside it ") + files[file];
        made.push_back({"a chart of hours" + its, std::nullopt, market.bars, width, width, file});
        if (within_the_day_alone) continue;
        for (const Unit unit : all_units)
            made.push_back({charts[unit] + its, unit, market.bars, width, charts[unit], file});
    }
    if (within_the_day_alone || fact == lost_bar) return made;
    if (fact == flat_day_off || fact == flat_day || fact == flat_saturday) return made;
    for (const File file : beside_them)
        for (const File its : {no_file, by_opening, by_date, by_close}) {
            const char* const how = file == by_opening ? "opening" : file == by_date ? "date" : "close";
            made.push_back({std::string("1D by ") + how + ", beside it " + files[its], one_day,
                            market.file(one_day, file), "1D", "1D", its, file != by_opening});
        }
    return made;
}

std::vector<Chart> charts_of(const Market& market, Way way) {
    if (way == told_by_file) return charts_told_by_file(market);
    const auto width = std::to_string(market.kind.width);
    std::vector<Chart> made;
    if (way != on_file)
        made.push_back({"a chart of hours", std::nullopt, market.bars, width, width, beside[way], false});
    if (way == live) return made;
    // On a chart of days or longer several days have an evening alone with the next date, and nobody asks that here.
    const bool alone = std::any_of(market.days.begin(), market.days.end(), [](const Day& day) { return !day.counts; });
    for (const Unit unit : all_units) {
        const std::string timeframe = charts[unit];
        if (way != on_file) {
            if (!alone || (unit != two_days && unit != three_days))
                made.push_back({timeframe, unit, market.bars, width, timeframe, beside[way], false});
            continue;
        }
        // Bars of several days tell nothing of the days in them without the file of these.
        const auto add = [&](bool with_dates, File file, int lacks = nowhere) {
            // "A daily bar of its own doesn't show it: only the next bar could tell for which date it stands." No two
            // weeks share a week, so there the bars tell it.
            const bool quiet = market.fact == quiet_friday || market.fact == quiet_fridays;
            if (quiet && !with_dates && unit < week) return;
            made.push_back({timeframe + (with_dates ? " by date" : " by opening") + ", beside it " + files[file]
                                + (lacks == nowhere ? "" : ", without the bar of " + name_of(lacks)),
                            unit, market.file(unit, with_dates ? by_date : by_opening, lacks), timeframe, timeframe,
                            file, with_dates, lacks});
        };
        // The exchange's own bars can have the stamps of the chart or other ones.
        for (const bool with_dates : {false, true}) {
            if (unit == one_day) add(with_dates, no_file);
            for (const File file : {by_opening, by_date}) add(with_dates, file);
        }
        // A chart can lack the bar in which a week or a month ends.
        if (market.fact == plain && (unit == two_days || unit == three_days))
            for (const int lacks : {26, 31}) add(false, by_date, lacks);
    }
    return made;
}

// A chart round the clock, such as a coin's, that asks for the days of another symbol. Their file is stamped at the
// openings and gives no ends, so each day ends with its hours: "a row ends with the last date that belongs to it".
class AnotherChart final : public source::PineStrategyHost {
public:
    std::vector<std::array<Stamp, 4>> reads;  // of each chart bar: a close and its time, without lookahead and with it
    bool taken = true;

    AnotherChart(const Kind& kind, const Market& market) {
        set_syminfo_type("crypto");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        const auto tell = [&](const char* field, const std::string& value) {
            taken = taken && set_symbol_facts(other, field, value);
        };
        tell("timezone", kind.zone.name);
        tell("session", kind.hours);
        tell("session_kind", "regular");
        tell("type", "futures");
        for (const int date : market.dates_off) tell("session_holidays", std::to_string(yyyymmdd(date)));
        const auto days = market.file(one_day, by_opening);
        std::vector<Stamp> ends;  // a whole day behind each stamp, which says nothing
        for (const auto& day : days) ends.push_back(day.timestamp + day_ms);
        taken = taken && set_symbol_feed(other, "1D", days.data(), ends.data(), static_cast<int>(days.size()));
    }

private:
    static constexpr char other[] = "MADE:OTHER";
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {false, true})
            register_security_eval(ahead ? 1 : 0, std::string(other), std::string("D"), input_tf_, ahead, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        now_[id == 0 ? 0 : 2] = in_ticks(bar.close);
        now_[id == 0 ? 1 : 3] = bar.timestamp;
    }
    void on_source_bar(const Bar&) override { reads.push_back(now_); }

    std::array<Stamp, 4> now_{nothing, nothing, nothing, nothing};
};

// "On each chart bar the site sees the last bar of the other symbol that has closed by the chart bar's close or that
// opened by the chart bar's open."
void check_as_another(const Market& market, const Where& where, Report& report) {
    // The chart begins ahead of the other file, for a request has no bar from before the chart.
    std::vector<Bar> hours;
    for (Stamp from = at(utc, first_date - 4, 0); from < at(utc, market.until + 2, 0); from += 60 * minute)
        hours.push_back({1, 1, 1, 1, 1, from});
    AnotherChart chart(market.kind, market);
    if (chart.taken) chart.run(hours.data(), static_cast<int>(hours.size()), "60", "60");
    if (!chart.taken || chart.last_run_status() || chart.reads.size() != hours.size())
        return report.stops(where, "expected " + std::to_string(hours.size()) + " bars, got "
                                       + std::to_string(chart.reads.size()) + "; " + chart.last_error());
    report.compared();
    const auto days = market.whole_ones(one_day);
    constexpr const char* asked[]{"request(\"D\"), close", "request(\"D\"), time",
                                  "request(\"D\") with lookahead, close", "request(\"D\") with lookahead, time"};
    for (std::size_t value = 0; value < 4; ++value) {
        const bool ahead = value > 1, time = value % 2;
        const auto what = time ? What::requested_time : What::requested_close;
        Report::Wrong wrong;
        std::size_t shown = 0;  // how many have closed or opened so far
        for (std::size_t bar = 0; bar < hours.size(); ++bar) {
            const auto from = hours[bar].timestamp, to = from + 60 * minute;
            const auto shows = [&](const Day& day) { return ahead ? day.stamp <= from : day.closes() <= to; };
            while (shown < days.size() && shows(market.days[days[shown]->first])) ++shown;
            const Stamp right = !shown ? nothing
                : time ? market.days[days[shown - 1]->first].stamp : static_cast<Stamp>(days[shown - 1]->end) * ticks;
            const Stamp got = chart.reads[bar][value];
            ++wrong.of;
            if (got == right) continue;
            if (!wrong.bars++)
                wrong.first = "first at " + when(utc, from) + " UTC: expected " + market.text(what, right) + ", got "
                    + market.text(what, got);
            // Its price is the number of a row that this bar hasn't seen.
            const auto row = static_cast<std::size_t>(std::max<Stamp>(got / ticks, 1)) - 1;
            if (!ahead && !time && row < market.rows.size() && market.rows[row].to > to) ++wrong.ahead;
        }
        report.tell(where, asked[value], wrong);
    }
    // The run has to name the day off if nobody has told it, and no other date.
    const std::string warnings = strategy_get_run_warnings(static_cast<BacktestEngine*>(&chart));
    constexpr std::string_view code = "other_symbol_beside_unlisted_day", field = "\"first_day\":\"";
    const auto day = warnings.find(code) == std::string::npos ? std::string::npos : warnings.find(field);
    const auto named = day == std::string::npos ? "none" : warnings.substr(day + field.size(), 10);
    const auto right = market.passed_over == nowhere ? "none" : name_of(market.passed_over).substr(4);
    if (named != right)
        report.tell(where, "the warning of a day off that nobody has named",
                    {1, 1, "expected " + right + ", got " + named, 0, {}});
}

// Beside the exchange's own days a requested bar of several days is made of them, as on TradingView: it has the open of
// the first one, the highest high, the lowest low, the close of the last one and the volume of all.
void check_prices_of_days(const Market& market, const std::function<Where(const std::string&)>& place, Report& report) {
    static const auto asked = [] {
        std::vector<Asked> its;
        for (const Unit unit : {one_day, two_days, three_days})
            for (const bool ahead : {false, true}) {
                const auto name = in("request", unit) + (ahead ? " with lookahead" : "");
                its.push_back({What::requested_open, unit, ahead, name + ", open"});
                its.push_back({What::requested_high, unit, ahead, name + ", high"});
                its.push_back({What::requested_low, unit, ahead, name + ", low"});
                its.push_back({What::requested_close, unit, ahead, name + ", close"});
                its.push_back({What::requested_volume, unit, ahead, name + ", volume"});
            }
        return its;
    }();
    const auto width = std::to_string(market.kind.width);
    for (const File file : {by_opening, by_date}) {
        const Chart chart{std::string("a chart of hours, beside it ") + files[file], std::nullopt, market.bars, width,
                          width, file};
        const auto played = play(market, market.kind.hours, chart, asked, false);
        const auto right = [&market](std::size_t bar, std::size_t value) {
            return market.right_on(bar, asked[value], false);
        };
        const auto row = [](std::size_t bar) { return bar; };
        compare_alone(market, place(chart.name), asked, played, market.rows.size(), right, row, report);
    }
}

// Requests of three and four hours and of a day beside prints, on the rows and on a chart of an hour that the run
// joins. "The chart's last bar in front of such a close then waits for the print [...] and holds the print, as in a run
// over all bars at once. So does a requested bar that holds it, also where the print makes a chart bar of its own"
// (docs/pages/streaming.md). So a request shows a bar as soon as it has all of its rows and the chart bar reaches its
// end.
void check_beside_prints(const Market& market, const std::function<Where(const std::string&)>& place, Report& report) {
    static const auto asked = [] {
        std::vector<Asked> its;
        for (const Unit unit : {three_hours, four_hours, one_day})
            its.push_back({What::requested_close, unit, false, in("request", unit) + ", close"});
        return its;
    }();
    const auto& rows = market.rows;
    struct Short {
        std::size_t last;  // its last row
        Stamp ends;
        bool of_a_print = false;  // it opens where the count ends, with nothing but the print there
    };
    using Bars = std::vector<Short>;
    // "A comma begins a new count", and "windows joined by `U` share one grid, and the break between them counts"
    // (docs/pages/mtf.md). A bar in which the count ends is cut there. If it ends just there, the next has the print.
    const bool joined = is_joined(market.kind);
    const auto count_by = [&](Stamp width) {
        Bars made;
        Stamp from = 0, to = 0, number = 0;  // where this count begins and ends, and the bar in it
        for (std::size_t row = 0; row < rows.size(); ++row) {
            const auto& its = rows[row];
            const auto& day = market.days[its.day];
            const bool anew = its.from == day.opens() || (its.first && !joined);
            if (anew) {
                const auto holds = [&](const Piece& piece) { return piece.from == its.from; };
                from = its.from;
                to = joined ? day.closes() : std::find_if(day.pieces.begin(), day.pieces.end(), holds)->to;
            }
            const auto before = std::exchange(number, (its.from - from) / width);
            const auto ends = from + (number + 1) * width;
            const bool of_a_print = its.from == to;
            if (anew || number != before) made.push_back({row, of_a_print ? ends : std::min(ends, to), of_a_print});
            made.back().last = row;
        }
        return made;
    };
    Bars days;
    for (std::size_t row = 0; row < rows.size(); ++row) {
        if (row == 0 || rows[row].day != rows[row - 1].day) days.push_back({row, market.days[rows[row].day].closes()});
        days.back().last = row;
    }
    const std::array<Bars, 3> requested{count_by(180 * minute), count_by(240 * minute), days};
    const auto history = market.history();
    const auto of_rows = std::to_string(market.kind.width);
    for (const int width : {market.kind.width, 60}) {
        const auto bars = count_by(width * minute);
        const Chart chart{"", std::nullopt, market.bars, of_rows, std::to_string(width), no_file};
        for (const bool is_live : {false, true}) {
            const auto where = place(std::string(is_live ? "live" : "finished") + ", a chart of " + chart.timeframe);
            const auto played = play(market, market.kind.hours, chart, asked, is_live);
            const auto right = [&](std::size_t bar, std::size_t value) -> std::optional<Stamp> {
                const Short& now = bars[bar];
                if (is_live && now.last < history) return std::nullopt;
                const auto& its = requested[value];
                const auto is_over = [&now](const Short& one) { return one.last <= now.last && one.ends <= now.ends; };
                const auto next = std::partition_point(its.begin(), its.end(), is_over);
                // No page says whether a bar of a print alone shows at once or with the next session.
                if (next != its.end() && next->of_a_print && next->last <= now.last) return std::nullopt;
                return next == its.begin() ? nothing : static_cast<Stamp>(std::prev(next)->last + 1) * ticks;
            };
            const auto row = [&](std::size_t bar) { return bars[bar].last; };
            compare_alone(market, where, asked, played, bars.size(), right, row, report);
        }
    }
}

// Hours that the script names itself, as in `time("D", "1500-2000,2100-0500,0900-1400")`. As on TradingView,
// each part belongs to the date on which it ends, wherever it stands in the text. So this day opens at 21:00 of the
// evening before and closes at 20:00. In front of a day and behind it "D" is na, and "60" between its parts as well. A
// week goes on there, up to the opening of the next one, and this is where it closes. An end at 24:00 or above is still
// of the date on which the part begins, also if it is written as 0000: `1500-2900` puts the night behind its day, and a
// Friday's has the Friday's date. Without days a single part means each date, and several mean Monday to Friday: what
// trades behind 21:00 on a Friday is na then, and Monday opens on Sunday.
void check_by_a_text(const Market& market, const Where& where, Report& report) {
    struct Text {
        const char* hours;
        Parts its;  // of each trading date
    };
    const Parts by_night{{-1, 2100, 2900}, {0, 900, 1400}, {0, 1500, 2000}}, by_day{{0, 900, 1400}, {0, 1500, 2000}},
        up_to_night{{0, 900, 1400}, {0, 1500, 2900}}, up_to_midnight{{0, 0, 500}, {0, 900, 1400}, {0, 1500, 2400}};
    const Text texts[]{{"1500-2000,2100-0500,0900-1400", by_night},
                       {"2100-0500,1500-2000,0900-1400", by_night},
                       {"2100-0500,0900-1400,1500-2000", by_night},
                       {"1500-2000,0900-1400", by_day},
                       {"0900-1400,1500-2000", by_day},
                       {"0900-1400,1500-2900", up_to_night},
                       {"1500-2900,0900-1400", up_to_night},
                       {"0900-1400,1500-0000,0000-0500", up_to_midnight},
                       {"0000-0500,1500-2400,0900-1400", up_to_midnight},
                       {"1500-0000", {{0, 1500, 2400}}}};
    const Zone& zone = market.kind.zone;
    const auto width = std::to_string(market.kind.width);
    const Chart chart{"", std::nullopt, market.bars, width, width, no_file};
    for (const Text& text : texts)
        for (const char* const its_days : {":1234567", ""}) {
            const auto hours = std::string(text.hours) + its_days;
            const bool on_each_date = *its_days || text.its.size() == 1;
            std::vector<Asked> asked;
            for (const Unit unit : {one_day, week, one_hour}) {
                const auto name = std::string("(\"") + units[unit] + "\", \"" + hours + "\")";
                asked.push_back({What::opening, unit, false, "time" + name, hours});
                asked.push_back({What::end, unit, false, "time_close" + name, hours});
            }
            const auto begins = [&](int date, const Part& part) { return at(zone, date + part.day, part.from); };
            const auto ends = [&](int date, const Part& part) { return at(zone, date + part.day, part.to); };
            const auto opens = [&](int date) { return begins(date, text.its.front()); };
            const auto right = [&](std::size_t bar, std::size_t value) -> std::optional<Stamp> {
                const Stamp from = market.rows[bar].from;
                const int date = date_at(zone, from);
                const auto unit = asked[value].unit;
                const bool is_opening = asked[value].what == What::opening;
                if (unit == week) {
                    int monday = date - weekday(date) + 7;
                    while (opens(monday) > from) monday -= 7;
                    return opens(is_opening ? monday : monday + 7);
                }
                for (const int its : {date - 1, date, date + 1}) {
                    const Stamp closes = ends(its, text.its.back());
                    if ((!on_each_date && weekday(its) > 4) || from < opens(its) || closes <= from) continue;
                    if (unit == one_day) return is_opening ? opens(its) : closes;
                    const bool trades = std::any_of(text.its.begin(), text.its.end(), [&](const Part& part) {
                        return begins(its, part) <= from && from < ends(its, part);
                    });
                    return !trades ? nothing : is_opening ? from : from + 60 * minute;
                }
                return nothing;
            };
            const auto played = play(market, market.kind.hours, chart, asked, false);
            const auto row = [](std::size_t bar) { return bar; };
            compare_alone(market, where, asked, played, market.rows.size(), right, row, report);
        }
}

void check(const Kind& kind, Way way, const Happens& happens, bool lends, Report& report) {
    const Market market(kind, happens, way == on_file || way == told_by_file || beside[way] != no_file);
    const DaysOfMarket days(market);
    std::optional<internal::TradingDayScope> lent, lent_to_twin;
    if (lends) lent.emplace(days, kind.zone.name, kind.hours);
    if (lends && kind.same_hours) lent_to_twin.emplace(days, kind.zone.name, kind.same_hours);
    const auto parsed = [&kind](const char* text) {
        return native_calendar::parse_session(text, kind.zone.name, native_calendar::as_written);
    };
    const auto place = [&](const std::string& chart) { return Where{name(kind, way), facts[market.fact], chart}; };
    if (way == other_symbol) return check_as_another(market, place("a chart round the clock"), report);
    if (market.fact == own_prices) return check_prices_of_days(market, place, report);
    if (way == with_prints) return check_beside_prints(market, place, report);
    if (way == by_a_text) return check_by_a_text(market, place("a chart of hours"), report);
    const auto hours = parsed(kind.hours), others = parsed(kind.same_hours ? kind.same_hours : kind.hours);
    if (!hours || !others) return report.not_compared(place("each chart"), "the hours can't be read");

    struct Runs {
        Chart chart;
        Played its;
        std::optional<Played> other, finished;  // for the other text of these hours, and the finished run of a live one
    };
    std::vector<Runs> runs;
    for (const auto& chart : charts_of(market, way)) {
        const auto& asked = what_a_script_reads(chart.unit);
        runs.push_back({chart, play(market, kind.hours, chart, asked, way == live), std::nullopt, std::nullopt});
        if (kind.same_hours) runs.back().other = play(market, kind.same_hours, chart, asked, way == live);
        else if (way == live) runs.back().finished = play(market, kind.hours, chart, asked, false);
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
            const auto* const twin = if_any(other);
            if (chart.unit) compare_longer(market, where, chart, its, twin, witnesses, report);
            else compare_rows(market, where, chart, way == live, its, twin, if_any(finished), witnesses, report);
            compare_warnings(market, where, chart, its, report);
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

// Takes the name of a kind of hours, with a slash and the way in which it is asked. Without one, or with an empty one,
// everything is asked. Behind it the word `each` prints every value that is wrong, also those of `known`, and `counts`
// prints what belongs into `counts`, line by line. With `lent` the engine gets the market's own days, wherever it asks
// for them in src/trading_day.hpp. Then each row of `known` says whether it stays, and every value of it is printed.
int main(int count, char** words) {
    const std::string only = count > 1 ? words[1] : "";
    const std::set<std::string> also(words + std::min(count, 2), words + count);
    const Words how{also.count("each") + also.count("lent") > 0, also.count("counts") > 0, also.count("lent") > 0};
    Report report(how);
    bool found = false;
    for (const auto& kind : kinds)
        for (const Way way : ways_of(kind)) {
            if (!only.empty() && only != name(kind, way)) continue;
            found = true;
            report.plays(name(kind, way));
            for (const auto& happens : facts_of(kind, way))
                if (is_asked(kind, happens, way)) check(kind, way, happens, how.lent, report);
        }
    if (!found) std::cerr << "FAIL no kind of hours and no way has this name\n";
    return report.finish() && found ? 0 : 1;
}
