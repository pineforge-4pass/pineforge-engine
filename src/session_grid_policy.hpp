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

// One declared window in minutes after local midnight; a close before its open runs over midnight.
struct WindowMinutes {
    int open = -1, close = -1;
    bool wraps() const { return close < open; }
    bool runs_overnight() const { return close > 0 && close <= open; }
};

// The first declared window sets the day's stamp, even before the first trade.
inline WindowMinutes first_window(const native_calendar::SessionCalendar& calendar) {
    if (calendar.windows().empty()) return {};
    const auto& window = calendar.windows().front();
    return {window.start_minutes(), window.end_minutes()};
}

inline WindowMinutes first_window(std::string_view session, std::string_view timezone,
                                  std::int64_t ms) {
    const auto* cal = native_calendar::kept_calendar(session, timezone);
    return cal ? first_window(native_calendar::schedule_at(*cal, ms)) : WindowMinutes{};
}

// Offsets from the regular first open, in local minutes. A comma restarts
// the count, U counts the break and S pauses until the next regular open.
struct Grid {
    int open = 0;
    int anchor = 0;
    int close = 1440;
    int extended = 1440;
    int next = 1440;
};

inline int offset(const native_calendar::SessionCalendar& cal, int minute) {
    return (minute - cal.origin_minutes() + 1440) % 1440;
}

inline int duration(int start, int end) {
    return end > start ? end - start : end + 1440 - start;
}

inline int regular_end(const native_calendar::SessionCalendar& cal) {
    int end = 0;
    for (const auto& w : cal.windows())
        end = std::max(end, offset(cal, w.start_minutes()) + duration(w.start_minutes(), w.end_minutes()));
    return cal.all_day() ? 1440 : std::min(end, 1440);
}

inline Grid grid_at(const native_calendar::SessionCalendar& cal, int minute, std::int64_t bucket_ms) {
    Grid result;
    const auto& windows = cal.windows();
    if (windows.empty()) return result;
    std::size_t first = 0;
    for (std::size_t i = 1; i < windows.size(); ++i) {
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
    for (std::size_t i = first; i < windows.size(); ++i) {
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
        const int end = start + duration(w.start_minutes(), w.end_minutes());
        if (end > result.close) {
            result.close = std::min(end, result.next);
            result.extended = std::min(result.next, std::max(result.close,
                start + duration(w.start_minutes(), w.extended_end_minutes())));
        }
    }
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
            const int close = start + duration(w.start_minutes(), w.end_minutes());
            const int extended = start + duration(w.start_minutes(), w.extended_end_minutes());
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
        edge(start + duration(w.start_minutes(), w.end_minutes()));
        edge(start + duration(w.start_minutes(), w.extended_end_minutes()));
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
        for (const auto& w : cal->windows()) {
            const int start = offset(*cal, w.start_minutes());
            if (start < group.open || start >= group.close) continue;
            if (w.separator_before() == 'S' && start > end) {
                const std::optional<std::int64_t> stop = wall(end), resume = wall(start);
                if (!stop || !resume) return false;
                const auto from = std::max(origin, *stop);
                if (*resume > from) visit(from, *resume);
            }
            end = std::max(end, start + duration(w.start_minutes(), w.end_minutes()));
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

inline bool has_restart(const native_calendar::SessionCalendar& cal) {
    for (const auto& w : cal.windows())
        if (w.separator_before() && !w.joins_previous()) return true;
    return false;
}

// Day grouping also needs the order of the declared legs.
inline bool night_leg_first(std::string_view session, std::string_view timezone, std::int64_t ms) {
    const auto* calendar = native_calendar::kept_calendar(session, timezone);
    if (!calendar) return false;
    const auto& active = native_calendar::schedule_at(*calendar, ms);
    return first_window(active).wraps() && has_restart(active);
}

// A given window list may have a day mask, but no additional window.
inline bool has_windows(std::string_view session, std::string_view windows) {
    return session.compare(0, windows.size(), windows) == 0 &&
        (session.size() == windows.size() || session[windows.size()] == ':');
}

// Special case. A session whose only window is "1800-1700" starts its daily
// bar stamp 60 minutes before the first trading open; every other session
// starts at the open. It is here only to match the reference behaviour. The
// general rule that replaces it takes the stamp lead from the session
// calendar's own data, the same for every session, with no session named in
// the code. To be removed after 2.0.0.
inline int day_stamp_lead(const native_calendar::SessionCalendar& calendar) {
    return has_windows(calendar.literal(), "1800-1700") ? 60 : 0;
}

}  // namespace pineforge::session_grid_policy
