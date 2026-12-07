#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace pineforge::session_grid_policy {

// A recorded window list may have a day mask, but no additional window.
inline bool has_windows(std::string_view session, std::string_view windows) {
    return session.compare(0, windows.size(), windows) == 0 &&
        (session.size() == windows.size() || session[windows.size()] == ':');
}

// Allow-list for the stamp lead relative to the first trading open (#1407).
inline int stamp_lead_minutes(std::string_view session) {
    return has_windows(session, "1800-1700") ? 60 : 0;
}

// Allow-list for the grid lead relative to the stamp (#1407).
inline int grid_lead_minutes(std::string_view session) {
    return has_windows(session, "0930-1200,1300-1600") ? 30 : 0;
}

// The recorded two-leg lists declared night leg first; the day leg closes 13:45 or 13:46.
inline bool night_leg_first(std::string_view s) {
    return has_windows(s, "1725-0500,0845-1345") || has_windows(s, "1725-0500,0845-1346") ||
           has_windows(s, "1500-0500,0845-1345") || has_windows(s, "1500-0500,0845-1346");
}

// Open of the final cell of a window [origin, end) on a grid of `width`: the cell that runs to
// `end`. A last cell that would open in the window's final minute joins the cell before it,
// which then runs to `end` (the 13:45-13:46 minute of an 08:45-13:46 leg joins the 12:45 hour).
inline std::int64_t last_cell_open(std::int64_t origin, std::int64_t end, std::int64_t width) {
    if (width <= 0 || end - origin <= width) return origin;
    const std::int64_t open = origin + (end - 1 - origin) / width * width;
    return end - open < width && end - open <= 60000 ? open - width : open;
}

// Each leg of a two-leg list starts its own intraday grid, in either declared order, when its
// legs fit the rule below (#1407); every list night_leg_first records fits it, in both orders.
// The rule subsumes the earlier allow-list of recorded two-leg lists, which it replaces.
inline bool windows_anchor_own_grid(std::string_view session) {
    // HHMM-HHMM,HHMM-HHMM. A day mask filters dates without moving the grid.
    constexpr std::size_t pair_size = 19;
    if (session.size() < pair_size || session[4] != '-' || session[9] != ',' ||
        session[14] != '-' || (session.size() > pair_size && session[pair_size] != ':')) return false;

    // Match parse_hhmm in native_calendar.cpp, including 24:00 as a close only.
    const auto minutes = [session](std::size_t offset, bool is_close) {
        const auto clock = session.substr(offset, 4);
        for (char c : clock) {
            if (c < '0' || c > '9') return -1;
        }
        const int hour = (clock[0] - '0') * 10 + (clock[1] - '0');
        const int minute = (clock[2] - '0') * 10 + (clock[3] - '0');
        if (is_close && hour == 24 && minute == 0) return 24 * 60;
        if (hour > 23 || minute > 59) return -1;
        return hour * 60 + minute;
    };
    struct Window { int open, close; };
    const Window first{minutes(0, false), minutes(5, true)};
    const Window second{minutes(10, false), minutes(15, true)};
    if (first.open < 0 || first.close < 0 || second.open < 0 || second.close < 0) return false;
    const bool first_wraps = first.close < first.open;
    const Window& night = first_wraps ? first : second;
    const Window& day = first_wraps ? second : first;

    // The day leg fits between the night close and the next night open. The
    // midnight split is fitted to the anchored 17:25 and 15:00 opens versus
    // the dated 19:00 open: more of the night must trade before midnight.
    // The gap limit is fitted to the anchored 3h45 break before a 5h day leg versus
    // the dated 10h break before a 1h leg.
    return 0 < night.close && night.close < day.open && day.open < day.close &&
           day.close < night.open && night.close < 24 * 60 - night.open &&
           day.open - night.close <= day.close - day.open;
}

}  // namespace pineforge::session_grid_policy
