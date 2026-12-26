#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/bar_of_date.hpp"
#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Which bar of a daily file holds what trades on a date? The list of trading days asks it in one place
// (src/bar_of_date.hpp), and two dates with the same bar are one day for it. Here the exchange has joined Wednesday,
// the 24th, with the Thursday behind it, in a file that stamps its bars in each of the four ways. A Saturday's trading
// is Monday's. Nothing is told ahead of the first bar and behind the last one. The hours and the dates are made up.

namespace {
using namespace pineforge;
using internal::DaysOnFile;
using internal::RowStamps;
using Stamp = std::int64_t;

constexpr char zone[] = "America/New_York";  // five hours behind UTC in all of January
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);  // the 1st is a Monday

// A clock on a day of January 2029, such as 1830.
constexpr Stamp at(int day, int clock) {
    return ((before_january + day) * 1440 + clock / 100 * 60 + clock % 100 + 300) * 60'000;
}

struct Clock {
    int day, clock;
};
DaysOnFile stamped(RowStamps how, const std::vector<Clock>& clocks) {
    std::vector<Stamp> stamps;
    for (const auto& one : clocks) stamps.push_back(at(one.day, one.clock));
    DaysOnFile file;
    file.stamps = std::make_shared<const internal::PeriodStamps>(std::move(stamps));
    file.how = how;
    return file;
}
DaysOnFile dated(const std::vector<int>& days) {
    std::vector<Stamp> dates;
    for (const int day : days) dates.push_back(before_january + day);
    DaysOnFile file;
    file.stamps = std::make_shared<const internal::PeriodStamps>(std::move(dates));
    file.dates = true;
    return file;
}
DaysOnFile with_rows_from(DaysOnFile file, Stamp from) {
    file.rows_from = from;
    return file;
}
DaysOnFile with_prices(DaysOnFile file, bool next_one_holds_it) {
    file.not_in_front = {{before_january + 25, next_one_holds_it}};
    return file;
}

constexpr int none = -1;
struct Ask {
    int day;                     // of January
    std::optional<bool> by_day;  // whether rows show that it trades by day
    int bar;
    bool opens_here = false;
};
struct Scene {
    const char* name;
    std::string windows;  // of the hours, which name Monday to Friday
    std::vector<DaysOnFile> files;
    std::vector<Ask> asks;
    const char* kind = "regular";
};

const std::optional<bool> unknown;
const std::string evenings = "1800-1700", early_and_late = "0400-2000";
const auto openings = stamped(RowStamps::plain, {{21, 1800}, {22, 1800}, {23, 1800}, {25, 1800}, {28, 1800}});
const auto regular = stamped(RowStamps::plain, {{22, 930}, {23, 930}, {25, 930}, {26, 930}});
const auto regular_closes = stamped(RowStamps::own_close, {{22, 1600}, {23, 1600}, {25, 1600}, {26, 1600}});

const std::vector<Scene> scenes{
    {"with dates", evenings, {dated({22, 23, 25, 26, 29})},
     {{19, true, none}, {22, true, 0}, {23, true, 1}, {24, true, 2}, {25, true, 2}, {26, true, 3}, {27, false, 4},
      {29, true, 4}, {30, true, none}}},
    // Friday, the 26th, ends early.
    {"where they end", evenings,
     {stamped(RowStamps::own_close, {{22, 1700}, {23, 1700}, {25, 1700}, {26, 1200}, {29, 1700}})},
     {{19, true, none}, {22, true, 0}, {23, true, 1}, {24, true, 2}, {25, true, 2}, {26, true, 3}, {27, false, 4},
      {29, true, 4}, {30, true, none}}},
    {"at the close in front", evenings,
     {stamped(RowStamps::last_close, {{19, 1700}, {22, 1700}, {23, 1700}, {25, 1700}, {26, 1700}})},
     {{19, true, none}, {22, true, 0}, {23, true, 1}, {24, true, 2}, {25, true, 2}, {26, true, 3}, {27, false, 4},
      {29, true, 4}, {30, true, none}}},
    {"where they open", evenings, {openings},
     {{19, true, none}, {22, true, 0, true}, {23, true, 1, true}, {24, true, 2, true}, {25, true, 2}, {25, false, 3},
      {25, unknown, none}, {26, true, 3, true}, {27, false, 4}, {29, true, 4, true}, {30, true, none}}},
    {"where they open, and the rows are still to come", evenings, {with_rows_from(openings, at(25, 0))},
     {{25, unknown, 2}}},
    {"where they open, and the rows begin later", evenings, {with_rows_from(openings, at(25, 1700))},
     {{25, unknown, none}}},
    {"where they open, and the bar of the 25th is lost", evenings, {with_prices(openings, false)},
     {{24, true, 2, true}, {25, true, none}, {25, false, 3}}},
    {"where they open, and the next bar begins with the 25th", evenings, {with_prices(openings, true)},
     {{24, true, 2, true}, {25, true, 3}, {26, true, 3, true}}},
    // Such a file has the regular hours alone, so the 24th can have traded outside them.
    {"beside early and late trading", early_and_late, {regular},
     {{22, true, 0, true}, {24, true, none}, {24, false, none}, {25, true, 2, true}}, "extended"},
    {"where they end, beside early and late trading", early_and_late, {regular_closes},
     {{23, true, 1}, {24, true, none}, {25, true, 2}}, "extended"},
    // The bars of the second one are counted behind those of the first.
    {"two files", evenings, {dated({22, 23, 25}), openings},
     {{25, true, 2}, {26, true, 6, true}, {29, true, 7, true}, {30, true, none}}},
    {"no file", evenings, {}, {{25, true, none}}},
};

