#pragma once

#include "native_calendar_memo.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <tuple>

namespace pineforge::session_grid_policy {

// Offsets from the regular first open, in local minutes. A comma restarts
// the count, U counts the break and S pauses until the next regular open.
struct Grid {
    int open = 0;
    int anchor = 0;
    int close = 1440;
    int extended = 1440;
    int next = 1440;
    bool later_day = false;  // by the windows that open on a later day alone (grid_at)
    // The windows that have a say, from `first` up to `behind`: those of one day where it is known, else all. Their
    // offsets count from the opening of the grid's day before where `shift` is -1440.
    std::size_t first = 0, behind = 0;
    int shift = 0;
};

inline int offset(const native_calendar::SessionCalendar& cal, int minute) {
    return (minute - cal.origin_minutes() + 1440) % 1440;
}

// The minutes a window trades: from its first minute on the day it opens to its
// last on the day it closes, both counted from its date. Where the two days
// leave no time between them, as for "1700-0000", it closes at the next such
// minute.
inline std::int64_t window_minutes(int start, int end, int opens, int closes) {
    const auto minutes = (std::int64_t{closes} - opens) * 1440 + end - start;
    return minutes > 0 ? minutes : end > start ? end - start : end + 1440 - start;
}

inline std::int64_t window_minutes(const native_calendar::SessionWindow& w) {
    return window_minutes(w.start_minutes(), w.end_minutes(), w.start_day_offset(), w.end_day_offset());
}

// The part of them on the grid, which starts again after 24 hours.
inline int grid_minutes(const native_calendar::SessionWindow& w, int end) {
    return static_cast<int>(std::min<std::int64_t>(1440,
        window_minutes(w.start_minutes(), end, w.start_day_offset(), w.end_day_offset())));
}

inline int grid_minutes(const native_calendar::SessionWindow& w) { return grid_minutes(w, w.end_minutes()); }

inline int regular_end(const native_calendar::SessionCalendar& cal) {
    int end = 0;
    for (const auto& w : cal.windows())
        end = std::max(end, offset(cal, w.start_minutes()) + grid_minutes(w));
    return cal.all_day() ? 1440 : std::min(end, 1440);
}

// The day on which a window opens, counted from the one on which the first window does.
// Only the hours of a single date can open on more than one. Below 0 before the first.
inline int opens_on(const native_calendar::SessionCalendar& cal, const native_calendar::SessionWindow& w) {
    const int night = native_calendar::night_from(cal);
    const auto opening = [night](const native_calendar::SessionWindow& window) {
        return native_calendar::opening_day(window.start_day_offset(), window.start_minutes(), night) * 1440
            + window.start_minutes();
    };
    const int behind = opening(w) - opening(cal.windows().front());
    return behind < 0 ? -1 : behind / 1440;
}

// `day` is the one that `minute` lies in, counted in the same way, where it is known. Two
// nights can open at the same minute of different days: while windows of this day trade
// and commas part them from the others, the others have no say.
//
// A window can also open ahead of the time at which the grid starts again and trade on
// behind it, as a Monday's from 07:00 to 22:00 behind a Saturday that opened at 10:00. It
// keeps its own count up to the next window. On this day it has opened at a minute below 0.
inline Grid grid_at(const native_calendar::SessionCalendar& cal, int minute, std::int64_t bucket_ms,
                    int day = -1) {
    Grid result;
    const auto& windows = cal.windows();
    result.behind = windows.size();
    if (windows.empty()) return result;
    std::size_t first = 0, count = windows.size();
    // Takes the windows that open on one day, if commas part them from the others and one of them is asked for.
    const auto take = [&](int opens, const auto& asked) {
        const auto its = [&](const auto& w) { return opens_on(cal, w) == opens; };
        const auto from = std::find_if(windows.begin(), windows.end(), its);
        const auto to = std::find_if_not(from, windows.end(), its);
        const auto apart = [&](auto at) {
            return at == windows.begin() || at == windows.end() || at->separator_before() == ',';
        };
        const auto trades = [&](const auto& w, const auto& holds) {
            const int start = offset(cal, w.start_minutes());
            return holds(start, start + grid_minutes(w, w.extended_end_minutes()));
        };
        if (!apart(from) || !apart(to)
            || std::none_of(from, to, [&](const auto& w) { return trades(w, asked); })) return false;
        first = result.first = static_cast<std::size_t>(from - windows.begin());
        count = result.behind = static_cast<std::size_t>(to - windows.begin());
        result.open = offset(cal, from->start_minutes());
        const auto goes_on = [](int, int end) { return end > 1440; };
        if (std::any_of(from, to, [&](const auto& w) { return trades(w, goes_on); })) result.next = 2880;
        return true;
    };
    if (day >= 0 && take(day, [&](int start, int end) { return start <= minute && minute < end; })) {
        result.later_day = day > 0;
    } else if (day > 0) {
        int next = 1440;
        for (const auto& w : windows)
            if (opens_on(cal, w) == day) next = std::min(next, offset(cal, w.start_minutes()));
        if (minute < next && take(day - 1, [](int, int end) { return end > 1440; })) {
            result.next = next + 1440;
            result.later_day = true;
            result.shift = -1440;
            minute += 1440;
        }
    }
    for (std::size_t i = first + 1; i < count; ++i) {
        const auto& w = windows[i];
        if (w.separator_before() != ',') continue;
        const int start = offset(cal, w.start_minutes());
        if (start > minute) result.next = std::min(result.next, start);
        else if (start > result.open) {
            result.open = start;
            first = i;
        }
    }
    const auto& head = windows[first];
    result.anchor = result.open - (head.start_minutes() - head.anchor_minutes() + 1440) % 1440;
    result.close = result.extended = result.open;
    int paused = 0;
    for (std::size_t i = first; i < count; ++i) {
        const auto& w = windows[i];
        if (i != first && w.separator_before() == ',') break;
        const int start = offset(cal, w.start_minutes());
        const auto from_anchor = [&](int m) { return (m - result.anchor - paused) * std::int64_t{60000}; };
        if (i != first && w.separator_before() == 'S') {
            // A full bar ends here. Otherwise the remaining minutes run after the break.
            if (minute < start && from_anchor(result.close) % bucket_ms == 0) break;
            paused += std::max(0, start - result.close);
        } else if (minute < result.extended && result.close < result.extended && result.extended <= start) {
            // Extend the preceding bar to the end of trading. A new cell
            // crossing the reopen keeps its own label inside the extension.
            const auto line = (from_anchor(result.close) + bucket_ms - 1) / bucket_ms * bucket_ms;
            if (line < from_anchor(result.extended)) {
                if (minute >= result.close && line + bucket_ms > from_anchor(start))
                    result.close = result.extended;
                break;
            }
        }
        const int end = start + grid_minutes(w);
        if (end > result.close) {
            result.close = std::min(end, result.next);
            result.extended = std::min(result.next, std::max(result.close,
                start + grid_minutes(w, w.extended_end_minutes())));
        }
    }
    if (result.shift)
        for (int* const at : {&result.open, &result.anchor, &result.close, &result.extended, &result.next})
            *at += result.shift;
    return result;
}

// Whether a bar of this width opens in a break, trades only behind it and still ends
// with the bar before it, at the extended close in front of the break.
inline bool opens_in_break(std::string_view session, std::string_view timezone, std::int64_t bucket_ms) {
    // Few hours have both, and each bar of a longer request asks.
    if (session.find('E') == session.npos || session.find('U') == session.npos) return false;
    const auto* calendar = native_calendar::kept_calendar(session, timezone);
    return calendar && !calendar->every_schedule([&](const native_calendar::SessionCalendar& cal) {
        return std::all_of(cal.windows().begin(), cal.windows().end(), [&](const auto& w) {
            const int start = offset(cal, w.start_minutes());
            const int close = start + grid_minutes(w);
            const int extended = start + grid_minutes(w, w.extended_end_minutes());
            return extended <= close || grid_at(cal, close, bucket_ms).close != extended;
        });
    });
}

// The next minute of the day behind `minute` at which grid_at can answer
// otherwise or a pause of counted_cell begins or ends: they compare the
// minute with the edges of the declared windows and with nothing else.
inline int grid_until(const native_calendar::SessionCalendar& cal, int minute) {
    int until = 1440;
    const auto edge = [&](int at) { if (at > minute) until = std::min(until, at); };
    for (const auto& w : cal.windows()) {
        const int start = offset(cal, w.start_minutes());
        edge(start);
        // One that goes on behind the next start of the grid ends on the day behind it.
        for (const int end : {start + grid_minutes(w), start + grid_minutes(w, w.extended_end_minutes())}) {
            edge(end);
            edge(end - 1440);
        }
    }
    return until;
}

// Remove stopped time before counting bars, then put it back on each edge.
// A bar ending exactly at the pause keeps that end; the next opens at the restart.
template<class Wall>
inline std::optional<std::tuple<std::int64_t, std::int64_t, std::int64_t>> counted_cell(
        const native_calendar::SessionCalendar* cal, const Grid& group,
        std::int64_t origin, std::int64_t point, std::int64_t width, Wall wall) {
    const auto advance = [](std::int64_t t, std::int64_t step) {
        return std::min(t, std::numeric_limits<std::int64_t>::max() - step) + step;
    };
    const auto cell = [&](std::int64_t elapsed) {
        const auto ordinal = elapsed / width;
        const auto open = origin + ordinal * width;
        return std::tuple{ordinal, open, advance(open, width)};
    };
    auto elapsed = point < origin ? 0 : point - origin;
    if (!cal || cal->windows().size() < 2 || cal->literal().find('S') == std::string_view::npos)
        return cell(elapsed);
    const auto pauses = [&](auto visit) {
        int end = group.open;
        for (std::size_t i = group.first; i < group.behind; ++i) {
            const auto& w = cal->windows()[i];
            const int start = offset(*cal, w.start_minutes()) + group.shift;
            if (start < group.open || start >= group.close) continue;
            if (w.separator_before() == 'S' && start > end) {
                const std::optional<std::int64_t> stop = wall(end), resume = wall(start);
                if (!stop || !resume) return false;
                const auto from = std::max(origin, *stop);
                if (*resume > from) visit(from, *resume);
            }
            end = std::max(end, start + grid_minutes(w));
        }
        return true;
    };
    if (!pauses([&](auto stop, auto resume) {
        elapsed -= std::clamp(point, stop, resume) - stop;
    })) return std::nullopt;
    auto result = cell(elapsed);
    if (!pauses([&](auto stop, auto resume) {
        auto& [ordinal, open, end] = result;
        if (open >= stop) open = advance(open, resume - stop);
        if (end > stop) end = advance(end, resume - stop);
    })) return std::nullopt;
    return result;
}

struct HoursCell {
    std::int64_t ordinal = 0;
    std::int64_t open = 0;
    std::int64_t end = 0;
    std::int64_t point = 0;  // the time that it was counted with

