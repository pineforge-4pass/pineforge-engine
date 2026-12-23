#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>
#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <string>

// Reading the hours and finding the bar that holds an instant are separate
// jobs. A new bar or a change of date need not read the same hours again.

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

// With one window and no symbol dates, the only calendar to look up is the
// one named by the argument. Both ends of the bar use that same reading.
bool reads_once(const std::string& session) {
    const EngineCall call;
    const auto before = EngineCall::calendar_lookups_for_test;
    for (int i = 0; i < 1000; ++i) {
        const Stamp bar = midnight(4, 1, 0) + (8 * 60 + i) * minute_ms;
        timeframe_time(bar, "1", session, "", "1", "UTC");
        timeframe_time_close(bar, "1", session, "", "1", "UTC", "24x7");
        passes_session_filter(session, "UTC", bar);
    }
    const auto reads = EngineCall::calendar_lookups_for_test - before;
    if (reads == 1) return true;
    std::cerr << "FAIL \"" << session << "\": expected one calendar read for 1000 bars, got "
              << reads << '\n';
    return false;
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
    bool ok = reads_once("0930-1600:23456");
    // The argument clock also accepts an end past midnight.
    ok = reads_once("2330-2430") && ok;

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
    for (const char* timeframe : {"15", "D", "W", "M"})
        for (const char* session : {"0930-1600:23456", "1800-0200", "24x7", "930-1600", "regular"})
            ok = looks_up_at_most(few, timeframe, session, april, days) && ok;
    ok = looks_up_at_most(few, "D", with_a_break, april, days) && ok;
    ok = looks_up_at_most(few, "2D", "0930-1600:23456", april, days) && ok;
    // Inside these windows bars of minutes also follow the feed's days, so each
    // one is worked out. Outside them nothing is.
    ok = looks_up_at_most(one_a_call, "15", with_a_break, april, days) && ok;

    // The clocks change on March 10. From two days before it to two days after it
    // every bar is worked out, even when its hours are already known.
    constexpr int around = 5;
    for (const char* timeframe : {"15", "D"})
        ok = looks_up_at_most(2 * around * bars_a_day + 10 * around, timeframe, "0930-1600:23456",
                              midnight(3, 8, 5), around) && ok;
    return ok ? 0 : 1;
}
