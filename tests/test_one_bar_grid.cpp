#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// Two readers say where an intraday bar begins and ends. The native calendar does it for a chart's
// bars and for orders, the timeframe reader for time(), time_close(), timeframe.change() and the
// requested and declared series. On one calendar both must name the same bar, also on a day whose
// clock goes forward or back.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;

struct Hours { std::string text, zone; };
const std::vector<Hours> calendars{
    {"24x7", "UTC"}, {"24x7", "America/New_York"}, {"24x7", "Europe/Berlin"}, {"24x7", "Asia/Tokyo"},
    {"0000-0000", "America/New_York"}, {"1700-1700", "America/New_York"}, {"1700-1600", "America/Chicago"},
    {"1800-1700", "America/New_York"}, {"1800-1700:23456", "America/New_York"},
    {"0930-1600", "America/New_York"}, {"0800-2200", "Europe/Berlin"}, {"0000-2300", "UTC"},
    {"0900-1130,1230-1500", "Asia/Tokyo"}, {"0845-1345,1500-0500", "Asia/Taipei"},
    {"1500-0500,0845-1345", "Asia/Taipei"}, {"0915-1530", "Asia/Kolkata"},
    {"1000-1845,1905-2350", "Europe/Moscow"}, {"0930-1130,1300-1500", "Asia/Shanghai"},
};

// Days of 2024: a plain week, then each weekend on which New York or Berlin changes its clocks.
struct Days { int month, first, count; };
constexpr Days spans[] = {{1, 15, 8}, {3, 8, 4}, {3, 29, 4}, {10, 25, 4}, {11, 1, 4}};

const std::vector<std::string> widths{"7", "25", "45", "100", "240", "390", "720", "7S"};
} // namespace

int main() {
    long asked = 0, wrong = 0;
    for (const auto& [text, zone] : calendars) {
        const auto calendar = native_calendar::parse_session(text, zone, native_calendar::as_written);
        if (!calendar) {
            std::cerr << "FAIL the hours " << text << " of " << zone << " are not read\n";
            return 1;
        }
        for (const auto& width : widths) {
            const auto period = native_calendar::parse_timeframe(width).value();
            const bool seconds = period.unit() == native_calendar::TimeframeUnit::Second;
            const Stamp length = period.count() * (seconds ? 1 : 60);
            const TimeframeAggregator series(width, seconds ? "1S" : "1", zone, text, native_calendar::as_written);
            for (const auto& span : spans) {
                const Stamp from = native_calendar::native_civil_days(2024, span.month, span.first) * day;
                std::optional<Stamp> last;
                Stamp last_open = 0;
                for (Stamp at = from; at < from + span.count * day; at += 61 * minute + 13'000) {
                    const auto bar = native_calendar::interval_containing(*calendar, period, at);
                    if (!bar || at < bar->eligible_open_ms || at >= bar->last_traded_close_ms) continue; // closed
                    ++asked;
                    const Stamp got[] = {session_intraday_bucket_open_ms(at, length, zone, text),
                                         session_intraday_bucket_end_ms(at, length, zone, text),
                                         series.bucket_open_ms(at),
                                         last && tf_change(*last, at, width, zone, text)};
                    const Stamp want[] = {bar->open_ms, bar->last_traded_close_ms, bar->open_ms,
                                          last && last_open != bar->open_ms};
                    constexpr const char* names[] = {"the opening", "the end", "a series' opening", "the change"};
                    for (int i = 0; i < 4; ++i)
                        if (got[i] != want[i] && ++wrong <= 20)
                            std::cerr << "FAIL " << text << " of " << zone << ", " << width << ", at " << at << ": "
                                      << names[i] << " is " << got[i] << ", in the calendar " << want[i] << '\n';
                    last = at;
                    last_open = bar->open_ms;
                }
            }
        }
    }
    std::cout << asked << " moments asked, " << wrong << " answers differ\n";
    return wrong || !asked;
}
