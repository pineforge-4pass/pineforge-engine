#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/shown_by_rows.hpp"
#include "../src/trading_on_date.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Has a chart early and late trading, how long does it go on behind the close, and does a date mostly end with a row
// there? Where nobody tells it the rows do (shown_beside_hours in src/shown_by_rows.hpp). A finished run looks at the
// first thirty dates together, a live one at those that it has. A row that ends by the opening shows such trading, and
// so does one an hour or more behind the close. Nearer to the close it can be an odd print. A short day that was named
// has its late trading sooner.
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

// The rows of one date, from one clock up to another.
struct Rows {
    int day, from, until;
};
// What they show of all dates: early and late trading (never, once, often), how long two dates have gone on behind the
// close, and how far behind it the last row opens on most of them. All in minutes, and -1 for none. And whether most of
// them have a row by itself at the close.
struct Shown {
    const char* trading;
    int late, last_row;
    bool print = false;
    bool operator==(const Shown& other) const {
        return std::string(trading) == other.trading && late == other.late && last_row == other.last_row
            && print == other.print;
    }
};
constexpr Shown nothing{"never", 0, -1};
struct Asked {
    int day;
    Shown finished, live;
};
struct Scene {
    const char* name;
    const char* hours;
    int width;      // of a row, in minutes
    int last_day;   // of the rows
    Rows every;     // weekday from the 1st on
    std::vector<Rows> others;
    std::vector<Asked> asked;
    const char* extended_hours = "0400-2000";
    int short_day = 0;  // named, from 9:30 to 13:00
    int evening = 0;    // from this clock up to 23:00 there are rows, too
    bool on_fridays = true;
};

const std::vector<Scene> scenes{
    // The first date of a live run has its own rows, for no other one lies before it.
    {"late trading on every date", "0930-1600", 15, 12, {0, 930, 2000}, {},
     {{1, {"often", 240, 225}, {"often", 0, -1}}, {2, {"often", 240, 225}, {"often", 0, -1}},
      {12, {"often", 240, 225}, {"often", 240, 225}}}},
    {"the regular hours alone", "0930-1600", 15, 12, {0, 930, 1600}, {},
     {{1, nothing, nothing}, {2, nothing, nothing}, {12, nothing, nothing}}},
    {"a print at every close", "0930-1600", 15, 12, {0, 930, 1615}, {},
     {{2, {"never", 0, 0, true}, nothing}, {12, {"never", 0, 0, true}, {"never", 0, 0, true}}}},
    // The row at 22:45 stands apart behind the print, so both are there on every date.
    {"a print at every close and a row by itself late in the evening", "0930-1600", 15, 12, {0, 930, 1615}, {},
     {{2, {"never", 420, 405, true}, nothing}, {12, {"never", 420, 405, true}, {"never", 420, 405, true}}}, "0400-2000",
     0, 2245},
    {"a late print on three dates", "0930-1600", 15, 45, {0, 930, 1600},
     {{3, 930, 1630}, {4, 930, 1630}, {24, 930, 1630}},
     {{2, {"never", 30, -1}, nothing}, {45, {"never", 30, -1}, {"never", 30, -1}}}},
    // Thirty dates know of one, and a live run on the 5th knows four of them. By the 61st it is as rare there.
    {"one evening", "0930-1600", 15, 61, {0, 930, 1600}, {{4, 930, 1800}},
     {{5, {"once", 0, -1}, {"often", 0, -1}}, {61, {"once", 0, -1}, {"once", 0, -1}}}},
    // Up to forty dates two are one in twenty.
    {"two evenings", "0930-1600", 15, 61, {0, 930, 1600}, {{4, 930, 1800}, {5, 930, 1800}},
     {{1, {"often", 120, -1}, nothing}, {61, {"once", 120, -1}, {"once", 120, -1}}}},
    // The live run learns it with the early row of the 2nd. A quarter of an hour ahead of the opening is enough.
    {"a thin share with early rows alone", "0930-1600", 15, 31, {0, 930, 1600}, {{2, 915, 1600}, {9, 915, 1600}},
     {{1, {"often", 0, -1}, nothing}, {2, {"often", 0, -1}, {"often", 0, -1}},
      {31, {"often", 0, -1}, {"often", 0, -1}}}},
    {"rows of two hours, and the first one reaches the opening", "0930-1600", 120, 12, {0, 800, 1600}, {},
     {{2, nothing, nothing}, {12, nothing, nothing}}},
    // Behind their end nothing counts as late trading. But the date ends there.
    {"told hours that end soon behind the close", "0930-1600", 15, 12, {0, 930, 1900}, {},
     {{12, {"never", 180, 165}, {"never", 180, 165}}}, "0900-1630"},
    // 13:00 to 17:00 lasts as long as 16:00 to 20:00.
    {"a short day that was named", "0930-1600", 15, 12, {0, 930, 2000}, {{2, 930, 1700}},
     {{12, {"often", 240, 225}, {"often", 240, 225}}}, "0400-2000", 2},
    // From 15:00 on the next day trades. At 13:45 there is a print.
    {"hours with a night", "1500-0500,0930-1345", 15, 12, {0, 930, 1400}, {},
     {{2, {"never", 0, 0, true}, nothing}, {12, {"never", 0, 0, true}, {"never", 0, 0, true}}}, "0400-2000", 0, 1500},
    // Round the clock the next day opens at the close, so only behind a Friday's can a print stand. The third one tells
    // a live run that the fourth will come.
    {"round the clock, a print at each Friday's close", "1700-1700:23456", 60, 26, {0, 0, 1700},
     {{5, 0, 1800}, {12, 0, 1800}, {19, 0, 1800}, {26, 0, 1800}},
     {{19, {"never", 0, 0, true}, nothing}, {26, {"never", 0, 0, true}, {"never", 0, 0, true}}}, "0400-2000", 0, 1700,
     false},
};

