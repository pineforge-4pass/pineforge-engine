#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/bar_of_date.hpp"
#include "../src/native_calendar_memo.hpp"
#include "../src/timezone.hpp"
#include "../src/trading_day.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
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
// before the one in front of it is over. In the third part the run is told no more than its days off, and its rows and
// the exchange's file say the rest. Then a test lends its own days to a whole run.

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
// A Friday off trades by day and by night for the Monday behind it. Monday's own part opens at the same time of the day
// as Friday's, and it is no evening: it lies on the Monday.
const std::vector<Day> friday_for_monday{
    {25, 19, By::hours, {{24, 1700, 3000}, {25, 845, 1545, 0, -700, Begins::counting}}},
    {29, 20, By::own_hours,
     {{26, 845, 1545}, {26, 1700, 3000, 0, 845, Begins::counting}, {29, 845, 1545, 0, -6315, Begins::counting}}},
    {30, 21, By::hours, {{29, 1700, 3000}, {30, 845, 1545, 0, -700, Begins::counting}}}};
// A Monday that opens on its Saturday by day. Its evening and its night have no `F`: they are those of the Sunday, for
// its own part by day follows.
std::vector<Day> evening_behind_a_saturday(By by) {
    return {{26, 20, By::hours, {{26, 900, 1200}}},
            {29, 21, by, {{27, 1000, 1300}, {28, 1700, 2100}, {28, 2200, 2900}, {29, 900, 1200}}},
            {30, 22, By::hours, {{30, 900, 1200}}}};
}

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
    // The Wednesday trades for Thursday there, so the row has the hours of both dates.
    {"a row of the list with two dates", "1700-1600:23456", {}, {}, {{at(23, 1700), at(25, 1600)}},
     {{23, 17, By::hours, {{22, 1700, 4000}}},
      {25, 18, By::list, {{23, 1700, 4000}, {24, 1700, 4000}}},
      {26, 19, By::hours, {{25, 1700, 4000}}}}},
    {"a row of the list with two dates, round the clock", "1700-1700:23456", wednesday, {},
     {{at(22, 1700), at(23, 1700)}, {at(23, 1700), at(25, 1700)}},
     {{23, 17, By::list, {{22, 1700, 4100}}},
      {25, 18, By::list, {{23, 1700, 4100}, {24, 1700, 4100}}},
      {26, 19, By::hours, {{25, 1700, 4100}}}}},
    {"a row of the list with two dates, one with hours of its own", "0900-1200,1300-1500:23456", {},
     {{20290124, "0900-1100"}}, {{at(23, 900), at(23, 1500)}, {at(24, 900), at(25, 1500)}},
     {{23, 17, By::list, {{23, 900, 1200}, {23, 1300, 1500}}},
      {25, 18, By::list, {{24, 900, 1100}, {25, 900, 1200}, {25, 1300, 1500}}},
      {26, 19, By::hours, {{26, 900, 1200}, {26, 1300, 1500}}}}},
    // These have the hours of one date alone: the text is open all day, or the row opens behind the evening before.
    {"a row of the list that opens on the evening before", "24x7", {}, {},
     {{at(21, 2200), at(22, 2100)}, {at(24, 2200), at(25, 2100)}},
     {{22, 22, By::list, {{21, 2200, 4500}}},
      {25, 23, By::list, {{24, 2200, 4500}}},
      {26, 24, By::hours, {{26, 0, 2400}}}}},
    {"a row of the list that opens in the afternoon of a day off", "1700-1600:23456", wednesday, {},
     {{at(22, 1700), at(23, 1600)}, {at(24, 1500), at(25, 1600)}},
     {{23, 17, By::list, {{22, 1700, 4000}}},
      {25, 18, By::list, {{24, 1500, 4000}}},
      {26, 19, By::hours, {{25, 1700, 4000}}}}},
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
    // Wednesday's own hours open ahead of those that Tuesday has.
    {"a date that the next one covers", "0900-1600:23456", {}, {{20290123, "1000-1400"}, {20290124, "0900F1-1600"}}, {},
     {{22, 16, By::hours, {{22, 900, 1600}}},
      {24, 17, By::own_hours, {{23, 900, 4000}}},
      {25, 18, By::hours, {{25, 900, 1600}}}}},
    // The night in front of days off counts for the first date behind them, whether or not its hours have an auction.
    {"a night five evenings ahead", "1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2", {20290126, 20290129},
     {{20290130, "1500F5-0500F4,0845-1345"}}, {},
     {{25, 19, By::hours, {{24, 1500, 2900}, {25, 845, 1345}}},
      {30, 20, By::own_hours, {{25, 1500, 2900}, {30, 845, 1345}}},
      {31, 21, By::hours, {{30, 1500, 2900}, {31, 845, 1345}}}}},
    {"a night five evenings ahead and an auction", "1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2",
     {20290126, 20290129}, {{20290130, "1500F5-0500F4,0845-1345E0845-1346"}}, {},
     {{25, 19, By::hours, {{24, 1500, 2900}, {25, 845, 1345}}},
      {30, 20, By::own_hours, {{25, 1500, 2900}, {30, 845, 1345, 1346}}},
      {31, 21, By::hours, {{30, 1500, 2900}, {31, 845, 1345}}}}},
    {"a day off that trades by day for the next date", "1700-0600U0845-1545:23456", {20290126},
     {{20290129, "0845F3-1545F3U1700F3-0600F2U0845-1545"}}, {}, friday_for_monday},
    {"the same beside hours by weekday", "1700F-0600U0845-1545:3456|1700F3-0600F2U0845-1545:2", {20290126},
     {{20290129, "0845F3-1545F3U1700F3-0600F2U0845-1545"}}, {}, friday_for_monday},
    {"the same without a night", "0845-1545:23456", {20290126}, {{20290129, "0845F3-1545F3,0845-1545"}}, {},
     {{25, 19, By::hours, {{25, 845, 1545}}},
      {29, 20, By::own_hours, {{26, 845, 1545}, {29, 845, 1545}}},
      {30, 21, By::hours, {{30, 845, 1545}}}}},
    {"a Monday that opens later than its Saturday", "0900-2200:3456|0800F2-1800F2,0800F1-1800F1,0900-2200:2", {}, {},
     {},
     {{26, 20, By::hours, {{26, 900, 2200}}},
      {29, 21, By::hours, {{27, 800, 1800}, {28, 800, 1800}, {29, 900, 2200}}},
      {30, 22, By::hours, {{30, 900, 2200}}}}},
    // The afternoon opens later in the day than the Saturday, and the morning earlier. No evening is among them.
    {"a Monday with a break behind its Saturday", "0900-1200,1300-1500:3456|1000F2-1200F2,0900-1200,1300-1500:2", {},
     {}, {},
     {{26, 20, By::hours, {{26, 900, 1200}, {26, 1300, 1500}}},
      {29, 21, By::hours, {{27, 1000, 1200}, {29, 900, 1200}, {29, 1300, 1500}}},
      {30, 22, By::hours, {{30, 900, 1200}, {30, 1300, 1500}}}}},
    {"an evening behind a Saturday by day", "0900-1200:3456|1000F2-1300F2,1700-2100,2200-0500,0900-1200:2", {}, {}, {},
     evening_behind_a_saturday(By::hours)},
    {"the same evening told for its date", "0900-1200:23456", {},
     {{20290129, "1000F2-1300F2,1700-2100,2200-0500,0900-1200"}}, {}, evening_behind_a_saturday(By::own_hours)},
    // They name Thursdays, and the 24th is a Wednesday.
    {"hours of a date that name another weekday", "0930-1600:23456", {}, {{20290124, "0930-1400:5"}}, {},
     {{23, 17, By::hours, {{23, 930, 1600}}}, {25, 18, By::hours, {{25, 930, 1600}}}}},
    {"hours of a date that name two other weekdays", "0930-1600:23456", {}, {{20290124, "0930-1200:3|0930-1400:5"}}, {},
     {{23, 17, By::hours, {{23, 930, 1600}}}, {25, 18, By::hours, {{25, 930, 1600}}}}},
    {"a night in which the clocks go ahead", "2000-0400:1234567", {}, {}, {},
     {{69, 69, By::hours, {{68, 2000, 2800}}}, {70, 70, By::hours, {{69, 2000, 2800}}},
      {71, 71, By::hours, {{70, 2000, 2800}}}}},
};

