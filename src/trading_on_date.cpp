#include "trading_on_date.hpp"

#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "native_calendar_memo.hpp"
#include "timezone.hpp"

#include <algorithm>
#include <cstddef>
#include <ctime>
#include <vector>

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

// This moment lies on `date`.
std::optional<TradingOnDate> work_out(std::int64_t ms, std::int64_t date, const std::string& tz,
                                      const std::string& session, const std::string& extended_hours) {
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::dates_worked_out_for_test;
#endif
    TradingOnDate here;
    here.date = date;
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

// The dates that were asked for last. A chart within the day asks for each of them twice: at its first bar, and once
// more for what all dates before the next one show beside their hours (shown_beside_hours).
struct KeptDate {
    std::uint64_t mark = 0;  // of all that its day rests on (trading_days_mark), or 0 for none
    std::string tz, session, extended_hours;
    TradingOnDate on;
};
}  // namespace

std::int64_t date_on_clock(std::int64_t ms, const std::string& tz) {
    const auto minute = minute_on_clock(ms, tz);
    return (minute - (minute % 1440 + 1440) % 1440) / 1440;
}

std::optional<TradingOnDate> trading_on_date(std::int64_t ms, const std::string& tz, const std::string& session,
                                             const std::string& extended_hours) {
    // The first dates of a history are asked for all at once (shown_beside_hours), and then one by one.
    thread_local std::vector<KeptDate> kept(32);
    thread_local std::size_t next = 0;
    const auto date = date_on_clock(ms, tz);
    const auto mark = trading_days_mark(tz, session);
    if (mark)
        for (const auto& one : kept)
            // Behind the opening of the next day the date is over.
            if (one.mark == mark && one.on.date == date && ms < one.on.until && one.tz == tz && one.session == session
                && one.extended_hours == extended_hours) return one.on;
    auto on = work_out(ms, date, tz, session, extended_hours);
    if (on) {
        auto& place = kept[next++ % kept.size()];
        place.mark = 0;  // a copy that fails leaves none
        place.tz = tz;
        place.session = session;
        place.extended_hours = extended_hours;
        place.on = *on;
        place.mark = mark;
    }
    return on;
}

}  // namespace pineforge::internal
