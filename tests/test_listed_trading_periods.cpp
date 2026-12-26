#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>
#include "../src/timezone.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <exception>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

// The day, the month and the two-day bar that hold an instant, when a session
// text lists its hours by trading date. A night belongs to the next listed date.
// So Monday's day begins on Friday evening, and so does a month whose first
// listed date is that Monday.
// Dates and prices are made up, and so are the hours but for Sydney's. The periods
// follow from the rule. Two things were recorded on TradingView: every evening in
// Sydney begins a day, and a holiday's hours join the next trading day.
// Each row runs in its own process with a time limit: a search that never ends is
// a failed row, not a test that never stops.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr unsigned limit_seconds = 20;
constexpr Stamp minute_ms = 60'000;

// Night 16:30-06:01 and day 08:45-15:50. Monday stands in an entry of its own.
constexpr char market[] = "1630F-0601U0845-1550:3456|1630F-0601U0845-1550:2";
// Night 18:30-03:15 and day 10:15-14:30, by weekday and in one entry.
constexpr char by_weekday[] = "1830F-0315U1015-1430:3456|1830F3-0315F2U1015-1430:2";
constexpr char one_entry[] = "1830-0315U1015-1430:23456";

// A date and time on the exchange clock.
struct Clock {
    int year, month, day, hour, minute;
};

Stamp stamp(const char* zone, const Clock& at) {
    const auto found = native_calendar::resolve_civil(zone, at.year, at.month, at.day, at.hour, at.minute);
    if (!found) throw std::runtime_error("NOT COMPARED: a date was not read");
    return found->epoch_ms;
}

