#pragma once

// What test_calendar_answers_agree.cpp still finds wrong. This list may only get shorter.

#include <cstddef>
#include <vector>

namespace calendar_answers {

// What has to be mended for a row to go.
enum Root {
    list_of_days, days_of_the_rows, longer_periods, bars_on_file, words_of_the_session, finished_and_live
};
constexpr const char* roots[]{"one list of trading days", "the days that only the rows show",
                              "weeks, months and several days", "the day of a bar on file",
                              "the words of the session", "one way for finished and live runs"};

// Something that is wrong, by its cause. A fact, a chart or a value stands for all that begin so, several are parted by
// a bar, and without any it is each one. The first row that fits and is counted for these hours takes the value. So
// the ones that take everything of some hours stand at the end. A row keeps its number for good. If its reason begins
// with `!`, a script sees a price from the future somewhere in it: no version may go out with such a row. A run that
// stops too soon has no values and no row.
struct Known {
    int number;
    Root root;
    const char *fact, *chart, *asked;
    const char* reason;
    const char* issue;  // under which people know it
};
const std::vector<Known> known{
    // Weeks, months and several days.
    {28, longer_periods, "plain", "2D by opening, beside it all by date, without|3D by opening, beside it all by date,"
     " without", "request(\"W\")|request(\"2W\")|request(\"M\")",
     "! In front of a bar that the chart lacks the week or the month that ends in it is shown already.", "none yet"},
    {24, longer_periods, "a week of days off", "3D", "request(\"W\")",
     "On a ready bar of three days that goes on behind a week of days off, the week in front of these is still shown.",
     "none yet"},
    {23, longer_periods, "a year that begins with a day off that nobody names", "",
     "request(\"M\"), time|request(\"2W\"), time",
     "A requested month or pair of weeks that begins with a day off opens with this day's usual opening.", "none yet"},
    {55, longer_periods, "a Friday off that trades for Monday", "a chart of hours|2D|3D", "request(\"2W\")",
     "Where Mondays have no night of their own, the evening of a Friday off that counts for Monday is a pair of weeks"
     " by itself.",
     "none yet"},
    {56, longer_periods, "a week without any trading", "2W", "the bar's time",
     "A pair of weeks that begins with a week without any trading opens with this week's usual night.", "none yet"},
    {21, longer_periods, "", "no chart",
     "inside: session_period_open_ms(), the week's opening|inside: session_period_open_ms(), the month's opening",
     "A place inside opens a week or a month with a day off that the run has named.", "none yet"},
    {33, longer_periods, "a week of days off|a day that opens late|a Friday off that trades for Monday", "no chart",
     "inside: session_period_open_ms(), the week's opening",
     "So it does where a Monday opens on the weekend, on top of what is wrong there.", "none yet"},
    {18, longer_periods, "a day off that nobody names", "", "",
     "With `24x7` a date without a bar doesn't count for several days, as it does with `1700-1700`.", "none yet"},

    // The day of a bar on file.
    {17, bars_on_file, "a Monday off that nobody names|a year that begins with a day off that nobody names", "1W|1M",
     "request(\"W\") with lookahead|request(\"M\") with lookahead",
     "With lookahead a chart of weeks or months shows the one before its own beside the exchange's, if this begins with"
     " a day off that nobody names.",
     "none yet"},
    {25, bars_on_file, "a night alone in front of days off", "", "request(\"W\")",
     "With a night alone beside them the exchange's weeks count for other days on ready bars of several days.",
     "#1808"},
    {26, bars_on_file, "a Friday off that trades for Monday", "", "request(\"W\")",
     "! A Friday off that trades for Monday stays in the old week on ready bars beside the exchange's weeks.",
     "none yet"},
    {27, bars_on_file, "", "2D by date|3D by date", "request(\"D\")",
     "A ready bar of several days whose stamp is a date ends a day early in New York, where midnight in UTC lies on the"
     " evening before.",
     "#1808"},
    {29, longer_periods, "", "2D|3D", "the bar's time_close|request(\"D\")",
     "The end of a ready bar of several days goes by the weekdays of the hours and not by the days on file.", "#1808"},
    {32, longer_periods, "a day off that nobody names|a Monday off that nobody names|a year that begins with a day off",
     "2D|3D", "the bar's time_close|request(\"D\")",
     "So it does where a Monday opens on the weekend, on top of what is wrong there.", "#1808"},

    {57, bars_on_file, "a date without a bar beside a named day off", "1D by date", "request(\"2D\")",
     "On ready daily bars that are stamped with their dates a bar of two days is over in front of a weekday without a"
     " bar, though this one counts.",
     "none yet"},
    {54, bars_on_file, "a Friday off that nobody names|two Fridays off that nobody names",
     "1W by opening|2W by opening", "",
     "! Where a ready bar of weeks opens on the evening of a Friday off that nobody names, the week in front of it"
     " closes with this Friday, and a pair of weeks has the usual opening. Beside entries that name their days, that"
     " evening counts for the old week as well, and `D` shows Monday's price there.",
     "none yet"},

    {64, longer_periods, "a day that opens late", "1W by date, beside it days by opening", "request(\"2W\")",
     "On ready weeks that are stamped with their dates a pair of weeks comes a bar late, if the exchange's days beside"
     " them are stamped at their openings and one of them opens late.",
     "none yet"},
    {65, longer_periods, "a Friday off that nobody names, behind an evening for Monday"
     "|two Fridays off that nobody names",
     "2D by date, beside it days by opening|3D by date, beside it days by opening", "request(\"W\")|request(\"2W\")",
     "Monday's bar on file opens on Thursday's evening there, and on ready bars of several days that are stamped with"
     " their dates the week in front of it takes it in.",
     "none yet"},

    {38, bars_on_file, "", "", "the run's word on the date that is passed over",
     "Somebody trades on a date that the exchange's days pass over, and the run doesn't say for which day it counts"
     " this.",
     "none yet"},
    {42, bars_on_file, "a bar that a file of openings has lost", "", "request(\"W\")|request(\"2W\")",
     "! Where a file of openings has lost Monday's bar the week before is over with its Thursday.", "none yet"},
    {58, bars_on_file, "a flat bar on file for a weekday without trading", "a chart of hours", "request(\"D\"), time",
     "A requested day for which the file has a flat bar alone opens at the stamp of this bar, such as midnight in UTC.",
     "none yet"},
    {63, bars_on_file, "a day off that nobody names", "a chart round the clock", "request(\"D\"), ",
     "Another symbol's file without ends has the same stamps whether a day off was joined with the next date or nobody"
     " traded. So its bar in front of a day off that nobody names comes a day late.",
     "none yet"},

    // The words of the session.
    {44, words_of_the_session, "an evening of a day off that has a bar on file", "", "session.islastbar",
     "Behind an evening outside the hours no later day has a last bar.", "none yet"},
    {3, words_of_the_session, "", "", "session.",
     "The session's words go by the usual hours alone. They leave out a Saturday that only the rows or the list show,"
     " the evening behind one, and the last bar of a date with hours of its own round the clock.",
     "none yet"},

    // Behind the words, for the days of the exchange's file take all others of their hours.
    {47, longer_periods, "closes of the exchange's own", "", "request(\"2D\")|request(\"3D\")",
     "Within the day a bar of several days closes with the day's last row and not at the exchange's own close.",
     "none yet"},
    {62, longer_periods, "prices and volumes of the exchange's own", "", "request(\"2D\")|request(\"3D\")",
     "Within the day a bar of several days has the prices and the volume of its rows, and not those of the exchange's"
     " own days.",
     "none yet"},
    {39, bars_on_file, "", "",
     "time(\"2D\")|time_close(\"2D\")|request(\"2D\")|time(\"3D\")|time_close(\"3D\")|request(\"3D\")",
     "Several days count a date that the exchange's days pass over, and leave one out that they have.", "none yet"},
    {40, bars_on_file, "", "2D|3D", "", "So do the bars of a chart of several days that the run joins.", "none yet"},
    {41, bars_on_file, "a Monday off|two days off in a row|a bar that the file has lost|a day off behind an evening|"
     "a day off that trades by night|a night alone that the file passes over", "", "",
     "! What trades on a date that the exchange's days pass over goes to the day in front of it, and this one into the"
     " new week.",
     "none yet"},
    {46, bars_on_file, "", "", "",
     "! A date that the exchange's days have is no day where the hours or the named days off leave it out.",
     "none yet"},

    // The days that only the rows show.
    {8, days_of_the_rows, "a Saturday that nobody names", "1D|2D|3D|1W", "request(\"D\"), close",
     "! Where the hours change from a date on, one Saturday that nobody names keeps `D` a day back beside the"
     " exchange's days, on every date that closes later than it.",
     "#1808"},
    {11, longer_periods, "a Saturday that nobody names|the list of all trading days", "2D|3D",
     "request(\"W\")|request(\"M\")",
     "! Where the hours change from a date on, weeks leave a Saturday out on ready bars of several days.", "none yet"},
    {15, days_of_the_rows, "a Saturday that nobody names", "", "time_tradingday",
     "time_tradingday gives a Saturday that only the rows show the date of the Monday behind it.", "none yet"},
    {16, longer_periods, "a Saturday that nobody names", "1D|2D|3D|1W", "time_close(\"W\")|the bar's time_close",
     "On a chart of days or longer a week that ends with a Saturday that nobody names closes with its Friday.",
     "none yet"},
    {37, longer_periods, "a Saturday that nobody names|the list of all trading days", "1W", "request(\"D\")",
     "On a ready bar of a week that ends with a Saturday `D` shows its Friday.", "none yet"},
    {9, days_of_the_rows, "a Saturday that nobody names", "", "",
     "! Beside entries that name their days, or where the hours change from a date on, a Saturday that only the rows"
     " show has no day at all. Written in one entry the same hours give it one.",
     "none yet"},
    {52, days_of_the_rows, "a print at each close and each break", "live", "",
     "Where only the rows show that a Monday's night lies on Sunday's evening, a live run ends the last bar of that"
     " night in front of the print there and never takes it. Its finished run has it.",
     "none yet"},

    // One list of trading days.
    {51, list_of_days, "a print at each close, also of half days", "", "request(\"180\")|request(\"240\")",
     "A requested bar of hours that the named end of a half day cuts short is over in front of the print there, and"
     " none has this. `D` has it.",
     "none yet"},
    {10, list_of_days, "a Saturday that nobody names|a Saturday with hours of its own|the list of all trading days",
     "1D", "",
     "Where the hours change from a date on, a Saturday has no day on the exchange's own daily bars, whoever names it.",
     "none yet"},
    {5, list_of_days, "a Saturday with hours of its own", "", "",
     "! The Saturday's own evening stays with the Monday whose window lies on it, too.", "none yet"},
    {4, list_of_days, "a Saturday with hours of its own|the list of all trading days",
     "1D|2D|3D|1W|1M|a chart of hours", "",
     "! A text of several entries, or one whose hours change from a date on, has no day for a Saturday with hours of"
     " its own or on the list of all trading days, where a chart is joined or the exchange's days lie beside it. There"
     " the Saturday belongs to its neighbour.",
     "none yet"},
    {6, list_of_days, "a Friday off that trades for Monday|a day that opens two evenings ahead", "1D|1W|2W", "",
     "Beside entries that name their days the hours of a day off that count for another date are a day of their own on"
     " a chart that the run joins, and stay in the old week.",
     "none yet"},
    {7, list_of_days, "a day off that trades in its evening", "", "",
     "Beside entries that name their days an evening alone on a day off has no day of its own.", "none yet"},
    {34, list_of_days, "an evening of a day off without trading", "a chart of hours", "the time of the bar to come",
     "An evening that a date has by hours of its own falls away if it lies on a day off.", "none yet"},
    {35, list_of_days, "a print at each Friday's close|a print in front of a day off", "a chart of hours",
     "the time of the bar to come",
     "A live run that is told of its prints doesn't name one as the bar to come, as its finished run does.",
     "none yet"},
    {31, list_of_days, "a print in front of a day off", "", "",
     "Where Sundays open later than the other evenings, the run doesn't know that its days meet. So the print in front"
     " of a day off itself counts for the day behind it.",
     "none yet"},
    {14, list_of_days, "a print at each Friday's close|a print in front of a day off", "1D", "",
     "The print at Friday's close makes a daily bar of its own.", "#1807"},
    {30, list_of_days, "a print in front of a day off", "", "",
     "The print in front of a day off opens the next trading day, its week and its month, though it is the last price"
     " of the day before.",
     "none yet"},
    {50, list_of_days, "", "a chart of hours", "time_close(\"D\")",
     "If a `U` joins the night to the day behind it, a Monday whose night is on Friday's evening closes on that"
     " Saturday, where nobody trades.",
     "none yet"},
    {19, list_of_days, "a Saturday with hours of its own|the list of all trading days", "no chart", "inside: ",
     "Places inside don't know a Saturday that only the lists of the run name.", "none yet"},
    {20, list_of_days, "a Saturday with hours of its own|the list of all trading days", "no chart",
     "inside: in_session()|inside: session_trades_at()|inside: session_day_ordinal()|inside: session_period_open_ms()",
     "Nor do they on hours with a night, or the evening behind it.", "none yet"},
    {22, list_of_days, "", "no chart", "inside: ",
     "Places inside give the night in front of a Monday, on Friday's evening, the Saturday's date and its close.",
     "none yet"},
    {61, list_of_days, "", "no chart", "inside: ",
     "Where the hours name no days, places inside don't know on which of its two evenings a Monday opens by the rows.",
     "none yet"},

    // Finished and live runs that part.
    {53, finished_and_live, "a print at each close and each break", "finished", "request(\"180\")",
     "Over history a requested bar that ends together with the chart's bar comes one bar late behind a print at a break"
     " that a `U` joins. A live run has it in time.",
     "none yet"},

    // What is left takes all others of its hours.
    {60, list_of_days, "", "", "",
     "Hours in several entries that name no days have only Friday's evening in front of a Monday. In one entry they"
     " have Sunday's as well.",
     "none yet"},
    {2, list_of_days, "", "", "",
     "! A Monday whose first window lies two days ahead opens on the last trading date in front of it, at that time of"
     " the day. So Friday is over there, and the bars of the weekend lie in no session.",
     "#1807, #1808, #1810"},
    {13, list_of_days, "", "", "",
     "The windows of a Monday that lie on the weekend are read by their time of the day alone. Their bars lie in no"
     " session, and the day ends at the latest of these times.",
     "#1807"},
};

// On which hours and in which way, as in the test's argument, on how many values and on how many of their bars, and on
// how many of these a price from the future. The test prints these lines anew if `counts` stands behind that argument.
struct Count {
    int row;
    const char* market;
    std::size_t values, bars, ahead = 0;
};
// Since the test lays two Fridays off that nobody names beside the one, and asks a ready chart of days for three days
// and for several days ahead, the same program counts more: 9,043 values on 652,462 bars and 325 from the future, for
// 8,045 on 624,373 and 323 before.
const std::vector<Count> counts{
    {2, "ahead/all_beside", 57, 2098, 34},  // until a Monday behind its Saturday opens with its own next window
    {2, "ahead/days_beside", 42, 1492},
    {2, "ahead/live", 26, 1698},
    {2, "ahead/on_file", 83, 531, 5},  // until a Monday behind its Saturday opens with its own next window
    {2, "ahead/rows", 58, 2693},
    {2, "changed/rows", 58, 2531},
    {3, "entries/rows", 2, 48},
    {3, "friday/rows", 4, 4},
    {3, "half/rows", 4, 4},
    {3, "joined/rows", 4, 4},
    {3, "night/all_beside", 4, 6},
    {3, "night/days_beside", 4, 6},
    {3, "night/live", 4, 6},
    {3, "night/rows", 4, 6},
    {3, "night/told_by_file", 6, 12},
    {3, "one/all_beside", 4, 4},
    {3, "one/days_beside", 4, 4},
    {3, "one/live", 2, 2},
    {3, "one/rows", 4, 4},
    {3, "own_night/rows", 4, 8},
    {3, "pause/rows", 4, 8},
    {3, "round/live", 2, 2},
    {3, "round/rows", 4, 4},
    {3, "weekday_nights/all_beside", 5, 8},
    {3, "weekday_nights/days_beside", 5, 8},
    {3, "weekday_nights/live", 2, 5},  // the same Saturday, in the run that stopped
    {3, "weekday_nights/rows", 5, 8},
    {3, "weekday_nights/told_by_file", 6, 12},
    {4, "entries/live", 2, 2},  // yes is right here, and the twin in one entry says no
    {4, "moved/all_beside", 5, 10},
    {4, "moved/days_beside", 5, 10},
    {4, "own_night/rows", 1, 1},
    {4, "weekday_nights/all_beside", 21, 569, 36},
    {4, "weekday_nights/days_beside", 26, 881},
    {4, "weekday_nights/live", 1, 18},
    {4, "weekday_nights/rows", 1, 18},
    {5, "evening/all_beside", 40, 740, 14},
    {5, "evening/days_beside", 31, 428},
    {5, "evening/live", 22, 108},
    {5, "evening/on_file", 32, 36, 2},  // D on ready weeks, for a later price of W
    {5, "evening/rows", 41, 953},
    {5, "weekday_nights/all_beside", 38, 824, 20},
    {5, "weekday_nights/days_beside", 17, 225},  // the chart's bar ends rightly, and the old value lies behind it
    {5, "weekday_nights/live", 22, 302},  // the run no longer stops on that Saturday
    {5, "weekday_nights/on_file", 14, 14, 2},  // D on ready weeks, for a later price of W
    {5, "weekday_nights/rows", 40, 1121},
    {6, "own_night/rows", 2, 10},
    {7, "evening/rows", 6, 51},
    {7, "friday/rows", 5, 17},
    {7, "own_night/rows", 5, 25},
    {8, "moved/days_beside", 4, 65, 2},
    {9, "entries/rows", 86, 6928},
    {9, "friday/rows", 87, 2136},
    {9, "moved/all_beside", 29, 66, 2},
    {9, "moved/days_beside", 37, 262},
    {9, "moved/rows", 29, 82},
    {9, "own_night/rows", 92, 3277},
    {9, "weekday_nights/all_beside", 6, 30},
    {9, "weekday_nights/days_beside", 6, 30},
    {9, "weekday_nights/rows", 8, 32},
    {10, "moved/on_file", 87, 808},
    {11, "moved/on_file", 18, 41, 1},
    {13, "evening/rows", 2, 548},
    {14, "entries/rows", 32, 576},
    {14, "round/rows", 28, 387},
    {15, "half/rows", 1, 13},
    {15, "joined/rows", 1, 23},
    {15, "one/rows", 1, 7},
    {15, "pause/rows", 1, 10},
    {15, "round/rows", 1, 24},
    {16, "half/rows", 3, 6},
    {16, "joined/on_file", 6, 12},
    {16, "joined/rows", 3, 6},
    {16, "moved/on_file", 12, 33},
    {16, "one/on_file", 6, 12},
    {16, "one/rows", 3, 6},
    {16, "pause/rows", 3, 6},
    {16, "round/rows", 4, 7},
    {17, "ahead/all_beside", 4, 4},
    {17, "evening/all_beside", 4, 4},
    {17, "moved/all_beside", 4, 4},
    {17, "night/all_beside", 4, 4},
    {17, "one/all_beside", 4, 4},
    {17, "weekday_nights/all_beside", 4, 4},
    {18, "clock/on_file", 48, 2445},
    {18, "clock/rows", 60, 15491},
    {19, "entries/rows", 4, 100},
    {19, "friday/rows", 5, 40},
    {19, "half/rows", 1, 14},
    {19, "joined/rows", 1, 24},
    {19, "moved/rows", 5, 35},
    {19, "one/rows", 1, 8},
    {19, "own_night/rows", 5, 65},
    {19, "pause/rows", 1, 12},
    {19, "round/rows", 1, 25},
    {20, "night/rows", 5, 93},
    {20, "weekday_nights/rows", 3, 63},
    {21, "friday/rows", 4, 241},
    {21, "half/rows", 4, 458},
    {21, "joined/rows", 4, 788},
    {21, "moved/rows", 3, 214},
    {21, "night/rows", 7, 1014},
    {21, "one/rows", 4, 262},
    {21, "own_night/rows", 4, 407},
    {21, "pause/rows", 4, 390},
    {21, "round/rows", 4, 822},
    {21, "weekday_nights/rows", 7, 1014},
    {22, "broken_night/rows", 6, 836},
    {22, "night/rows", 76, 12537},
    {22, "two_evenings/rows", 6, 1056},
    {22, "united/rows", 9, 1617},
    {22, "weekday_nights/rows", 16, 567},
    {23, "own_night/rows", 2, 312},
    {24, "ahead/on_file", 8, 24},  // three days by date have what three days by opening have
    {24, "evening/on_file", 8, 14},
    {24, "joined/on_file", 4, 4},
    {24, "moved/on_file", 4, 6},
    {24, "night/on_file", 8, 14},
    {24, "one/on_file", 4, 6},
    {24, "weekday_nights/on_file", 8, 14},
    {25, "night/on_file", 10, 30},
    {25, "weekday_nights/on_file", 10, 36},
    {26, "one/on_file", 5, 16, 9},
    {27, "one/on_file", 56, 648},
    {28, "ahead/on_file", 4, 4, 4},
    {28, "evening/on_file", 4, 4, 4},
    {28, "joined/on_file", 4, 4, 4},
    {28, "moved/on_file", 4, 4, 4},
    {28, "night/on_file", 4, 4, 4},
    {28, "one/on_file", 4, 4, 4},
    {28, "weekday_nights/on_file", 4, 4, 4},
    {29, "joined/on_file", 48, 650},
    {29, "moved/on_file", 48, 658},
    {29, "night/on_file", 44, 616},
    {29, "one/on_file", 32, 440},
    {29, "weekday_nights/on_file", 50, 626},
    {30, "round/live", 7, 220},
    {30, "round/rows", 14, 301},
    {31, "late_sunday/live", 14, 326},
    {31, "late_sunday/rows", 35, 499},
    {32, "ahead/on_file", 36, 558},
    {32, "evening/on_file", 36, 558},
    {33, "ahead/rows", 3, 216},
    {33, "changed/rows", 3, 216},
    {33, "evening/rows", 2, 121},
    {34, "night/all_beside", 1, 1},
    {34, "night/days_beside", 1, 1},
    {34, "night/rows", 1, 1},
    {34, "weekday_nights/all_beside", 1, 1},
    {34, "weekday_nights/days_beside", 1, 1},
    {34, "weekday_nights/rows", 1, 1},
    {35, "late_sunday/live", 1, 8},
    {35, "round/live", 2, 14},
    {37, "joined/on_file", 4, 4},
    {37, "moved/on_file", 6, 6},
    {37, "one/on_file", 5, 5},
    {38, "joined/told_by_file", 58, 58},
    {38, "night/told_by_file", 121, 121},
    {38, "one/told_by_file", 58, 58},
    {38, "weekday_nights/told_by_file", 121, 121},
    {39, "joined/told_by_file", 327, 79704},
    {39, "night/told_by_file", 585, 95744},
    {39, "one/told_by_file", 481, 42064},
    {39, "weekday_nights/told_by_file", 653, 111883},
    {40, "joined/told_by_file", 391, 1615},
    {40, "night/told_by_file", 511, 2326},
    {40, "one/told_by_file", 538, 2606},
    {40, "weekday_nights/told_by_file", 677, 2933},
    {41, "joined/told_by_file", 222, 2526},
    {41, "night/told_by_file", 268, 4735, 20},
    {41, "one/told_by_file", 405, 4953, 16},
    {41, "weekday_nights/told_by_file", 483, 11913, 20},
    {42, "night/told_by_file", 4, 171, 19},
    {42, "one/told_by_file", 4, 63, 7},
    {42, "weekday_nights/told_by_file", 4, 171, 19},
    {44, "one/told_by_file", 3, 111},
    {46, "night/told_by_file", 180, 689, 22},
    {46, "one/told_by_file", 8, 10},
    {46, "weekday_nights/told_by_file", 240, 3460, 43},
    {47, "joined/told_by_file", 8, 9710},
    {47, "night/told_by_file", 8, 8022},
    {47, "one/told_by_file", 8, 2958},
    {47, "weekday_nights/told_by_file", 8, 8022},
    {50, "united/live", 2, 168},
    {50, "united/rows", 2, 308},
    {51, "noon/prints", 8, 84},
    {52, "sunday_night/prints", 2, 172},
    {53, "united_noon/prints", 1, 39},
    {54, "night/on_file", 19, 29},
    {54, "weekday_nights/on_file", 37, 75, 4},
    {55, "own_night/rows", 4, 214},
    {56, "night/all_beside", 1, 1},
    {56, "night/days_beside", 1, 1},
    {56, "night/rows", 1, 1},
    {57, "moved/on_file", 3, 3},
    {57, "one/on_file", 3, 3},
    {58, "night/told_by_file", 1, 18},
    {58, "weekday_nights/told_by_file", 1, 18},
    {60, "unnamed_entries/rows", 109, 25720},
    {61, "unnamed/rows", 10, 4272},
    {62, "joined/told_by_file", 40, 48550},
    {62, "night/told_by_file", 40, 40110},
    {62, "one/told_by_file", 40, 14790},
    {62, "weekday_nights/told_by_file", 40, 40110},
    {63, "joined/other_symbol", 2, 48},
    {64, "evening/on_file", 3, 4},
    {64, "night/on_file", 3, 3},
    {64, "weekday_nights/on_file", 3, 4},
    {65, "night/on_file", 18, 48},
    {65, "weekday_nights/on_file", 18, 48},
};

}  // namespace calendar_answers