std::string text(const std::optional<TradingDay>& day) {
    if (!day) return "no day";
    std::string all = "January " + std::to_string(day->date - before_january)
        + (day->counts ? "" : " that doesn't count") + " by " + std::to_string(static_cast<int>(day->by));
    for (const auto& part : day->parts)
        all += "; " + when(part.from) + " to " + when(part.to) + ", late until " + when(part.late_until) + ", from "
            + when(part.counted_from) + ", " + std::to_string(static_cast<int>(part.begins));
    return all;
}
TradingDay made(const Day& day) {
    TradingDay all;
    all.date = before_january + day.date;
    all.counts = day.number != 0;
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
// The same with its place in its year, which is a question of its own.
void hold(const std::string& what, const std::optional<TradingDay>& got, const Day& right, const std::string& hours) {
    hold(what, got, made(right));
    const int number = got ? internal::trading_day_number(*got, zone, hours) : 0;
    if (number == right.number) return;
    ok = false;
    std::cerr << "FAIL " << what << ": expected the number " << right.number << " in its year, got " << number << '\n';
}

SymInfo symbol_of(const Scene& scene) {
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = scene.hours;
    symbol.session_holidays = scene.off;
    symbol.session_corrections = scene.own;
    return symbol;
}

// What a run knows of its symbol. It has shown its rows, also where there are none.
internal::TradingCalendarScope scope_of(const SymInfo& symbol, const SessionDates* list,
                                        const internal::RowsOfRun& rows,
                                        const internal::EarlyOpenings* shown = nullptr) {
    return {nullptr, list, &symbol, shown, nullptr, nullptr, nullptr, nullptr, nullptr, false, nullptr, &rows};
}
// Rows of an hour, from the first clock of each piece up to the second one.
std::vector<Bar> hourly(const std::vector<Part>& pieces) {
    std::vector<Bar> bars;
    for (const auto& piece : pieces)
        for (Stamp ms = at(piece.day, piece.from); ms < at(piece.day, piece.to); ms += 60 * minute)
            bars.push_back({1, 1, 1, 1, 1, ms});
    return bars;
}

void has_these_days(const std::string& scene, const std::string& hours, const std::vector<Day>& days) {
    const std::string clock = zone;
    // The number of a day doesn't hang on what was asked before it.
    if (const auto late = internal::trading_day_behind(before_january + 339, clock, hours))
        (void)internal::trading_day_number(*late, clock, hours);
    for (std::size_t place = 0; place < days.size(); ++place) {
        const auto right = made(days[place]);
        const auto name = scene + ", January " + std::to_string(days[place].date);
        hold(name, internal::trading_day_of(right.date, clock, hours), days[place], hours);
        for (const auto& part : right.parts)
            for (const Stamp ms : {part.from, part.to - 1})
                hold(name + ", at " + when(ms), internal::trading_day_at(ms, clock, hours), right);
        if (place + 1 == days.size()) continue;
        const auto next = made(days[place + 1]);
        hold(name + ", up to the next one", internal::trading_day_at(next.opens - 1, clock, hours), right);
        hold(name + ", the next one", internal::trading_day_behind(right.date, clock, hours), next);
        hold(name + ", back from the next one", internal::trading_day_before(next.date, clock, hours), right);
        for (auto date = right.date + 1; date < next.date; ++date) {
            hold(name + ", a day off behind it", internal::trading_day_of(date, clock, hours), std::nullopt);
            hold(name + ", behind a day off", internal::trading_day_behind(date, clock, hours), next);
        }
    }
}

void has_the_days_written_down(const Scene& scene) {
    const auto symbol = symbol_of(scene);
    const internal::RowsOfRun none;
    const auto scope = scope_of(symbol, &scene.list, none);
    has_these_days(scene.name, scene.hours, scene.days);
}

// Nobody has told anything but the days off or the list, and the rows show the rest. Each of them lasts an hour, from
// the first clock of a piece up to the second one.
void reads_the_rows_of_the_run() {
    struct Shown {
        const char *name, *hours;
        std::vector<std::int32_t> off;
        std::vector<Part> rows;
        std::vector<Day> days;
        std::vector<std::pair<std::int32_t, std::string>> own = {};
        SessionDates list = {};
        const char* type = "stock";
    };
    const std::vector<Shown> shown{
        // A week opens with such a date all the same, but it has no place among the days that count.
        {"nobody has traded on the Wednesday", "0930-1600:23456", {},
         {{19, 930, 1600}, {22, 930, 1600}, {23, 930, 1600}, {25, 930, 1600}, {26, 930, 1600}},
         {{22, 16, By::hours, {{22, 930, 1600}}}, {23, 17, By::hours, {{23, 930, 1600}}},
          {24, 0, By::hours, {{24, 930, 1600}}}, {25, 18, By::hours, {{25, 930, 1600}}},
          {26, 19, By::hours, {{26, 930, 1600}}}}},
        {"a Saturday that trades", "0930-1600:23456", {},
         {{26, 930, 1600}, {27, 930, 1600}, {29, 930, 1600}},
         {{26, 20, By::hours, {{26, 930, 1600}}}, {27, 21, By::rows, {{27, 930, 1600}}},
          {29, 22, By::hours, {{29, 930, 1600}}}}},
        // Friday ends early, and the Saturday trades as long as a Thursday.
        {"a Saturday beside a short Friday", "0930-1600:2345|0930-1300:6", {},
         {{26, 930, 1300}, {27, 930, 1600}, {29, 930, 1600}},
         {{26, 20, By::hours, {{26, 930, 1300}}}, {27, 21, By::rows, {{27, 930, 1600}}},
          {29, 22, By::hours, {{29, 930, 1600}}}}},
        {"a Saturday beside a night", "1500-0500,0845-1345:23456", {},
         {{25, 1500, 2900}, {26, 845, 1345}, {26, 1500, 2900}, {27, 845, 1345}, {29, 845, 1345}},
         {{26, 20, By::hours, {{25, 1500, 2900}, {26, 845, 1345}}},
          {29, 21, By::hours, {{26, 1500, 2900}, {27, 845, 1345}, {29, 845, 1345}}}}},
        // Monday has no night in front of it there, so the Saturday is a day by itself.
        {"a Saturday beside a Monday without a night", "2100F-2330F,1000-1800:3456|1000-1800:2", {},
         {{25, 2100, 2330}, {26, 1000, 1800}, {26, 2100, 2330}, {27, 1000, 1800}, {29, 1000, 1800}},
         {{26, 20, By::hours, {{25, 2100, 2330}, {26, 1000, 1800}}},
          {27, 21, By::rows, {{26, 2100, 2330}, {27, 1000, 1800}}},
          {29, 22, By::hours, {{29, 1000, 1800}}}}},
        // Its own hours say when it trades on the Friday, and not the usual ones.
        {"a Monday that names a Friday off", "0930-1600:23456", {20290126},
         {{25, 930, 1600}, {26, 930, 1230}, {29, 930, 1600}},
         {{25, 19, By::hours, {{25, 930, 1600}}},
          {29, 20, By::own_hours, {{26, 930, 1230}, {29, 930, 1600}}}},
         {{20290129, "0930F3-1230F3,0930-1600"}}},
        {"a day off with trading in its evening alone", "0930-1600:23456", wednesday,
         {{23, 930, 1600}, {24, 1600, 1800}, {25, 930, 1600}},
         {{23, 17, By::hours, {{23, 930, 1600}}}, {24, 0, By::rows, {{24, 1600, 1800}}},
          {25, 18, By::hours, {{25, 930, 1600}}}}},
        {"trading on a day off", "1700-1700:23456", wednesday,
         {{22, 1700, 4100}, {23, 1700, 4100}, {24, 1700, 4100}},
         {{23, 17, By::hours, {{22, 1700, 4100}}}, {25, 18, By::hours, {{23, 1700, 4100}, {24, 1700, 4100}}}}},
        // A `U` joins the night to the day, and so the evening behind the day off to its session.
        {"trading on a day off, joined over the night", "1800F-0200U0900-1100:23456", wednesday,
         {{22, 1800, 2600}, {23, 900, 1100}, {23, 1800, 2600}, {24, 900, 1100}, {24, 1800, 2600}, {25, 900, 1100}},
         {{23, 17, By::hours, {{22, 1800, 2600}, {23, 900, 1100, 0, -600, Begins::counting}}},
          {25, 18, By::hours,
           {{23, 1800, 2600}, {24, 900, 1100, 0, -600, Begins::counting}, {24, 1800, 2600, 0, -600, Begins::counting},
            {25, 900, 1100, 0, -3000, Begins::counting}}}}},
        {"a print in front of a day off", "1700-1700:23456", wednesday,
         {{22, 1700, 4200}, {24, 1700, 4100}},
         {{23, 17, By::hours, {{22, 1700, 4100}}}, {25, 18, By::hours, {{24, 1700, 4100}}}}},
        // The text puts Monday's night on Friday's evening in both.
        {"a night on Sunday's evening", "1900-0745,0830-1320:23456", {},
         {{25, 1900, 3145}, {26, 830, 1320}, {28, 1900, 3145}, {29, 830, 1320}},
         {{26, 20, By::hours, {{25, 1900, 3145}, {26, 830, 1320}}},
          {29, 21, By::hours, {{28, 1900, 3145}, {29, 830, 1320}}}}},
        {"a night on Friday's evening", "1500-0500,0845-1345", {},
         {{25, 1500, 2900}, {26, 845, 1345}, {26, 1500, 2900}, {29, 845, 1345}},
         {{26, 20, By::hours, {{25, 1500, 2900}, {26, 845, 1345}}},
          {29, 21, By::hours, {{26, 1500, 2900}, {29, 845, 1345}}}}},
        // Friday is off, and nobody has said so. The night in front of it counts for Monday.
        {"a night in front of a Friday without a day", "1500-0500,0845-1345:23456", {},
         {{24, 1500, 2900}, {25, 845, 1345}, {25, 1500, 2900}, {29, 845, 1345}},
         {{25, 19, By::hours, {{24, 1500, 2900}, {25, 845, 1345}}},
          {29, 20, By::hours, {{25, 1500, 2900}, {26, 1500, 2900}, {29, 845, 1345}}}}},
        {"a night in front of a Friday without a day, of any kind of symbol", "1500-0500,0845-1345:23456", {},
         {{24, 1500, 2900}, {25, 845, 1345}, {25, 1500, 2900}, {29, 845, 1345}},
         {{25, 19, By::hours, {{24, 1500, 2900}, {25, 845, 1345}}},
          {29, 20, By::hours, {{25, 1500, 2900}, {26, 1500, 2900}, {29, 845, 1345}}}},
         {}, {}, "crypto"},
        // Monday is off and trades for Tuesday. The text puts its night on Friday's evening, ahead of the Saturday.
        {"a Monday off behind a Saturday", "1500-0500,0845-1345:23456", {20290129},
         {{25, 1500, 2900}, {26, 845, 1345}, {26, 1500, 2900}, {27, 900, 1200}, {29, 845, 1345}, {29, 1500, 2900},
          {30, 845, 1345}},
         {{26, 20, By::hours, {{25, 1500, 2900}, {26, 845, 1345}}},
          {27, 21, By::own_hours, {{27, 900, 1200}}},
          {30, 22, By::hours, {{29, 845, 1345}, {29, 1500, 2900}, {30, 845, 1345}}}},
         {{20290127, "0900-1200"}}},
        // The list only says that Thursday opens on Tuesday's evening. The night has traded on Wednesday's, too.
        {"a row of the list with two nights", "1500-0500,0845-1345:23456", {},
         {{22, 1500, 2900}, {23, 845, 1345}, {23, 1500, 2900}, {24, 845, 1345}, {24, 1500, 2900}, {25, 845, 1345}},
         {{23, 17, By::list, {{22, 1500, 2900}, {23, 845, 1345}}},
          {25, 18, By::list, {{23, 1500, 2900}, {24, 845, 1345}, {24, 1500, 2900}, {25, 845, 1345}}}},
         {}, {{at(22, 1500), at(23, 1345)}, {at(23, 1500), at(25, 1345)}}},
        {"a row of the list with two nights joined to their days", "1800F-0200U0900-1100:23456", {},
         {{22, 1800, 2600}, {23, 900, 1100}, {23, 1800, 2600}, {24, 1800, 2600}, {25, 900, 1100}},
         {{23, 17, By::list, {{22, 1800, 2600}, {23, 900, 1100, 0, -600, Begins::counting}}},
          {25, 18, By::list,
           {{23, 1800, 2600}, {24, 1800, 2600, 0, -600, Begins::counting},
            {25, 900, 1100, 0, -3000, Begins::counting}}}},
         {}, {{at(22, 1800), at(23, 1100)}, {at(23, 1800), at(25, 1100)}}},
    };
    for (const auto& scene : shown) {
        SymInfo symbol;
        symbol.timezone = zone;
        symbol.session = scene.hours;
        symbol.session_holidays = scene.off;
        symbol.session_corrections = scene.own;
        symbol.type = scene.type;
        const auto bars = hourly(scene.rows);
        internal::RowsOfRun rows;
        rows.take_history(bars.data(), bars.size(), 60 * minute);
        const auto scope = scope_of(symbol, scene.list.empty() ? nullptr : &scene.list, rows);
        has_these_days(scene.name, scene.hours, scene.days);
    }
}

// The hours that its rows have shown of a Saturday stay the same, whatever was asked in between. The 91st is the 1st of
// April, a Sunday that the list has, and a date has the place of the one 64 days before it.
void keeps_what_rows_have_shown() {
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = "0930-1600:2345|0930-1300:6";
    symbol.type = "stock";
    const SessionDates list{{at(86, 930), at(86, 1600)}, {at(91, 930), at(91, 1600)}};
    const auto bars = hourly({{26, 930, 1300}, {27, 930, 1600}, {29, 930, 1600}});
    internal::RowsOfRun rows;
    rows.take_history(bars.data(), bars.size(), 60 * minute);
    const auto scope = scope_of(symbol, &list, rows);
    const Day saturday{27, 21, By::rows, {{27, 930, 1600}}}, sunday{91, 64, By::list, {{91, 930, 1600}}};
    const auto ask = [&](int day) { return internal::trading_day_of(before_january + day, zone, symbol.session); };
    hold("a Saturday with rows", ask(27), saturday, symbol.session);
    hold("a Saturday that the list leaves out", ask(90), std::nullopt);
    hold("a Sunday on the list", ask(91), sunday, symbol.session);
    hold("the Saturday with rows once more", ask(27), saturday, symbol.session);
}

// Whoever asks can hold the hours of the symbol. A thread keeps the texts of fewer hours than these 140 dates have, one
// of its own each. Every text names the weekday behind its date, so they are all off, up to Monday, the 162nd day.
void keeps_the_hours_of_the_symbol() {
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = "0930-1600:23456";
    for (int day = 22; day < 162; ++day) {
        const auto civil = native_calendar::native_civil_date(before_january + day);
        const int closes = 10'000 + (578 + day) / 60 * 100 + (578 + day) % 60;
        symbol.session_corrections.emplace_back(
            static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day),
            "0930-" + std::to_string(closes).substr(1) + ':' + std::to_string((day + 1) % 7 + 1));
    }
    const internal::RowsOfRun none;
    const auto scope = scope_of(symbol, nullptr, none);
    const auto* const hours = native_calendar::kept_calendar(symbol.session, symbol.timezone);
    const Day june{162, 16, By::hours, {{162, 930, 1600}}};
    hold("behind 140 dates with hours of their own",
         internal::trading_day_behind(before_january + 19, hours->timezone(), hours->literal()), june, symbol.session);
}

