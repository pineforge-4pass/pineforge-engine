#pragma once

#include <cstdint>
#include <string_view>

namespace pineforge::session_grid_policy {

// A recorded window list may have a day mask, but no additional window.
inline bool has_windows(std::string_view session, std::string_view windows) {
    return session.compare(0, windows.size(), windows) == 0 &&
        (session.size() == windows.size() || session[windows.size()] == ':');
}

// Stamp lead relative to the first trading open.
inline int stamp_lead_minutes(std::string_view session) {
    return has_windows(session, "1800-1700") ? 60 : 0;
}

// Grid lead relative to the stamp. HKEX has a grid lead, but no stamp lead.
inline int grid_lead_minutes(std::string_view session) {
    return has_windows(session, "0930-1200,1300-1600") ? 30 : 0;
}

// The recorded two-leg lists declared night leg first; the day leg closes 13:45 or 13:46.
inline bool night_leg_first(std::string_view s) {
    return has_windows(s, "1725-0500,0845-1345") || has_windows(s, "1725-0500,0845-1346") ||
           has_windows(s, "1500-0500,0845-1345") || has_windows(s, "1500-0500,0845-1346");
}

// Each leg of a recorded two-leg list starts its own intraday grid, in either declared order.
inline bool windows_anchor_own_grid(std::string_view s) {
    return night_leg_first(s) || has_windows(s, "0845-1345,1725-0500") ||
           has_windows(s, "0845-1346,1725-0500") || has_windows(s, "0845-1345,1500-0500") ||
           has_windows(s, "0845-1346,1500-0500");
}

// Open of the final cell of a window [origin, end) on a grid of `width`: the cell that runs to
// `end`. A last cell that would open in the window's final minute joins the cell before it,
// which then runs to `end` (the 13:45-13:46 minute of an 08:45-13:46 leg joins the 12:45 hour).
inline std::int64_t last_cell_open(std::int64_t origin, std::int64_t end, std::int64_t width) {
    if (width <= 0 || end - origin <= width) return origin;
    const std::int64_t open = origin + (end - 1 - origin) / width * width;
    return end - open < width && end - open <= 60000 ? open - width : open;
}

}  // namespace pineforge::session_grid_policy
