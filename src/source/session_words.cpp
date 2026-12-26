#include "session_words.hpp"

#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#include "multi_day_periods.hpp"

#include <algorithm>
#include <limits>

namespace pineforge::source {
namespace {
using internal::TradingDay;
using Begins = TradingDay::Part::Begins;

bool anew(const TradingDay::Part& part) { return part.begins == Begins::anew; }
// An auction behind a part still belongs to it.
std::int64_t over(const TradingDay::Part& part) { return std::max(part.to, part.late_until); }
// The hours without the days that they name.
std::string clocks_of(const std::string& hours) { return hours.substr(0, hours.find(':')); }

// Whether a bar that opens in the break in front of a part goes on into it, and trades there. Behind a comma the chart
// counts its bars anew, so only one that was handed in whole goes on over that.
bool goes_into(const SessionWords::Asked& bar, std::int64_t open, const TradingDay::Part& part) {
    return open < part.from && part.from < open + bar.width && (!anew(part) || (bar.chart && !bar.joined));
}

// Where a bar ends that trades in this part. The bars of a session count from Part::counted_from on, so the one at an
// opening can be cut there, and in a pause the count stands still.
std::int64_t end_of(const SessionWords::Asked& bar, const TradingDay::Parts& parts, const TradingDay::Part* part) {
    auto ends = bar.open + bar.width;
    if (bar.open == part->from) {
        auto counted = bar.open - part->counted_from;
        for (const auto* one = part; one != parts.begin() && !anew(*one); --one)
            if (one->begins == Begins::paused) counted -= one->from - one[-1].to;
        ends -= counted % bar.width;
    }
    for (++part; part != parts.end() && part->begins == Begins::paused && part[-1].to < ends; ++part)
        ends += part->from - part[-1].to;
    return ends;
}

// Hours within one date have no date here if their parts are written in another order than the clock's. What is early
// and what is late goes by the clock for them, too, and nothing else does.
void by_clock(SessionWords::Flags& flags, std::int64_t open, const SymInfo& symbol) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    if (session.find_first_of(",U") == std::string::npos) return;
    const auto& hours = symbol.extended_hours.empty() ? internal::usual_extended_hours : symbol.extended_hours;
    const bool early = session_in_premarket(session, tz, open, {}, hours);
    const bool late = !early && session_in_postmarket(session, tz, open, {}, hours);
    if ((!early && !late) || internal::trading_on_date(open, tz, session, hours)) return;
    flags.early = early;
    flags.late = late;
}
}  // namespace

bool share_in_new_york(const SymInfo& symbol) {
    return symbol.timezone == "America/New_York" && clocks_of(symbol.session) == "0930-1600";
}

bool regular_beside_whole_day(const SymInfo& symbol) {
    return !symbol.regular_hours.empty() && clocks_of(symbol.regular_hours) != clocks_of(symbol.session);
}

// The bar and what lies around it.
struct SessionWords::Look {
    const Asked& bar;
    const std::string &tz, &session;

    // The chart can have bars of its own without a row.
    std::optional<std::int64_t> next_row(std::int64_t ms) const {
        const auto row = internal::next_row(ms, tz, session);
        const auto alone = bar.chart ? bar.chart->chart_only_after(ms - 1) : std::nullopt;
        return alone ? std::min(*alone, row.value_or(*alone)) : row;
    }
    // A bar that came between these two moments, none of them behind the opening of this bar. If the one in front of it
    // is a later one, the history tells.
    std::optional<std::int64_t> came_between(std::int64_t from, std::int64_t until) const {
        const bool told = bar.before && *bar.before < until;
        const auto came = told ? bar.before : internal::next_row(from, tz, session);
        return came && from <= *came && *came < until ? came : std::nullopt;
    }
    bool came_from(std::int64_t from) const { return came_between(from, bar.open).has_value(); }
    // Whether this is a bar of a live chart, which has no row behind it.
    bool live() const { return bar.chart && !bar.all_came; }
};

