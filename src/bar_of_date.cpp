#include "bar_of_date.hpp"

#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>

#include "native_calendar_memo.hpp"
#include "timezone.hpp"

#include <algorithm>

namespace pineforge::internal {
namespace {
using Scope = TradingCalendarScope;

// Calls `ask` with each file of the run in force, up to the first one for which it returns true. Without any run the
// days that somebody has made of a file and put in force by themselves are such a file: their stamps are openings.
template <class Ask>
void each_file(const std::string& tz, const std::string& session, const Ask& ask) {
    if (Scope::in_force()) {
        const auto* const shown = Scope::symbol_in_force(tz, session) ? Scope::openings_in_force() : nullptr;
        if (!shown) return;
        for (const auto& file : shown->days_on_file)
            if (ask(*file)) return;
        return;
    }
    const auto* const days = active_native_day_partition();
    if (!days || days->tz != tz || days->session != session) return;
    DaysOnFile file;
    file.stamps = std::shared_ptr<const PeriodStamps>(std::shared_ptr<void>(), &days->stamps);
    file.rows_from = std::numeric_limits<std::int64_t>::min();
    (void)ask(file);
}

// The bar in one file, or none if this one says nothing of the date. With `regular_alone` a date can trade in the early
// and late hours that the file leaves out, so only a bar of its own tells something.
std::optional<BarOfDate> bar_in(const DaysOnFile& file, const TradingDay& by_hours, std::int64_t front_closes,
                                std::optional<bool> by_day, bool regular_alone) {
    const auto *const first = file.stamps->begin(), *const end = file.stamps->end();
    // The text can open a date while the day in front still trades: a Monday on Friday's evening, ahead of a Saturday.
    const auto from = std::max(by_hours.opens, front_closes);
    if (file.dates || file.how == RowStamps::own_close) {
        const auto* const bar = file.dates ? std::lower_bound(first, end, by_hours.date)
                                           : std::upper_bound(first, end, from);
        if (bar == end) return std::nullopt;
        const bool own = *bar <= (file.dates ? by_hours.date : by_hours.closes);
        if (!own && (bar == first || regular_alone)) return std::nullopt;
        return BarOfDate{static_cast<std::size_t>(bar - first), false};
    }
    const bool at_openings = file.how == RowStamps::plain;
    const auto* const behind = at_openings ? std::lower_bound(first, end, by_hours.closes)
                                           : std::upper_bound(first, end, from);
    if (behind == first) return std::nullopt;
    const auto bar = static_cast<std::size_t>(behind - first) - 1;
    if (front_closes <= first[bar]) return BarOfDate{bar, at_openings};
    if (behind == end || regular_alone) return std::nullopt;
    if (!at_openings) return BarOfDate{bar, false};
    if (by_day && !*by_day) return BarOfDate{bar + 1, false};
    if (!by_day && by_hours.closes <= file.rows_from) return std::nullopt;
    const auto told = std::lower_bound(file.not_in_front.begin(), file.not_in_front.end(), by_hours.date,
                                       [](const auto& row, std::int64_t date) { return row.first < date; });
    if (told == file.not_in_front.end() || told->first != by_hours.date) return BarOfDate{bar, false};
    return told->second ? std::optional(BarOfDate{bar + 1, false}) : std::nullopt;
}
}  // namespace

std::optional<BarOfDate> bar_of_date(const TradingDay& by_hours, std::int64_t front_closes, std::optional<bool> by_day,
                                     const std::string& tz, const std::string& session) {
    const auto* const symbol = Scope::symbol_in_force(tz, session);
    const bool regular_alone = symbol && symbol->session_kind == "extended" && !symbol->regular_hours.empty();
    std::optional<BarOfDate> found;
    std::size_t asked = 0;  // the bars of the files that had no answer
    each_file(tz, session, [&](const DaysOnFile& file) {
        found = bar_in(file, by_hours, front_closes, by_day, regular_alone);
        if (found) found->bar += asked;
        asked += file.stamps->size();
        return found.has_value();
    });
    return found;
}

std::optional<bool> night_right_before_on_file(std::int64_t date, const std::string& tz, const std::string& session) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || hours->dated() || !native_calendar::splits_overnight(*hours)) return std::nullopt;
    const auto weekdays = hours->trading_days();
    const int evening = hours->origin_minutes();
    std::int64_t apart = 1;  // from the last date before it that they name
    while (apart < 7 && !(weekdays & (1u << (((date - apart + 4) % 7 + 7) % 7 + 1)))) ++apart;
    if (apart == 1) return std::nullopt;
    std::optional<bool> right_before;
    each_file(tz, session, [&](const DaysOnFile& file) {
        const auto& stamps = *file.stamps;
        if (file.dates || file.how != RowStamps::plain || stamps.empty()) return false;
        const auto opens_on = [&](std::int64_t before) {
            return std::binary_search(stamps.begin(), stamps.end(), wall_minute_ms(before * 1440 + evening, tz));
        };
        const auto look = [&](std::int64_t on) {
            if (opens_on(on - 1)) right_before = true;
            else if (opens_on(on - apart)) right_before = false;
        };
        const auto midnight = [&](std::int64_t on) { return wall_minute_ms(on * 1440, tz); };
        for (auto on = date; !right_before && stamps.front() < midnight(on); on -= 7) look(on);
        for (auto on = date + 7; !right_before && midnight(on - 7) <= stamps.back(); on += 7) look(on);
        return right_before.has_value();
    });
    return right_before;
}

std::uint64_t bar_of_date_mark(const std::string& tz, const std::string& session) {
    std::uint64_t mark = 0;
    const auto mix = [&mark](std::uint64_t value) {
        mark = (mark ^ value) * 0x9e3779b97f4a7c15u;
        mark ^= mark >> 32;
    };
    // Within an engine call a file only grows. Outside of one nothing tells when another file has taken its place, so
    // all that stands in it is a part of the mark.
    const bool in_call = tz_util::ZoneRestoreScope::calendar_generation() != 0;
    each_file(tz, session, [&](const DaysOnFile& file) {
        const auto& stamps = *file.stamps;
        mix(stamps.size());
        if (in_call) {
            mix(reinterpret_cast<std::uintptr_t>(&stamps));
            if (!stamps.empty()) mix(static_cast<std::uint64_t>(stamps.back()));
            return false;
        }
        for (const auto stamp : stamps) mix(static_cast<std::uint64_t>(stamp));
        mix(static_cast<std::uint64_t>(file.how) * 2 + file.dates);
        mix(static_cast<std::uint64_t>(file.rows_from));
        for (const auto& [date, next_one_holds_it] : file.not_in_front)
            mix(static_cast<std::uint64_t>(date) * 2 + next_one_holds_it);
        return false;
    });
    return mark;
}

}  // namespace pineforge::internal
