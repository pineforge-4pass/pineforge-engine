#include "trading_day_of_row.hpp"

#include <pineforge/native_calendar.hpp>

#include "engine_internal.hpp"
#include "native_calendar_memo.hpp"
#include "period_by_prices.hpp"
#include "timezone.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <iterator>
#include <map>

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

std::optional<DatedElsewhere> dated_elsewhere(const std::vector<Bar>& file, const std::vector<Bar>& laid, bool at_ends,
                                              CalendarPeriod unit, const FinerBars& finer, const std::string& tz,
                                              const std::string& session) {
    // Round the clock the run takes such dates for ends where the prices tell it, and reads the file rightly then.
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (hours && hours->all_day()) return std::nullopt;
    const auto all = [&](const auto& is_one) { return std::all_of(file.begin(), file.end(), is_one); };
    const bool by_utc = all([](const Bar& bar) { return bar.timestamp % whole_day == 0; });
    const auto midnight = [&](const Bar& bar) { return by_clock(bar.timestamp, tz).time == 0; };
    const auto outside = [&](const Bar& bar) {
        return session_covered_instant_ms(bar.timestamp, tz, session) != bar.timestamp;
    };
    if (file.empty() || !finer.count || (!by_utc && !all(midnight) && (at_ends || !all(outside)))) return std::nullopt;
    std::vector<std::int64_t> dates;
    dates.reserve(file.size());
    for (const Bar& bar : file) dates.push_back(by_utc ? bar.timestamp / whole_day : by_clock(bar.timestamp, tz).date);
    const auto period_of = [&](std::int64_t date) { return joined_period(date, unit, 1); };
    const auto beside = [&](const DatePeriod& its, int steps) {  // the one so many steps behind it
        return !steps ? its : period_of(steps < 0 ? its.first - 1 : its.last + 1);
    };

    // A row of a day counts by its date, wherever it is stamped. To ask for a date costs far more than to look at a
    // row, so only the rows at the ends of the periods are asked, and each of them once.
    const bool of_days = finer.ms == 0;
    const Bar *const rows = finer.bars, *const rows_end = rows + finer.count;
    const auto from_stamp = [&](std::int64_t ms) {
        return std::lower_bound(rows, rows_end, ms, [](const Bar& row, std::int64_t at) { return row.timestamp < at; });
    };
    std::map<std::int64_t, std::int64_t> known;  // the dates of rows, by their stamps
    const auto date_of = [&](const Bar& row) {
        const auto [kept, is_new] = known.try_emplace(row.timestamp);
        if (!is_new) return kept->second;
        const auto at = by_clock(row.timestamp, tz);
        if (of_days && finer.stamps == RowStamps::plain && at.named) return kept->second = *at.named;
        const auto day = trading_day_of_row(row.timestamp, finer.stamps, tz, session);
        return kept->second = day ? day->date : at.date;
    };
    const auto from_date = [&](std::int64_t date) {  // of rows of a day, the first one with this date or a later one
        const Bar* row = from_stamp(date * whole_day);
        while (row != rows_end && date_of(*row) < date) ++row;
        while (row != rows && date <= date_of(row[-1])) --row;
        return row;
    };
    const auto trades = [&](std::int64_t date, std::int64_t until) {  // on one of these dates
        if (of_days) return from_date(date) != from_date(until);
        const auto first = trading_day_behind(date - 1, tz, session), last = trading_day_behind(until - 1, tz, session);
        return first && last && from_stamp(first->opens) != from_stamp(last->opens);
    };
    // Whether a bar that opens on this date does so with the first trading day of its period, with a later one or with
    // one in front of that. Of a date inside of it the run's rows say this, if they have the days before.
    enum class Opens { rightly, later, sooner };
    const auto first_date = date_of(*rows), last_date = date_of(rows_end[-1]);
    const auto opens_on = [&](std::int64_t date, const DatePeriod& its) -> std::optional<Opens> {
        if (date == its.first) return Opens::rightly;
        if (date < its.first) {
            const auto day = trading_day_behind(date - 1, tz, session);
            return day && day->date >= its.first ? Opens::rightly : Opens::sooner;
        }
        const bool inside = date <= its.last;
        if (inside && (its.first < first_date || last_date < date)) return std::nullopt;
        return inside && !trades(its.first, date) ? Opens::rightly : Opens::later;
    };
    // What the bars hold: so many periods behind the one with the bar's date, or by bar the one whose first trading day
    // has this date.
    int steps = 0;
    std::vector<std::int64_t> opened;
    const auto held = [&](std::size_t bar) {
        return opened.empty() ? beside(period_of(dates[bar]), steps) : period_of(opened[bar]);
    };
    // The first bar that opens otherwise. A single one can open later for a reason of its own, as where the exchange
    // counts one day for the next, so most of them have to. But one that opens too soon shows a price that nobody
    // knows yet.
    const auto first_other = [&](const auto& opens) {
        std::optional<std::size_t> first;
        std::size_t asked = 0, others = 0;
        bool sooner = false;
        for (std::size_t bar = 0; bar < file.size(); ++bar) {
            const std::optional<Opens> its = opens(bar);
            asked += its.has_value();
            if (!its || *its == Opens::rightly) continue;
            sooner = sooner || *its == Opens::sooner;
            if (!others++) first = bar;
        }
        return sooner || 2 * others > asked ? first : std::nullopt;
    };
    const auto by_date = [&](std::size_t bar) { return opens_on(dates[bar], held(bar)); };

    // No more of the two is laid side by side than the prices are asked for. A bar of the file counts there if the run
    // has its period and the two beside it, and twenty of these are enough for one answer.
    constexpr std::size_t one_answer = 22;
    const auto begin = of_days ? std::lower_bound(dates.begin(), dates.end(), first_date) - dates.begin()
        : std::lower_bound(file.begin(), file.end(), rows->timestamp,
                           [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; }) - file.begin();
    const auto place = static_cast<std::size_t>(begin), count = std::min(file.size() - place, 3 * one_answer);
    const Bar* const part = file.data() + place;
    const auto ask = [&](const NamedPeriod& named, std::size_t from = 0) {
        const auto behind = [&](std::size_t bar, int step) { return named(bar + from, step); };
        return period_by_prices(part + from, count - from, rows, finer.count, behind);
    };
    const auto dated = [&](std::int64_t date, std::int64_t until) -> std::optional<PeriodSpan> {  // rows of days
        if (date < first_date) return std::nullopt;
        const Bar *const first = from_date(date), *const behind = from_date(until);
        return behind == rows_end ? std::nullopt : std::optional(PeriodSpan{first->timestamp, behind->timestamp});
    };
    std::map<std::int64_t, std::optional<PeriodSpan>> spans;  // by the first date: three bars ask for each
    const auto span = [&](const DatePeriod& its) {
        const auto [kept, is_new] = spans.try_emplace(its.first);
        if (!is_new) return kept->second;
        if (of_days) return kept->second = dated(its.first, its.last + 1);
        const auto first = trading_day_behind(its.first - 1, tz, session);
        const auto last = trading_day_before(its.last + 1, tz, session);
        if (first && last && first->date <= last->date) kept->second = PeriodSpan{first->opens, last->closes};
        return kept->second;
    };
    // The bars can also begin on another day of the week and be right as they stand, or be too few for an answer. The
    // closes show it then, and three bars are enough: from one to the next they move as those of the rows do at the
    // ends that the run gives them.
    const auto opens_with = [&](std::size_t bar) {
        const auto stamp = laid[bar].timestamp;
        const auto day = of_days ? trading_day_of_row(stamp, RowStamps::plain, tz, session) : std::nullopt;
        return day ? from_date(day->date) : from_stamp(stamp);
    };
    const auto read_rightly = [&] {
        double apart = 0, moved = 0;
        int asked = 0;
        for (auto bar = std::max<std::size_t>(place, 1); bar + 1 < file.size(); ++bar) {
            const Bar *const from = opens_with(bar), *const until = opens_with(bar + 1);
            if (until == rows_end) break;
            if (from == rows) continue;
            const double own = until[-1].close / from[-1].close;
            apart += std::abs(file[bar].close / file[bar - 1].close - own);
            moved += std::abs(own - 1);
            ++asked;
        }
        return asked > 1 && 4 * apart < moved;
    };
    const auto untold = [&]() -> std::optional<DatedElsewhere> {
        steps = 0;
        opened.clear();
        const auto other = first_other(by_date);
        return other && !read_rightly() ? std::optional(DatedElsewhere{*other, false}) : std::nullopt;
    };
    if (!count) return untold();

    // A date that names the period beside its bar's own one lies at that end of it where the two meet. If one doesn't,
    // the file has dates of more than one kind.
    const auto meets = [&](std::int64_t date, int step) {
        const auto its = beside(period_of(date), step);
        if (!step || date == (step > 0 ? its.first - 1 : its.last + 1)) return true;
        const auto next = step > 0 ? trading_day_behind(date, tz, session) : trading_day_before(date, tz, session);
        return next && (step > 0 ? its.first <= next->date : next->date <= its.last);
    };
    const auto named = [&](std::size_t bar, int step) { return span(beside(period_of(dates[place + bar]), step)); };
    const auto told = ask(named);
    // Nearly every file bears the dates of first days, and its bars hold what these name.
    if (told == 0) {
        auto bar = place;
        while (bar < place + count && by_date(bar).value_or(Opens::rightly) == Opens::rightly) ++bar;
        if (bar == place + count) return std::nullopt;
    }
    const bool one_kind = told
        && std::all_of(dates.begin(), dates.end(), [&](std::int64_t date) { return meets(date, *told); });
    // The dates of the openings can lie on both sides. Such a period opens in front of its own first date, or on that
    // date as behind a day off. By the hours alone: whether it holds, the prices say.
    const auto opened_on = [&](const std::vector<Bar>& some) {
        auto found = dates_of_openings(some, unit, 1, tz, session, false, {}, {});
        for (auto& stamp : found) stamp = by_clock(stamp, tz).date;
        return found;
    };
    const auto there = one_kind && *told ? std::vector<std::int64_t>{} : opened_on({part, part + count});
    const auto by_opening = [&](std::size_t bar, int step) { return span(beside(period_of(there[bar]), step)); };
    bool ahead = false;
    for (std::size_t bar = 0; bar < there.size(); ++bar)
        ahead = ahead || period_of(there[bar]).first != period_of(dates[place + bar]).first;
    if (ahead && ask(by_opening) == 0) {
        opened = opened_on(file);
        if (opened.empty()) return untold();
    } else {
        // Where the dates are those of first days already, it takes a second answer to say that the bars hold others.
        const bool sure = one_kind && (!*told || first_other(by_date)
                                       || (count > one_answer && ask(named, one_answer) == told));
        if (!sure) return untold();
        steps = *told;
    }
    // How the run opens a bar by now: with the first of its own rows that isn't ahead of the stamp. Beside them nothing
    // shows it. If the bars of the file end at their stamps, the last day has to be over there, else the next one opens
    // too soon.
    const auto as_laid = [&](std::size_t bar) -> std::optional<Opens> {
        const auto its = held(bar);
        if (at_ends) {
            const auto next = trading_day_behind(dates[bar] - 1, tz, session);
            return next && its.last < next->date ? Opens::rightly : Opens::sooner;
        }
        const auto stamp = laid[bar].timestamp;
        const Bar* const first = from_stamp(stamp);
        return stamp < rows->timestamp || first == rows_end ? std::nullopt : opens_on(date_of(*first), its);
    };
    const auto other = first_other(as_laid);
    if (!other || !first_other(by_date)) return std::nullopt;
    // A clock can have cut the file at these midnights. What trades from one stamp up to the next comes nearer then,
    // and no bar holds such a period. Where nobody trades around the midnight both have the same rows and tell nothing.
    const auto cut = ask([&](std::size_t bar, int step) -> std::optional<PeriodSpan> {
        const auto its = span(beside(held(place + bar), std::min(step, 0)));
        if (step || !its || bar + 1 == count) return step ? its : std::nullopt;
        const auto next = of_days ? dated(dates[place + bar], dates[place + bar + 1])
                                  : std::optional(PeriodSpan{part[bar].timestamp, part[bar + 1].timestamp});
        const bool same = next && from_stamp(next->from) == from_stamp(its->from)
            && from_stamp(next->until) == from_stamp(its->until);
        return same ? std::nullopt : next;
    });
    return cut == 0 ? std::nullopt : std::optional(DatedElsewhere{*other, true});
}

std::int64_t date_of_stamp(std::int64_t stamp, const std::string& tz) {
    const auto at = by_clock(stamp, tz);
    return at.named.value_or(at.date);
}

std::string time_text(std::int64_t ms, const std::string& tz) {
    const auto at = by_clock(ms, tz);
    const auto date = native_calendar::native_civil_date(at.date);
    const auto minutes = static_cast<int>(at.time / 60'000);
    char text[64];
    std::snprintf(text, sizeof text, "%04lld-%02d-%02d %02d:%02d", static_cast<long long>(date.year), date.month,
                  date.day, minutes / 60, minutes % 60);
    return text;
}

}  // namespace pineforge::internal