// A file with a bar for each day says which dates are one day, and gives a day to one that the hours or the user leave
// out. Its bars are stamped where they open or have the date alone.
void reads_the_file_of_days() {
    struct Filed {
        const char *name, *hours;
        std::vector<std::int32_t> off;
        bool dates;
        std::vector<std::pair<int, int>> stamps;  // the day of January and the clock
        std::vector<Part> rows;
        std::vector<Day> days;
        internal::RowStamps how = internal::RowStamps::plain;
    };
    const std::vector<Filed> filed{
        // Nobody has told that the exchange counts the Wednesday for Thursday.
        {"two dates with one bar", "1800-1700:23456", {}, false,
         {{21, 1800}, {22, 1800}, {23, 1800}, {25, 1800}, {28, 1800}},
         {{21, 1800, 4100}, {22, 1800, 4100}, {23, 1800, 4100}, {24, 1800, 4100}, {25, 1800, 4100}, {28, 1800, 4100}},
         {{22, 16, By::file, {{21, 1800, 4100}}}, {23, 17, By::file, {{22, 1800, 4100}}},
          {25, 18, By::file, {{23, 1800, 4100}, {24, 1800, 4100}}}, {26, 19, By::file, {{25, 1800, 4100}}}}},
        {"a date that the file leaves out", "0930-1600:23456", {}, true, {{22, 0}, {23, 0}, {25, 0}, {26, 0}},
         {{22, 930, 1600}, {23, 930, 1600}, {25, 930, 1600}, {26, 930, 1600}},
         {{22, 16, By::file, {{22, 930, 1600}}}, {23, 17, By::file, {{23, 930, 1600}}},
          {25, 18, By::file, {{25, 930, 1600}}}, {26, 19, By::file, {{26, 930, 1600}}}}},
        // It has no place in runs of days all the same.
        {"a day off with a bar of its own", "0930-1600:23456", wednesday, true,
         {{22, 0}, {23, 0}, {24, 0}, {25, 0}, {26, 0}},
         {{22, 930, 1600}, {23, 930, 1600}, {24, 930, 1600}, {25, 930, 1600}, {26, 930, 1600}},
         {{23, 17, By::file, {{23, 930, 1600}}}, {24, 0, By::file, {{24, 930, 1600}}},
          {25, 18, By::file, {{25, 930, 1600}}}}},
        // Without a bar of its own such a Saturday would be a part of Monday's day.
        {"a Saturday with a bar of its own beside a night", "1500-0500,0845-1345:23456", {}, true,
         {{25, 0}, {26, 0}, {27, 0}, {29, 0}, {30, 0}},
         {{25, 1500, 2900}, {26, 845, 1345}, {26, 1500, 2900}, {27, 845, 1345}, {29, 845, 1345}, {30, 845, 1345}},
         {{26, 20, By::file, {{25, 1500, 2900}, {26, 845, 1345}}},
          {27, 21, By::file, {{26, 1500, 2900}, {27, 845, 1345}}},
          {29, 22, By::file, {{27, 1500, 2900}, {29, 845, 1345}}}}},
        // By the text Monday opens on Friday's evening, too, and each of the two dates finds its own bar all the same.
        {"such a Saturday in a file of closes", "1500-0500,0845-1345:23456", {}, false,
         {{25, 1345}, {26, 1345}, {27, 1345}, {29, 1345}, {30, 1345}},
         {{25, 1500, 2900}, {26, 845, 1345}, {26, 1500, 2900}, {27, 845, 1345}, {29, 845, 1345}, {30, 845, 1345}},
         {{26, 20, By::file, {{25, 1500, 2900}, {26, 845, 1345}}},
          {27, 21, By::file, {{26, 1500, 2900}, {27, 845, 1345}}},
          {29, 22, By::file, {{27, 1500, 2900}, {29, 845, 1345}}}}, internal::RowStamps::own_close},
        {"such a Saturday in a file of the closes in front", "1500-0500,0845-1345:23456", {}, false,
         {{24, 1345}, {25, 1345}, {26, 1345}, {27, 1345}, {29, 1345}},
         {{25, 1500, 2900}, {26, 845, 1345}, {26, 1500, 2900}, {27, 845, 1345}, {29, 845, 1345}, {30, 845, 1345}},
         {{26, 20, By::file, {{25, 1500, 2900}, {26, 845, 1345}}},
          {27, 21, By::file, {{26, 1500, 2900}, {27, 845, 1345}}},
          {29, 22, By::file, {{27, 1500, 2900}, {29, 845, 1345}}}}, internal::RowStamps::last_close},
        // Monday has no bar. But no day of Monday's ends at the Saturday's close, so that bar is the Saturday's.
        {"such a Saturday in front of a Monday without a bar", "1500-0500,0845-1345:23456", {}, false,
         {{25, 1345}, {26, 1345}, {27, 1345}, {30, 1345}, {31, 1345}}, {},
         {{26, 20, By::file, {{25, 1500, 2900}, {26, 845, 1345}}},
          {27, 21, By::file, {{26, 1500, 2900}, {27, 845, 1345}}},
          {30, 22, By::file, {{29, 1500, 2900}, {30, 845, 1345}}}}, internal::RowStamps::own_close},
        {"the same in a file of the closes in front", "1500-0500,0845-1345:23456", {}, false,
         {{24, 1345}, {25, 1345}, {26, 1345}, {27, 1345}, {30, 1345}}, {},
         {{26, 20, By::file, {{25, 1500, 2900}, {26, 845, 1345}}},
          {27, 21, By::file, {{26, 1500, 2900}, {27, 845, 1345}}},
          {30, 22, By::file, {{29, 1500, 2900}, {30, 845, 1345}}}}, internal::RowStamps::last_close},
        // Behind the last bar nothing tells whether Monday has it as well. But the Saturday has traded by day.
        {"a Saturday with the last bar on file", "1500-0500,0845-1345:23456", {}, false,
         {{24, 1500}, {25, 1500}, {26, 1500}},
         {{24, 1500, 2900}, {25, 845, 1345}, {25, 1500, 2900}, {26, 845, 1345}, {26, 1500, 2900}, {27, 845, 1345}},
         {{26, 20, By::file, {{25, 1500, 2900}, {26, 845, 1345}}},
          {27, 21, By::file, {{26, 1500, 2900}, {27, 845, 1345}}},
          {29, 22, By::hours, {{27, 1500, 2900}, {29, 845, 1345}}}}},
        // The text puts Monday's night on Friday's evening. On a chart of days its own stamp alone shows where it is.
        {"a chart of days with a night on Sunday's evening", "1900-0745,0830-1320:23456", {}, false,
         {{23, 1900}, {24, 1900}, {25, 1900}, {28, 1900}, {29, 1900}}, {},
         {{26, 20, By::file, {{25, 1900, 3145}, {26, 830, 1320}}},
          {29, 21, By::file, {{28, 1900, 3145}, {29, 830, 1320}}}}},
        // Nobody has said which dates are off in the next two. The bar in front of them holds what trades behind them,
        // and the dates in between have none: a Friday and its weekend, or a Wednesday and a Thursday.
        {"a weekend inside one bar", "1500-0500,0845-1345:23456", {}, false,
         {{23, 1500}, {24, 1500}, {25, 1500}, {29, 1500}, {30, 1500}},
         {{23, 1500, 2900}, {24, 845, 1345}, {24, 1500, 2900}, {25, 845, 1345}, {25, 1500, 2900}, {29, 845, 1345},
          {29, 1500, 2900}, {30, 845, 1345}, {30, 1500, 2900}},
         {{25, 19, By::file, {{24, 1500, 2900}, {25, 845, 1345}}},
          {29, 20, By::file, {{25, 1500, 2900}, {26, 1500, 2900}, {29, 845, 1345}}},
          {30, 21, By::file, {{29, 1500, 2900}, {30, 845, 1345}}}}},
        {"two weekdays inside one bar", "1500-0500,0845-1345:23456", {}, false,
         {{19, 1500}, {22, 1500}, {23, 1500}, {26, 1500}, {29, 1500}},
         {{19, 1500, 2900}, {22, 845, 1345}, {22, 1500, 2900}, {23, 845, 1345}, {23, 1500, 2900}, {26, 845, 1345},
          {26, 1500, 2900}, {29, 845, 1345}, {29, 1500, 2900}},
         {{23, 17, By::file, {{22, 1500, 2900}, {23, 845, 1345}}},
          {26, 18, By::file, {{23, 1500, 2900}, {25, 1500, 2900}, {26, 845, 1345}}},
          {29, 19, By::file, {{26, 1500, 2900}, {29, 845, 1345}}}}},
        // Monday is off, and nobody has said so. The last bar opens on Friday's evening, and the rows tell its date.
        {"a Monday off behind the last opening on file", "1500-0500,0845-1345:23456", {}, false,
         {{24, 1500}, {25, 1500}, {26, 1500}},
         {{24, 1500, 2900}, {25, 845, 1345}, {25, 1500, 2900}, {26, 845, 1345}, {26, 1500, 2900}, {30, 845, 1345}},
         {{26, 20, By::file, {{25, 1500, 2900}, {26, 845, 1345}}},
          {30, 21, By::hours, {{26, 1500, 2900}, {29, 1500, 2900}, {30, 845, 1345}}}}},
    };
    for (const auto& scene : filed) {
        SymInfo symbol;
        symbol.timezone = zone;
        symbol.session = scene.hours;
        symbol.session_holidays = scene.off;
        symbol.type = "stock";
        std::vector<Stamp> stamps;
        for (const auto& [day, clock] : scene.stamps)
            stamps.push_back(scene.dates ? before_january + day : at(day, clock));
        internal::DaysOnFile file;
        file.stamps = std::make_shared<const internal::PeriodStamps>(std::move(stamps));
        file.how = scene.how;
        file.dates = scene.dates;
        internal::EarlyOpenings shown;
        shown.days_on_file.push_back(std::make_shared<const internal::DaysOnFile>(file));
        const auto bars = hourly(scene.rows);
        internal::RowsOfRun rows;
        rows.take_history(bars.data(), bars.size(), 60 * minute);
        const auto scope = scope_of(symbol, nullptr, rows, &shown);
        has_these_days(scene.name, scene.hours, scene.days);
    }
    // Days of a file that somebody has put in force outside of any run say the same.
    const auto& scene = filed.front();
    NativeDayPartition alone;
    alone.tz = zone;
    alone.session = scene.hours;
    for (const auto& [day, clock] : scene.stamps) alone.stamps.push_back(at(day, clock));
    const NativeDayPartitionScope scope(&alone);
    has_these_days("a file without a run", scene.hours, scene.days);
}

