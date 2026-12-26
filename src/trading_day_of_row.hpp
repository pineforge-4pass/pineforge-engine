#pragma once

// For which trading day does a row stand that a file has stamped so? One answer for every file and for whoever reads
// it: the run's own rows, the exchange's days, weeks and months beside them, a second feed, and the files of another
// symbol by the days of that one. It is always one of the days of trading_day.hpp, under the same scope as these.

#include "trading_day.hpp"

#include <pineforge/timeframe.hpp>  // CalendarPeriod, RowStamps

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pineforge::internal {

// `how` says where the file stamps its rows. That is found out once for the whole file (row_stamps), since a single
// stamp can look like an opening and like a close.
//
// RowStamps::plain, where the row opens, or its date. The first of these that fits:
// - A day opens at the stamp: that day. The stamp says itself on which evening it opens, and no price is asked.
// - The stamp is a midnight, by the exchange's clock or by UTC, and carries only a date: the day of this date, also
//   while the day in front of it still trades. If the date has no day, the next one behind it.
// - A day holds the stamp: that day, in a break between two of its parts as well.
// - Between two days: the one that opens next, also behind a day that has closed early.
//
// RowStamps::own_close, where the row ends: the day that ends at the stamp. If none does, the last one that has opened
// ahead of it. That one has closed early, or the stamp lies behind its end.
//
// RowStamps::close_before and RowStamps::last_close, a close in front of the row: the next day behind the one that ends
// at the stamp or, if none does, behind the date on which the stamp lies by the exchange's clock. So Monday's row can
// have a stamp on the Sunday or on the Friday.
//
// A row of a week, a month or several days has the stamp of one of its days: of the last one where it ends at its
// stamp, else mostly of the first one. It gives this day, and the week that holds this day is the row's own. Two rows
// can stand for one day. Each of them gets it here, and which one a request shows is another question.
//
// The rows of a file that the midnight of another place cuts are no days (FileCut). Each of them lasts from its stamp
// up to the next one, so nobody asks here for which day it stands.
//
// A date that the exchange's daily file passes over has no day, and what trades on it is a part of another one. The
// days know this already, and nobody has to look into the file for it again. Whether the market trades at a moment is
// no question about a row: trading_day_at() and TradingDay::trades_at() say it.
//
// None where the hours can't be read or no such day is known.
std::optional<TradingDay> trading_day_of_row(std::int64_t stamp, RowStamps how, const std::string& tz,
                                             const std::string& session);

// By these openings the rows of a feed follow each other and are held against the hours, wherever it stamps them.
struct RowOpening {
    // Where that day opens, or the stamp itself if there is none. A row at the opening that the hours give its date stays
    // there, also if the day opens at another time: with a day off in front of it, or with later hours of its own.
    std::int64_t opens;
    // Whether the stamp is a midnight or lies where a part of the day opens, as the day part does behind a night without
    // trading. A feed can have all of its rows elsewhere, such as at the closes. But one that comes behind a row in
    // place, as 9:31 behind 9:30, is an error of the feed.
    bool in_place;
};
RowOpening opening_of_row(std::int64_t stamp, RowStamps how, const std::string& tz, const std::string& session);

// The row's own date. A midnight names it, whether the hours have that date or not, and for any other stamp the hours
// alone say it.
std::optional<std::int64_t> date_named(std::int64_t stamp, RowStamps how, const std::string& tz,
                                       const std::string& session);

// Whether the row's own date is no day, so that the row stands for the one beside it: the run was told that the date is
// off, or the hours leave it out, and no row has shown that it trades. A row that is stamped where a day of the run
// opens is that day's, whichever date the hours alone would give it: the night in front of a day off counts for the
// next day, which opens there then.
bool stands_for_no_day(std::int64_t stamp, RowStamps how, const std::string& tz, const std::string& session);

// Weeks can be made of days that are stamped at their openings, as pandas makes them from one Monday's midnight to the
// next. Each of them bears that Monday then, and begins with the Tuesday, whose day opens on the evening. The rows of
// the `run` tell it: on most of these Mondays the own day has some on an evening in front, and the week doesn't open
// with them. So it is with months from one 1st to the next. Such a file holds other days than the weeks and months of
// the exchange do. These can bear the date on whose evening they open. Behind a day off that nobody has told it looks
// the same for one of them. But most of these dates lie in the week or month in front, and that speaks against it.
bool made_of_openings(const std::vector<Bar>& rows, CalendarPeriod unit, int count, const std::string& tz,
                      const std::string& session, const FinerBars& run);

// Which days off of the `symbol` have a bar of their own among these `days` of a ready chart, written as yyyymmdd. The
// market traded on such a date then, whatever the run was told. One bar for it and for the next trading date is that
// date's. In a file that is cut at midnights inside the sessions each date has a bar, and that shows nothing.
std::vector<std::int32_t> days_off_with_own_bar(const SymInfo& symbol, const FinerBars& days,
                                                const std::string& scratch_directory);

// A file can date each day by its opening, and each week and month by that of its first day. That is the evening in front
// of a day mostly, and the next day behind this date. But a day can also open in the morning of its own date, as all of
// them do from a change of the hours on, and then no evening of the next day begins there. By the hours none begins in
// front of days off either, but the row in front holds that date then, or is of the same week or month. Gives the
// exchange's own midnight of each row's trading date. Empty if a stamp is no date, or if two rows would get one.
//
// `made`: whether the rows are weeks or months that are made_of_openings().
// `given`: the stamps of the days on file beside weeks or months, `dated`: the same days at the midnights of their
// dates. A month can begin with a Saturday that trades without a word to the run. By the hours a Monday opens there.
// But the file of days has a row for each of the two, and the month begins with the one that has its stamp.
std::vector<std::int64_t> dates_of_openings(const std::vector<Bar>& rows, CalendarPeriod unit, int count,
                                            const std::string& tz, const std::string& session, bool made,
                                            const std::vector<std::int64_t>& given, const std::vector<Bar>& dated);

// Whether a stamp is no more than the date on which its day `opens`.
bool names_opening(std::int64_t stamp, std::int64_t opens, const std::string& tz);

// Whether a file of days has the dates of its openings, by these dates alone and whatever its prices are. Such a file
// has nearly all of them and passes over others that trade: a market without a Friday's evening opens no day on a
// Friday, and one that opens a Monday on the evening before does so on a Sunday. Only its last 260 bars are asked.
// False where the days open on their own dates, or on so many of them that the two are alike but for days off.
bool passes_over_dates_without_opening(const std::vector<Bar>& rows, const std::string& tz,
                                       const std::string& session);

// Two days can open on one date, as Monday's in the morning and Tuesday's in the evening. A file of days with one bar
// for each date lacks one of them then, and it lacks no other day. Gives when the run's `rows` open these days. But
// the bar with that date can open with the first of these rows, at its price. Then it holds the day, too.
//
// `given`: the stamps of the file, `dated`: its bars at the midnights of their trading dates (dates_of_openings), and
// `opened`: the same bars where the run opens them. By the hours a day off that nobody has told seems to be another
// day without a bar: what trades in front of it opens the next one, and the bar of that one has the date of the day
// off. So each bar lasts up to the first date that trades by day.
std::vector<std::int64_t> days_without_bar(const std::vector<std::int64_t>& given, const std::vector<Bar>& dated,
                                           const std::vector<Bar>& opened, const Bar* rows, std::size_t count,
                                           const std::string& tz, const std::string& session);

// A file of single weeks or months can bear dates and no times. The run reads each date as the first day of what its bar
// holds. But many files date a week by its last day or by the Sunday behind it, and a month by its last day. Others
// have the date of the evening on which the period opens, and that can lie in the one before. No date tells these kinds
// apart. The prices of the run's `finer` rows do (period_by_prices), within the day or a day each. A stamp outside the
// hours, as some minutes behind the close, says no more than its date.
//
// `file`: its bars with the stamps that they came with, `laid`: the same where the run opens them, and `at_ends`:
// whether it takes each of them to end at its stamp. None where the run reads the file rightly, where its dates are
// those of first days, where a stamp lies in the hours, and where the weeks begin on another day and bear its date.
struct DatedElsewhere {
    std::size_t bar;  // the first one that the run doesn't open with the first day of what it holds
    // Whether the prices say so of most bars, or of one that opens too soon. If they say nothing, it is the first bar
    // whose date isn't that of a first day, where most dates aren't.
    bool told;
};
std::optional<DatedElsewhere> dated_elsewhere(const std::vector<Bar>& file, const std::vector<Bar>& laid, bool at_ends,
                                              CalendarPeriod unit, const FinerBars& finer, const std::string& tz,
                                              const std::string& session);

// For the words of a warning: the date that a stamp names, if it is a midnight as above, else the one on which it lies,
// and a time by the exchange's clock, such as 2030-01-06 17:00.
std::int64_t date_of_stamp(std::int64_t stamp, const std::string& tz);
std::string time_text(std::int64_t ms, const std::string& tz);

}  // namespace pineforge::internal
