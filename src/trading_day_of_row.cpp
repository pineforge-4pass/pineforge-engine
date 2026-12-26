#include "trading_day_of_row.hpp"

#include <pineforge/native_calendar.hpp>

#include "engine_internal.hpp"
#include "timezone.hpp"

#include <algorithm>
#include <ctime>
#include <iterator>

namespace pineforge::internal {

namespace {
constexpr std::int64_t whole_day = 86'400'000;

struct ByClock {
    std::int64_t date;                  // on which the stamp lies by the exchange's clock
    std::int64_t time;                  // of that date, in ms by the same clock
    std::optional<std::int64_t> named;  // the date that it names, if it is a midnight by that clock or by UTC
};
ByClock by_clock(std::int64_t stamp, const std::string& tz) {
    std::tm local{};
    decompose_ms_local(stamp, tz, local);
    const auto date = native_calendar::native_civil_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    const auto time = std::int64_t{1000} * (local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec) + stamp % 1000;
    const bool by_utc = stamp % whole_day == 0;
    return {date, time, time == 0 ? std::optional(date) : by_utc ? std::optional(stamp / whole_day) : std::nullopt};
}
}  // namespace

std::optional<TradingDay> trading_day_of_row(std::int64_t stamp, RowStamps how, const std::string& tz,
                                             const std::string& session) {
    const auto [date, time, named] = by_clock(stamp, tz);
    if (how != RowStamps::plain) {
        // No day opens before the one in front of it is over. So if one ends at the stamp, it is the last one that has
        // opened ahead of it.
        auto over = trading_day_at(stamp - 1, tz, session);
        if (how == RowStamps::own_close) return over;
        return trading_day_behind(over && over->closes == stamp ? over->date : date, tz, session);
    }

    auto day = trading_day_at(stamp, tz, session);
    if (day && day->opens == stamp) return day;
    if (named) {
        auto own = trading_day_of(*named, tz, session);
        return own ? own : trading_day_behind(*named, tz, session);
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
    // The night of a Monday can lie on Friday's evening by the hours, and in the market on Sunday's. A row that is
    // stamped there says itself where its day opens.
    const auto at = by_clock(stamp, tz);
    if (how == RowStamps::plain && day->opens < stamp && at.date == day->date - 1
        && at.time == by_clock(day->opens, tz).time) return {stamp, true};
    const auto opens_here = [stamp](const TradingDay::Part& part) { return part.from == stamp; };
    return {day->opens, TradingPeriod::only_a_date(stamp, tz)
                || std::any_of(day->parts.begin(), day->parts.end(), opens_here)};
}

std::optional<std::int64_t> date_named(std::int64_t stamp, RowStamps how, const std::string& tz,
                                       const std::string& session) {
    const TradingCalendarScope hours_alone(nullptr, nullptr, nullptr);
    const auto day = trading_day_of_row(stamp, how, tz, session);
    if (how == RowStamps::plain && !(day && day->opens == stamp))
        if (const auto named = by_clock(stamp, tz).named) return named;
    return day ? std::optional(day->date) : std::nullopt;
}

bool stands_for_no_day(std::int64_t stamp, RowStamps how, const std::string& tz, const std::string& session) {
    const auto named = date_named(stamp, how, tz, session);
    const auto day = trading_day_of_row(stamp, how, tz, session);
    return named && (!day || (day->date != *named && day->opens != stamp));
}

bool made_of_openings(const std::vector<Bar>& rows, CalendarPeriod unit, int count, const std::string& tz,
                      const std::string& session, const FinerBars& run) {
    if (unit == CalendarPeriod::DAY) return false;
    const auto begins = [&](std::int64_t date) { return joined_period(date, unit, count).first; };
    int made = 0;  // how many more of them than of the others
    for (const Bar& row : rows) {
        const auto named = by_clock(row.timestamp, tz).named;
        const auto day = named ? trading_day_of(*named, tz, session) : std::nullopt;
        const auto next = day ? trading_day_behind(*named, tz, session) : std::nullopt;
        if (!next) continue;
        if (begins(next->date) != begins(*named)) {
            --made;
            continue;
        }
        const auto midnight = wall_minute_ms(*named * 1440, tz);
        const auto* const end = run.bars + run.count;
        const auto* first = std::lower_bound(run.bars, end, day->opens,
                                             [](const Bar& one, std::int64_t at) { return one.timestamp < at; });
        while (first != end && first->timestamp < midnight && !day->trades_at(first->timestamp)) ++first;
        if (first == end || (first == run.bars && first->timestamp >= midnight)) continue;  // no rows from that time
        made += first->timestamp < midnight && first->open != row.open ? 1 : -1;
    }
    return made > 0;
}

std::vector<std::int64_t> dates_of_openings(const std::vector<Bar>& rows, CalendarPeriod unit, int count,
                                            const std::string& tz, const std::string& session, bool made,
                                            const std::vector<std::int64_t>& given, const std::vector<Bar>& dated) {
    const auto begins = [&](std::int64_t date) {
        return unit == CalendarPeriod::DAY ? date : joined_period(date, unit, count).first;
    };
    std::vector<std::int64_t> dates;
    std::int64_t in_front = 0;  // the date on which the row in front opens
    for (const Bar& row : rows) {
        const auto named = by_clock(row.timestamp, tz).named;
        if (!named) return {};
        const auto begins_there = [&](const std::optional<TradingDay>& day) {
            return day && std::any_of(day->parts.begin(), day->parts.end(), [&](const TradingDay::Part& part) {
                return by_clock(part.from, tz).date == *named;
            });
        };
        const auto next = trading_day_behind(*named, tz, session);
        const bool held = !dates.empty() && begins(dates.back()) >= begins(*named);  // by the row in front
        // Both days can begin there. The row of a week or a month that has both opens with the first one.
        const bool together = next && begins(next->date) == begins(*named);
        const bool own = !held && !made && (together || !begins_there(next))
            && begins_there(trading_day_of(*named, tz, session));
        auto date = own || !next ? *named + !own : next->date;
        // The day with the same stamp knows better, for the row behind it can have told its date as below.
        const auto day = std::lower_bound(given.begin(), given.end(), row.timestamp);
        if (day != given.end() && *day == row.timestamp) {
            const auto its = by_clock(dated[static_cast<std::size_t>(day - given.begin())].timestamp, tz).date;
            if (begins(its) == begins(date)) date = std::min(date, its);
        }
        // By the hours two rows can open in front of one day, as beside a Saturday that trades without a word to the
        // run. The date of the first one lies right behind its opening then.
        const auto ordered = [&dates] { return dates.size() < 2 || dates.end()[-2] < dates.back(); };
        dates.push_back(date);
        if (!ordered()) dates.end()[-2] = in_front + 1;
        if (!ordered() || (dates.size() > 2 && dates.end()[-2] <= dates.end()[-3])) return {};
        in_front = *named;
    }
    for (auto& date : dates) date = wall_minute_ms(date * 1440, tz);
    return dates;
}

bool names_opening(std::int64_t stamp, std::int64_t opens, const std::string& tz) {
    return by_clock(stamp, tz).named == by_clock(opens, tz).date;
}

bool passes_over_dates_without_opening(const std::vector<Bar>& rows, const std::string& tz,
                                       const std::string& session) {
    std::vector<std::int64_t> named, trading, opening;  // the dates on file, those of the days, and where these open
    for (std::size_t row = rows.size() - std::min<std::size_t>(rows.size(), 260); row < rows.size(); ++row) {
        const auto date = by_clock(rows[row].timestamp, tz).named;
        if (!date) return false;
        if (named.empty() || named.back() < *date) named.push_back(*date);
    }
    if (named.empty()) return false;
    for (auto day = trading_day_behind(named.front() - 1, tz, session); day;
         day = trading_day_behind(day->date, tz, session)) {
        const auto opens = by_clock(day->opens, tz).date;
        if (opens > named.back()) break;
        if (day->date <= named.back()) trading.push_back(day->date);
        if (opens >= named.front() && (opening.empty() || opening.back() < opens)) opening.push_back(opens);
    }
    const auto apart_from = [&named](const std::vector<std::int64_t>& dates) {
        std::vector<std::int64_t> apart;  // the dates that only one of the two has
        std::set_symmetric_difference(named.begin(), named.end(), dates.begin(), dates.end(),
                                      std::back_inserter(apart));
        return apart.size();
    };
    const auto from_days = apart_from(trading), from_openings = apart_from(opening);
    return from_days >= from_openings + 3 && from_days > 2 * from_openings;
}

std::vector<std::int64_t> days_without_bar(const std::vector<std::int64_t>& given, const std::vector<Bar>& dated,
                                           const std::vector<Bar>& opened, const Bar* rows, std::size_t count,
                                           const std::string& tz, const std::string& session) {
    // The first row from `ms` on, if it comes ahead of `until`.
    const auto first_row = [&](std::int64_t ms, std::int64_t until) -> std::optional<std::int64_t> {
        const auto opens_before = [](const Bar& row, std::int64_t at) { return row.timestamp < at; };
        const auto* const row = std::lower_bound(rows, rows + count, ms, opens_before);
        return row != rows + count && row->timestamp < until ? std::optional(row->timestamp) : std::nullopt;
    };
    const auto trades_by_day = [&](std::int64_t date) {
        const auto midnight = wall_minute_ms(date * 1440, tz);
        const auto day = trading_day_of(date, tz, session);
        if (!day) return first_row(midnight, midnight + whole_day).has_value();
        const auto* const part = std::find_if(day->parts.begin(), day->parts.end(),
                                              [midnight](const TradingDay::Part& one) { return one.from >= midnight; });
        return first_row(part != day->parts.end() ? part->from : midnight, day->closes).has_value();
    };
    std::vector<std::int64_t> openings;
    for (std::size_t bar = 1; bar < dated.size(); ++bar) {
        const auto day = trading_day_before(by_clock(dated[bar].timestamp, tz).date, tz, session);
        if (!day) continue;
        auto front = by_clock(dated[bar - 1].timestamp, tz).date;  // the last date of the bar in front
        while (front < day->date && !trades_by_day(front)) front = trading_day_behind(front, tz, session)->date;
        const auto opens = front < day->date ? first_row(day->opens, day->closes) : std::nullopt;
        if (opens && *opens < opened[bar].timestamp && names_opening(given[bar], *opens, tz))
            openings.push_back(*opens);
    }
    return openings;
}

}  // namespace pineforge::internal
