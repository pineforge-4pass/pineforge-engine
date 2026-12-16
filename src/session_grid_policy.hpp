#pragma once

#include "native_calendar_memo.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>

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

// Offsets from the regular first open, in local minutes. A joined window
// continues its predecessor's clock even when no bar trades in the break.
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
        if (w.joins_previous()) continue;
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
    for (std::size_t i = first; i < windows.size(); ++i) {
        const auto& w = windows[i];
        if (i != first && !w.joins_previous()) break;
        const int start = offset(cal, w.start_minutes());
        // An inner extension can widen the last cell only if the entire
        // following cell lies in the break. Never shorten a crossing cell.
        if (minute < result.extended && result.close < result.extended && result.extended <= start) {
            const auto from_anchor = [&](int m) { return (m - result.anchor) * std::int64_t{60000}; };
            const auto line = (from_anchor(result.close) + bucket_ms - 1) / bucket_ms * bucket_ms;
            if (line < from_anchor(result.extended) && line + bucket_ms <= from_anchor(start)) break;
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

// A recorded window list may have a day mask, but no additional window.
inline bool has_windows(std::string_view session, std::string_view windows) {
    return session.compare(0, windows.size(), windows) == 0 &&
        (session.size() == windows.size() || session[windows.size()] == ':');
}

// Allow-list for the stamp lead relative to the first trading open (#1407).
inline int day_stamp_lead(const native_calendar::SessionCalendar& calendar) {
    return has_windows(calendar.literal(), "1800-1700") ? 60 : 0;
}

}  // namespace pineforge::session_grid_policy