template <class Row>
bool passes(const char* name, Row row) {
    std::cerr.flush();
    const pid_t child = ::fork();
    if (child < 0) {
        std::cerr << "NOT COMPARED " << name << ": no process could be started\n";
        return false;
    }
    if (child == 0) {
        std::signal(SIGALRM, SIG_DFL);
        ::alarm(limit_seconds);
        bool ok = false;
        try {
            ok = row();
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
        }
        std::cerr.flush();
        ::_exit(ok ? 0 : 1);
    }
    int status = 0;
    pid_t ended = 0;
    do {
        ended = ::waitpid(child, &status, 0);
    } while (ended < 0 && errno == EINTR);
    if (ended == child && WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
    std::cerr << "FAIL " << name;
    if (ended == child && WIFSIGNALED(status)) {
        if (WTERMSIG(status) == SIGALRM) std::cerr << ": no answer within " << limit_seconds << " seconds";
        else std::cerr << ": ended by signal " << WTERMSIG(status);
    }
    std::cerr << '\n';
    return false;
}

struct Period {
    const char* name;
    const char* hours;
    const char* timeframe;
    Clock at, opens, last_close, next_opens;
};

constexpr Period periods[] = {
    {"Thursday by day", market, "D",
     {2026, 10, 29, 11, 0}, {2026, 10, 28, 16, 30}, {2026, 10, 29, 15, 50}, {2026, 10, 29, 16, 30}},
    {"Friday by day", market, "D",
     {2026, 10, 30, 11, 0}, {2026, 10, 29, 16, 30}, {2026, 10, 30, 15, 50}, {2026, 10, 30, 16, 30}},
    {"Friday's night is Monday's", market, "D",
     {2026, 10, 30, 20, 0}, {2026, 10, 30, 16, 30}, {2026, 11, 2, 15, 50}, {2026, 11, 2, 16, 30}},
    {"Friday's night, on Saturday", market, "D",
     {2026, 10, 31, 3, 0}, {2026, 10, 30, 16, 30}, {2026, 11, 2, 15, 50}, {2026, 11, 2, 16, 30}},
    {"Monday by day", market, "D",
     {2026, 11, 2, 11, 0}, {2026, 10, 30, 16, 30}, {2026, 11, 2, 15, 50}, {2026, 11, 2, 16, 30}},
    {"Tuesday by day", market, "D",
     {2026, 11, 3, 11, 0}, {2026, 11, 2, 16, 30}, {2026, 11, 3, 15, 50}, {2026, 11, 3, 16, 30}},
    // November 1, 2026 and June 1, 2025 are Sundays.
    {"October ends on a Friday evening", market, "M",
     {2026, 10, 15, 11, 0}, {2026, 9, 30, 16, 30}, {2026, 10, 30, 15, 50}, {2026, 10, 30, 16, 30}},
    {"November begins on a Friday evening", market, "M",
     {2026, 11, 2, 11, 0}, {2026, 10, 30, 16, 30}, {2026, 11, 30, 15, 50}, {2026, 11, 30, 16, 30}},
    {"November's first night, still in October", market, "M",
     {2026, 10, 30, 20, 0}, {2026, 10, 30, 16, 30}, {2026, 11, 30, 15, 50}, {2026, 11, 30, 16, 30}},
    {"the middle of November", market, "M",
     {2026, 11, 16, 11, 0}, {2026, 10, 30, 16, 30}, {2026, 11, 30, 15, 50}, {2026, 11, 30, 16, 30}},
    {"May ends on a Friday evening", market, "M",
     {2025, 5, 15, 11, 0}, {2025, 4, 30, 16, 30}, {2025, 5, 30, 15, 50}, {2025, 5, 30, 16, 30}},
    {"a Tuesday whose night stands in Monday's evening",
     "1800F-0300U1000-1400:3456|1800F3-0300F2U1000-1400:2", "D",
     {2024, 1, 16, 11, 0}, {2024, 1, 15, 18, 0}, {2024, 1, 16, 14, 0}, {2024, 1, 16, 18, 0}},
    // The next two have no date without hours beside them.
    {"Wednesday by day", by_weekday, "D",
     {2030, 1, 2, 11, 0}, {2030, 1, 1, 18, 30}, {2030, 1, 2, 14, 30}, {2030, 1, 2, 18, 30}},
    {"Friday by day, one entry", one_entry, "D",
     {2030, 1, 4, 11, 0}, {2030, 1, 3, 18, 30}, {2030, 1, 4, 14, 30}, {2030, 1, 4, 18, 30}},
};

// The same on a clock that is UTC and on one west of it.
bool period_is(const Period& want) {
    bool ok = true;
    for (const char* zone : {"UTC", "America/New_York"}) {
        const auto calendar = native_calendar::parse_session(want.hours, zone);
        const auto timeframe = native_calendar::parse_timeframe(want.timeframe);
        if (!calendar || !timeframe) {
            std::cerr << "NOT COMPARED: the hours or the timeframe were refused\n";
            return false;
        }
        const auto got = native_calendar::interval_containing(*calendar, *timeframe, stamp(zone, want.at));
        const Stamp opens = stamp(zone, want.opens), last_close = stamp(zone, want.last_close);
        const Stamp next_opens = stamp(zone, want.next_opens);
        if (got && got->open_ms == opens && got->last_traded_close_ms == last_close
            && got->next_period_open_ms == next_opens) continue;
        std::cerr << zone << ": expected opening " << opens << ", last close " << last_close
                  << ", next opening " << next_opens << "; got ";
        if (got) std::cerr << got->open_ms << ", " << got->last_traded_close_ms << ", " << got->next_period_open_ms;
        else std::cerr << "no period";
        std::cerr << '\n';
        ok = false;
    }
    return ok;
}

class Chart final : public source::PineStrategyHost {
public:
    struct Row {
        Stamp time;
        double volume;
        Stamp day_opens;  // time("D")
        bool new_day;     // timeframe.change("D")
    };

    Chart(const char* zone, const char* session) {
        set_syminfo_timezone(zone);
        set_syminfo_session(session);
    }

    bool play(const std::vector<Bar>& bars, const char* input, const char* chart) {
        timeframe_ = chart;
        run(bars.data(), static_cast<int>(bars.size()), input, chart);
        if (!last_run_status() && last_error().empty() && !rows.empty()) return true;
        std::cerr << "NOT COMPARED: expected status 0, no error and some bars; got " << last_run_status()
                  << ", '" << last_error() << "', " << rows.size() << " bars\n";
        return false;
    }

    std::vector<Row> rows;

private:
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const auto day_opens = pineforge::pine_time(time, "D", "", "", timeframe_, syminfo_.timezone,
                                                    syminfo_.session);
        const bool new_day = !rows.empty()
            && tf_change(rows.back().time, time, "D", syminfo_.timezone, syminfo_.session);
        rows.push_back({time, bar.volume, day_opens, new_day});
    }

    std::string timeframe_;
};

