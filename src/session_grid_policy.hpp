#pragma once

#include <chrono>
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

// Each recorded pair of windows can be declared in either order.
inline bool windows_anchor_own_grid(std::string_view session) {
    return has_windows(session, "1500-0500,0845-1345") || has_windows(session, "0845-1345,1500-0500") ||
           has_windows(session, "1725-0500,0845-1345") || has_windows(session, "0845-1345,1725-0500") ||
           has_windows(session, "1500-0500,0845-1346") || has_windows(session, "0845-1346,1500-0500") ||
           has_windows(session, "1725-0500,0845-1346") || has_windows(session, "0845-1346,1725-0500");
}

// Open of the final cell when it absorbs a short tail; otherwise the leg end.
inline std::int64_t final_cell_open(std::int64_t origin, std::int64_t end,
                                    std::int64_t width) {
    if (origin >= end) return end;
    const auto length = end - origin;
    const auto tail = length % width;
    using namespace std::chrono;
    constexpr auto minute_ms = duration_cast<milliseconds>(minutes{1}).count();
    if (length <= width || tail == 0 || tail > minute_ms) return end;
    return end - tail - width;
}

}  // namespace pineforge::session_grid_policy
