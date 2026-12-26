#pragma once

// What do the rows of a run show of its trading days? The text of the hours leaves three things open, and nobody may
// have told them: whether a date trades that it leaves out, such as a Saturday, on which evening the night in front of
// a Monday trades, and whether somebody traded on a day off. Then the rows say it, as the last ones that are asked
// before the text itself: behind the hours of single dates, the days off, the list of all trading days and the bars on
// file (TradingDay::By).
//
// This is the only place that asks them, and it says where a row lies and nothing else. Whether a date is a day of its
// own then, or counts for the next one that trades, is a rule about days. So the list of days asks here
// (trading_day.hpp), and whoever needs a day asks that list.
//
// Only rows shorter than a day are asked. A bar of a day or longer stands for dates, wherever it comes from, and what
// it says of them is a question about bars on file (trading_day_of_row.hpp).

#include "trading_day.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace pineforge::internal {

struct ShownByRows {
    // Those of the day's parts in which a row lies, as they were handed in. A row lies where it opens, also in the
    // auction behind a part (Part::late_until). One that opens between two parts lies in the one that it reaches, and
    // one ahead of the first part in none. A single one at the very moment at which the day before ends is the print at
    // that close and shows nothing: round the clock the next part opens there, too, and only a second row in that part
    // shows that somebody traded in it. These are parts and no opening. When the next day opens behind a day off with
    // trading is for the list to say: on hours within one date with the first part of it, also if nobody traded there.
    TradingDay::Parts traded;
    // Whether nobody traded in the other parts. A history says so if it has a row ahead of the day and one behind it.
    // The rows that come later in a live run never do: they can add a day, and they take none away.
    bool all_known = false;
    // Whether somebody traded by day: in a part that opens on the date itself, or in the only one that it has. The
    // night in front of a date says nothing of that. None while no row tells it.
    std::optional<bool> by_day;
    // Trading behind the end of a day without a row in its parts, such as an evening on a holiday: from the first of
    // these rows up to the end of the last one. The exchange's midnight ends it, and so does the opening of the next
    // date. A later row of a live run can move its end, for nobody knows there which one is the last.
    std::optional<TradingDay::Part> late_alone;
    // Behind dates that the hours leave out, as on a Monday, the text can put the night on the evening of the last date
    // that it names, also where it names its days, and a market can trade it on the one right before its own. Whether
    // it does: by the rows of these evenings, else by those of the last such date before it with a row on either, else,
    // in a history, by those of the first one behind it. None on other dates, on hours without such a night, in a text
    // of several entries, which says it itself, and while no row has shown it.
    std::optional<bool> night_right_before;
};

// `day` is what the hours alone would make of a date, whatever weekday it is and whoever has told it off, and its night
// lies on the evening right before it. `before` and `behind` are the same for the dates beside it: at the close of the
// one a print can lie, and where the other opens the late trading ends. So the evening of a Friday is a part of the
// Saturday here, and that of a Sunday one of the Monday.
//
// They are the rows of the symbol of the TradingCalendarScope in force on the calling thread, as for the days. Where
// there is none, or it has no rows, nothing is shown.
ShownByRows shown_by_rows(const TradingDay& before, const TradingDay& day, const TradingDay& behind,
                          const std::string& tz, const std::string& session);

// Another number as soon as a row has come that changes one of these answers, for trading_days_mark().
std::uint64_t shown_by_rows_mark(const std::string& tz, const std::string& session);

// The first row from this moment on. On a chart of the regular hours alone it tells where a day ended whose end nobody
// has told: with the last row in front of it. Only a history has it. In a live run nobody knows what comes next, and
// behind the last row nothing tells whether the day went on.
std::optional<std::int64_t> next_row(std::int64_t ms, const std::string& tz, const std::string& session);

// How long trading goes on behind the close of a day, in ms, as far as the rows of the dates before this one have shown
// it: the longest time that two of them have reached. 0 where fewer than one date in ten has a row behind its close. A
// thin share has one on a third of its dates or more, and a file of the regular hours an odd one on a date or two a
// year. So an odd row counts for nothing, neither for whether there is late trading nor for its end, and the print at
// the very close is none at all.
//
// A live run knows no later dates, so a history goes by the earlier ones, too. Where only one date lies before this one
// it says it alone, and the first date of a history has its own rows.
//
// It counts from the close that the list of days gives. So a short day that was named ends its late trading as much
// sooner, and so does a weekday that closes sooner than the others.
std::int64_t late_trading_shown(std::int64_t date, const std::string& tz, const std::string& session);

}  // namespace pineforge::internal
