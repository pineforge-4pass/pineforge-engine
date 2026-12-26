#include "shown_by_rows.hpp"

#include <pineforge/bar.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "native_calendar_memo.hpp"
#include "session_grid_policy.hpp"
#include "timezone.hpp"
#include "trading_on_date.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <ctime>
#include <limits>
#include <utility>
#include <vector>

// A day comes here with any parts that lie in order of time, on whatever dates an `F` puts them: a Monday's can lie on
// the Saturday before it. Where parts of two days hold the same row it is named for both, and the list of days decides
// between them. On which evening the night in front of a date trades is asked by the date and the hours, and not by
// these parts, also for one text that names its days, such as `1900-0745,0830-1320:23456`.

namespace pineforge::internal {
namespace {
using native_calendar::SessionCalendar;
using native_calendar::SessionWindow;
using Part = TradingDay::Part;

constexpr int day_minutes = 1440;
constexpr auto no_row = std::numeric_limits<std::int64_t>::min(), any_row = std::numeric_limits<std::int64_t>::max();

// No two runs get the same one.
std::uint64_t next_mark() {
    static std::atomic<std::uint64_t> marks{0};
    return ++marks;
}

const RowsOfRun* rows_of(const std::string& tz, const std::string& session) {
    const bool known = TradingCalendarScope::symbol_in_force(tz, session) != nullptr;
    const auto* const rows = known ? TradingCalendarScope::rows_in_force() : nullptr;
    return rows && rows->width_ms ? rows : nullptr;
}

// A moment on the exchange's clock.
struct Clock {
    std::int64_t date;  // in days since 1970
    int minute;
};
Clock clock_of(std::int64_t ms, const std::string& tz) {
    std::tm local{};
    decompose_ms_local(ms, tz, local);
    return {native_calendar::native_civil_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday),
            local.tm_hour * 60 + local.tm_min};
}

const Bar* history_from(const RowsOfRun& rows, std::int64_t ms) {
    // A chart asks bar for bar, so most answers lie at the last one or right behind it.
    const auto here = [&](std::size_t place) {
        return place <= rows.count && (!place || rows.history[place - 1].timestamp < ms)
            && (place == rows.count || ms <= rows.history[place].timestamp);
    };
    for (const auto place : {rows.looked_at, rows.looked_at + 1})
        if (here(place)) return rows.history + (rows.looked_at = place);
    const auto* const row = std::lower_bound(rows.history, rows.history + rows.count, ms,
                                             [](const Bar& one, std::int64_t at) { return one.timestamp < at; });
    rows.looked_at = static_cast<std::size_t>(row - rows.history);
    return row;
}
// The first row from `ms` on, and the last one before it.
std::optional<std::int64_t> first_from(const RowsOfRun& rows, std::int64_t ms) {
    if (const auto* const row = history_from(rows, ms); row != rows.history + rows.count) return row->timestamp;
    const auto stretch = std::lower_bound(rows.live.begin(), rows.live.end(), ms,
                                          [](const auto& one, std::int64_t at) { return one.last < at; });
    if (stretch == rows.live.end()) return std::nullopt;
    for (const auto row : {stretch->first, stretch->second})
        if (ms <= row) return row;
    return stretch->last;
}
std::optional<std::int64_t> last_before(const RowsOfRun& rows, std::int64_t ms) {
    const auto behind = std::lower_bound(rows.live.begin(), rows.live.end(), ms,
                                         [](const auto& one, std::int64_t at) { return one.first < at; });
    if (behind != rows.live.begin()) {
        const auto& its = behind[-1];
        return its.last < ms ? its.last : its.second < ms ? its.second : its.first;
    }
    const auto* const row = history_from(rows, ms);
    return row != rows.history ? std::optional(row[-1].timestamp) : std::nullopt;
}
bool row_alone(const RowsOfRun& rows, std::int64_t ms) {
    if (first_from(rows, ms) != ms) return false;
    const auto more = first_from(rows, ms + 1);
    return !more || ms + rows.width_ms < *more;
}

// An auction behind a part is its own.
std::int64_t over(const Part& part) { return std::max(part.to, part.late_until); }

// A single row at `close`, where the day before ends, is the print there and lies in no part.
bool has_row(const RowsOfRun& rows, const Part& part, std::int64_t close) {
    auto row = first_from(rows, part.from);
    if (row == close) row = first_from(rows, close + 1);
    return row && *row < over(part);
}
// Whether a row opens in the break between two parts and reaches the second one.
bool has_row_in_break(const RowsOfRun& rows, const Part& before, const Part& part) {
    const auto row = last_before(rows, part.from);
    return row && over(before) <= *row && part.from < *row + rows.width_ms;
}

bool named(const SessionCalendar& hours, std::int64_t date) {
    const auto weekday = ((date + 4) % 7 + 7) % 7;  // 0 is a Sunday
    return (hours.on_day(date).trading_days() >> (weekday + 1) & 1) != 0;
}

// Round the clock a date opens where the one before it closes, and when the first row there comes live, nobody knows
// yet whether a second one follows. Whether it is trading: in front of a date that the hours name, unless the run was
// told of prints, or the feed has sent one at the last close that nobody traded behind, as at a Friday's.
bool goes_on_live(const RowsOfRun& rows, const TradingDay& before, const TradingDay& day, const SessionCalendar& hours,
                  const std::string& tz) {
    const bool live = !rows.live.empty() && rows.live.front().first <= before.closes;
    if (!live || rows.prints || day.parts.front().from != before.closes) return false;
    if (day.date != before.date + 1 || !named(hours, day.date)) return false;
    const auto close = clock_of(before.closes, tz);
    for (int back = 1; back <= 7; ++back) {
        const auto at = wall_minute_ms((close.date - back) * day_minutes + close.minute, tz);
        const auto next = first_from(rows, at + 1);
        if (named(hours, before.date - back) && next && *next - at >= 86'400'000) return first_from(rows, at) != at;
    }
    return true;
}

// The text can put the night in front of a date on an earlier evening than the one right before it. It does so for the
// first date that the hours name behind others that they leave out, as for a Monday, whose night it puts on Friday's.
class NightsBehindWeekends {
public:
    NightsBehindWeekends(const SessionCalendar& hours, const RowsOfRun& rows) : hours_(hours), rows_(rows) {}

