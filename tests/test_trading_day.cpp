#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/timezone.hpp"
#include "../src/trading_day.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A trading day has one place to ask for it (src/trading_day.hpp): which day holds a moment, what is the day of a
// date, which one comes next and which one came last. The first part has the days of some made hours written down with
// their parts: a night in front of each day, the same nights by weekday, a Monday that opens on its Saturday, the marks
// for auctions and breaks. A day off has no day, a date with hours of its own has exactly these, and the list of all
// trading days gives every date its hours. What trades on the evening of a Saturday counts for Monday.
//
// The second part asks all four questions for a year of such days: they give the same days, and none of them opens
// before the one in front of it is over. In the third part a test lends its own days to a whole run.

namespace {
using namespace pineforge;
using internal::TradingDay;
using By = TradingDay::By;
using Begins = TradingDay::Part::Begins;
using Stamp = std::int64_t;

// Its clocks go ahead by an hour on Sunday, 11 March 2029, at two: the 70th day of the year.
constexpr char zone[] = "America/New_York";
constexpr Stamp minute = 60'000;
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);  // the 1st is a Monday
constexpr Stamp summer = (before_january + 70) * 1440 + 120;

// A clock on a day of January 2029, or behind it: 32 is the 1st of February. It reads such as 1830, and past 2400 it
// is one of the next day.
constexpr Stamp at(int day, int clock) {
    const Stamp minutes = (before_january + day) * 1440 + clock / 100 * 60 + clock % 100;
    return (minutes + (minutes < summer ? 300 : 240)) * minute;
}
std::string when(Stamp ms) {
    const Stamp clock = ms / minute - (ms / minute < summer + 300 ? 300 : 240) - before_january * 1440;
    const auto two = [](Stamp number) { return std::to_string(100 + number).substr(1); };
    return std::to_string(clock / 1440) + ' ' + two(clock / 60 % 24) + ':' + two(clock % 60);
}

struct Part {
    int day, from, to;
    int late = 0, counted = 0;  // clocks of the same day, where they aren't `to` and `from`
    Begins begins = Begins::anew;
};
struct Day {
    int date, number;
    By by;
    std::vector<Part> parts;
};
struct Scene {
    const char* name;
    std::string hours;
    std::vector<std::int32_t> off;
    std::vector<std::pair<std::int32_t, std::string>> own;
    SessionDates list;
    std::vector<Day> days;  // from the first one to the last one all of them
};

const std::vector<Day> nights{{22, 16, By::hours, {{19, 1500, 2900}, {22, 845, 1345}}},
                              {23, 17, By::hours, {{22, 1500, 2900}, {23, 845, 1345}}},
                              {25, 18, By::hours, {{24, 1500, 2900}, {25, 845, 1345}}},
                              {26, 19, By::own_hours, {{25, 1500, 2900}, {26, 845, 1145}}},
                              {27, 20, By::own_hours, {{26, 1500, 2900}, {27, 845, 1345}}},
                              {29, 21, By::hours, {{27, 1500, 2900}, {29, 845, 1345}}}};
const std::vector<std::int32_t> wednesday{20290124};
const std::vector<std::pair<std::int32_t, std::string>> friday_and_saturday{{20290126, "1500-0500,0845-1145"},
                                                                            {20290127, "1500-0500,0845-1345"}};

