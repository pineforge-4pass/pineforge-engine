#include "trading_day_of_row.hpp"

#include <pineforge/native_calendar.hpp>

#include "timezone.hpp"

#include <algorithm>
#include <ctime>

namespace pineforge::internal {

std::optional<TradingDay> trading_day_of_row(std::int64_t stamp, RowStamps how, const std::string& tz,
                                             const std::string& session) {
    constexpr std::int64_t second = 1000, whole_day = 86'400 * second;
    std::tm local{};
    decompose_ms_local(stamp, tz, local);
    const auto date = native_calendar::native_civil_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);

    if (how != RowStamps::plain) {
        // No day opens before the one in front of it is over. So if one ends at the stamp, it is the last one that has
        // opened ahead of it.
        auto over = trading_day_at(stamp - 1, tz, session);
        if (how == RowStamps::own_close) return over;
        return trading_day_behind(over && over->closes == stamp ? over->date : date, tz, session);
    }

    auto day = trading_day_at(stamp, tz, session);
    if (day && day->opens == stamp) return day;
    const bool midnight = !local.tm_hour && !local.tm_min && !local.tm_sec && stamp % second == 0;
    if (midnight || stamp % whole_day == 0) {
        const auto named = midnight ? date : stamp / whole_day;
        auto own = trading_day_of(named, tz, session);
        return own ? own : trading_day_behind(named, tz, session);
    }
    if (day && stamp < day->closes) return day;
    return trading_day_behind(day ? day->date : date - 1, tz, session);
}

RowOpening opening_of_row(std::int64_t stamp, RowStamps how, const std::string& tz, const std::string& session) {
    if (how == RowStamps::plain) {
        const TradingCalendarScope hours_alone(nullptr, nullptr, nullptr);
        const auto usual = trading_day_at(stamp, tz, session);
        if (usual && usual->opens == stamp) return {stamp, true};
    }
    const auto day = trading_day_of_row(stamp, how, tz, session);
    if (!day) return {stamp, true};
    const auto opens_here = [stamp](const TradingDay::Part& part) { return part.from == stamp; };
    return {day->opens, TradingPeriod::only_a_date(stamp, tz)
                || std::any_of(day->parts.begin(), day->parts.end(), opens_here)};
}

}  // namespace pineforge::internal