const SessionWords::Stretch& SessionWords::around(const Asked& bar, const SymInfo& symbol, bool days_named) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto mark = internal::trading_days_mark(tz, session);
    auto& here = here_;
    auto& on = here.on;
    if (here.mark == mark && here.width == bar.width && on.from <= bar.open && bar.open < on.until) return here;
    here = {};
    here.mark = mark;
    here.width = bar.width;
    rows_ = internal::shown_by_rows_mark(tz, session);  // a part of the other mark
    const bool untold = symbol.extended_hours.empty();
    const auto& hours = untold ? internal::usual_extended_hours : symbol.extended_hours;
    if (auto date = internal::trading_on_date(bar.open, tz, session, hours)) {
        here.one_date = true;
        on = *date;
    } else {
        auto day = internal::trading_day_at(bar.open, tz, session);
        const auto known = day ? day->date : internal::date_on_clock(bar.open, tz) - 1;
        auto behind = internal::trading_day_behind(known, tz, session);
        // A bar can open ahead of a day and hold its opening.
        if (behind && behind->opens < bar.open + bar.width && (!day || day->closes <= bar.open)) {
            day = behind;
            behind = internal::trading_day_behind(day->date, tz, session);
        }
        on.from = day ? std::min(day->opens, bar.open) : bar.open;
        on.until = std::numeric_limits<std::int64_t>::max();
        if (behind) on.until = std::max(bar.open, behind->opens - bar.width) + 1;
        if (day) on.day = *day;
        // A day can open on the evening of an earlier date that has a day itself. By daylight it is asked for like any
        // date, or the answer would hang on the bar that a run asks for first.
        const auto its_date = wall_minute_ms(on.day.date * 1440, tz);
        if (day && bar.open < its_date && internal::trading_on_date(its_date, tz, session, hours))
            on.until = std::min(on.until, its_date);
        const internal::TradingCalendarScope text_alone(nullptr, nullptr, nullptr);
        if (const auto usual = internal::trading_day_behind(on.day.date - 1, tz, session)) on.usual = *usual;
    }
    const auto& parts = on.day.parts;
    if (parts.empty()) return here;
    const auto closes = here.ends = parts.back().to;
    here.hours_end = std::max(over(parts.back()), on.usual.closes);
    here.counts_from = on.early_from;
    here.counts_until = on.late_until;
    // Hours that never close have no end to be told.
    if (continuous_symbol_session(session)) return here;
    // After a comma each session ends on schedule.
    const bool by_rows = std::count_if(on.usual.parts.begin(), on.usual.parts.end(), anew) < 2;
    const bool on_day_off = here.one_date && on.day.date != on.date;
    here.learns = by_rows && (!days_named || on_day_off || on.day.by == TradingDay::By::rows);
    here.learns_inside = by_rows && on.day.by != TradingDay::By::own_hours;
    const auto shown = here.one_date ? internal::shown_beside_hours(on.date, &on, tz, session, hours)
                                     : internal::shown_beside_hours(on.day.date, nullptr, tz, session, hours);
    here.last_row = shown.last_row;
    here.print = shown.print;
    here.early = shown.early;
    // Ahead of the opening the first early row of a live date can still come, so the next bar looks again.
    if (!here.early && bar.open < parts.front().from) here.width = 0;
    if (!here.one_date) return here;

    // A day that closes sooner than usual ends its late trading as much sooner.
    const auto behind_close = [&](std::int64_t length) {
        return std::max(closes, std::min(std::min(closes, on.usual.closes) + length, on.until));
    };
    if (untold) here.counts_until = on.late_until = std::max(on.late_until, behind_close(shown.late));
    const bool by_kind = symbol.session_kind == "extended", new_york = share_in_new_york(symbol);
    here.extended = by_kind || ((new_york || !untold) && shown.often);
    // The kind alone doesn't say whether the session holds the regular hours or the whole day.
    const bool whole_day = by_kind && untold && !new_york && (regular_beside_whole_day(symbol) || !shown.once);
    here.late_trading = here.extended && !whole_day;
    // Where most dates have the same row behind their close, it is none, and neither is an evening alone.
    here.odd_behind = bar.chart && new_york && !here.extended && !on.evening_alone && !shown.last_row && !shown.print;
    if (here.late_trading) {
        const bool by_last_row = !by_kind && untold && shown.last_row && shown.last_row->opens > 0;
        here.ends = by_last_row ? behind_close(shown.last_row->ends) : on.late_until;
    } else if (!untold) {
        // Without such trading a date can go on beside the told hours, as on a special evening.
        const auto usual = internal::trading_on_date(bar.open, tz, session, internal::usual_extended_hours);
        here.counts_from = std::min(here.counts_from, usual->early_from);
        here.counts_until = std::max(here.counts_until, usual->late_until);
    }
    return here;
}

