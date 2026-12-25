#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/native_calendar_memo.hpp"
#include "../src/timezone.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// A run keeps what the calendar said about the time between two listed dates.
// Each kept answer has to be the one that a search of the lists gives: at every
// minute around holidays and short days, in whatever order the bars ask, and
// after a change of the lists, of the hours or of the zone. The hours, dates and
// prices are made up.

namespace {
using namespace pineforge;
using Scope = internal::TradingCalendarScope;
using Call = tz_util::ZoneRestoreScope;  // the engine opens one for each of its calls
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, hour_ms = 60 * minute, day_ms = 24 * hour_ms;

constexpr Stamp midnight(int year, int month, int day) {  // in UTC
    return native_calendar::native_civil_days(year, month, day) * day_ms;
}

// A date the symbol lists: with hours of its own, or as a holiday.
struct Listed {
    std::int32_t date;
    const char* hours = nullptr;
};

SymInfo symbol_of(const char* zone, const char* hours, const std::vector<Listed>& dates) {
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = hours;
    for (const auto& listed : dates) {
        if (listed.hours) symbol.session_corrections.emplace_back(listed.date, listed.hours);
        else symbol.session_holidays.push_back(listed.date);
    }
    return symbol;
}

// The owner of the kept answers for a symbol with these hours.
internal::EarlyOpenings keeper_of(const native_calendar::SessionCalendar& hours) {
    internal::EarlyOpenings openings;
    openings.hours = &hours;
    return openings;
}

// All that the calendar says about an instant, or about a date given for it.
struct Answer {
    bool in_hours = false, listed = false, carried = false;
    std::string hours;
    Stamp opens = 0, closes = 0, date = 0, filed_at = 0;
    std::optional<bool> held;
    std::optional<Stamp> session_open;