// A chart of two days from hourly bars steps over the weekend, whether the hours
// stand in one entry or in two. The trading dates of a year are paired from its
// first: January 11 and 12, 15 and 16, 17 and 18.
bool two_day_chart() {
    constexpr char zone[] = "America/New_York";
    std::vector<Bar> bars;
    for (const int date : {11, 12, 15, 16, 17})
        for (int hour = 9; hour < 16; ++hour)
            bars.push_back({50, 51, 49, 50, 1, stamp(zone, {2024, 1, date, hour, 30})});
    using Bars = std::vector<std::pair<Stamp, double>>;
    const auto read = [&](const char* session) {
        Chart chart(zone, session);
        Bars result;
        if (chart.play(bars, "60", "2D"))
            for (const auto& row : chart.rows) result.emplace_back(row.time, row.volume);
        return result;
    };
    const auto one = read("0930-1600:23456"), two = read("0930-1600:3456|0930-1600:2");
    const Bars pairs{{stamp(zone, {2024, 1, 11, 9, 30}), 14}, {stamp(zone, {2024, 1, 15, 9, 30}), 14}};
    if (one == two && one.size() >= pairs.size() && one[0] == pairs[0] && one[1] == pairs[1]) return true;
    std::cerr << "expected the same bars twice, beginning";
    for (const auto& [time, volume] : pairs) std::cerr << ' ' << time << '/' << volume;
    for (const auto* got : {&one, &two}) {
        std::cerr << "; got";
        for (const auto& [time, volume] : *got) std::cerr << ' ' << time << '/' << volume;
    }
    std::cerr << '\n';
    return false;
}

// Every evening begins a trading day, Friday's as well as Monday's. The comma
// between Monday's night and its day window begins none.
bool evenings_in_sydney() {
    constexpr char zone[] = "Australia/Sydney";
    Chart chart(zone, "1700-1630:3456|1700F3-0800F2,0900-1630:2");
    std::vector<Bar> bars;
    const auto window = [&](const Clock& first, const Clock& last) {
        for (Stamp at = stamp(zone, first); at <= stamp(zone, last); at += 30 * minute_ms)
            bars.push_back({50, 51, 49, 50, 1, at});
    };
    window({2001, 1, 12, 9, 0}, {2001, 1, 12, 16, 0});   // Friday by day
    window({2001, 1, 12, 17, 0}, {2001, 1, 13, 7, 30});  // Friday's evening, into Saturday
    window({2001, 1, 15, 9, 0}, {2001, 1, 15, 16, 0});   // Monday by day
    window({2001, 1, 15, 17, 0}, {2001, 1, 16, 16, 0});  // Monday's evening, into Tuesday
    if (!chart.play(bars, "30", "30")) return false;
    const Stamp thursday = stamp(zone, {2001, 1, 11, 17, 0});
    const Stamp friday = stamp(zone, {2001, 1, 12, 17, 0});
    const Stamp monday = stamp(zone, {2001, 1, 15, 17, 0});
    bool ok = chart.rows.size() == bars.size();
    if (!ok) std::cerr << "expected " << bars.size() << " bars, got " << chart.rows.size() << '\n';
    for (const auto& row : chart.rows) {
        const Stamp opens = row.time < friday ? thursday : row.time < monday ? friday : monday;
        const bool begins = row.time == friday || row.time == monday;
        if (row.day_opens == opens && row.new_day == begins) continue;
        std::cerr << "bar " << row.time << ": expected time(\"D\") " << opens << ", new day " << begins
                  << "; got " << row.day_opens << ", " << row.new_day << '\n';
        ok = false;
    }
    return ok;
}

// ta.vwap starts again with every trading day. A night of 35 bars and a day window
// of 17 make 52. Priced 100 to 151 their mean is 125.5, priced 200 to 251 it is 225.5.
bool vwap_by_trading_day() {
    ta::VWAP average;
    const auto mean_of = [&](double price, const Clock& night, const Clock& by_day) {
        double mean = 0;
        for (const auto& [first, count] : {std::pair{stamp("UTC", night), 35}, std::pair{stamp("UTC", by_day), 17}})
            for (int i = 0; i < count; ++i)
                mean = average.compute(price++, 1, first + i * 15 * minute_ms, "UTC", by_weekday);
        return mean;
    };
    const double friday = mean_of(100, {2030, 1, 3, 18, 30}, {2030, 1, 4, 10, 15});
    const double monday = mean_of(200, {2030, 1, 4, 18, 30}, {2030, 1, 7, 10, 15});
    if (friday == 125.5 && monday == 225.5) return true;
    std::cerr << "expected 125.5 for Friday and 225.5 for Monday; got " << friday << " and " << monday << '\n';
    return false;
}