const std::vector<Scene> scenes{
    {"a night in front of each day", "1500-0500,0845-1345:23456", wednesday, friday_and_saturday, {}, nights},
    {"the same nights by weekday", "1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2", wednesday,
     friday_and_saturday, {}, nights},
    {"a Monday that opens on its Saturday", "0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2", {},
     {{20290127, "1000-1800"}}, {},
     {{22, 16, By::hours, {{20, 1000, 1800}, {21, 1000, 1800}, {22, 700, 2200}}},
      {23, 17, By::hours, {{23, 700, 2200}}},
      {24, 18, By::hours, {{24, 700, 2200}}},
      {25, 19, By::hours, {{25, 700, 2200}}},
      {26, 20, By::hours, {{26, 700, 2200}}},
      {27, 21, By::own_hours, {{27, 1000, 1800}}},
      {29, 22, By::hours, {{28, 1000, 1800}, {29, 700, 2200}}}}},
    {"round the clock", "1700-1700:23456", wednesday, {}, {},
     {{23, 17, By::hours, {{22, 1700, 4100}}}, {25, 18, By::hours, {{24, 1700, 4100}}},
      {26, 19, By::hours, {{25, 1700, 4100}}}, {29, 20, By::hours, {{28, 1700, 4100}}}}},
    {"no hours at all", "", {}, {}, {},
     {{27, 27, By::hours, {{27, 0, 2400}}}, {28, 28, By::hours, {{28, 0, 2400}}}}},
    {"auctions and breaks", "0930-1200A0900E0920-1206U1300-1500S1530-1600,1700-1800:23456", {}, {}, {},
     {{22, 16, By::hours,
       {{22, 930, 1200, 1206, 900}, {22, 1300, 1500, 0, 900, Begins::counting},
        {22, 1530, 1600, 0, 900, Begins::paused}, {22, 1700, 1800}}},
      {23, 17, By::hours,
       {{23, 930, 1200, 1206, 900}, {23, 1300, 1500, 0, 900, Begins::counting},
        {23, 1530, 1600, 0, 900, Begins::paused}, {23, 1700, 1800}}}}},
    {"the list of all trading days", "0930-1600:23456", {}, {},
     {{at(1, 930), at(1, 1600)}, {at(23, 930), at(23, 1600)}, {at(24, 1100), at(24, 1600)},
      {at(26, 930), at(26, 1300)}, {at(27, 930), at(27, 1600)}},
     {{23, 2, By::list, {{23, 930, 1600}}}, {24, 3, By::list, {{24, 1100, 1600}}},
      {26, 4, By::list, {{26, 930, 1300}}}, {27, 5, By::list, {{27, 930, 1600}}},
      {29, 6, By::hours, {{29, 930, 1600}}}}},
    // Thursday, the 25th, opens on Tuesday's evening there, and nobody trades by day on the Wednesday.
    {"a night in front of a day off by the list", "1500-0500,0845-1345:23456", {}, {},
     {{at(19, 1500), at(22, 1345)}, {at(22, 1500), at(23, 1345)}, {at(23, 1500), at(25, 1345)},
      {at(25, 1500), at(26, 1345)}},
     {{22, 16, By::list, {{19, 1500, 2900}, {22, 845, 1345}}},
      {23, 17, By::list, {{22, 1500, 2900}, {23, 845, 1345}}},
      {25, 18, By::list, {{23, 1500, 2900}, {25, 845, 1345}}},
      {26, 19, By::list, {{25, 1500, 2900}, {26, 845, 1345}}},
      {29, 20, By::hours, {{26, 1500, 2900}, {29, 845, 1345}}}}},
    {"a day that opens over a day off by its own hours", "1700-1600:23456", wednesday,
     {{20290125, "1700F2-1200F1,1700-1600"}}, {},
     {{23, 17, By::hours, {{22, 1700, 4000}}},
      {25, 18, By::own_hours, {{23, 1700, 3600}, {24, 1700, 4000}}},
      {26, 19, By::hours, {{25, 1700, 4000}}}}},
    // Monday's own hours take the evening that is all of Tuesday.
    {"a date without anything left", "2100F-2300F:23456", {}, {{20290122, "2000-2400"}}, {},
     {{22, 16, By::own_hours, {{22, 2000, 2400}}},
      {24, 17, By::hours, {{23, 2100, 2300}}},
      {25, 18, By::hours, {{24, 2100, 2300}}}}},
    {"a night in which the clocks go ahead", "2000-0400:1234567", {}, {}, {},
     {{69, 69, By::hours, {{68, 2000, 2800}}}, {70, 70, By::hours, {{69, 2000, 2800}}},
      {71, 71, By::hours, {{70, 2000, 2800}}}}},
};