SessionWords::Flags SessionWords::of(const Asked& bar, const SymInfo& symbol, bool days_named) {
    // So far from 1970 no day has two ends that can be told in ms.
    constexpr auto far = std::numeric_limits<std::int64_t>::max() / 2;
    if (bar.open < -far || far < bar.open) return {};
    const auto& here = around(bar, symbol, days_named);
    const auto& parts = here.on.day.parts;
    const Look look{bar, symbol.timezone, symbol.session};
    Flags flags;
    const auto* const part = here.on.evening_alone
        ? parts.end()
        : std::find_if(parts.begin(), parts.end(), [&](const Part& one) { return bar.open < over(one); });
    const bool trades = part != parts.end() && (part->from <= bar.open || reaches(look, part, bar.open));
    if (trades) in_hours(flags, look, part);
    else beside(flags, look);
    if (!trades && !flags.market && !here.one_date) by_clock(flags, bar.open, symbol);
    const auto& hours = day_with_hours().parts;
    if (!hours.empty() && bar.open == hours.back().to && has_print(look)) {
        const auto* session = hours.end() - 1;
        while (session != hours.begin() && !anew(*session)) --session;
        flags.first = flags.first_regular = flags.begins = !look.came_from(session->from);
        flags.last = flags.last_regular = true;
    }

    // Behind this bar a first one can only come where the hours or the early trading open a session, and right behind
    // an opening that the grid has cut.
    goes_on_from_ = bar.open;
    goes_on_until_ = here.on.until;
    const auto begins = [&](std::int64_t from) {
        if (bar.open < from + bar.width)
            goes_on_until_ = std::min(goes_on_until_, std::max(bar.open, from - bar.width) + 1);
    };
    if (here.one_date) begins(here.counts_from);
    for (const auto& one : parts)
        if (anew(one)) begins(one.from);
    return flags;
}

// The day by its hours. An evening alone is trading behind them, and so is a print alone at their close.
const TradingDay& SessionWords::day_with_hours() const {
    return here_.on.evening_alone ? here_.on.usual : here_.on.day;
}

// Whether a bar that opens ahead of this part goes on into it, and trades there. Such a bar can open in the break in
// front of the part, or between two days and hold the opening of the second one. But on hours within one date the bar
// that holds their opening is an early one: recorded on TradingView, a bar is told by where it opens.
bool SessionWords::reaches(const Look& look, const Part* part, std::int64_t open) const {
    const auto& day = here_.on.day;
    if (part != day.parts.begin()) return over(part[-1]) <= open && goes_into(look.bar, open, *part);
    if (here_.one_date || part->from <= open || open + look.bar.width <= part->from) return false;
    const auto front = internal::trading_day_before(day.date, look.tz, look.session);
    return !front || front->closes <= open;
}

// The same by the text of the hours, whatever was named of this date, and also in the middle of a part.
bool SessionWords::in_usual_hours(const Look& look, std::int64_t open) const {
    auto day = std::optional(here_.on.usual);
    if (!here_.one_date) {
        const internal::TradingCalendarScope text_alone(nullptr, nullptr, nullptr);
        day = internal::trading_day_at(open, look.tz, look.session);
    }
    if (!day || open < day->opens) return false;
    const auto& parts = day->parts;
    const auto* const part = std::find_if(parts.begin(), parts.end(), [&](const Part& one) { return open < one.to; });
    return part != parts.end() && (part->from <= open || goes_into(look.bar, open, *part));
}

// Whether the hours of the date end with a print: a bar that opens at the very close, and none behind it on that day,
// or none within the length of a row (row_alone_at). On a date with early bars it is a late one, and so it is where
// late trading goes on there. Where a list ends the day ahead of its hours they go on behind that. They can do so
// behind an early close that the date has of its own, too, so there any later bar counts.
bool SessionWords::has_print(const Look& look) const {
    const auto& on = here_.on;
    const auto& day = day_with_hours();
    const auto closes = day.parts.back().to;
    if (here_.late_trading || here_.odd_behind || here_.early || on.until <= closes) return false;
    if (closes < on.usual.closes && day.by != TradingDay::By::own_hours) return false;
    const auto row = look.bar.open == closes ? std::optional(closes) : look.next_row(closes);
    const auto more = look.next_row(closes + 1);
    if (row && *row != closes) return false;
    if (row && (more || look.bar.all_came))
        return !more || on.until <= *more
            || (on.usual.closes <= closes && internal::row_alone_at(closes, look.tz, look.session));
    return look.live() && here_.print;
}

// Where the last bar of the date is to be expected behind its hours: a live run has no row there yet, and goes by the
// dates before.
std::optional<std::int64_t> SessionWords::expected_end(const Look& look) const {
    const auto closes = here_.on.day.parts.back().to;
    const auto& last = here_.last_row;
    // Behind a print nothing more is to come. But on a date with early bars the row at the close is a late one.
    const bool expects = look.live() && last && (here_.early || (last->opens > 0 && !here_.print))
        && here_.hours_end <= closes + last->opens;
    return expects ? std::optional(closes + last->ends) : std::nullopt;
}

