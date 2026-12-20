#include <pineforge/native_calendar.hpp>
#include "../src/native_calendar_memo.hpp"

#include <cstdint>
#include <iostream>

int main() {
    using namespace pineforge::native_calendar;
    const auto calendar = parse_session("0900-1600:23456", "UTC");
    const auto hour = parse_timeframe("60");
    const auto month = parse_timeframe("M");
    if (!calendar || !hour || !month) {
        std::cerr << "NOT COMPARED: expected calendar/hour/month 1/1/1, got "
                  << bool(calendar) << '/' << bool(hour) << '/' << bool(month) << '\n';
        return 1;
    }

    // The month starts on Saturday, but its first input opens on Monday.
    constexpr std::int64_t hour_ms = 3'600'000;
    constexpr auto saturday = 1'738'368'000'000LL;
    constexpr auto noon = saturday + 12 * hour_ms;
    constexpr auto monday_open = saturday + (48 + 9) * hour_ms;
    SessionDayMemo memo;
    const auto friday = interval_containing(*calendar, *hour, *month, noon - 24 * hour_ms, memo);
    const auto direct = interval_containing(*calendar, *hour, *month, noon);
    const auto cached = interval_containing(*calendar, *hour, *month, noon, memo);
    if (!friday || !direct || !cached) {
        std::cerr << "NOT COMPARED: expected Friday/direct/cached intervals 1/1/1, got "
                  << bool(friday) << '/' << bool(direct) << '/' << bool(cached) << '\n';
        return 1;
    }
    if (friday->next_input_open_ms != monday_open || direct->next_input_open_ms != monday_open
        || cached->next_input_open_ms != monday_open) {
        std::cerr << "FAIL: expected next input " << monday_open << ", got Friday "
                  << friday->next_input_open_ms << ", direct " << direct->next_input_open_ms
                  << ", cached " << cached->next_input_open_ms << '\n';
        return 1;
    }
    return 0;
}