std::string text(const std::optional<TradingDay>& day) {
    if (!day) return "no day";
    std::string all = "January " + std::to_string(day->date - before_january) + ", number "
        + std::to_string(day->number) + " by " + std::to_string(static_cast<int>(day->by));
    for (const auto& part : day->parts)
        all += "; " + when(part.from) + " to " + when(part.to) + ", late until " + when(part.late_until) + ", from "
            + when(part.counted_from) + ", " + std::to_string(static_cast<int>(part.begins));
    return all;
}
TradingDay made(const Day& day) {
    TradingDay all;
    all.date = before_january + day.date;
    all.number = day.number;
    all.by = day.by;
    for (const auto& part : day.parts)
        all.parts.push_back({at(part.day, part.from), at(part.day, part.to),
                             at(part.day, part.late ? part.late : part.to),
                             at(part.day, part.counted ? part.counted : part.from), part.begins});
    all.opens = all.parts.front().from;
    all.closes = all.parts.back().to;
    return all;
}
bool same(const std::optional<TradingDay>& a, const std::optional<TradingDay>& b) {
    return text(a) == text(b) && (!a || (a->opens == b->opens && a->closes == b->closes));
}

bool ok = true;
void hold(const std::string& what, const std::optional<TradingDay>& got, const std::optional<TradingDay>& right) {
    if (same(got, right)) return;
    ok = false;
    std::cerr << "FAIL " << what << ": expected " << text(right) << ", got " << text(got) << '\n';
}

SymInfo symbol_of(const Scene& scene) {
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = scene.hours;
    symbol.session_holidays = scene.off;
    symbol.session_corrections = scene.own;
    return symbol;
}

void has_the_days_written_down(const Scene& scene) {
    const auto symbol = symbol_of(scene);
    const internal::TradingCalendarScope scope(nullptr, &scene.list, &symbol);
    const std::string clock = zone;
    // The number of a day doesn't hang on what was asked before it.
    (void)internal::trading_day_of(before_january + 340, clock, scene.hours);
    const auto& days = scene.days;
    for (std::size_t place = 0; place < days.size(); ++place) {
        const auto right = made(days[place]);
        const auto name = std::string(scene.name) + ", January " + std::to_string(days[place].date);
        hold(name, internal::trading_day_of(right.date, clock, scene.hours), right);
        for (const auto& part : right.parts)
            for (const Stamp ms : {part.from, part.to - 1})
                hold(name + ", at " + when(ms), internal::trading_day_at(ms, clock, scene.hours), right);
        if (place + 1 == days.size()) continue;
        const auto next = made(days[place + 1]);
        hold(name + ", up to the next one", internal::trading_day_at(next.opens - 1, clock, scene.hours), right);
        hold(name + ", the next one", internal::trading_day_behind(right.date, clock, scene.hours), next);
        hold(name + ", back from the next one", internal::trading_day_before(next.date, clock, scene.hours), right);
        for (auto date = right.date + 1; date < next.date; ++date) {
            hold(name + ", a day off behind it", internal::trading_day_of(date, clock, scene.hours), std::nullopt);
            hold(name + ", behind a day off", internal::trading_day_behind(date, clock, scene.hours), next);
        }
    }
}

void gives_the_same_days_to_each_question(const Scene& scene) {
    const auto symbol = symbol_of(scene);
    const internal::TradingCalendarScope scope(nullptr, &scene.list, &symbol);
    const tz_util::ZoneRestoreScope call;  // as in a run
    const std::string clock = zone;
    auto day = internal::trading_day_behind(before_january - 20, clock, scene.hours);
    for (int days = 0; day && days < 300; ++days) {
        const auto name = std::string(scene.name) + ", day " + std::to_string(day->date - before_january);
        hold(name + ", by its date", internal::trading_day_of(day->date, clock, scene.hours), day);
        hold(name + ", by its opening", internal::trading_day_at(day->opens, clock, scene.hours), day);
        hold(name + ", by its last moment", internal::trading_day_at(day->closes - 1, clock, scene.hours), day);
        const auto next = internal::trading_day_behind(day->date, clock, scene.hours);
        if (!next) break;
        hold(name + ", back from the next one", internal::trading_day_before(next->date, clock, scene.hours), day);
        const auto year = [](const TradingDay& of) { return native_calendar::native_civil_date(of.date).year; };
        const int number = year(*next) == year(*day) ? day->number + 1 : 1;
        if (day->closes > next->opens || next->number != number) {
            ok = false;
            std::cerr << "FAIL " << name << ": the next one opens at " << when(next->opens) << " and has number "
                      << next->number << ", expected not before " << when(day->closes) << " and " << number << '\n';
        }
        day = next;
    }
}