    auto fields() const {
        return std::tie(in_hours, listed, carried, hours, opens, closes, date, filed_at, held, session_open);
    }
    bool operator==(const Answer& other) const { return fields() == other.fields(); }
};

std::ostream& operator<<(std::ostream& out, const Answer& answer) {
    out << (answer.in_hours ? "in hours, " : "out of hours, ");
    if (!answer.listed) return out << "nothing listed";
    out << (answer.carried ? "moved to day " : "day ") << answer.date << " with '" << answer.hours << "' from "
        << answer.opens << " to " << answer.closes << ", filed at " << answer.filed_at;
    if (answer.held) out << (*answer.held ? ", held" : ", not held");
    if (answer.session_open) out << ", session from " << *answer.session_open;
    return out;
}

Answer ask(Stamp ms, const SymInfo& symbol, std::optional<Stamp> date = std::nullopt) {
    Answer answer;
    answer.in_hours = Scope::holds_chart_open(ms, symbol.timezone, symbol.session);
    if (const auto day = Scope::corrected_day(ms, symbol.timezone, symbol.session, date)) {
        answer.listed = true;
        answer.carried = day->carried;
        answer.hours = day->hours;
        answer.opens = day->bounds.open;
        answer.closes = day->bounds.close;
        answer.date = day->date;
        answer.filed_at = day->filed_at;
        answer.held = day->held;
        answer.session_open = day->session_open;
    }
    return answer;
}

// The same question to a calendar that keeps nothing.
template<class Question>
auto alone(const SymInfo& symbol, const internal::TradingSessions& file, const Question& question) {
    const Scope scope(nullptr, &file, &symbol);
    return question();
}

struct Row {
    const char* name;
    const char* zone;
    const char* hours;
    std::vector<Listed> dates;
    Stamp first;
    int days;
    bool window = false;   // a later bar of the day has to find its window kept
    bool on_file = false;  // days on file beside the hours: no Sunday, and a short Saturday
    bool charted = false;  // an evening apart from the day: a chart's own bars date its days
};

const Row rows[] = {
    // Dates out of order and twice: the first hours of a date count, and hours
    // count before a holiday. Those of the 7th cannot be read.
    {"hours within a day", "America/New_York", "0930-1600:23456",
     {{20301111}, {20301104}, {20301111}, {20301105}, {20301105, "1000-1400"}, {20301108, "0930-1300"},
      {20301108, "0930-1200"}, {20301107, "x"}},
     midnight(2030, 11, 2), 11},
    {"hours past midnight", "America/New_York", "1800-1700:23456",
     {{20301128}, {20301129, "1800-1300"}}, midnight(2030, 11, 26), 7},
    {"a clock that goes back before a holiday", "America/New_York", "1800-1700:23456",
     {{20301104}}, midnight(2030, 11, 2), 4},
    {"a clock that goes forward before a holiday", "America/New_York", "1800-1700:23456",
     {{20300311}, {20300308, "1800-1300"}}, midnight(2030, 3, 8), 5},
    {"both evenings beside a weekend", "Asia/Hong_Kong", "1500-0500,0845-1346",
     {{20300114}, {20300118, "0845-1100"}}, midnight(2030, 1, 10), 10, false, false, true},
    {"an evening beside its day and no listed date", "Asia/Taipei", "1500-0500,0845-1345",
     {}, midnight(2030, 1, 24), 12, false, false, true},
    {"an evening joined to a day", "Asia/Hong_Kong", "1900-0745U0830-1320",
     {{20300114}}, midnight(2030, 1, 10), 7},
    {"hours by weekdays", "UTC", "1830F-0315U1015-1430:3456|1830F3-0315F2U1015-1430:2",
     {{20300116}, {20300110, "1015-1200"}}, midnight(2030, 1, 9), 10},
    {"hours with a dated part", "UTC",
     "0900-1500:23456#20300114/1000-1400:23456#20300121/0900-1500:23456",
     {{20300116}, {20300110, "0900-1200"}}, midnight(2030, 1, 11), 12},
    {"hours that name days before their date", "UTC", "1830F-0315U1015-1430:23456",
     {{20300114, "1830F3-0315F2U1015-1430:2"}, {20300122, "1730F5-0000F4,0930-1600"}},
     midnight(2030, 1, 9), 14},
    {"dates that open on an earlier evening", "UTC", "1800-1600:23456",
     {{20300116, "1700-1600"}, {20300121, "1700-1600"}}, midnight(2030, 1, 14), 10},
    {"a date with an evening among days without one", "America/New_York", "0930-1600:23456",
     {{20300116, "1700-1600"}}, midnight(2030, 1, 14), 6},
    {"dates before 1970", "America/New_York", "0930-1600:23456",
     {{19691127}, {19691128, "0930-1300"}}, midnight(1969, 11, 25), 7},
    {"a clock that goes back over midnight", "America/Sao_Paulo", "2200-2100:1234567",
     {{20190216}, {20190221, "2200-1200"}}, midnight(2019, 2, 14), 8},
    {"a clock that leaves out midnight", "America/Sao_Paulo", "2200-2100:1234567",
     {{20181104}, {20181106}}, midnight(2018, 11, 1), 6},
    {"a turn of the year near the last one", "UTC", "0900-1500", {{99981228}}, midnight(9998, 12, 26), 8, true},
    {"days on file", "UTC", "0900-1500:23456",
     {{20300116}, {20300110, "0900-1200"}}, midnight(2030, 1, 4), 14, true, true},
    {"no listed date", "America/New_York", "0930-1600:23456", {}, midnight(2030, 11, 1), 5},
};

enum Walk { Forward, Backward, Jumps };

const char* name_of(Walk walk) {
    return walk == Forward ? "forward" : walk == Backward ? "backward" : "in jumps";
}

// The first of these dates is a Friday. On Mondays trading opens an hour later.
internal::TradingSessions days_of(const Row& row) {
    internal::TradingSessions::Values dates;
    for (int i = 0; row.on_file && i < row.days; ++i) {
        const Stamp date = row.first + i * day_ms;
        if (i % 7 != 2)
            dates.emplace_back(date + (i % 7 == 3 ? 10 : 9) * hour_ms, date + (i % 7 == 1 ? 12 : 15) * hour_ms);
    }
    return internal::TradingSessions(std::move(dates));
}

bool same_answers(const Row& row) {
    const auto hours = native_calendar::parse_session(row.hours, row.zone, native_calendar::as_written);
    if (!hours) {
        std::cerr << "NOT COMPARED " << row.name << ": expected hours that can be read, got '" << row.hours << "'\n";
        return false;
    }
    const auto symbol = symbol_of(row.zone, row.hours, row.dates);
    const auto file = days_of(row);

    // Every minute, and the last instant before each quarter of an hour.
    std::vector<Stamp> instants;
    for (Stamp ms = row.first; ms < row.first + row.days * day_ms; ms += minute) {
        if (ms % (15 * minute) == 0) instants.push_back(ms - 1);
        instants.push_back(ms);
    }

    const Call call;
    std::vector<Answer> fresh;
    bool listed = row.dates.empty();
    alone(symbol, file, [&] {
        for (const Stamp ms : instants) {
            fresh.push_back(ask(ms, symbol));
            listed |= fresh.back().listed;
        }
    });

    bool ok = true;
    for (const auto walk : {Forward, Backward, Jumps}) {
        const auto openings = keeper_of(*hours);
        const Scope scope(nullptr, &file, &symbol, &openings);
        // Each way of keeping has to be met, or the comparison shows nothing.
        bool quiet = false, window = false, one_day = false, equal = true;
        const auto compare = [&](const char* what, Stamp ms, const Answer& want, const Answer& got) {
            if (want == got) return;
            equal = false;
            std::cerr << "FAIL " << row.name << ' ' << name_of(walk) << ", " << what << " at " << ms
                      << ": expected " << want << "; got " << got << '\n';
        };
        for (std::size_t i = 0; equal && i < instants.size(); ++i) {
            const auto at = walk == Forward ? i : walk == Backward ? instants.size() - 1 - i
                                                                   : i * 7919 % instants.size();
            const Stamp ms = instants[at];
            compare("a bar", ms, fresh[at], ask(ms, symbol));
            quiet |= !fresh[at].listed && Scope::quiet_around(ms, symbol.timezone, symbol.session).holds(ms);
            window |= openings.answers.window.holds(ms);
            if (i % 60 == 0) {
                const Stamp date = (ms - (ms % day_ms + day_ms) % day_ms) / day_ms;
                for (Stamp given = date - 1; given <= date + 3; ++given)
                    compare("a given date", ms, alone(symbol, file, [&] { return ask(ms, symbol, given); }),
                            ask(ms, symbol, given));
            }
            if (i % 15) continue;
            for (const Stamp width : {15 * minute, 6 * hour_ms, day_ms}) {
                if (!scope.within_one_day(ms - width, ms)) continue;
                one_day = true;
                if (!alone(symbol, file, [&] {
                        return pineforge::tf_change(ms - width, ms, "D", symbol.timezone, symbol.session);
                    })) continue;
                equal = false;
                std::cerr << "FAIL " << row.name << ' ' << name_of(walk) << ", bars at " << ms - width << " and "
                          << ms << ": expected two days, got one\n";
            }
        }
        ok &= equal;
        const bool asks_day = !hours->dated() && !row.on_file;
        if (!equal || (listed && quiet && (window || !row.window) && (one_day || !asks_day))) continue;
        ok = false;
        std::cerr << "NOT COMPARED " << row.name << ' ' << name_of(walk)
                  << ": expected a listed date and answers that were kept, got " << (listed ? "" : "no ")
                  << "listed date, " << (quiet ? "" : "no ") << "quiet time, " << (window ? "" : "no ") << "window, "
                  << (one_day ? "" : "no ") << "common day\n";
    }
    return ok;
}

// The days as a chart's own bars date them, with a bar wherever the hours and the
// lists allow one.
NativeDayPartition charted_days(const Row& row, const std::vector<Bar>& bars) {
    std::vector<Bar> chart;
    for (const auto& bar : bars)
        if (Scope::holds_chart_open(bar.timestamp, row.zone, row.hours)) chart.push_back(bar);
    const auto count = static_cast<int>(chart.size());
    const auto stamps = internal::two_leg_trading_day_stamps(row.zone, row.hours, chart.data(), count);
    NativeDayPartition days;
    if (build_native_day_partition(days, row.zone, row.hours, stamps, chart.data(), count))
        days.last_bound = stamps.back();
    else std::cerr << "NOT COMPARED " << row.name << ": expected bars that date their days, got none\n";
    return days;
}

// The opening of a day, a week or a month comes with the time for which it
// stands. There is a bar at every quarter of an hour, on the listed holidays too.
bool same_openings(const Row& row, bool charted) {
    const auto hours = native_calendar::parse_session(row.hours, row.zone, native_calendar::as_written);
    if (!hours) return false;  // same_answers says it
    const auto symbol = symbol_of(row.zone, row.hours, row.dates);
    const auto file = days_of(row);
    std::vector<Bar> bars;
    for (Stamp ms = row.first; ms < row.first + row.days * day_ms; ms += 15 * minute)
        bars.push_back({100, 100, 100, 100, 1, ms});

    const Call call;
    auto kept = keeper_of(*hours);
    Scope::find_early_openings(symbol, bars.data(), bars.size(), kept);
    auto searched = kept;
    searched.hours = nullptr;  // without them nothing is kept
    NativeDayPartition days;
    if (charted) {
        const Scope scope(nullptr, &file, &symbol, &searched);
        days = charted_days(row, bars);
        if (days.empty()) return false;
    }
    const NativeDayPartitionScope in_force(charted ? &days : nullptr);
    bool ok = true;
    for (const auto unit : {CalendarPeriod::DAY, CalendarPeriod::WEEK, CalendarPeriod::MONTH}) {
        const char* const name = unit == CalendarPeriod::DAY ? "day" : unit == CalendarPeriod::WEEK ? "week" : "month";
        internal::FeedCalendar clock;
        Stamp open = 0, until = std::numeric_limits<Stamp>::min();
        std::size_t asked = 0;
        bool equal = true;
        for (std::size_t i = 0; equal && i < 2 * bars.size(); ++i) {
            const Stamp ms = bars[i / 2].timestamp - (i % 2 == 0);
            if (ms >= until) {
                const Scope scope(nullptr, &file, &symbol, &kept);
                open = internal::period_open_until(ms, symbol.timezone, symbol.session, unit, clock, until);
                ++asked;
            }
            const Scope scope(nullptr, &file, &symbol, &searched);
            const Stamp want = session_period_open_ms(ms, symbol.timezone, symbol.session, unit);
            equal = open == want;
            if (!equal) std::cerr << "FAIL " << row.name << ", the opening of the " << name << " that holds " << ms
                                  << ": expected " << want << ", got " << open << '\n';
        }
        ok &= equal;
        // Hours of several entries ask for every bar.
        if (!equal || hours->dated() || asked * 10 < 9 * 2 * bars.size()) continue;
        ok = false;
        std::cerr << "NOT COMPARED " << row.name << ", the opening of the " << name << ": expected a tenth of the "
                  << 2 * bars.size() << " bars from a kept answer, got " << 2 * bars.size() - asked << '\n';
    }
    return ok;
}

// More kinds of hours, for what a script asks about its day.
const Row more_rows[] = {
    {"round the clock", "UTC", "24x7", {}, midnight(2030, 1, 30), 7},
    {"a day of 24 hours and a clock that goes back", "America/New_York", "1700-1700", {}, midnight(2030, 11, 1), 5},
    {"a day of 24 hours and a clock that goes forward", "America/New_York", "1700-1700:23456",
     {{20300315}}, midnight(2030, 3, 8), 8},
    {"an evening that ends before midnight", "Asia/Hong_Kong", "1700-2330,0915-1630",
     {}, midnight(2030, 1, 30), 7, false, false, true},
    {"a break at noon", "Asia/Tokyo", "0900-1130,1230-1500", {{20300201}}, midnight(2030, 1, 29), 8},
    {"a break at noon on days on file", "UTC", "0900-1130,1230-1500", {}, midnight(2030, 1, 25), 12, false, true},
};

// time() and time_close() of a day, a week and a month and the trading date for which ta.vwap adds up.
// A request of whole days asks for the opening of the day as well, and before the chart.
struct Day {
    Stamp opens[3] = {}, closes[3] = {}, date = 0, in_days = 0;