void SessionWords::in_hours(Flags& flags, const Look& look, const Part* part) const {
    const auto& bar = look.bar;
    const auto& on = here_.on;
    const auto& parts = on.day.parts;
    flags.market = true;
    const auto* first = part;
    while (first != parts.begin() && !anew(*first)) --first;
    const auto* const behind = std::find_if(part + 1, parts.end(), anew);
    const bool opens_day = first == parts.begin(), ends_day = behind == parts.end();

    // Behind an opening that the grid has cut there are two first bars, unless a bar from ahead of it holds it.
    const bool held = bar.before && reaches(look, first, *bar.before), came = held || look.came_from(first->from);
    flags.first_regular = !came || (!held && bar.open - first->from < bar.width);
    if (flags.first_regular) {
        const bool can_have_early_ones = opens_day && here_.one_date;
        const auto ahead = can_have_early_ones ? look.came_between(here_.counts_from, first->from) : std::nullopt;
        // Bars ahead of a late opening that lie in the usual hours are no early ones.
        flags.first = !ahead || (!here_.late_trading && in_usual_hours(look, *ahead));
        flags.begins = flags.first && !came;
    }

    // The auction behind the hours comes after the bar that has ended with them.
    if (part->to <= bar.open) return;
    const auto closes = behind[-1].to, ends = end_of(bar, parts, part);
    flags.last_regular = closes <= ends;
    if (!flags.last_regular && bar.open == first->from) {
        // The second one of them can end the session.
        const auto* const next = std::find_if(part, behind, [&](const Part& one) { return ends < one.to; });
        auto second = bar;
        second.open = std::max(ends, next->from);
        flags.last_regular = second.open - bar.open < bar.width && closes <= end_of(second, parts, next);
    }
    if (!flags.last_regular && bar.chart && (ends_day ? here_.learns : here_.learns_inside)) {
        const auto row = look.next_row(ends);
        flags.last_regular = row && closes <= *row;
    }
    flags.last = flags.last_regular;
    if (!ends_day) return;
    // No stop of the data ends the whole day of an extended chart.
    if (here_.extended) flags.last = here_.ends <= ends;
    if (here_.late_trading) return;
    // The bar with the print at the close is the last one. That is this one, or the print has a bar of its own.
    if (flags.last_regular && has_print(look)) {
        if (!bar.joined || ends <= closes) flags.last = flags.last_regular = false;
        return;
    }
    // Bars behind the hours make the date longer, but an odd one doesn't: a live run couldn't tell that it comes.
    if (!here_.one_date || !flags.last || here_.odd_behind) return;
    const auto row = look.next_row(bar.joined ? std::max(ends, here_.hours_end) : here_.hours_end);
    if (row ? *row < here_.counts_until : expected_end(look).has_value()) flags.last = false;
}

void SessionWords::beside(Flags& flags, const Look& look) const {
    const auto& bar = look.bar;
    const auto& on = here_.on;
    const auto& parts = on.day.parts;
    // Recorded on TradingView: a bar behind an early close, in the usual hours, is still in the market and has no flag,
    // unless the chart has late trading. That begins with the early close.
    if (!here_.late_trading && in_usual_hours(look, bar.open)) {
        flags.market = true;
        return;
    }
    if (!here_.one_date) return;
    flags.early = on.early(bar.open);
    flags.late = on.late(bar.open);
    const bool in_break = parts.front().from <= bar.open && bar.open < parts.back().from;
    if (in_break || bar.open < here_.counts_from || here_.counts_until <= bar.open) return;
    flags.first = flags.begins = !look.came_from(here_.counts_from);
    const auto holds = [&bar](std::int64_t end) { return bar.open < end && end <= bar.open + bar.width; };
    if (here_.late_trading) {
        flags.last = holds(here_.ends);
        return;
    }
    // An odd bar ends nothing, and neither does what stands apart behind the print at the close.
    if (here_.odd_behind || has_print(look)) return;
    // On any other chart the last bar of the date ends it, in a request only one that reaches the end of late trading.
    const auto row = bar.chart ? look.next_row(bar.open + bar.width) : std::nullopt;
    if (row || (bar.chart && bar.all_came)) flags.last = !row || here_.counts_until <= *row;
    else flags.last = holds(here_.counts_until) || holds(expected_end(look).value_or(bar.open));
}

bool SessionWords::stops_short(const Asked& bar, const SymInfo& symbol, bool days_named) {
    const auto flags = of(bar, symbol, days_named);
    const auto& on = here_.on;
    const auto& day = on.day;
    const bool named = day.by == TradingDay::By::own_hours || day.by == TradingDay::By::list
        || (here_.one_date && day.date != on.date);  // trading on a day off
    if (flags.last || named || day.parts.empty() || (here_.one_date && !on.trades)) return false;
    return bar.open < here_.ends;
}

}  // namespace pineforge::source