void gives_the_same_days_to_each_question(const Scene& scene) {
    const auto symbol = symbol_of(scene);
    const internal::RowsOfRun none;
    const auto scope = scope_of(symbol, &scene.list, none);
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
        const auto its = [&](const TradingDay& of) { return internal::trading_day_number(of, clock, scene.hours); };
        const int number = year(*next) == year(*day) ? its(*day) + 1 : 1;
        if (day->closes > next->opens || its(*next) != number) {
            ok = false;
            std::cerr << "FAIL " << name << ": the next one opens at " << when(next->opens) << " and has number "
                      << its(*next) << ", expected not before " << when(day->closes) << " and " << number << '\n';
        }
        day = next;
    }
}

// The time in which nothing changes: each quarter of an hour in it has the same day in the same part, by all that the
// symbol knows and by its hours alone, and has the same time around it. The busiest day of these scenes has four parts.
void tells_how_long_nothing_changes(const Scene& scene) {
    const auto symbol = symbol_of(scene);
    const internal::RowsOfRun none;
    const auto scope = scope_of(symbol, &scene.list, none);
    const tz_util::ZoneRestoreScope call;  // as in a run
    const std::string clock = zone;
    constexpr Stamp quarter = 15 * minute;
    const int first = scene.days.front().date - 3, last = scene.days.back().date + 3;
    const auto said_of = [&](Stamp ms) {
        const auto day = internal::trading_day_at(ms, clock, scene.hours);
        const auto* const part = day ? day->part_at(ms) : nullptr;
        return text(day) + (part ? "; in the part from " + when(part->from) : "; in no part");
    };
    internal::Unchanged before;
    std::string said_before;
    int times = 0;
    for (Stamp ms = at(first, 0); ms < at(last, 0); ms += quarter) {
        const auto date = when(ms).substr(0, when(ms).find(' '));
        auto said = date + ": " + said_of(ms);
        {
            const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
            said += "; by the hours alone " + said_of(ms);
        }
        const auto time = internal::trading_day_unchanged(ms, clock, scene.hours);
        const bool goes_on = before.holds(ms);
        const bool right = goes_on ? time.from == before.from && time.until == before.until && said == said_before
                                   : !time.holds(ms - quarter);
        const bool clock_changes = date == "70";
        if (!right || time.holds(ms) == clock_changes) {
            ok = false;
            std::cerr << "FAIL " << scene.name << ", at " << when(ms) << ": nothing changes from " << when(time.from)
                      << " to " << when(time.until) << ", and right before it from " << when(before.from) << " to "
                      << when(before.until) << ". It has " << said << ", and before it " << said_before << '\n';
        }
        times += !goes_on && !clock_changes;
        before = time;
        said_before = said;
    }
    if (times <= 9 * (last - first)) return;
    ok = false;
    std::cerr << "FAIL " << scene.name << ": something changes " << times << " times in " << last - first << " days\n";
}

