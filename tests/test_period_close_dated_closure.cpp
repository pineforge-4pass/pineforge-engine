// A dated session closes for two weeks at a month's end. The month's last
// traded session-day is the Friday before the closure: neither a closed
// weekday nor a day the search never tested may stand in for it.
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <cstdio>

namespace {
using namespace pineforge;
namespace nc = pineforge::native_calendar;
constexpr char zone[] = "America/New_York";
constexpr char plain[] = "0930-1600:23456";
// The same weekdays, closed from 2024-03-18 up to (not including) 2024-04-01.
constexpr char closure[] = "0930-1600:23456#20240318/#20240401/0930-1600:23456";

int failures = 0;

std::int64_t at(int month, int day, int hour, int minute) {
    const auto t = nc::resolve_civil(zone, 2024, month, day, hour, minute);
    return t ? t->epoch_ms : -1;
}

void check(const char* name, std::int64_t got, std::int64_t want) {
    if (got == want) {
        std::printf("PASS %s %lld\n", name, static_cast<long long>(got));
        return;
    }
    ++failures;
    std::printf("FAIL %s got %lld want %lld\n", name, static_cast<long long>(got),
                static_cast<long long>(want));
}
} // namespace

int main() {
    const std::int64_t thursday = at(3, 14, 11, 0);
    const std::int64_t before_closure = at(3, 15, 16, 0);
    const std::int64_t last_friday = at(3, 29, 16, 0);
    if (thursday < 0 || before_closure < 0 || last_friday < 0) {
        std::printf("NOT COMPARED: %s did not resolve the civil times\n", zone);
        return 1;
    }
    // Without the closure the month ends on its last Friday.
    check("plain month", session_period_last_traded_close_ms(thursday, zone, plain, CalendarPeriod::MONTH),
          last_friday);
    // The week before the closure ends on its own Friday either way.
    check("closure week", session_period_last_traded_close_ms(thursday, zone, closure, CalendarPeriod::WEEK),
          before_closure);
    // 2024-03-18 to 2024-03-31 are closed, more than a week: the month's
    // last traded session-day is Friday 2024-03-15.
    check("closure month", session_period_last_traded_close_ms(thursday, zone, closure, CalendarPeriod::MONTH),
          before_closure);
    return failures == 0 ? 0 : 1;
}
