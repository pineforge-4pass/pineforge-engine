#pragma once

// Which bar of the exchange's daily file holds what trades on a date? The list of trading days asks this for each date
// that the hours name or a row shows, once neither hours of the date's own nor the list of all trading days has
// spoken. Nobody else asks: whoever needs a day goes to trading_day.hpp, and whoever has a row to
// trading_day_of_row.hpp. What the file says is no word of the user, so it lists no days (lists_days).
//
// TWO DATES WITH THE SAME BAR ARE ONE DAY, AND IT HAS THE LATER DATE. So the file makes a day of a date with a bar of
// its own, and it passes over one whose bar a later date has as well.

#include "trading_day.hpp"

#include <pineforge/bar.hpp>
#include <pineforge/timeframe.hpp>  // FileCut, FinerBars, PeriodStamps, RowStamps

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::internal {

// A file with one bar for each day, as it is asked here. The run opens it once, and what takes a look at its own rows
// or at prices is written down then. EarlyOpenings::days_on_file lends it. A file that a clock has cut (FileCut) has no
// bar for a single date and isn't lent.
struct DaysOnFile {
    // The stamps of its bars, in order, or with `dates` the date that each one stands for, in days since 1970.
    std::shared_ptr<const PeriodStamps> stamps;
    RowStamps how = RowStamps::plain;
    bool dates = false;
    // With `dates` and hours of several entries: these name each of the dates, and none lies more than ten days behind
    // the one before it.
    bool all_named = false;
    // From here on the run has rows shorter than a day, and they tell what trades by day, or will tell it in a live
    // run. By default it has none.
    std::int64_t rows_from = std::numeric_limits<std::int64_t>::max();
    // Dates that trade by day although no bar opens on them, in order, if the bar in front doesn't hold them by its
    // prices: whether the next one does. If it doesn't either, the file has lost their bar.
    std::vector<std::pair<std::int64_t, bool>> not_in_front;
};
// `bars` are the days as they are on file, `opened` the same ones at the openings that the run has given them, and
// `rows` its own rows, if there are shorter ones. `how` and `cut` say what row_stamps() and file_cut() have found. A
// bar can be stamped ahead of its opening, as on the evening before, and then it is asked by the opening. The dates are
// those that the bars stand for, also where the midnights of another place name the ones before. Null for a file that a
// clock has cut, and where two bars have one date. With a limit on the memory of the run a long file has its stamps
// under `directory`.
std::shared_ptr<const DaysOnFile> days_on_file(const Bar* bars, std::size_t count, const Bar* opened, RowStamps how,
                                               FileCut cut, const FinerBars& rows, const std::string& tz,
                                               const std::string& session, const std::string& directory = {});

struct BarOfDate {
    std::size_t bar = 0;  // its place in the file. The bars of a second file are counted on behind those of the first
    // Whether the file stamps an opening on this date. Then the day opens here, also if nothing has traded yet, as on
    // the evening before a day off. Else only that is a part of the day which rows show.
    bool opens_here = false;
};

// `by_hours` is the day that the hours make of the date, `front_closes` where they end the day in front of it, and
// `by_day` whether rows lie in a part of it that opens on the date itself, or in its only part. None: no row tells it.
//
// It is one bar for each way in which a file can stamp its rows:
// - with dates, by the exchange's midnight or that of UTC: the first bar from this date on,
// - where they end (RowStamps::own_close): the first bar stamped behind the opening of the date, or behind
//   `front_closes` if that is later,
// - at a close in front of them (close_before, last_close): the last bar stamped no later than that,
// - where they open: the last bar stamped ahead of the end of the date. If that lies ahead of `front_closes`, no bar
//   opens on this date, not even between the two days. Then the bar is the one in front only if the date trades
//   `by_day`, and else the next one, which holds this evening.
// A price is asked for in one case alone, for there no stamp speaks: the date trades by day and no bar opens on it.
// The bar in front holds it, unless its prices say otherwise (DaysOnFile::not_in_front). If the file has lost a bar,
// the hours go on to decide.
//
// None, so that the hours decide: ahead of the first bar and behind the last one, for a date on which no bar opens
// ahead of the run's own rows, since then nobody can tell whether it traded `by_day`, and for a date without a bar on
// an extended chart that is told its regular hours, since the file has these alone. The last bar has its own date, and
// nobody knows yet whether a later one belongs to it as well. So a date that the hours leave out is a day only if the
// next one has another bar.
//
// Rows of one day speak like such a file, also where they are the chart itself. If there are both, the one that
// stamps dates or closes is asked first. A row of several days, a week or a month says nothing of single dates.
std::optional<BarOfDate> bar_of_date(const TradingDay& by_hours, std::int64_t front_closes, std::optional<bool> by_day,
                                     const std::string& tz, const std::string& session);

// Whether a date that hours of several entries leave out, such as a Saturday, can be a day by its bar on file. It can't
// without a file, nor where each file has `all_named` and nobody has told the run of any date: a date in between only
// seems to have the bar behind it then, for the next date that the hours name has that one.
bool can_hold_left_out_date(const std::string& tz, const std::string& session);

// On which evening the night of a date opens that lies behind dates which the hours leave out, such as a Monday:
// whether on the one right before it, and not on that of the last date that they name. The text can leave that open,
// and a file that stamps openings shows it: by the bar of this date, else by that of the last such date before it with
// one, else by that of the first one behind it. None by any other file, on other dates, on hours without a night in
// front of the day, and in a text of several entries, which says it itself.
std::optional<bool> night_right_before_on_file(std::int64_t date, const std::string& tz, const std::string& session);

// Another number as soon as one of these answers can be another one, for trading_days_mark(), and 0 without any file.
// The bars of a file stay the same through a run, but a live chart of days gets new ones. As long as none comes, the
// number stays from one call of the engine to the next.
std::uint64_t bar_of_date_mark(const std::string& tz, const std::string& session);

}  // namespace pineforge::internal