    bool operator==(const Day& other) const {
        return std::equal(std::begin(opens), std::end(opens), other.opens)
            && std::equal(std::begin(closes), std::end(closes), other.closes) && date == other.date
            && in_days == other.in_days;
    }
};

std::ostream& operator<<(std::ostream& out, const Day& day) {
    return out << "openings " << day.opens[0] << ", " << day.opens[1] << " and " << day.opens[2] << ", closes "
               << day.closes[0] << ", " << day.closes[1] << " and " << day.closes[2] << " of date " << day.date
               << ", and " << day.in_days << " in a request of days";
}

const char* const frames[] = {"D", "W", "M"};

Day day_of(Stamp ms, const SymInfo& symbol) {
    Day day;
    day.in_days = timeframe_time(ms, "D", "", "", "1D", symbol.timezone, symbol.session);
    for (int i = 0; i < 3; ++i) {
        day.opens[i] = timeframe_time(ms, frames[i], "", "", "15", symbol.timezone, symbol.session);
        day.closes[i] = timeframe_time_close(ms, frames[i], "", "", "15", symbol.timezone, symbol.session);
    }
    day.date = Scope::date_in_force(ms, symbol.timezone, symbol.session);
    return day;
}

// The bars of a day share these answers, and none of them begins a period.
bool same_days(const Row& row, bool every_bar_counts, bool charted) {
    const auto hours = native_calendar::parse_session(row.hours, row.zone, native_calendar::as_written);
    if (!hours) {
        std::cerr << "NOT COMPARED " << row.name << ": expected hours that can be read, got '" << row.hours << "'\n";
        return false;
    }
    auto symbol = symbol_of(row.zone, row.hours, row.dates);
    if (every_bar_counts) symbol.session_kind = "extended";
    const auto file = days_of(row);
    // Two days more: every bar asks on the days that follow a traded holiday.
    const int days = row.days + 2;
    std::vector<Bar> bars;
    std::vector<Stamp> instants;  // around each quarter of an hour
    for (Stamp ms = row.first; ms < row.first + days * day_ms; ms += 15 * minute) {
        bars.push_back({100, 100, 100, 100, 1, ms});
        for (const Stamp at : {ms - 1, ms, ms + minute}) instants.push_back(at);
    }
    auto openings = keeper_of(*hours);
    Scope::find_early_openings(symbol, bars.data(), bars.size(), openings);
    const Scope scope(nullptr, &file, &symbol, &openings);
    NativeDayPartition own;
    if (charted) {
        own = charted_days(row, bars);
        if (own.empty()) return false;
    }
    const NativeDayPartitionScope in_force(charted ? &own : nullptr);
    const auto keeps_date = [&](Stamp ms) {
        const auto* day = Scope::kept_day(ms, symbol.timezone, symbol.session, true);
        return day && day->dated.holds(ms);
    };

    // Day by day at the same hour: no bar follows another one of its date, so each
    // is looked up by itself.
    std::vector<Day> fresh(instants.size());
    {
        const Call call;
        const auto step = instants.size() / days;
        for (std::size_t i = 0; i < instants.size(); ++i) {
            const auto at = i % days * step + i / days;
            fresh[at] = day_of(instants[at], symbol);
            if (!Scope::kept_day(instants[at], symbol.timezone, symbol.session) && !keeps_date(instants[at])) continue;
            std::cerr << "NOT COMPARED " << row.name << ": expected " << instants[at]
                      << " looked up by itself, got a kept day or date\n";
            return false;
        }
    }

    bool ok = true;
    for (const auto walk : {Forward, Backward, Jumps}) {
        const Call call;
        std::size_t kept = 0, dates = 0;
        bool equal = true;
        for (std::size_t i = 0; equal && i < instants.size(); ++i) {
            // A jump, and then the two instants that follow there.
            const auto at = walk == Forward ? i : walk == Backward ? instants.size() - 1 - i
                                                : (i / 3 * 7919 + i % 3) % instants.size();
            const Stamp ms = instants[at];
            const auto got = day_of(ms, symbol);
            equal = got == fresh[at];
            if (!equal) std::cerr << "FAIL " << row.name << ' ' << name_of(walk) << ", the day of " << ms
                                  << ": expected " << fresh[at] << "; got " << got << '\n';
            dates += keeps_date(ms);
            const auto* day = Scope::kept_day(ms, symbol.timezone, symbol.session);
            if (!day) continue;
            ++kept;
            const Stamp first = day->time.from;
            for (int unit = 0; unit < (day->longer ? 3 : 1); ++unit) {
                if (!pineforge::tf_change(first, ms, frames[unit], symbol.timezone, symbol.session)) continue;
                equal = false;
                std::cerr << "FAIL " << row.name << ' ' << name_of(walk) << ", bars at " << first << " and " << ms
                          << ": expected two periods of " << frames[unit] << ", got one\n";
            }
        }
        ok &= equal;
        // A chart's bars come forward. Several entries ask for every bar. Several windows
        // over a night do so for the date, and for the day where bars outside them count.
        const bool night = hours->windows().size() > 1 && native_calendar::extends_past_midnight(*hours);
        if (!equal || hours->dated() || (night ? kept || every_bar_counts : kept && dates) || walk != Forward) continue;
        ok = false;
        std::cerr << "NOT COMPARED " << row.name << ": expected kept days and dates, got " << kept << " and " << dates << '\n';
    }
    return ok;
}

// Two symbols take turns in one place, each with a holiday of its own.
bool symbols_in_turn() {
    const char* const usual = "0900-1500:23456";
    const auto hours = native_calendar::parse_session(usual, "UTC");
    if (!hours) return false;  // changed_symbol says it
    const internal::TradingSessions none{};
    const auto one = symbol_of("UTC", usual, {{20300115}}), two = symbol_of("UTC", usual, {{20300116}});
    const auto openings = keeper_of(*hours), others = keeper_of(*hours);
    // Every quarter of an hour of the 14th, 15th and 16th.
    const auto ask_both = [&](std::vector<Day>& days) {
        auto here = one, there = two;
        const auto *keeper = &openings, *next = &others;
        for (Stamp ms = midnight(2030, 1, 14); ms < midnight(2030, 1, 17); ms += 15 * minute) {
            for (int turn = 0; turn < 2; ++turn) {
                const Scope scope(nullptr, &none, &here, keeper);
                days.push_back(day_of(ms, here));
                std::swap(here, there);
                std::swap(keeper, next);
            }
        }
    };
    std::vector<Day> want, got;
    ask_both(want);
    {
        const Call call;
        ask_both(got);
    }
    bool differ = false;
    for (std::size_t i = 0; i < want.size(); ++i) {
        differ |= !(want[i] == want[i ^ 1]);
        if (want[i] == got[i]) continue;
        std::cerr << "FAIL symbols in turn, answer " << i << ": expected " << want[i] << "; got " << got[i] << '\n';
        return false;
    }
    if (!differ) std::cerr << "NOT COMPARED symbols in turn: expected days that differ, got the same\n";
    return differ;
}

// The kept answer is that of the lists in force: `listed` says which it is.
bool in_force(const char* name, Stamp ms, const SymInfo& symbol, bool listed) {
    const internal::TradingSessions none{};
    const auto want = alone(symbol, none, [&] { return ask(ms, symbol); }), got = ask(ms, symbol);
    if (want == got && want.listed == listed) return true;
    std::cerr << (want.listed == listed ? "FAIL " : "NOT COMPARED ") << name << " at " << ms << ": expected "
              << (listed ? "a listed date, " : "no listed date, ") << want << "; got " << got << '\n';
    return false;
}

bool changed_symbol() {
    const char* const usual = "0900-1500:23456";
    const auto hours = native_calendar::parse_session(usual, "UTC");
    if (!hours) {
        std::cerr << "NOT COMPARED a changed symbol: expected hours that can be read, got '" << usual << "'\n";
        return false;
    }
    const auto noon = [](int day) { return midnight(2030, 1, day) + 12 * hour_ms; };
    auto symbol = symbol_of("UTC", usual, {{20300110}});
    auto other = symbol_of("UTC", usual, {{20300109}, {20300108}});
    const auto openings = keeper_of(*hours), others = keeper_of(*hours);
    const internal::TradingSessions none{};
    const Scope scope(nullptr, &none, &symbol, &openings);
    bool ok = true;
    {
        const Call call;
        ok &= in_force("the first call", noon(15), symbol, false);
        if (!Scope::quiet_around(noon(15), symbol.timezone, symbol.session).holds(noon(15))) {
            std::cerr << "NOT COMPARED a changed symbol: expected a kept answer, got none\n";
            ok = false;
        }
    }
    // The list has its old place and length, and another date.
    symbol.session_holidays[0] = 20300115;
    const Call call;
    ok &= in_force("the next call", noon(15), symbol, true) && in_force("the next call", noon(10), symbol, false);
    symbol.session_holidays.push_back(20300110);
    ok &= in_force("a longer list", noon(10), symbol, true) && in_force("a longer list", noon(9), symbol, false);
    std::swap(symbol, other);
    ok &= in_force("another list", noon(9), symbol, true) && in_force("another list", noon(10), symbol, false);
    std::swap(symbol, other);
    ok &= in_force("the first list again", noon(9), symbol, false)
        && in_force("the first list again", noon(10), symbol, true);
    {
        const Scope nested(nullptr, &none, &other, &others);
        ok &= in_force("a nested symbol", noon(9), other, true) && in_force("a nested symbol", noon(10), other, false);
    }
    ok &= in_force("after a nested symbol", noon(9), symbol, false)
        && in_force("after a nested symbol", noon(10), symbol, true);

    // 19:00 on the 9th belongs to the 10th under hours past midnight, and it is
    // the morning of the 10th in Tokyo.
    const Stamp evening = noon(9) + 7 * hour_ms;
    ok &= in_force("the usual hours", evening, symbol, false);
    symbol.session = "1800-1700:23456";
    ok &= in_force("other hours", evening, symbol, true);
    symbol.session = usual;
    symbol.timezone = "Asia/Tokyo";
    ok &= in_force("another zone", evening, symbol, true);
    symbol.timezone = "UTC";
    return in_force("the usual hours again", evening, symbol, false) && ok;
}

class Chart final : public source::PineStrategyHost {
public:
    // Of each bar: its time, its trading date, and whether a day begins there.
    using Reads = std::vector<std::tuple<Stamp, Stamp, bool>>;
    Reads chart, request;
    std::vector<std::pair<Stamp, double>> daily;  // completed daily bars: time and volume
    bool asks_other = false;                      // hourly bars of symbol B instead of daily ones

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_other) register_security_eval(0, "B", "60", input_tf_, false, false, false);
        else register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (asks_other) read(bar, request);
        else if (complete) daily.emplace_back(bar.timestamp, bar.volume);
    }
    void on_source_bar(const Bar& bar) override { read(bar, chart); }
    void read(const Bar& bar, Reads& reads) const {
        const bool begins = !reads.empty() && tf_change(std::get<0>(reads.back()), bar.timestamp, "D",
                                                        syminfo_.timezone, syminfo_.session);
        reads.emplace_back(bar.timestamp, pine_time_tradingday_calendar(bar.timestamp), begins);
    }
};