std::vector<Bar> rows_of(const Scene& scene) {
    std::vector<Bar> rows;
    const auto add = [&](Stamp from, Stamp until) {
        for (auto ms = from; ms < until; ms += scene.width * minute) rows.push_back({1, 1, 1, 1, 1, ms});
    };
    for (int day = 1; day <= scene.last_day; ++day) {
        if ((day - 1) % 7 > 4) continue;
        auto its = scene.every;
        for (const auto& other : scene.others)
            if (other.day == day) its = other;
        add(at(day, its.from), at(day, its.until));
        if (scene.evening && (scene.on_fridays || (day - 1) % 7 != 4)) add(at(day, scene.evening), at(day, 2300));
    }
    return rows;
}

bool ok = true;

void shows_what_the_rows_have(const Scene& scene) {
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
        const auto hold = [&](const Asked& asked, const char* how) {
            const auto on = internal::trading_on_date(at(asked.day, 0), zone, scene.hours, scene.extended_hours);
            const auto got = internal::shown_beside_hours(before_january + asked.day, on ? &*on : nullptr, zone,
                                                          scene.hours, scene.extended_hours);
            const Shown shown{got.often ? "often" : got.once ? "once" : "never", static_cast<int>(got.late / minute),
                              got.last_row ? static_cast<int>(got.last_row->opens / minute) : -1, got.print};
            const auto& right = live ? asked.live : asked.finished;
            const bool lasts = !got.last_row || got.last_row->ends == got.last_row->opens + scene.width * minute;
            if (shown == right && lasts) return;
            ok = false;
            std::cerr << "FAIL " << scene.name << (live ? ", live, day " : ", day ") << asked.day << how
                      << ": expected " << right.trading << ' ' << right.late << ' ' << right.last_row
                      << (right.print ? " print" : "") << ", got " << shown.trading << ' ' << shown.late << ' '
                      << shown.last_row << (shown.print ? " print" : "")
                      << (lasts ? "" : ", a row of another length") << '\n';
        };
        for (const auto& asked : scene.asked) {
            for (; next < rows.size() && rows[next].timestamp < at(asked.day, 1200); ++next)
                of_run.note(rows[next].timestamp, zone, scene.hours);
            hold(asked, "");
            hold(asked, ", asked again");
        }
        hold(scene.asked.front(), ", back again");
    }
}

// A chart asks for one date after the other, and a request that a script makes while it runs asks for an earlier one in
// between, on every bar. Over ten years nobody can count all dates for each of them. So the rows of a date are read
// once: when they change here behind the count, no answer does.
void counts_each_date_once() {
    const Scene regular{"counted once", "0930-1600", 15, 87, {0, 930, 1600}, {}, {}};
    auto rows = rows_of(regular);
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = regular.hours;
    internal::RowsOfRun of_run;
    of_run.take_history(rows.data(), rows.size(), regular.width * minute);
    const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol, nullptr, nullptr, nullptr, nullptr, nullptr,
                                               nullptr, false, nullptr, &of_run);
    const auto shows_none = [&](int day, const char* when) {
        const auto on = internal::trading_on_date(at(day, 0), zone, regular.hours, regular.extended_hours);
        if (!internal::shown_beside_hours(before_january + day, &*on, zone, regular.hours, regular.extended_hours).once)
            return;
        ok = false;
        std::cerr << "FAIL " << regular.name << ", day " << day << when << ": expected no late trading, got some\n";
    };
    shows_none(86, "");
    // The last row of each date up to the 81st goes to 17:00, and that is late trading.
    for (std::size_t i = 0; rows[i].timestamp < at(82, 0); ++i)
        if (rows[i + 1].timestamp - rows[i].timestamp > 60 * minute) rows[i].timestamp += 75 * minute;
    for (const int day : {85, 86, 3, 86}) shows_none(day, ", with other rows behind the count");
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
    for (const auto& [ms, row] : right) {
        const auto got = internal::next_row(ms, zone, symbol.session).value_or(0);
        if (got == row) continue;
        ok = false;
        std::cerr << "FAIL the next row from minute " << (ms - at(1, 0)) / minute << " on: expected " << row
                  << ", got " << got << '\n';
    }
}
}  // namespace

int main() {
    for (const auto& scene : scenes) shows_what_the_rows_have(scene);
    counts_each_date_once();
    finds_the_next_row_of_a_history();
    return ok ? 0 : 1;
}