// Where nobody has looked at any rows, whoever asks for a moment has one there. On a day off it counts for the next
// day, and on a Saturday it makes a day of the date, or with a night in front of each day a part of Monday's. So the
// answer is good for this moment alone.
void counts_a_moment_on_a_date_without_a_day() {
    struct Moment {
        const char *name, *hours;
        std::vector<std::int32_t> off;
        Stamp ms;
        Day day;
    };
    const std::vector<Moment> moments{
        {"in the evening in front of a day off", "1700-1700:23456", wednesday, at(23, 1800),
         {25, 18, By::hours, {{23, 1700, 4100}, {24, 1700, 4100}}}},
        {"at the close in front of a day off", "1700-1700:23456", wednesday, at(23, 1700),
         {23, 17, By::hours, {{22, 1700, 4100}}}},
        {"in the afternoon of a day off", "0930-1200,1300-1600:23456", wednesday, at(24, 1400),
         {25, 18, By::hours, {{24, 930, 1200}, {24, 1300, 1600}, {25, 930, 1200}, {25, 1300, 1600}}}},
        {"behind the hours of a day off", "0930-1600:23456", wednesday, at(24, 1700),
         {23, 17, By::hours, {{23, 930, 1600}}}},
        {"on a Saturday", "0930-1600:23456", {}, at(27, 1000), {27, 21, By::rows, {{27, 930, 1600}}}},
        {"on a Saturday beside a night", "1500-0500,0845-1345:23456", {}, at(27, 900),
         {29, 21, By::hours, {{26, 1500, 2900}, {27, 845, 1345}, {29, 845, 1345}}}},
        {"in the night of a Monday off", "1500-0500,0845-1345:23456", {20290129}, at(26, 1600),
         {30, 21, By::hours, {{26, 1500, 2900}, {29, 1500, 2900}, {30, 845, 1345}}}},
    };
    for (const auto& moment : moments) {
        SymInfo symbol;
        symbol.timezone = zone;
        symbol.session = moment.hours;
        symbol.session_holidays = moment.off;
        const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol);
        hold(moment.name, internal::trading_day_at(moment.ms, zone, moment.hours), moment.day, moment.hours);
        if (!internal::trading_day_unchanged(moment.ms, zone, moment.hours).holds(moment.ms)) continue;
        ok = false;
        std::cerr << "FAIL " << moment.name << ": the answer is good for more than this moment\n";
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
         Day{24, 18, By::hours, {{24, 930, 1600}}}, hours);
    const auto before = internal::trading_days_mark(clock, hours);
    symbol.session_holidays = wednesday;
    hold("a day off", internal::trading_day_of(date, clock, hours), std::nullopt);
    if (before != internal::trading_days_mark(clock, hours)) return;
    ok = false;
    std::cerr << "FAIL the same mark with a day off more\n";
}