// 09:00 to 14:00 UTC, from Monday the 7th to Friday the 18th.
std::vector<Bar> hourly_bars() {
    std::vector<Bar> bars;
    for (int date = 7; date <= 18; ++date) {
        if (date == 12 || date == 13) continue;
        for (int at = 9; at <= 14; ++at)
            bars.push_back({100, 100, 100, 100, 1, midnight(2030, 1, date) + at * hour_ms});
    }
    return bars;
}

bool play(const char* name, Chart& host) {
    const auto bars = hourly_bars();
    host.chart.clear();
    host.request.clear();
    host.daily.clear();
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    const auto asked = host.asks_other ? host.request.size() == bars.size() : !host.daily.empty();
    if (host.last_run_status() == 0 && host.last_error().empty() && host.chart.size() == bars.size() && asked)
        return true;
    std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars and an answered request, got "
              << host.chart.size() << " bars, " << host.request.size() + host.daily.size() << " answers and '"
              << host.last_error() << "'\n";
    return false;
}

bool same_reads(const char* name, const Chart::Reads& want, const Chart::Reads& got) {
    if (want == got) return true;
    std::size_t at = 0;
    while (at < want.size() && at < got.size() && want[at] == got[at]) ++at;
    const auto say = [&](const Chart::Reads& reads) {
        if (at < reads.size())
            std::cerr << "date " << std::get<1>(reads[at]) << (std::get<2>(reads[at]) ? " begins" : " goes on");
        else std::cerr << "no bar";
    };
    std::cerr << "FAIL " << name << ", bar " << at << ": expected ";
    say(want);
    std::cerr << ", got ";
    say(got);
    std::cerr << '\n';
    return false;
}