    // Whether the night of this date trades right before it: by its own rows, else by those of the last such date with
    // any, else, for a history, by those of the next one.
    std::optional<bool> right_before(std::int64_t date) const {
        if (!has_two_evenings(date)) return std::nullopt;
        if (!rows_.live.empty())
            for (const auto first = clock_of(rows_.live.front().first, hours_.timezone()).date; date >= first; --date)
                if (const auto shown = by_rows(date, any_row)) return shown;
        const auto& nights = of_the_history();
        if (nights.empty()) return std::nullopt;
        const auto later = std::upper_bound(nights.begin(), nights.end(), date,
                                            [](std::int64_t one, const auto& night) { return one < night.first; });
        return (later == nights.begin() ? *later : later[-1]).second;
    }

private:
    bool names(std::int64_t date) const { return named(hours_, date); }
    bool has_two_evenings(std::int64_t date) const { return names(date) && !names(date - 1); }

    // By the rows up to `newest`. The first evening with a row is the one that trades.
    std::optional<bool> by_rows(std::int64_t date, std::int64_t newest) const {
        if (!has_two_evenings(date)) return std::nullopt;
        auto named = date - 2;
        while (!names(named)) --named;
        if (trades_on(named, newest)) return false;
        return trades_on(date - 1, newest) ? std::optional(true) : std::nullopt;
    }
    bool trades_on(std::int64_t evening, std::int64_t newest) const {
        const auto ms_of = [this](std::int64_t minute) { return wall_minute_ms(minute, hours_.timezone()); };
        return std::any_of(hours_.windows().begin(), hours_.windows().end(), [&](const SessionWindow& window) {
            if (window.start_minutes() < hours_.origin_minutes()) return false;  // it trades by day
            const auto opens = evening * day_minutes + window.start_minutes();
            const auto row = first_from(rows_, ms_of(opens));
            return row && *row <= newest && *row < ms_of(opens + session_grid_policy::window_minutes(window));
        });
    }