SymInfo symbol_with(const char* hours) {
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = hours;
    return symbol;
}

bool day_turns(const SymInfo& symbol, Stamp before, Stamp after) {
    const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol);
    return tf_change(before, after, "1D", symbol.timezone, symbol.session);
}

struct Step {
    Clock before, after;
    bool new_day;
};

bool days_turn(const SymInfo& symbol, const std::vector<Step>& steps) {
    bool ok = true;
    for (const auto& step : steps) {
        const Stamp before = stamp("UTC", step.before), after = stamp("UTC", step.after);
        const bool got = day_turns(symbol, before, after);
        if (got == step.new_day) continue;
        std::cerr << "from bar " << before << " to " << after << ": expected new day " << step.new_day
                  << ", got " << got << '\n';
        ok = false;
    }
    return ok;
}

// A holiday's day window goes to the next trading day. Monday's evening opens that
// same day, which ends on Tuesday evening.
bool holiday_on_a_monday() {
    auto symbol = symbol_with(by_weekday);
    symbol.session_holidays.push_back(20300107);
    return days_turn(symbol, {{{2030, 1, 4, 14, 15}, {2030, 1, 7, 10, 15}, true},
                              {{2030, 1, 7, 14, 15}, {2030, 1, 7, 18, 30}, false},
                              {{2030, 1, 8, 14, 15}, {2030, 1, 8, 18, 30}, true}});
}

// A special day trades its own hours and no others, also on a Tuesday, whose
// night stands in Monday's evening.
bool special_tuesday() {
    auto symbol = symbol_with(by_weekday);
    symbol.session_corrections.emplace_back(20300108, "1015-1200");
    bool ok = days_turn(symbol, {{{2030, 1, 7, 14, 15}, {2030, 1, 8, 10, 15}, true},
                                 {{2030, 1, 8, 10, 15}, {2030, 1, 8, 11, 45}, false},
                                 {{2030, 1, 8, 11, 45}, {2030, 1, 8, 18, 30}, true}});
    const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol);
    const std::pair<Clock, bool> bars[] = {{{2030, 1, 8, 10, 15}, true}, {{2030, 1, 8, 12, 0}, false}};
    for (const auto& [at, inside] : bars) {
        const bool got = internal::TradingCalendarScope::holds_chart_open(
            stamp("UTC", at), symbol.timezone, symbol.session);
        if (got == inside) continue;
        std::cerr << "at " << at.hour << ':' << at.minute << ": expected inside " << inside << ", got " << got << '\n';
        ok = false;
    }
    return ok;
}

// The hours end after a Friday. The Monday after it has an entry of its own that
// trades on Tuesdays only, so no later date has a window: every bar reads the
// same clock as without that entry.
bool special_day_after_the_last_hours() {
    const auto plain = symbol_with("0930-1600:23456#20300105/x");
    auto special = plain;
    special.session_corrections.emplace_back(20300107, "1015-1200:3");
    const Stamp monday = stamp("UTC", {2030, 1, 7, 0, 0});
    for (int minute = 0; minute < 24 * 60; minute += 5) {
        const Stamp at = monday + minute * minute_ms, next = at + 5 * minute_ms;
        const bool want = day_turns(plain, at, next), got = day_turns(special, at, next);
        if (got == want) continue;
        std::cerr << "bar " << at << ": expected new day " << want << ", got " << got << '\n';
        return false;
    }
    return true;
}