// A holiday comes between two runs of one object. The hours and the zone cannot
// change there: the engine refuses them on a used object. Each run is the one of
// a new object with all the settings so far.
bool next_runs() {
    struct Change {
        const char* name;
        bool (*make)(Chart&);
    };
    const Change changes[] = {
        {"a first run", [](Chart& host) {
             host.set_syminfo_timezone("UTC");
             host.set_syminfo_session("0900-1500:23456");
             return host.add_session_correction(20300110, "0600-1500");
         }},
        {"a run with a new holiday", [](Chart& host) { return host.add_session_holiday(20300116); }},
    };
    Chart used;
    bool ok = true;
    for (std::size_t i = 0; i < std::size(changes); ++i) {
        const char* const name = changes[i].name;
        const auto before = used.chart;
        Chart fresh;
        bool ready = changes[i].make(used);
        for (std::size_t j = 0; j <= i; ++j) ready = changes[j].make(fresh) && ready;
        if (!ready) std::cerr << "NOT COMPARED " << name << ": expected valid settings, got a refusal\n";
        if (!ready || !play(name, used) || !play(name, fresh)) return false;
        if (fresh.chart == before) {
            std::cerr << "NOT COMPARED " << name << ": expected other answers than in the run before, got the same\n";
            ok = false;
        }
        ok &= same_reads(name, fresh.chart, used.chart);
        if (used.daily == fresh.daily) continue;
        std::cerr << "FAIL " << name << ": expected the " << fresh.daily.size()
                  << " daily bars of a new object, got others\n";
        ok = false;
    }
    return ok;
}