// In a run a requested symbol takes the place of the chart's. Their lists can have the same length, and then their
// dates or the kinds of the symbols tell them apart.
void tells_symbols_apart_that_take_turns() {
    const tz_util::ZoneRestoreScope call;  // as in a run
    const std::string clock = zone, hours = "0930-1600:23456";
    SymInfo symbol;
    symbol.timezone = clock;
    symbol.session = hours;
    symbol.type = "stock";
    auto other = symbol;
    symbol.session_holidays = wednesday;
    other.session_holidays = {20290125};
    const auto bars = hourly({{23, 930, 1600}, {26, 930, 1600}});
    internal::RowsOfRun rows;
    rows.take_history(bars.data(), bars.size(), 60 * minute);
    const auto scope = scope_of(symbol, nullptr, rows);
    const auto ask = [&](int day) { return internal::trading_day_of(before_january + day, clock, hours); };
    const Day wednesday_trades{24, 18, By::hours, {{24, 930, 1600}}};
    const Day thursday_trades{25, 18, By::hours, {{25, 930, 1600}}};
    for (const char* turn : {"the first turn", "the second turn"}) {
        hold(std::string(turn) + ", the chart's day off", ask(24), std::nullopt);
        hold(std::string(turn) + ", the chart's day", ask(25), thursday_trades, hours);
        std::swap(symbol, other);
        hold(std::string(turn) + ", the other symbol's day off", ask(25), std::nullopt);
        hold(std::string(turn) + ", the other symbol's day", ask(24), wednesday_trades, hours);
        std::swap(symbol, other);
    }
    // Without a list only the rows can tell that nobody traded on these dates, and of some kinds they don't.
    for (auto* const one : {&symbol, &other}) one->session_holidays = SessionHolidays();
    other.type = "crypto";
    const auto counts = [&] { return ask(24) && ask(24)->counts; };
    const bool of_a_stock = counts();
    std::swap(symbol, other);
    if (!of_a_stock && counts()) return;
    ok = false;
    std::cerr << "FAIL a Wednesday without trading counts for a stock, or doesn't for the other kind behind it\n";
}