bool ok = true;
void hold(const std::string& name, const std::optional<internal::BarOfDate>& got, const Ask& right) {
    const auto text = [](bool has, std::size_t bar, bool opens_here) {
        return !has ? std::string("none") : "bar " + std::to_string(bar) + (opens_here ? ", opening there" : "");
    };
    const auto told = text(got.has_value(), got ? got->bar : 0, got && got->opens_here);
    const auto expected = text(right.bar != none, static_cast<std::size_t>(right.bar), right.opens_here);
    if (told == expected) return;
    ok = false;
    std::cerr << "FAIL " << name << ", January " << right.day << ": expected " << expected << ", got " << told << '\n';
}

// What the list asks for a date: with the day that the hours make of it, whatever weekday it is.
std::optional<internal::BarOfDate> ask(const Ask& of, const std::string& windows) {
    const auto date = before_january + of.day;
    const auto hours = windows + ":23456";
    const auto made = [&] {
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        return std::pair(internal::trading_day_of(date, zone, windows + ":1234567").value(),
                         internal::trading_day_before(date, zone, hours).value().closes);
    }();
    return internal::bar_of_date(made.first, made.second, of.by_day, zone, hours);
}

void check(const Scene& scene) {
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = scene.windows + ":23456";
    symbol.session_kind = scene.kind;
    internal::EarlyOpenings shown;
    for (const auto& file : scene.files) shown.days_on_file.push_back(std::make_shared<const DaysOnFile>(file));
    const internal::TradingCalendarScope run(nullptr, nullptr, &symbol, &shown);
    for (const auto& one : scene.asks) hold(scene.name, ask(one, scene.windows), one);
}

// Outside of a run days that somebody has put in force answer for their own hours, and not where the hours are asked
// for alone.
void reads_days_without_a_run() {
    NativeDayPartition days;
    days.tz = zone;
    days.session = evenings + ":23456";
    days.stamps = *openings.stamps;
    const NativeDayPartitionScope scope(&days);
    hold("days without a run", ask({25, unknown, 2}, evenings), {25, unknown, 2});
    hold("days of other hours", ask({25, true, none}, "1900-1700"), {25, true, none});
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    hold("the hours alone", ask({25, true, none}, evenings), {25, true, none});
}

// What was kept for a file has another mark as soon as anything in the file is another one, also in the same place.
// Within a call of the engine that is a bar more, as a live chart of days gets it.
void marks_another_file() {
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = evenings + ":23456";
    const auto stamps = std::make_shared<internal::PeriodStamps>();
    const auto file = std::make_shared<DaysOnFile>();
    file->stamps = stamps;
    internal::EarlyOpenings shown;
    shown.days_on_file.push_back(file);
    const internal::TradingCalendarScope run(nullptr, nullptr, &symbol, &shown);
    std::optional<std::uint64_t> before;
    const auto look = [&](const char* change) {
        const auto now = internal::bar_of_date_mark(symbol.timezone, symbol.session);
        const auto again = internal::bar_of_date_mark(symbol.timezone, symbol.session);
        if (now == again && before != now) return void(before = now);
        ok = false;
        std::cerr << "FAIL the mark with " << change << ": expected another one than before, " << before.value_or(0)
                  << ", and twice the same, got " << now << " and " << again << '\n';
    };
    *stamps = *openings.stamps;
    look("five bars");
    *stamps = std::vector<Stamp>{at(21, 1800), at(22, 1800), at(24, 1800), at(25, 1800), at(28, 1800)};
    look("one of them stamped a day later");
    file->how = RowStamps::own_close;
    look("another way of stamping");
    file->dates = true;
    look("dates");
    file->rows_from = at(25, 0);
    look("rows from another day on");
    file->not_in_front = {{before_january + 25, false}};
    look("a lost bar");
    file->not_in_front = {{before_january + 25, true}};
    look("one that the next bar holds");
    const tz_util::ZoneRestoreScope call;  // as in a run
    look("a call of the engine");
    stamps->push_back(at(29, 1800));
    look("a bar more in it");
}
}  // namespace

int main() {
    for (const auto& scene : scenes) check(scene);
    reads_days_without_a_run();
    marks_another_file();
    return ok ? 0 : 1;
}