// The chart and symbol B have the same bars and hours. Each has its own lists.
bool another_symbol() {
    Chart both, chart, other;
    bool ready = true;
    for (auto* host : {&both, &chart, &other}) {
        host->set_syminfo_timezone("UTC");
        host->set_syminfo_session("0900-1500:23456");
    }
    for (auto* host : {&both, &chart})
        ready &= host->add_session_correction(20300110, "0600-1500") && host->add_session_holiday(20300116);
    ready &= other.add_session_correction(20300115, "0600-1500") && other.add_session_holiday(20300109);

    const auto bars = hourly_bars();
    std::vector<Stamp> closes;
    for (const auto& bar : bars) closes.push_back(bar.timestamp + hour_ms);
    both.asks_other = true;
    ready &= both.set_symbol_facts("B", "timezone", "UTC") && both.set_symbol_facts("B", "session_kind", "regular")
        && both.set_symbol_facts("B", "session", "0900-1500:23456")
        && both.set_symbol_facts("B", "session_corrections", "20300115=0600-1500")
        && both.set_symbol_facts("B", "session_holidays", "20300109")
        && both.set_symbol_feed("B", "60", bars.data(), closes.data(), static_cast<int>(bars.size()));
    if (!ready) std::cerr << "NOT COMPARED another symbol: expected valid settings, got a refusal\n";
    if (!ready || !play("two symbols", both) || !play("the chart alone", chart) || !play("symbol B alone", other))
        return false;
    if (chart.chart == other.chart) {
        std::cerr << "NOT COMPARED another symbol: expected lists that differ, got the same answers\n";
        return false;
    }
    const bool own = same_reads("the chart beside symbol B", chart.chart, both.chart);
    return same_reads("symbol B beside the chart", other.chart, both.request) && own;
}