    // Each such date with a row on one of its evenings. A row of a live run says nothing of the dates before it.
    const std::vector<std::pair<std::int64_t, bool>>& of_the_history() const {
        auto& nights = rows_.nights;
        if (nights) return *nights;
        nights.emplace();
        if (!rows_.count) return *nights;
        const auto newest = rows_.history[rows_.count - 1].timestamp;
        const auto last = clock_of(newest, hours_.timezone()).date + 7;
        for (auto date = clock_of(rows_.history->timestamp, hours_.timezone()).date; date <= last; ++date)
            if (const auto shown = by_rows(date, newest)) nights->emplace_back(date, *shown);
        return *nights;
    }

    const SessionCalendar& hours_;
    const RowsOfRun& rows_;
};

// What the rows of one date show beside its hours.
struct Beside {
    bool early = false;                  // a row ahead of the opening
    bool shows = false;                  // early or late trading
    std::optional<std::int64_t> behind;  // how far behind the close the last one opens, if that isn't in the hours
    bool pause = true;                   // whether one can lie there. Round the clock the next day opens at the close
    bool alone = false;                  // the hours end with a row by itself at the close
};
// `is_over`: all rows of the date count. Else only its early ones do.
Beside beside_hours(const RowsOfRun& rows, const TradingOnDate& on, bool is_over) {
    constexpr std::int64_t hour = 3'600'000;
    Beside its;
    if (!on.trades) return its;
    // An evening alone lies behind the hours, too.
    const auto& hours = (on.evening_alone ? on.usual : on.day).parts;
    const auto opens = hours.front().from;
    const auto first = first_from(rows, on.early_from);
    its.early = first && *first < opens;
    its.shows = first && *first + rows.width_ms <= opens;
    if (!is_over) return its;
    // Behind an early close the usual hours go on, and a row there shows nothing.
    const auto ends = hours.back().to, closes = std::max(ends, on.usual.closes);
    const auto last = last_before(rows, on.until), late = last_before(rows, on.extended_until);
    if (last && (*last == ends || closes <= *last)) its.behind = *last - ends;
    its.alone = closes == ends && !its.early && row_alone(rows, ends);
    its.shows = its.shows || (late && closes + hour <= *late);
    return its;
}
Beside beside_hours(const RowsOfRun& rows, std::int64_t date, const std::string& tz, const std::string& session,
                    const std::string& extended_hours) {
    if (const auto on = trading_on_date(wall_minute_ms(date * day_minutes, tz), tz, session, extended_hours))
        return beside_hours(rows, *on, true);
    // Hours over midnight have no such trading. But a print can follow their close.
    Beside its;
    const auto day = trading_day_of(date, tz, session);
    const auto next = day ? trading_day_behind(date, tz, session) : std::nullopt;
    const auto last = next ? last_before(rows, next->opens) : std::nullopt;
    if (last && day->closes <= *last) its.behind = *last - day->closes;
    its.pause = next && day->closes < next->opens;
    its.alone = its.pause && row_alone(rows, day->closes);
    return its;
}
}  // namespace

void RowsOfRun::take_history(const Bar* rows, std::size_t n, int64_t width) {
    history = rows;
    count = n;
    width_ms = width;
    nights.reset();
    beside = {};
    looked_at = 0;
    mark = next_mark();
}