// Trading on a day off belongs to the next trading date, also when that one is
// two years away: behind a list of days off, on the first date of a later entry,
// or on a date with hours of its own.
bool trading_resumes_after_two_years() {
    constexpr auto closes = native_calendar::native_civil_days(2030, 1, 7);
    constexpr auto resumes = native_calendar::native_civil_days(2032, 1, 5);  // Mondays both
    auto listed = symbol_with("0930-1600:23456");
    for (auto date = closes; date < resumes; ++date) {
        const auto off = native_calendar::native_civil_date(date);
        listed.session_holidays.push_back(static_cast<std::int32_t>(off.year * 10000 + off.month * 100 + off.day));
    }
    auto entry = symbol_with("0930-1600:23456#20300105/x#20320105/0930-1600:23456");
    entry.session_holidays.push_back(20300107);
    auto special = symbol_with("0930-1600:23456#20300105/x");
    special.session_holidays.push_back(20300107);
    special.session_corrections.emplace_back(20320105, "1015-1200");

    using Scope = internal::TradingCalendarScope;
    const Stamp at = stamp("UTC", {2030, 1, 7, 11, 0});
    bool ok = true;
    for (const auto& [name, symbol] : {std::pair{"days off", &listed}, std::pair{"a later entry", &entry},
                                       std::pair{"hours of its own", &special}}) {
        const Scope scope(nullptr, nullptr, symbol);
        const auto day = Scope::corrected_day(at, symbol->timezone, symbol->session);
        if (day && day->date == resumes) continue;
        std::cerr << name << ": expected the trading date " << resumes << ", got "
                  << (day ? std::to_string(day->date) : "none") << '\n';
        ok = false;
    }
    return ok;
}

// Before the first date with hours every civil date is a day of its own, also in
// a run, which keeps the answers it has found.
bool days_before_the_first_hours() {
    const tz_util::ZoneRestoreScope as_in_a_run;
    const auto symbol = symbol_with("#20300107/0930-1600:23456");
    const bool ok = days_turn(symbol, {{{2030, 1, 2, 11, 0}, {2030, 1, 3, 11, 0}, true},
                                       {{2030, 1, 3, 11, 0}, {2030, 1, 3, 12, 0}, false},
                                       {{2030, 1, 4, 11, 0}, {2030, 1, 7, 11, 0}, true}});
    const Stamp midnight = stamp("UTC", {2030, 1, 3, 0, 0});
    const Stamp opens = session_period_open_ms(midnight + 11 * 60 * minute_ms, symbol.timezone, symbol.session,
                                               CalendarPeriod::DAY);
    if (opens == midnight) return ok;
    std::cerr << "expected the day to open at " << midnight << ", got " << opens << '\n';
    return false;
}

bool special_monday_in_one_entry() {
    auto symbol = symbol_with(one_entry);
    symbol.session_corrections.emplace_back(20300107, "1015-1200");
    return days_turn(symbol, {{{2030, 1, 4, 14, 15}, {2030, 1, 7, 10, 15}, true}});
}

