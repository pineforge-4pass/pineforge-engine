#pragma once

// What test_calendar_answers_agree.cpp still finds wrong. This list may only get shorter.

#include <cstddef>
#include <vector>

namespace calendar_answers {

// What has to be mended for a row to go.
enum Root { order_of_the_text, list_of_days, days_of_the_rows, longer_periods, bars_on_file, words_of_the_session };
constexpr const char* roots[]{"the order in which hours are written", "one list of trading days",
                              "the days that only the rows show", "weeks, months and several days",
                              "the day of a bar on file", "the words of the session"};

// Something that is wrong, by its cause. A fact, a chart or a value stands for all that begin so, several are parted by
// a bar, and without any it is each one. The first row that fits and is counted for these hours takes the value. So
// the ones that take everything of some hours stand at the end. A row keeps its number for good.
struct Known {
    int number;
    Root root;
    const char *fact, *chart, *asked;
    const char* reason;
    const char* issue;  // under which people know it
};
const std::vector<Known> known{
    {1, order_of_the_text, "", "", "",
     "The day written first makes a day that begins in the morning and has the night behind it, not in front.",
     "#1807, #1808, #1810"},

    // Weeks, months and several days.
    {28, longer_periods, "plain", "2D by opening, beside it all by date, without|3D by opening, beside it all by date,"
     " without", "request(\"W\")|request(\"M\")",
     "In front of a bar that the chart lacks the week or the month that ends in it is shown already.", "none yet"},
    {24, longer_periods, "a week of days off", "3D", "request(\"W\")",
     "On a ready bar of three days that goes on behind a week of days off, the week in front of these is still shown.",
     "none yet"},
    {23, longer_periods, "a year that begins with a day off that nobody names", "", "request(\"M\"), time",
     "A requested month that begins with a day off opens with this day's usual opening.", "none yet"},
    {21, longer_periods, "", "no chart", "inside: session_period_open_ms(), the week's opening",
     "A place inside opens a week with a day off that the run has named.", "none yet"},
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
     "A Friday off that trades for Monday stays in the old week on ready bars beside the exchange's weeks.",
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

    // The words of the session.
    {3, words_of_the_session, "", "", "session.",
     "The session's words go by the usual hours alone. They leave out a Saturday that only the rows or the list show,"
     " the evening behind one, and the last bar of a date with hours of its own round the clock.",
     "none yet"},

    // The days that only the rows show.
    {8, days_of_the_rows, "a Saturday that nobody names", "1D|2D|3D|1W", "request(\"D\"), close",
     "Where the hours change from a date on, one Saturday that nobody names keeps `D` a day back beside the exchange's"
     " days, on every date that closes later than it.",
     "#1808"},
    {11, longer_periods, "a Saturday that nobody names|the list of all trading days", "2D|3D",
     "request(\"W\")|request(\"M\")",
     "Where the hours change from a date on, weeks leave a Saturday out on ready bars of several days.", "none yet"},
    {15, days_of_the_rows, "a Saturday that nobody names", "", "time_tradingday",
     "time_tradingday gives a Saturday that only the rows show the date of the Monday behind it.", "none yet"},
    {16, longer_periods, "a Saturday that nobody names", "1D|2D|3D|1W", "time_close(\"W\")|the bar's time_close",
     "On a chart of days or longer a week that ends with a Saturday that nobody names closes with its Friday.",
     "none yet"},
    {37, longer_periods, "a Saturday that nobody names|the list of all trading days", "1W", "request(\"D\")",
     "On a ready bar of a week that ends with a Saturday `D` shows its Friday.", "none yet"},
    {9, days_of_the_rows, "a Saturday that nobody names", "", "",
     "Beside entries that name their days, or where the hours change from a date on, a Saturday that only the rows show"
     " has no day at all. Written in one entry the same hours give it one.",
     "none yet"},

    // One list of trading days.
    {10, list_of_days, "a Saturday that nobody names|a Saturday with hours of its own|the list of all trading days",
     "1D", "",
     "Where the hours change from a date on, a Saturday has no day on the exchange's own daily bars, whoever names it.",
     "none yet"},
    {5, list_of_days, "a Saturday with hours of its own", "", "",
     "The Saturday's own evening stays with the Monday whose window lies on it, too.", "none yet"},
    {4, list_of_days, "a Saturday with hours of its own|the list of all trading days",
     "1D|2D|3D|1W|1M|a chart of hours", "",
     "A text of several entries, or one whose hours change from a date on, has no day for a Saturday with hours of its"
     " own or on the list of all trading days, where a chart is joined or the exchange's days lie beside it. There the"
     " Saturday belongs to its neighbour.",
     "none yet"},
    {6, list_of_days, "a Friday off that trades for Monday|a day that opens two evenings ahead", "1D|1W", "",
     "Beside entries that name their days the hours of a day off that count for another date are a day of their own on"
     " a chart that the run joins, and stay in the old week.",
     "none yet"},
    {7, list_of_days, "a day off that trades in its evening", "", "",
     "Beside entries that name their days an evening alone on a day off has no day of its own.", "none yet"},
    {12, list_of_days, "a day that opens late", "1D", "the bar's",
     "Beside entries that name their days the daily bar of a date that opens late has the usual opening.", "none yet"},
    {36, list_of_days, "a day that opens late", "1D", "time(\"W\")|request(\"D\") with lookahead",
     "And on that bar `D` with lookahead is still the day before, and the week the old one.", "none yet"},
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
    {19, list_of_days, "a Saturday with hours of its own|the list of all trading days", "no chart", "inside: ",
     "Places inside don't know a Saturday that only the lists of the run name.", "none yet"},
    {20, list_of_days, "a Saturday with hours of its own|the list of all trading days", "no chart",
     "inside: in_session()|inside: session_trades_at()|inside: session_day_ordinal()|inside: session_period_open_ms()",
     "Nor do they on hours with a night, or the evening behind it.", "none yet"},
    {22, list_of_days, "", "no chart", "inside: ",
     "Places inside give the night in front of a Monday, on Friday's evening, the Saturday's date and its close.",
     "none yet"},

    // What is left takes all others of its hours.
    {2, list_of_days, "", "", "",
     "A Monday whose first window lies two days ahead opens on the last trading date in front of it, at that time of"
     " the day. So Friday is over there, and the bars of the weekend lie in no session.",
     "#1807, #1808, #1810"},
    {13, list_of_days, "", "", "",
     "The windows of a Monday that lie on the weekend are read by their time of the day alone. Their bars lie in no"
     " session, and the day ends at the latest of these times.",
     "#1807"},
};

// On which hours and in which way, as in the test's argument, on how many values and on how many of their bars.
struct Count {
    int row;
    const char* market;
    std::size_t values, bars;
};
const std::vector<Count> counts{
    {1, "behind/rows", 2258, 751570}, {1, "behind/days_beside", 2049, 494055}, {1, "behind/all_beside", 1959, 493524},
    {1, "behind/on_file", 768, 20930}, {1, "behind/live", 368, 162454},

    {2, "ahead/rows", 1423, 245690}, {2, "ahead/days_beside", 1168, 97496}, {2, "ahead/all_beside", 963, 128061},
    {2, "ahead/on_file", 443, 6961}, {2, "ahead/live", 299, 60406}, {2, "changed/rows", 1257, 167382},

    {3, "one/rows", 4, 4}, {3, "one/days_beside", 4, 4}, {3, "one/all_beside", 4, 4}, {3, "one/live", 2, 2},
    {3, "joined/rows", 4, 4}, {3, "pause/rows", 4, 8}, {3, "half/rows", 4, 4}, {3, "round/rows", 4, 4},
    {3, "round/live", 2, 2}, {3, "entries/rows", 2, 48}, {3, "friday/rows", 4, 4}, {3, "own_night/rows", 4, 8},
    {3, "night/rows", 4, 6}, {3, "night/days_beside", 4, 6}, {3, "night/all_beside", 4, 6}, {3, "night/live", 4, 6},
    {3, "weekday_nights/rows", 7, 12}, {3, "weekday_nights/days_beside", 7, 12},
    {3, "weekday_nights/all_beside", 7, 12}, {3, "weekday_nights/live", 2, 5},

    {4, "friday/rows", 23, 25}, {4, "own_night/rows", 24, 26}, {4, "entries/rows", 23, 25}, {4, "entries/live", 1, 1},
    {4, "moved/rows", 23, 25}, {4, "moved/days_beside", 27, 34}, {4, "moved/all_beside", 25, 32},
    {4, "weekday_nights/rows", 25, 45}, {4, "weekday_nights/days_beside", 44, 902},
    {4, "weekday_nights/all_beside", 37, 588}, {4, "weekday_nights/live", 1, 18},

    {5, "evening/rows", 93, 4346}, {5, "evening/days_beside", 81, 2973}, {5, "evening/all_beside", 78, 2803},
    {5, "evening/on_file", 49, 421}, {5, "evening/live", 34, 2663}, {5, "weekday_nights/rows", 90, 2106},
    {5, "weekday_nights/days_beside", 79, 1851}, {5, "weekday_nights/all_beside", 76, 1642},
    {5, "weekday_nights/on_file", 39, 249}, {5, "weekday_nights/live", 1, 1},

    {6, "friday/rows", 15, 20}, {6, "own_night/rows", 15, 20}, {6, "entries/rows", 15, 20}, {6, "evening/rows", 18, 49},
    {6, "evening/days_beside", 16, 47}, {6, "evening/all_beside", 16, 45}, {6, "weekday_nights/rows", 21, 27},
    {6, "weekday_nights/days_beside", 17, 23}, {6, "weekday_nights/all_beside", 17, 21},

    {7, "friday/rows", 5, 17}, {7, "own_night/rows", 5, 25}, {7, "evening/rows", 19, 2371},

    {8, "moved/days_beside", 4, 65},

    {9, "entries/rows", 76, 6814}, {9, "friday/rows", 77, 2023}, {9, "own_night/rows", 82, 3164},
    {9, "moved/rows", 28, 81}, {9, "moved/days_beside", 35, 260}, {9, "moved/all_beside", 28, 65},
    {9, "weekday_nights/rows", 8, 32}, {9, "weekday_nights/days_beside", 6, 30},
    {9, "weekday_nights/all_beside", 6, 30},

    {10, "moved/on_file", 33, 281},
    {11, "moved/on_file", 9, 18},

    {12, "friday/rows", 1, 1}, {12, "own_night/rows", 1, 1}, {12, "entries/rows", 1, 1}, {12, "evening/rows", 2, 11},
    {12, "weekday_nights/rows", 1, 1},

    {13, "evening/rows", 192, 25810}, {13, "evening/days_beside", 123, 12732}, {13, "evening/all_beside", 125, 12734},
    {13, "evening/on_file", 92, 763}, {13, "evening/live", 101, 9664},

    {14, "round/rows", 20, 270}, {14, "entries/rows", 26, 428},

    {15, "one/rows", 1, 7}, {15, "joined/rows", 1, 23}, {15, "pause/rows", 1, 10}, {15, "half/rows", 1, 13},
    {15, "round/rows", 1, 24},

    {16, "one/rows", 3, 6}, {16, "joined/rows", 3, 6}, {16, "pause/rows", 3, 6}, {16, "half/rows", 3, 6},
    {16, "round/rows", 4, 7}, {16, "one/on_file", 5, 11}, {16, "joined/on_file", 5, 11}, {16, "moved/on_file", 9, 25},

    {17, "one/all_beside", 4, 4}, {17, "night/all_beside", 4, 4}, {17, "weekday_nights/all_beside", 4, 4},
    {17, "ahead/all_beside", 5, 5}, {17, "evening/all_beside", 4, 4}, {17, "moved/all_beside", 4, 4},

    {18, "clock/rows", 45, 15207}, {18, "clock/on_file", 12, 614},

    {19, "one/rows", 1, 8}, {19, "joined/rows", 1, 24}, {19, "pause/rows", 1, 12}, {19, "half/rows", 1, 14},
    {19, "round/rows", 1, 25}, {19, "entries/rows", 5, 125}, {19, "moved/rows", 6, 42}, {19, "friday/rows", 6, 48},
    {19, "own_night/rows", 6, 78},

    {20, "night/rows", 5, 93}, {20, "weekday_nights/rows", 3, 63},

    {21, "one/rows", 2, 54}, {21, "joined/rows", 2, 164}, {21, "pause/rows", 2, 78}, {21, "half/rows", 2, 94},
    {21, "round/rows", 2, 172}, {21, "moved/rows", 1, 14}, {21, "friday/rows", 2, 48}, {21, "own_night/rows", 2, 85},
    {21, "night/rows", 3, 174}, {21, "weekday_nights/rows", 4, 300},

    {22, "night/rows", 55, 9675}, {22, "weekday_nights/rows", 2, 42}, {22, "broken_night/rows", 8, 1067},
    {22, "two_evenings/rows", 8, 1287},

    {23, "own_night/rows", 1, 208},

    {24, "one/on_file", 3, 4}, {24, "joined/on_file", 3, 3}, {24, "night/on_file", 7, 13},
    {24, "weekday_nights/on_file", 7, 13}, {24, "ahead/on_file", 7, 16}, {24, "evening/on_file", 7, 13},
    {24, "moved/on_file", 3, 4},

    {25, "night/on_file", 9, 29}, {25, "weekday_nights/on_file", 9, 35},
    {26, "one/on_file", 3, 14},
    {27, "one/on_file", 22, 256},

    {28, "one/on_file", 2, 2}, {28, "joined/on_file", 2, 2}, {28, "night/on_file", 2, 2},
    {28, "weekday_nights/on_file", 2, 2}, {28, "ahead/on_file", 2, 2}, {28, "evening/on_file", 2, 2},
    {28, "moved/on_file", 2, 2},

    {29, "one/on_file", 32, 440}, {29, "joined/on_file", 40, 545}, {29, "night/on_file", 30, 467},
    {29, "weekday_nights/on_file", 40, 601}, {29, "moved/on_file", 40, 551},

    {30, "round/rows", 14, 301}, {30, "round/live", 7, 220},
    {31, "late_sunday/rows", 33, 495}, {31, "late_sunday/live", 14, 326},
    {32, "ahead/on_file", 30, 481}, {32, "evening/on_file", 30, 483},
    {33, "ahead/rows", 3, 3185}, {33, "evening/rows", 2, 121}, {33, "changed/rows", 3, 2135},

    {34, "night/rows", 1, 1}, {34, "night/days_beside", 1, 1}, {34, "night/all_beside", 1, 1},
    {34, "weekday_nights/rows", 1, 1}, {34, "weekday_nights/days_beside", 1, 1},
    {34, "weekday_nights/all_beside", 1, 1},

    {35, "round/live", 2, 14}, {35, "late_sunday/live", 1, 8},
    {36, "weekday_nights/rows", 1, 1}, {36, "weekday_nights/all_beside", 2, 2},
    {37, "one/on_file", 3, 3}, {37, "joined/on_file", 2, 2}, {37, "moved/on_file", 3, 3},
};

}  // namespace calendar_answers