void RowsOfRun::note(int64_t ms, const std::string& tz, const std::string& session) {
    const auto newest = !live.empty() ? live.back().last : count ? history[count - 1].timestamp : no_row;
    if (!width_ms || ms <= newest) return;  // each of its trades can tell the same row
    const bool begins = live.empty() || until <= ms, second = !begins && live.back().first == newest;
    if (begins) {
        const auto now = clock_of(ms, tz);
        const auto ms_of = [&](int minute) { return wall_minute_ms(now.date * day_minutes + minute, tz); };
        int ends = day_minutes;
        bool inside = false, closed = false, traded = false;  // whether a window holds it, and of those behind it today
        const auto look = [&](const SessionCalendar& entry) {
            inside = inside || entry.all_day();
            for (const auto& window : entry.windows()) {
                const int from = window.start_minutes(), to = window.end_minutes();
                const bool over_midnight = to <= from, opened = from <= now.minute, closes = now.minute < to;
                for (const int edge : {from, to, window.extended_end_minutes()})
                    if (now.minute < edge) ends = std::min(ends, edge);
                inside = inside || (over_midnight ? opened || closes : opened && closes);
                if (!to || closes) continue;
                const auto row = first_from(*this, ms_of(over_midnight ? 0 : from));
                closed = true;
                traded = traded || (row && *row < ms_of(to));
            }
            return true;
        };
        if (const auto* const hours = native_calendar::kept_calendar(session, tz)) (void)hours->every_schedule(look);
        alone = !inside && closed && !traded;
        until = ms_of(ends);
        live.push_back({ms, ms, ms});
    } else {
        live.back().last = ms;
        if (second) live.back().second = ms;
    }
    // A part trades with its first row, or with its second one where the day before closes with the first. An evening
    // alone goes on with each row, and one in a break can reach the part behind it. Any other row shows nothing new.
    if (begins || second || alone || until < ms + width_ms) mark = next_mark();
}

ShownByRows shown_by_rows(const TradingDay& before, const TradingDay& day, const TradingDay& behind,
                          const std::string& tz, const std::string& session) {
    ShownByRows shown;
    const auto* const rows = rows_of(tz, session);
    if (!rows || day.parts.empty()) return shown;
    const auto ends = over(day.parts.back());
    shown.all_known = rows->count && rows->history->timestamp < day.parts.front().from
        && ends <= rows->history[rows->count - 1].timestamp;

    const auto midnight = wall_minute_ms(day.date * day_minutes, tz);
    const auto next_midnight = wall_minute_ms((day.date + 1) * day_minutes, tz);
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    const auto print = hours && goes_on_live(*rows, before, day, *hours, tz) ? no_row : before.closes;
    for (std::size_t place = 0; place < day.parts.size(); ++place) {
        const auto& part = day.parts[place];
        const bool trades = has_row(*rows, part, print)
            || (place && has_row_in_break(*rows, day.parts[place - 1], part));
        if (trades) shown.traded.push_back(part);
        const bool by_day = day.parts.size() == 1 || (midnight <= part.from && part.from < next_midnight);
        if (by_day && (trades || (shown.all_known && !shown.by_day))) shown.by_day = trades;
    }
    // Where a date has no part of its own by day, its hours end in the pause in front of the next date.
    if (shown.traded.empty() && midnight <= day.parts.back().from) {
        const auto until = behind.parts.empty() ? next_midnight : std::min(next_midnight, behind.opens);
        const auto first = first_from(*rows, ends);
        auto last = last_before(*rows, until);
        // The next opening cuts such a row, and then another one opens right there. Where the next one comes a whole
        // length behind it, the row goes on into the next date and is of that one. Live nobody knows it when the row
        // comes, so only a history tells it.
        const auto* const next = last ? history_from(*rows, *last + 1) : nullptr;
        if (next && next != rows->history + rows->count && next->timestamp == *last + rows->width_ms
            && until < next->timestamp && until < next_midnight) last = last_before(*rows, *last);
        if (first && last && *first <= *last) {
            const auto to = std::min(*last + rows->width_ms, until);
            shown.late_alone = Part{*first, to, to, *first, Part::Begins::anew};
        }
    }
    if (hours && !hours->dated() && native_calendar::splits_overnight(*hours))
        shown.night_right_before = NightsBehindWeekends(*hours, *rows).right_before(day.date);
    return shown;
}