// A day off that comes between two questions counts for the second one, also outside of a run.
void sees_a_day_off_that_comes_later() {
    const std::string clock = zone, hours = "0930-1600:23456";
    SymInfo symbol;
    symbol.timezone = clock;
    symbol.session = hours;
    const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol);
    const auto date = before_january + 24;
    hold("a day like the others", internal::trading_day_of(date, clock, hours),
         made({24, 18, By::hours, {{24, 930, 1600}}}));
    const auto before = internal::trading_days_mark(clock, hours);
    symbol.session_holidays = wednesday;
    hold("a day off", internal::trading_day_of(date, clock, hours), std::nullopt);
    if (before != internal::trading_days_mark(clock, hours)) return;
    ok = false;
    std::cerr << "FAIL the same mark with a day off more\n";
}

// A date whose times 64 bits can't name has no day.
void ends_with_time_itself() {
    const std::string clock = zone;
    for (const Stamp ms : {std::numeric_limits<Stamp>::min(), std::numeric_limits<Stamp>::max()}) {
        const Stamp date = ms / 86'400'000;
        hold("the end of time", internal::trading_day_of(date, clock, ""), std::nullopt);
        hold("beyond the end of time",
             ms < 0 ? internal::trading_day_before(date, clock, "") : internal::trading_day_behind(date, clock, ""),
             std::nullopt);
    }
}

// One day that no text of hours could give.
class OneDay final : public internal::TradingDaySource {
public:
    std::optional<TradingDay> at(Stamp) const override { return day(); }
    std::optional<TradingDay> of(Stamp) const override { return day(); }
    std::optional<TradingDay> behind(Stamp) const override { return day(); }
    std::optional<TradingDay> before(Stamp) const override { return day(); }
    static TradingDay day() { return made({7, 77, By::list, {{3, 1234, 1235}}}); }
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::optional<TradingDay>> by_run, by_hours;
    std::vector<std::uint64_t> marks;

    Script() {
        set_syminfo_timezone(zone);
        set_syminfo_session("0930-1600:23456");
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto &clock = syminfo_.timezone, &hours = syminfo_.session;
        by_run.push_back(internal::trading_day_at(bar.timestamp, clock, hours));
        marks.push_back(internal::trading_days_mark(clock, hours));
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        by_hours.push_back(internal::trading_day_at(bar.timestamp, clock, hours));
    }
};

void takes_the_days_that_a_test_lends() {
    std::vector<Bar> bars;
    for (const int day : {22, 23}) bars.push_back({1, 1, 1, 1, 1, at(day, 930)});
    const auto usual = [](std::size_t bar) {
        const int date = bar ? 23 : 22;
        return made({date, date - 6, By::hours, {{date, 930, 1600}}});
    };
    for (const bool lends : {false, true}) {
        Script script;
        const OneDay other;
        std::optional<internal::TradingDayScope> scope;
        if (lends) scope.emplace(other, zone, "0930-1600:23456");
        script.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
        const std::string name = lends ? "a run with a lent day" : "a run";
        if (script.by_run.size() != bars.size() || script.marks.front() != script.marks.back()) {
            ok = false;
            std::cerr << "FAIL " << name << ": " << script.by_run.size()
                      << " bars, or two marks where nothing has changed; " << script.last_error() << '\n';
            return;
        }
        for (std::size_t bar = 0; bar < bars.size(); ++bar) {
            hold(name, script.by_run[bar], lends ? OneDay::day() : usual(bar));
            hold(name + ", by the hours alone", script.by_hours[bar], usual(bar));
        }
    }
}
}  // namespace

int main() {
    for (const auto& scene : scenes) {
        has_the_days_written_down(scene);
        gives_the_same_days_to_each_question(scene);
    }
    sees_a_day_off_that_comes_later();
    ends_with_time_itself();
    takes_the_days_that_a_test_lends();
    return ok ? 0 : 1;
}