// The first week at once and the second bar by bar. A run keeps the lists it
// began with: a holiday that comes while it is open belongs to the next one.
bool live_runs() {
    const auto bars = hourly_bars();
    const std::size_t known = bars.size() / 2, monday_noon = known + 3;
    const auto live = [&](const char* name, Chart& host, bool holiday_comes) {
        host.chart.clear();
        host.request.clear();
        host.daily.clear();
        bool ok = host.stream_begin(bars.data(), static_cast<int>(known), "60", "60");
        for (std::size_t i = known; ok && i < bars.size(); ++i) {
            if (holiday_comes && i == monday_noon) ok = host.add_session_holiday(20300116);
            ok = ok && host.stream_push_bar(bars[i]);
        }
        ok = ok && host.stream_end(false);
        if (ok && host.last_error().empty() && host.chart.size() == bars.size() && !host.daily.empty()) return true;
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars and an answered request, got "
                  << host.chart.size() << " bars, " << host.daily.size() << " answers and '" << host.last_error()
                  << "'\n";
        return false;
    };
    const auto same = [](const char* name, const Chart& want, const Chart& got) {
        const bool chart = same_reads(name, want.chart, got.chart);
        if (want.daily == got.daily) return chart;
        std::cerr << "FAIL " << name << ": expected the " << want.daily.size()
                  << " daily bars of a new object, got others\n";
        return false;
    };

    Chart used, plain, listed;
    bool ready = true;
    for (auto* host : {&used, &plain, &listed}) {
        host->set_syminfo_timezone("UTC");
        host->set_syminfo_session("0900-1500:23456");
        ready &= host->add_session_correction(20300110, "0600-1500");
    }
    ready &= listed.add_session_holiday(20300116);
    if (!ready) std::cerr << "NOT COMPARED live runs: expected valid settings, got a refusal\n";
    const char* const open = "a live run while a holiday comes", * const next = "the live run after it";
    if (!ready || !live("a live run without the holiday", plain, false)
        || !live("a live run with the holiday", listed, false) || !live(open, used, true)) return false;
    if (plain.chart == listed.chart) {
        std::cerr << "NOT COMPARED live runs: expected other answers with the holiday, got the same\n";
        return false;
    }
    const bool kept = same(open, plain, used);
    return live(next, used, false) && same(next, listed, used) && kept;
}

