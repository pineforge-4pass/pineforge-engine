#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>
#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <string>

// time() and time_close() of a script's session look its calendar up when the
// day turns and when a window opens or closes, not again for each bar between.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using EngineCall = tz_util::ZoneRestoreScope;

constexpr Stamp minute_ms = 60'000;
constexpr int bars_a_day = 1440;  // of one minute

// Midnight in New York, which is that many hours behind UTC.
constexpr Stamp midnight(int month, int day, int hours) {
    return (native_calendar::native_civil_days(2030, month, day) * 1440 + hours * 60) * minute_ms;
}

// Asks both questions on every bar of these days, in one engine call.
bool looks_up_at_most(std::uint64_t most, const std::string& timeframe, const std::string& session,
                      Stamp first, int days) {
    const std::string zone = "America/New_York", chart = "1", hours = "0930-1600";
    const EngineCall call;
    const auto before = EngineCall::calendar_lookups_for_test;
    for (int i = 0; i < days * bars_a_day; ++i) {
        const Stamp bar = first + i * minute_ms;
        timeframe_time(bar, timeframe, session, zone, chart, zone, hours);
        timeframe_time_close(bar, timeframe, session, zone, chart, zone, hours);
    }
    const auto lookups = EngineCall::calendar_lookups_for_test - before;
    if (lookups != 0 && lookups <= most) return true;
    std::cerr << "FAIL time(\"" << timeframe << "\", \"" << session << "\"): expected 1 to " << most
              << " look-ups for " << days * bars_a_day << " bars, got " << lookups << '\n';
    return false;
}
}  // namespace

int main() {
    // The symbol behind the word "regular", with a holiday.
    SymInfo symbol;
    symbol.timezone = "America/New_York";
    symbol.session = symbol.regular_hours = "0930-1600";
    symbol.session_holidays = {20300527};
    const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);

    // 100,800 bars. No clock changes from April to June.
    constexpr int days = 70;
    constexpr Stamp april = midnight(4, 1, 4);
    constexpr std::uint64_t few = 10 * days, one_a_call = 2 * days * bars_a_day;
    const std::string with_a_break = "0930-1130,1300-1500";
    bool ok = true;
    for (const char* timeframe : {"15", "D", "W", "M"})
        for (const char* session : {"0930-1600:23456", "1800-0200", "24x7", "930-1600", "regular"})
            ok = looks_up_at_most(few, timeframe, session, april, days) && ok;
    ok = looks_up_at_most(few, "D", with_a_break, april, days) && ok;
    ok = looks_up_at_most(few, "2D", "0930-1600:23456", april, days) && ok;
    // Inside these windows bars of minutes also follow the feed's days, so each
    // one is worked out. Outside them nothing is.
    ok = looks_up_at_most(one_a_call, "15", with_a_break, april, days) && ok;

    // The clocks change on March 10. From two days before it to two days after it
    // every bar is worked out, with one look-up.
    constexpr int around = 5;
    for (const char* timeframe : {"15", "D"})
        ok = looks_up_at_most(2 * around * bars_a_day + 10 * around, timeframe, "0930-1600:23456",
                              midnight(3, 8, 5), around) && ok;
    return ok ? 0 : 1;
}
