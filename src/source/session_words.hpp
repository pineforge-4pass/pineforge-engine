#pragma once

// What the words of the session say of a bar: session.isfirstbar, session.islastbar, the same two with _regular,
// session.ismarket, session.ispremarket and session.ispostmarket. All of them read the trading day that everybody else
// reads, and its parts (trading_day.hpp).
//
// A SESSION HAS ONE FIRST AND ONE LAST BAR. A comma in the hours begins another session, a `U` or an `S` goes on with
// the same one, and what trades on a day off has a session of its own. The first bar is the first one that is there.
// The last bar is the one that ends with the trading of its session, so a session without a bar there has none.
// BUT WHERE THE GRID CUTS THE FIRST BAR the next one opens less than a bar's width behind the opening, and it is a
// first bar, too. If it ends the session, both of them are last bars. Recorded on TradingView. No session begins with
// that second one (SessionFlags::begins).
//
// A PRINT AT THE CLOSE with a bar of its own is the last one of the day, and the bar in front of it is not. Recorded on
// TradingView. A live run can't know that one will come. It waits for it where most dates before have had one, or where
// it was told so with closing_prints.
//
// EARLY AND LATE TRADING lies on the date of hours that keep within one date (trading_on_date.hpp), from 04:00 to 20:00
// if nobody told `extended_hours`. On a chart that has it the whole day ends with it, and only the pair with _regular
// keeps to the hours. The run was told so by `session_kind`. Or the rows show it (shown_beside_hours), but only where
// these hours are known: told, or those of a share in New York. On any other chart each bar beside the hours makes its
// own date longer, and the last one ends it. A trade an hour behind the close can be a print there like any other.
//
// THE KIND ALONE doesn't say what the session holds, the regular hours or the whole day, as our guide has it. For a
// share in New York it is the regular hours. Elsewhere it is the whole day if other `regular_hours` stand beside it, or
// if no row lies beside it on the dates that are known.
//
// WHERE NOBODY HAS NAMED A DAY the run can't know that one was cut short, and the rows behind a bar tell it: the last
// one in the hours of a day is its last bar. As soon as a single day is named, the timetable holds for all of them. A
// live run has no rows behind its bar, so it goes by the hours.

#include "../native_execution_consumer.hpp"
#include "../shown_by_rows.hpp"
#include "../trading_on_date.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace pineforge::source {

// By its regular hours in `session`. Its early trading begins at 04:00, and its late trading ends at 20:00.
bool share_in_new_york(const SymInfo& symbol);
// Whether the symbol has other regular hours than those in `session`.
bool regular_beside_whole_day(const SymInfo& symbol);

class SessionWords {
public:
    using Flags = PineStrategyHost::SessionFlags;

    struct Asked {
        std::int64_t open = 0, width = 1;    // of the bar, in ms
        std::optional<std::int64_t> before;  // where the bar in front of it opens. Without one the rows tell it
        // The run whose chart has this bar. Only such a bar asks when a day ended that nobody named. A requested day
        // ends on schedule: recorded on TradingView.
        const NativeExecutionConsumer::Unmoved* chart = nullptr;
        bool joined = false;    // out of shorter rows
        bool all_came = false;  // a run over history: nothing comes behind its last row
    };

    // All with the days of this symbol in force on the calling thread. `days_named`: the run was told of a day.
    Flags of(const Asked& bar, const SymInfo& symbol, bool days_named);
    // Up to where the bars belong to the same date, or on hours over midnight to the same day.
    std::int64_t day_until(const Asked& bar, const SymInfo& symbol, bool days_named) {
        return around(bar, symbol, days_named).on.until;
    }
    // Whether that day has no last bar if this is the last one that comes, although nobody has named the day.
    bool stops_short(const Asked& bar, const SymInfo& symbol, bool days_named);
    // Whether a bar is surely no first one, seen from the bar that was asked for last. `rows`: RowsOfRun::mark.
    bool goes_on(std::int64_t open, std::optional<std::int64_t> before, std::uint64_t rows) const noexcept {
        return before && goes_on_from_ <= *before && open < goes_on_until_ && rows == rows_;
    }

private:
    using Part = internal::TradingDay::Part;
    struct Look;
    // What all bars of one date have in common, or of one day on hours over midnight.
    struct Stretch {
        std::uint64_t mark = 0;
        std::int64_t width = 0;
        internal::TradingOnDate on;  // over midnight without the hours of early and late trading
        bool one_date = false;
        bool early = false;          // the date has a row ahead of its hours
        bool extended = false;       // the chart is an extended one
        bool late_trading = false;   // and its late trading comes behind the hours in `session`
        bool odd_behind = false;     // a share in New York without it: a bar behind the close is an odd one
        // Nobody has told where a session ends: the last one of the day, and one that traded on a day off.
        bool learns = false, learns_inside = false;
        std::int64_t counts_from = 0, counts_until = 0;  // the bars of the date that can have flags open here
        std::int64_t ends = 0;       // the end of the whole day, with its late trading
        std::int64_t hours_end = 0;  // of the usual hours, too, if the day is over sooner
        std::optional<internal::ShownBesideHours::Row> last_row;  // on most dates before
        bool print = false;                                       // and whether they end with one at their close
    };
    const Stretch& around(const Asked& bar, const SymInfo& symbol, bool days_named);
    const internal::TradingDay& day_with_hours() const;
    bool reaches(const Look& look, const Part* part, std::int64_t open) const;
    bool in_usual_hours(const Look& look, std::int64_t open) const;
    bool has_print(const Look& look) const;
    std::optional<std::int64_t> expected_end(const Look& look) const;
    void in_hours(Flags& flags, const Look& look, const Part* part) const;
    void beside(Flags& flags, const Look& look) const;

    Stretch here_;
    std::int64_t goes_on_from_ = 0, goes_on_until_ = 0;
    std::uint64_t rows_ = 0;
};

}  // namespace pineforge::source