std::uint64_t shown_by_rows_mark(const std::string& tz, const std::string& session) {
    const auto* const rows = rows_of(tz, session);
    return rows ? rows->mark : 0;
}

std::optional<std::int64_t> next_row(std::int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const rows = rows_of(tz, session);
    const auto* const row = rows ? history_from(*rows, ms) : nullptr;
    return row && row != rows->history + rows->count ? std::optional(row->timestamp) : std::nullopt;
}

bool row_alone_at(std::int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const rows = rows_of(tz, session);
    return rows && row_alone(*rows, ms);
}

ShownBesideHours shown_beside_hours(std::int64_t date, const TradingOnDate* on, const std::string& tz,
                                    const std::string& session, const std::string& extended_hours) {
    using UpTo = RowsOfRun::BesideHours::UpTo;
    constexpr std::size_t first_dates = 30;
    ShownBesideHours shown;
    const auto* const rows = rows_of(tz, session);
    if (!rows) return shown;
    auto& known = rows->beside;
    const auto newest = rows->count ? rows->history[rows->count - 1].timestamp : no_row;
    // A chart asks date for date, so mostly there is one of them to count. A live run can go on with the last date of
    // its history, so that one never counts ahead of its time. But early rows that it has already show the trading.
    bool begun = false;
    while (const auto row = first_from(*rows, known.from)) {
        const auto of = clock_of(*row, tz).date, behind = wall_minute_ms((of + 1) * day_minutes, tz);
        const bool is_over = behind <= newest;
        if (date <= of && (first_dates <= known.dates.size() || !is_over)) {
            const auto last = date < of && *row <= newest && known.dates.size() < first_dates
                ? trading_on_date(wall_minute_ms(of * day_minutes, tz), tz, session, extended_hours) : std::nullopt;
            begun = last && beside_hours(*rows, *last, false).shows;
            break;
        }
        const auto its = beside_hours(*rows, of, tz, session, extended_hours);
        auto all = known.dates.empty() ? UpTo{} : known.dates.back();
        all.date = of;
        all.show += its.shows;
        all.pauses += its.pause;
        all.alone += its.alone;
        if (its.behind) {
            all.twice = std::max(all.twice, std::min(all.most, *its.behind));
            all.most = std::max(all.most, *its.behind);
            const auto times = ++known.times[*its.behind];
            if (all.often_times <= times) all.often = *its.behind, all.often_times = times;
        }
        known.dates.push_back(all);
        known.over += is_over;
        known.from = behind;
    }
    // Those before the date, and the first ones of a history in any case.
    const auto front = std::partition_point(known.dates.begin(), known.dates.end(),
                                            [&](const UpTo& one) { return one.date < date; });
    const auto before = static_cast<std::size_t>(front - known.dates.begin());
    const auto count = std::max(before, std::min(first_dates, known.over));
    const auto all = count ? known.dates[count - 1] : UpTo{};

    // The early rows of the date itself come long before its close. Without another date all it has so far count.
    auto dates = static_cast<std::int64_t>(count) + begun, show = all.show + begun;
    const auto here = on ? beside_hours(*rows, *on, !count) : Beside{};
    if (!count || all.date < date) {
        dates += !count || here.shows;
        show += here.shows;
    }
    shown.early = here.early;
    shown.once = show > 0;
    shown.often = show > 0 && dates <= show * 20;
    if (all.twice > 0) shown.late = all.twice + rows->width_ms;
    const auto on_most = [&all](std::int64_t times) { return 3 <= times && all.pauses <= times * 2; };
    if (on_most(all.often_times)) shown.last_row = ShownBesideHours::Row{all.often, all.often + rows->width_ms};
    shown.print = rows->prints || on_most(all.alone);
    return shown;
}

}  // namespace pineforge::internal
