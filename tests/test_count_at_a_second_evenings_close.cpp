#include "../src/session_grid_policy.hpp"

#include <iostream>

// The hours of a date can open on several evenings. "While windows of this day trade and commas part them from the
// others, the others have no say" (src/session_grid_policy.hpp), so each evening begins the count of its bars anew. A
// closing print comes at the very minute at which its evening closes, and it still counts with it. What trades behind
// that minute doesn't: there the count goes by the clock of all windows, as on any day without one that trades.

namespace {
using namespace pineforge;

bool check(const char* hours, int day, int minute, int opens, int closes) {
    const auto calendar = native_calendar::parse_session(hours, "UTC", native_calendar::as_written);
    if (!calendar) {
        std::cerr << "FAIL " << hours << ": not read\n";
        return false;
    }
    const auto grid = session_grid_policy::grid_at(*calendar, minute, 300 * 60'000, day);
    if (grid.open == opens && grid.close == closes) return true;
    std::cerr << "FAIL " << hours << ", day " << day << ", minute " << minute << ": counted from " << grid.open
              << " to " << grid.close << ", expected " << opens << " to " << closes << '\n';
    return false;
}
}  // namespace

// The minutes count from the first evening's opening, and the days with them.
int main() {
    // A holiday trades until noon, and behind it the date itself from 17:00 to 16:00.
    const char* const holiday = "1700F2-1200F1,1700-1600";
    bool ok = check(holiday, 1, 1379, 0, 1380);
    ok &= check(holiday, 1, 1380, 0, 1380);  // the print
    // An evening five days ahead closes at 5:00. A row of the next morning, at 9:30, counts from 8:45.
    const char* const far_evening = "1500F5-0500F4,0845-1345";
    ok &= check(far_evening, 0, 840, 0, 840);  // the print
    ok &= check(far_evening, 0, 1110, 1065, 1365);
    return ok ? 0 : 1;
}