// A live chart whose script asks when `days` end, whether new ones begin, and when they
// began. Friday, the 18th, is off, and what trades there counts for the Monday behind it.
// That one trades up to 19:00 by hours of its own, but Tuesday opens at 17:00 by the usual
// ones, and with it two new days. With another day off at the year's begin Monday `opens`
// them: at 17:00 on the Thursday, for the Friday has traded, and all that comes behind it
// is theirs. `long_days` have rows from 7:00 to 19:00 as well. The live run has the bars of
// the same run over history and reads on each what that one reads.
bool live_run_over_a_friday_off(const char* chart, const std::array<const char*, 2>& days, const char* monday,
                                const std::vector<int>& long_days, bool opens) {
    class Script final : public source::PineStrategyHost {
    public:
        Script(const std::array<const char*, 2>& asked, const char* own, bool opens) : asked_(asked) {
            set_syminfo_type("futures");
            set_syminfo_timezone("UTC");
            set_syminfo_session("1700-1600");
            told = add_session_holiday(20300118) && add_session_correction(20300121, own)
                && (!opens || add_session_holiday(20300102));
        }
        bool told = false;
        std::vector<std::array<Stamp, 7>> read;  // the bar, then three words of each timeframe

    private:
        void on_source_bar(const Bar& bar) override {
            const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &own = session_timeframe();
            const auto now = bar.timestamp, before = read.empty() ? now : read.back()[0];
            std::array<Stamp, 7> said{now};
            for (std::size_t one = 0; one < asked_.size(); ++one) {
                said[3 * one + 1] = pine_time_close(now, asked_[one], "", "", own, zone, hours);
                said[3 * one + 2] = before != now && tf_change(before, now, asked_[one], zone, hours);
                said[3 * one + 3] = pine_time(now, asked_[one], "", "", own, zone, hours);
            }
            read.push_back(said);
        }
        const std::array<const char*, 2> asked_;
    };
    constexpr Stamp hour = 60 * minute_ms, day = 24 * hour;
    const auto on = [](int date, int clock) { return stamp("UTC", {2030, 1, date, clock, 0}); };
    std::vector<Bar> rows;
    std::size_t history = 0;
    for (Stamp at = on(6, 17); at < on(25, 16); at += 30 * minute_ms) {
        const auto weekday = ((at + 7 * hour) / day + 3) % 7;  // of its trading date, 0 is a Monday
        bool trades = weekday < 5 && (at % day < 16 * hour || 17 * hour <= at % day);
        for (const int date : long_days) trades = trades || (on(date, 7) <= at && at < on(date, 19));
        if (trades) rows.push_back({50, 51, 49, 50, 1, at});
        if (at < on(13, 17)) history = rows.size();
    }
    Script script(days, monday, opens), finished(days, monday, opens);
    const bool begun = script.told && script.stream_begin(rows.data(), static_cast<int>(history), "30", chart);
    auto taken = history;
    while (begun && taken < rows.size() && script.stream_push_bar(rows[taken])) ++taken;
    if (!begun || taken != rows.size() || !script.stream_end()) {
        std::cerr << "expected all of the " << rows.size() << " rows to be taken, got " << taken << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    finished.run(rows.data(), static_cast<int>(rows.size()), "30", chart);
    const auto &want = finished.read, &got = script.read;
    bool ok = !want.empty() && want.size() == got.size();
    if (!ok) std::cerr << "expected " << want.size() << " bars as over history, got " << got.size() << '\n';
    const char* const words[]{"time_close", "timeframe.change", "time"};
    for (std::size_t bar = 0; bar < std::min(want.size(), got.size()); ++bar)
        for (std::size_t word = 0; word < want[bar].size(); ++word) {
            if (want[bar][word] == got[bar][word]) continue;
            ok = false;
            std::cerr << "at " << want[bar][0] << ", ";
            if (word) std::cerr << words[(word - 1) % 3] << "(\"" << days[(word - 1) / 3] << "\")";
            else std::cerr << "the bar";
            std::cerr << ": expected " << want[bar][word] << " as over history, got " << got[bar][word] << '\n';
        }
    const auto begin = on(opens ? 17 : 21, 17);
    const auto first = std::find_if(want.begin(), want.end(), [&](const auto& bar) { return bar[0] == begin; });
    if (first != want.end() && (*first)[2] && (*first)[3] == begin) return ok;
    std::cerr << "expected a bar at " << begin << " that begins two days, got "
              << (first == want.end() ? "none" : "others that began at " + std::to_string((*first)[3])) << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& want : periods) ok &= passes(want.name, [&] { return period_is(want); });
    ok &= passes("a chart of two days over a weekend", two_day_chart);
    ok &= passes("each evening in Sydney begins a day", evenings_in_sydney);
    ok &= passes("ta.vwap by trading day", vwap_by_trading_day);
    ok &= passes("a holiday on a Monday", holiday_on_a_monday);
    ok &= passes("a special Tuesday", special_tuesday);
    ok &= passes("a special day after the last hours", special_day_after_the_last_hours);
    ok &= passes("two years without trading", trading_resumes_after_two_years);
    ok &= passes("days before the first hours", days_before_the_first_hours);
    ok &= passes("a special Monday, one entry", special_monday_in_one_entry);
    const std::pair<const char*, std::vector<int>> mondays[]{
        {"0700-1900", {21}}, {"0700F3-1900F3,0700-1900", {18, 21}}};
    for (const auto& monday : mondays)
        for (const bool opens : {false, true}) {
            const auto name = std::string("live over a Friday off, with Monday's hours ") + monday.first
                + (opens ? " as the first of two days" : "");
            ok &= passes((name + ", on a chart of days").c_str(), [&] {
                return live_run_over_a_friday_off("D", {"2D", "3D"}, monday.first, monday.second, opens);
            });
            ok &= passes((name + ", on a chart of two days").c_str(), [&] {
                return live_run_over_a_friday_off("2D", {"2D", "D"}, monday.first, monday.second, opens);
            });
        }
    return ok ? 0 : 1;
}