// A live run calls the engine for each row. As long as nothing has changed the days are kept from call to call, and so
// they are beside the days of a file, which can be in force in one place of a call and not in the next one. What the
// run is told between two rows counts for the next one, also where a list keeps its place and its length.
void keeps_its_days_from_call_to_call() {
    const std::string clock = zone, hours = "0930-1600:23456";
    SymInfo symbol;
    symbol.timezone = clock;
    symbol.session = hours;
    symbol.session_holidays = wednesday;
    symbol.session_corrections = {{20290126, "0930-1200,1230-1300"}};
    const internal::RowsOfRun none;
    const auto in_a_call = [&](const auto& ask) {
        const tz_util::ZoneRestoreScope call;
        const auto scope = scope_of(symbol, nullptr, none);
        return ask();
    };
    const auto day_of = [&](int day) {
        return in_a_call([&] { return internal::trading_day_of(before_january + day, clock, hours); });
    };
    const auto mark = [&] { return internal::trading_days_mark(clock, hours); };
    NativeDayPartition file;
    file.tz = clock;
    file.session = hours;
    file.stamps.push_back(at(23, 930));
    const auto first = in_a_call(mark), second = in_a_call(mark), beside = in_a_call([&] {
        const NativeDayPartitionScope days(&file);
        return mark();
    });
    if (first != second || first != beside) {
        ok = false;
        std::cerr << "FAIL the mark is another one in the next call, or beside the days of a file\n";
    }
    hold("a day off", day_of(24), std::nullopt);
    hold("a short day", day_of(26), made({26, 19, By::own_hours, {{26, 930, 1200}, {26, 1230, 1300}}}));
    symbol.session_holidays.front() = 20290125;
    symbol.session_corrections.front().second.replace(15, 4, "1330");
    hold("another day off in its place", day_of(25), std::nullopt);
    hold("the date that was off before", day_of(24), made({24, 18, By::hours, {{24, 930, 1600}}}));
    hold("another close in its place", day_of(26), made({26, 19, By::own_hours, {{26, 930, 1200}, {26, 1230, 1330}}}));
}

