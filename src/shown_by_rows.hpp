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
    // shows that somebody traded in it. When such a row comes live nobody knows yet whether a second one will. In front
    // of a date that the hours name it shows trading by itself, unless the run was told of prints (RowsOfRun::prints)
    // or the feed has sent one at the last close that nobody traded behind. These are parts and no opening. When the
    // next day opens behind a day off with trading is for the list to say: on hours within one date with the first part
    // of it, also if nobody traded there.
    TradingDay::Parts traded;
    // Whether nobody traded in the other parts. A history says so if it has a row ahead of the day and one behind it.
    // The rows that come later in a live run never do: they can add a day, and they take none away.
    bool all_known = false;
    // Whether somebody traded by day: in a part that opens on the date itself, or in the only one that it has. The
    // night in front of a date says nothing of that. None while no row tells it.
    std::optional<bool> by_day;
    // Trading behind the end of a day without a row in its parts, such as an evening on a holiday: from the first of
    // these rows up to the end of the last one. The exchange's midnight ends it, and so does the opening of the next
    // date. A row that goes on over this opening is of the next date, but only a history can show that it does, and a
    // live run takes nothing back. A later row of a live run can move its end, for nobody knows there which one is the
    // last. Hours that run from evening to evening, as 1800-1700, have none: a row behind their end comes just ahead
    // of the next opening.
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

// Whether a row has opened at this moment and no other one within its own length behind it. Where the market trades on
// there is no pause, so such a row at the close of a day is the print there. One that comes later stands apart and
// shows nothing, as a trade at the closing price an hour behind the auction does.
bool row_alone_at(std::int64_t ms, const std::string& tz, const std::string& session);

struct TradingOnDate;  // trading_on_date.hpp

// What the rows show of trading beside the hours, for whoever wasn't told of it. The times count from the close of each
// day as the list of days gives it. So a short day that was named ends its late trading as much sooner.
struct ShownBesideHours {
    struct Row {
        std::int64_t opens, ends;  // in ms behind the close. One that opens with 0 is the print at the very close
    };
    // Whether there is early and late trading inside the `extended_hours`: on any date, and on one in twenty or more. A
    // date shows it by a row that ends by the opening, or by one that opens an hour or more behind the close. Nearer to
    // the close an odd print looks the same, and an auction. A row that reaches the opening shows nothing, and neither
    // does one behind an early close, for it can lie in the usual hours.
    bool once = false, often = false;
    // Whether the date itself has a row ahead of its opening.
    bool early = false;
    // How long two of the dates have gone on behind their close. A single one can be odd.
    std::int64_t late = 0;
    // The last row of the date, if half of the dates or more, and three at least, end with one at that very time. Only
    // a date with a pause behind its close is asked: round the clock that is a Friday, for the next day opens at the
    // close of any other.
    std::optional<Row> last_row;
    // Whether the date is to end with a print at its close: the run was told so, or as many of these dates have a row
    // by itself there (row_alone_at), whatever stands apart behind it.
    bool print = false;
};

// By the dates before this one and at least the first thirty of a history, for a thin share can trade for months before
// it trades late. The early rows of the date itself count as well, because they come long before its close, and so do
// those of a date among the thirty on which the history ends. A live run has the first dates in its warm-up. With fewer
// than thirty it knows less than its own finished run, and on these dates the two can differ, unless the run was told
// of such trading.
//
// `on` is what trades on the date with these extended hours, and null on hours over midnight. These have no early and
// no late trading, but a last row.
//
// Whether a chart has early and late trading was counted on shares of New York beside TradingView's own flags: whole
// files, the same ones from many later beginnings and cut to a few days, and cut to the regular hours with odd rows put
// in. Of other markets nothing is known. A trade an hour behind the close can be anything there, so whoever asks has to
// know the hours of such trading (SessionWords).
ShownBesideHours shown_beside_hours(std::int64_t date, const TradingOnDate* on, const std::string& tz,
                                    const std::string& session, const std::string& extended_hours);

}  // namespace pineforge::internal
