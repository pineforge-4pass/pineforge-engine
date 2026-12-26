#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/shown_by_rows.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Has a chart late trading, and how long does it go on behind the close? Where nobody tells it the rows do
// (late_trading_shown in src/shown_by_rows.hpp). They speak for the dates behind them, so a live run hears the same as
// its own finished run. An odd row says nothing, neither that there is late trading nor how long it lasts, and the
// print at the close is no trading behind it. A short day that was named has its late trading sooner.
//
// next_row() tells a chart where a day ended that nobody named. Only a history has such a row.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr char zone[] = "Asia/Kuala_Lumpur";  // eight hours ahead of UTC all year
constexpr Stamp minute = 60'000;
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);  // the 1st is a Monday

// A clock on a day of January 2029, or behind it: the 32nd is the first of February.
constexpr Stamp at(int day, int clock) {
    return ((before_january + day) * 1440 + clock / 100 * 60 + clock % 100 - 480) * minute;
}
std::int32_t yyyymmdd(int day) {
    const auto civil = native_calendar::native_civil_date(before_january + day);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

// The weekdays from the 1st on have rows from 9:30 up to the close, and these up to another clock.
struct Until {
    int day, clock;
};
struct Asked {
    int day, minutes;  // how long its late trading lasts
};
struct Scene {
    const char* name;
    const char* hours;
    int width;     // of a row, in minutes
    int last_day;  // of the rows
    int every_day;  // up to this clock
    std::vector<Until> others;
    std::vector<Asked> asked;
    int short_day = 0;  // named, from 9:30 to 13:00
    int evening = 0;    // from this clock up to 23:00 there are rows, too
};

const std::vector<Scene> scenes{
    // The first date has its own rows, for no other one lies before it.
    {"late trading on every date", "0930-1600", 15, 12, 2000, {}, {{1, 240}, {2, 240}, {12, 240}}},
    {"the regular hours alone", "0930-1600", 15, 12, 1600, {}, {{1, 0}, {2, 0}, {12, 0}}},
    {"an odd row on one date", "0930-1600", 5, 19, 1600, {{4, 1610}}, {{4, 0}, {5, 0}, {19, 0}}},
    // Two of 22 dates are fewer than one in ten. Two of 19 are more.
    {"an odd row on two dates of a month", "0930-1600", 5, 31, 1600, {{4, 1610}, {25, 1615}}, {{26, 10}, {31, 0}}},
    // A thin share: every third date trades behind the close, and only two of them up to 20:00.
    {"a thin share", "0930-1600", 15, 31, 1600, {{3, 1745}, {8, 2000}, {11, 1815}, {16, 2000}, {19, 1700}},
     {{4, 0}, {9, 105}, {12, 135}, {17, 240}, {31, 240}}},
    {"the same with a single row at 20:15", "0930-1600", 15, 31, 1600,
     {{3, 1745}, {8, 2000}, {11, 1815}, {16, 2000}, {19, 1700}, {22, 2030}}, {{23, 240}, {31, 240}}},
    {"a print at every close", "0930-1600", 15, 12, 1615, {}, {{1, 0}, {2, 0}, {12, 0}}},
    // 13:00 to 17:00 lasts as long as 16:00 to 20:00.
    {"a short day that was named", "0930-1600", 15, 12, 2000, {{2, 1700}}, {{2, 240}, {3, 240}, {12, 240}}, 2},
    {"a short day that nobody named", "0930-1600", 15, 12, 2000, {{2, 1700}}, {{2, 240}, {3, 60}, {4, 240}}},
    // From 15:00 on the next day trades.
    {"hours with a night", "1500-0500,0930-1345", 15, 12, 1345, {}, {{2, 0}, {12, 0}}, 0, 1500},
};

std::vector<Bar> rows_of(const Scene& scene) {
    std::vector<Bar> rows;
    const auto add = [&](Stamp from, Stamp until) {
        for (auto ms = from; ms < until; ms += scene.width * minute) rows.push_back({1, 1, 1, 1, 1, ms});
    };
    for (int day = 1; day <= scene.last_day; ++day) {
        if ((day - 1) % 7 > 4) continue;
        int until = scene.every_day;
        for (const auto& other : scene.others)
            if (other.day == day) until = other.clock;
        add(at(day, 930), at(day, until));
        if (scene.evening) add(at(day, scene.evening), at(day, 2300));
    }
    return rows;
}

bool ok = true;
void hold(const std::string& what, Stamp got, Stamp expected) {
    if (got == expected) return;
    ok = false;
    std::cerr << "FAIL " << what << ": expected " << expected << ", got " << got << '\n';
}

void lasts_as_long_as_the_rows_have_shown(const Scene& scene) {
    const auto rows = rows_of(scene);
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = scene.hours;
    if (scene.short_day) symbol.session_corrections.push_back({yyyymmdd(scene.short_day), "0930-1300"});
    // A finished run has all rows at once. A live one has the first date, and then each date has those before it.
    for (const bool live : {false, true}) {
        internal::RowsOfRun of_run;
        std::size_t next = rows.size();
        if (live)
            for (next = 0; rows[next].timestamp < at(2, 0);) ++next;
        of_run.take_history(rows.data(), next, scene.width * minute);
        const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol, nullptr, nullptr, nullptr, nullptr,
                                                   nullptr, nullptr, false, nullptr, &of_run);
        for (const auto& [day, minutes] : scene.asked) {
            for (; next < rows.size() && rows[next].timestamp < at(day, 1200); ++next)
                of_run.note(rows[next].timestamp, zone, scene.hours);
            const auto name = std::string(scene.name) + (live ? ", live, day " : ", day ") + std::to_string(day);
            const auto shown = [&, date = before_january + day] {
                return internal::late_trading_shown(date, zone, scene.hours) / minute;
            };
            hold(name, shown(), minutes);
            hold(name + ", asked again", shown(), minutes);
        }
        // Somebody can ask for an earlier date once more.
        const auto& [day, minutes] = scene.asked.front();
        hold(std::string(scene.name) + ", back again",
             internal::late_trading_shown(before_january + day, zone, scene.hours) / minute, minutes);
    }
}

void finds_the_next_row_of_a_history() {
    const std::vector<Bar> rows{{1, 1, 1, 1, 1, at(1, 930)}, {1, 1, 1, 1, 1, at(1, 945)}, {1, 1, 1, 1, 1, at(2, 930)}};
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = "0930-1600";
    internal::RowsOfRun of_run;
    of_run.take_history(rows.data(), rows.size(), 15 * minute);
    of_run.note(at(2, 945), zone, symbol.session);
    const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol, nullptr, nullptr, nullptr, nullptr, nullptr,
                                               nullptr, false, nullptr, &of_run);
    const std::vector<std::pair<Stamp, Stamp>> right{{at(1, 0), at(1, 930)},     {at(1, 930), at(1, 930)},
                                                     {at(1, 931), at(1, 945)},   {at(1, 1000), at(2, 930)},
                                                     {at(1, 930), at(1, 930)},   {at(2, 930), at(2, 930)},
                                                     {at(2, 945), Stamp{0}}};  // a live row is none
    for (const auto& [ms, row] : right)
        hold("the next row from minute " + std::to_string((ms - at(1, 0)) / minute) + " on",
             internal::next_row(ms, zone, symbol.session).value_or(0), row);
}
}  // namespace

int main() {
    for (const auto& scene : scenes) lasts_as_long_as_the_rows_have_shown(scene);
    finds_the_next_row_of_a_history();
    return ok ? 0 : 1;
}