// Nobody trades from Monday, the 8th, to the end of March 2030: each date is off, or the hours leave it out. Then they
// go on, or a date has hours of its own.
void finds_the_next_day_after_a_year() {
    constexpr Stamp last = before_january + 5, next = native_calendar::native_civil_days(2030, 4, 1);
    std::vector<std::int32_t> off;
    for (auto date = last + 3; date < next; ++date) {
        const auto day = native_calendar::native_civil_date(date);
        off.push_back(static_cast<std::int32_t>(day.year * 10000 + day.month * 100 + day.day));
    }
    const std::string pause = "0930-1600:23456#20290106/x";
    const std::vector<Scene> long_ones{
        {"a year of days off", "0930-1600:23456", off, {}, {}, {}},
        {"a year without hours", pause + "#20300401/0930-1600:23456", {}, {}, {}, {}},
        {"a date behind the last hours", pause, {}, {{20300401, "1015-1200"}}, {}, {}}};
    const auto date_of = [](const std::optional<TradingDay>& day) { return day ? day->date - before_january : 0; };
    for (const auto& scene : long_ones) {
        const auto symbol = symbol_of(scene);
        const internal::RowsOfRun none;
        const auto scope = scope_of(symbol, nullptr, none);
        const auto behind = date_of(internal::trading_day_behind(last, zone, scene.hours));
        const auto before = date_of(internal::trading_day_before(next, zone, scene.hours));
        if (behind == next - before_january && before == last - before_january) continue;
        ok = false;
        std::cerr << "FAIL " << scene.name << ": expected the day " << next - before_january << " behind "
                  << last - before_january << ", and back, got " << behind << " and " << before << '\n';
    }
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
    int number(const TradingDay&) const override { return 77; }
    static TradingDay day() { return made({7, 77, By::list, {{3, 1234, 1235}}}); }
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::optional<TradingDay>> by_run, by_hours;
    std::vector<int> numbers;  // of the first ones
    std::vector<bool> hold_on;  // whether they are good for more than their moment
    std::vector<std::uint64_t> marks;

    Script() {
        set_syminfo_timezone(zone);
        set_syminfo_session("0930-1600:23456");
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto &clock = syminfo_.timezone, &hours = syminfo_.session;
        by_run.push_back(internal::trading_day_at(bar.timestamp, clock, hours));
        numbers.push_back(by_run.back() ? internal::trading_day_number(*by_run.back(), clock, hours) : 0);
        hold_on.push_back(internal::trading_day_unchanged(bar.timestamp, clock, hours).holds(bar.timestamp));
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
            if (script.hold_on[bar] != lends) continue;
            ok = false;
            std::cerr << "FAIL " << name << ": an answer is good for " << (lends ? "more than" : "no more than")
                      << " its moment\n";
        }
        if (script.numbers == (lends ? std::vector<int>{77, 77} : std::vector<int>{16, 17})) continue;
        ok = false;
        std::cerr << "FAIL " << name << ": the numbers of its days are " << script.numbers.front() << " and "
                  << script.numbers.back() << '\n';
    }
}
}  // namespace

int main() {
    for (const auto& scene : scenes) {
        has_the_days_written_down(scene);
        gives_the_same_days_to_each_question(scene);
        tells_how_long_nothing_changes(scene);
    }
    reads_the_rows_of_the_run();
    keeps_what_rows_have_shown();
    reads_the_file_of_days();
    counts_a_moment_on_a_date_without_a_day();
    sees_a_day_off_that_comes_later();
    tells_symbols_apart_that_take_turns();
    keeps_its_days_from_call_to_call();
    finds_the_next_day_after_a_year();
    ends_with_time_itself();
    takes_the_days_that_a_test_lends();
    keeps_the_hours_of_the_symbol();
    return ok ? 0 : 1;
}
