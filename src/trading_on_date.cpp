#include "trading_on_date.hpp"

#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "native_calendar_memo.hpp"
#include "timezone.hpp"

#include <algorithm>
#include <ctime>

namespace pineforge::internal {
namespace {
// In minutes since 1970 on this clock.
std::int64_t minute_on_clock(std::int64_t ms, const std::string& tz) {
    std::tm local{};
    decompose_ms_local(ms, tz, local);
    const auto date = native_calendar::native_civil_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    return date * 1440 + local.tm_hour * 60 + local.tm_min;
}

// What a text makes of a date, or of the next one that it names, put on this date. A Saturday that trades has the hours
// of the other dates.
std::optional<TradingDay> by_text(std::int64_t date, const std::string& tz, const std::string& hours) {
    auto day = trading_day_behind(date - 1, tz, hours);
    if (!day || day->date == date) return day;
    const auto moved = [&, by = (date - day->date) * 1440](std::int64_t ms) {
        return wall_minute_ms(minute_on_clock(ms, tz) + by, tz);
    };
    TradingDay::Parts parts;
    for (auto part : day->parts) {
        for (auto* const time : {&part.from, &part.to, &part.late_until, &part.counted_from}) *time = moved(*time);
        parts.push_back(part);
    }
    day->parts = parts;
    day->date = date;
    day->opens = moved(day->opens);
    day->closes = moved(day->closes);
    return day;
}
}  // namespace

std::int64_t date_on_clock(std::int64_t ms, const std::string& tz) {
    const auto minute = minute_on_clock(ms, tz);
    return (minute - (minute % 1440 + 1440) % 1440) / 1440;
}

std::optional<TradingOnDate> trading_on_date(std::int64_t ms, const std::string& tz, const std::string& session,
                                             const std::string& extended_hours) {
    TradingOnDate here;
    const auto date = here.date = date_on_clock(ms, tz);
    here.from = wall_minute_ms(date * 1440, tz);
    here.until = wall_minute_ms((date + 1) * 1440, tz);
    std::optional<TradingDay> extended;
    bool named = false;
    {
        const TradingCalendarScope text_alone(nullptr, nullptr, nullptr);
        const auto usual = by_text(date, tz, session);
        if (!usual || usual->parts.empty() || usual->opens < here.from || here.until < usual->closes)
            return std::nullopt;
        here.usual = here.day = *usual;
        named = trading_day_of(date, tz, session).has_value();
        extended = by_text(date, tz, extended_hours);
    }
    // What trades on a day off is a part of a later day, so one day can have parts on several dates.
    auto day = trading_day_of(date, tz, session);
    if (!day) day = trading_day_at(here.until - 1, tz, session);
    if (day) {
        // Such a day can also open on the evening of a date that has a day of its own. Then the date is over there.
        const auto next = trading_day_behind(day->date, tz, session);
        if (next && next->opens <= ms) return std::nullopt;
        if (next) here.until = std::min(here.until, next->opens);
        TradingDay::Parts parts;
        for (const auto& part : day->parts) {
            if (part.to <= here.from || here.until <= part.from) continue;
            if (part.from < here.from || here.until < part.to) return std::nullopt;
            parts.push_back(part);
        }
        here.trades = !parts.empty();
        if (here.trades) {
            here.day = *day;
            here.day.parts = parts;
        }
    }
    const auto& parts = here.day.parts;
    here.evening_alone = here.day.by == TradingDay::By::rows && here.usual.closes <= parts.back().from;
    const auto closes = parts.back().to;
    here.early_from = extended ? std::max(here.from, extended->opens) : parts.front().from;
    here.late_until = here.extended_until = closes;
    if (!extended) return here;
    const auto* const hours = native_calendar::kept_calendar(extended_hours, tz);
    const bool short_day = named && closes < here.usual.closes && !(hours && hours->dated());
    here.extended_until = std::min(here.until, extended->closes - (short_day ? here.usual.closes - closes : 0));
    here.late_until = std::max(closes, here.extended_until);
    return here;
}

}  // namespace pineforge::internal