// A script that asks for these times on every bar gets most of them from an earlier bar of the same window of
// the hours. One that asks at one hour of the day only gets none in that way.
const char* const asked_for[] = {"D", "2D", "W", "2W", "M", "3M"};

class Asker final : public source::PineStrategyHost {
public:
    std::size_t first = 0, step = 1;
    std::vector<std::vector<Stamp>> answers;  // of each bar, none where it doesn't ask

private:
    void on_source_bar(const Bar& bar) override {
        answers.emplace_back();
        if ((answers.size() - 1) % step != first) return;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        for (const char* tf : asked_for) {
            answers.back().push_back(pine_time(bar.timestamp, tf, "", "", script_tf_, zone, hours));
            answers.back().push_back(pine_time_close(bar.timestamp, tf, "", "", script_tf_, zone, hours));
        }
    }
};

bool times_of_a_script(const char* zone, const char* hours, bool lists) {
    // Every hour of two weeks from Monday, 25 March on. A month and a quarter begin in them.
    std::vector<Bar> bars;
    for (int i = 0; i < 14 * 24; ++i) bars.push_back({100, 100, 100, 100, 1, midnight(2030, 3, 25) + i * hour_ms});
    const std::string name = std::string("times of ") + hours + (lists ? " with two days off" : "");
    const auto play = [&](std::size_t first, std::size_t step) {
        Asker host;
        host.first = first;
        host.step = step;
        host.set_syminfo_timezone(zone);
        host.set_syminfo_session(hours);
        // A Friday, and the Monday with which the month begins.
        const bool ready = !lists || (host.add_session_holiday(20300329) && host.add_session_holiday(20300401));
        if (ready) host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
        if (!ready || host.last_run_status() != 0 || !host.last_error().empty() || host.answers.size() != bars.size()) {
            std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars, got " << host.answers.size()
                      << " and '" << host.last_error() << "'\n";
            host.answers.clear();
        }
        return std::move(host.answers);
    };
    const auto each = play(0, 1);
    std::size_t days = 0;
    for (std::size_t i = 1; i < each.size(); ++i) days += each[i][0] != each[i - 1][0];
    if (days < 8) {
        std::cerr << "NOT COMPARED " << name << ": expected eight days or more, got " << days << '\n';
        return false;
    }
    for (std::size_t first = 0; first < 24; ++first) {
        const auto once = play(first, 24);
        if (once.empty()) return false;
        for (std::size_t bar = first; bar < once.size(); bar += 24)
            for (std::size_t i = 0; i < once[bar].size(); ++i) {
                if (once[bar][i] == each[bar][i]) continue;
                std::cerr << "FAIL " << name << ", " << (i % 2 ? "time_close" : "time") << " of " << asked_for[i / 2]
                          << " at " << bars[bar].timestamp << ": expected " << once[bar][i] << ", got " << each[bar][i]
                          << '\n';
                return false;
            }
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        ok = same_answers(row) && same_openings(row, false) && ok;
        if (row.charted) ok = same_openings(row, true) && ok;
    }
    for (const bool every_bar_counts : {false, true}) {
        const auto compare = [&](const Row& row) {
            ok = same_days(row, every_bar_counts, false) && ok;
            if (row.charted) ok = same_days(row, every_bar_counts, true) && ok;
        };
        for (const auto& row : rows) compare(row);
        for (const auto& row : more_rows) compare(row);
    }
    ok &= symbols_in_turn();
    ok &= changed_symbol();
    ok &= next_runs();
    ok &= another_symbol();
    ok &= live_runs();
    const std::pair<const char*, const char*> markets[]{
        {"America/New_York", "0930-1600"}, {"UTC", "24x7"}, {"America/New_York", "1800-1700:23456"},
        {"America/Chicago", "1900-0745,0830-1320:23456"}, {"Asia/Taipei", "1500-0500,0845-1345"},
        {"Asia/Tokyo", "0900-1130,1230-1500:23456"}};
    for (const bool lists : {false, true})
        for (const auto& [zone, hours] : markets) ok = times_of_a_script(zone, hours, lists) && ok;
    return ok ? 0 : 1;
}