    // Whether the cell reaches its group's close, and so runs on through the extension.
    bool closes(std::int64_t close) const { return point < close && end >= close; }
};

// The cell of a day's hours that holds `ms`: one rule for the two readers of intraday bars,
// the native calendar's and the timeframe one. The group opens at `start` and trades to
// `close`; its extension ends at `extended`, which is `close` without one. A time inside the
// extension is counted in front of the close, and no cell opens before its group. Where a
// cell that does not close the group ends is for its reader to say.
template<class Wall>
inline std::optional<HoursCell> hours_cell(
        const native_calendar::SessionCalendar* cal, const Grid& group, std::int64_t origin,
        std::int64_t start, std::int64_t close, std::int64_t extended, std::int64_t ms,
        std::int64_t width, Wall wall) {
    const auto point = ms >= close && ms < extended ? close - 1 : ms;
    const auto cell = counted_cell(cal, group, origin, point, width, wall);
    if (!cell) return std::nullopt;
    const auto [ordinal, open, end] = *cell;
    return HoursCell{ordinal, std::max(open, start), end, point};
}

inline bool has_restart(const native_calendar::SessionCalendar& cal) {
    for (const auto& w : cal.windows())
        if (w.separator_before() && !w.joins_previous()) return true;
    return false;
}

// Whether U joins a night and a day to one session. Trading on a holiday then goes on
// in the evening of the next trading date.
inline bool joined_over_night(const native_calendar::SessionCalendar& cal) {
    return cal.windows().size() > 1 && !has_restart(cal) && native_calendar::extends_past_midnight(cal);
}

// Whether a night stands apart from the day part behind it. Joined by U, both
// are one trading day.
inline bool night_leg_first(std::string_view session, std::string_view timezone, std::int64_t ms) {
    const auto* calendar = native_calendar::kept_calendar(session, timezone);
    if (!calendar) return false;
    const auto* day = native_calendar::first_day_part(native_calendar::schedule_at(*calendar, ms));
    return day && !day->joins_previous();
}

}  // namespace pineforge::session_grid_policy
