#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/timezone.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// With a list of all trading days, bars of several days are counted from the first listed day of each year, and the run
// looks for that day anew with each of these bars. A list of forty years holds most of its days far away from the bar,
// and to ask the zone's clock about them costs far more than to compare two times. So a year of such questions reads
// the clock a few times, however long the list is. The bars are those that somebody finds who counts through the list
// day by day, wherever the zone lies, also on hours that end with midnight. The dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Scope = tz_util::ZoneRestoreScope;

constexpr Stamp minute = 60'000;

struct Zone {
    const char* name;
    int behind_utc;     // in minutes; New York's summer time is left out, and every day keeps its date
    int opens, closes;  // in minutes from midnight of the date
};
constexpr Zone zones[]{{"America/New_York", 300, 570, 960},     {"Etc/GMT+12", 720, 570, 960},
                       {"Etc/GMT+12", 720, 0, 1440},            {"Pacific/Kiritimati", -840, 570, 960},
                       {"Pacific/Kiritimati", -840, 0, 1440},   {"Asia/Tokyo", -540, 540, 900},
                       {"UTC", 0, 0, 1440}};

struct Day {
    Stamp date;
    int year;
};

// The weekdays from the December ahead of these years to the last of them.
std::vector<Day> weekdays(int first_year, int last_year) {
    std::vector<Day> days;
    const auto end = native_calendar::native_civil_days(last_year + 1, 1, 1);
    for (auto date = native_calendar::native_civil_days(first_year - 1, 12, 1); date < end; ++date)
        if ((date + 3) % 7 < 5) days.push_back({date, static_cast<int>(native_calendar::native_civil_date(date).year)});
    return days;
}

SessionDates listed(const std::vector<Day>& days, const Zone& zone) {
    SessionDates::Values out;
    for (const auto& day : days) {
        const auto midnight = (day.date * 1440 + zone.behind_utc) * minute;
        out.emplace_back(midnight + zone.opens * minute, midnight + zone.closes * minute);
    }
    return SessionDates(std::move(out));
}

int failures = 0;

// Each bar of `count` days against the count through the list. The first year begins inside the list and has no count,
// and nobody knows where a bar ends that the end of the list cuts short.
void same_bars(const Zone& zone, int count) {
    const auto days = weekdays(2024, 2027);
    const auto dates = listed(days, zone);
    const auto frame = native_calendar::parse_timeframe(std::to_string(count) + "D");
    for (std::size_t i = 0; i < days.size(); ++i) {
        const auto same_year = [&](const Day& day) { return day.year == days[i].year; };
        const auto first_of_year = static_cast<std::size_t>(
            std::find_if(days.begin(), days.end(), same_year) - days.begin());
        const auto first = i - (i - first_of_year) % static_cast<std::size_t>(count);
        const auto whole = first + static_cast<std::size_t>(count);
        auto end = first + 1;  // behind the bar's last day
        while (end < days.size() && end < whole && same_year(days[end])) ++end;
        const bool cut = end == days.size() && end < whole;
        const bool counted = days[i].year > 2023 && !cut;
        const auto got = dated_period(dates, dates[i].first, *frame, zone.name, "0930-1600");
        if (got.has_value() == counted
            && (!got || (got->open == dates[first].first && got->close == dates[end - 1].second))) continue;
        std::cerr << "FAIL " << zone.name << ", hours to minute " << zone.closes << ", " << count << "D, listed day "
                  << i << ": expected " << (counted ? "days " : "no bar, not days ") << first << " to " << end - 1
                  << ", got ";
        if (got) std::cerr << got->open << " to " << got->close << '\n';
        else std::cerr << "none\n";
        ++failures;
        return;
    }
}

// How often a year of bars of two days reads the clock.
std::uint64_t clocks(int years) {
    const auto dates = listed(weekdays(2027 - years, 2027), zones[0]);
    const auto frame = native_calendar::parse_timeframe("2D");
    const auto before = Scope::clocks_read_for_test;
    int found = 0;
    for (auto i = dates.size() - 400; i < dates.size() - 140; ++i)
        found += dated_period(dates, dates[i].first, *frame, zones[0].name, "0930-1600").has_value();
    if (found != 260) {
        std::cerr << "NOT COMPARED: expected 260 bars on a list of " << years << " years, got " << found << '\n';
        ++failures;
    }
    return Scope::clocks_read_for_test - before;
}
}  // namespace

int main() {
    for (const auto& zone : zones)
        for (const int count : {2, 3, 5}) same_bars(zone, count);
    for (const int years : {4, 40}) {
        const auto read = clocks(years);
        const bool ok = read <= 60;
        (ok ? std::cout : std::cerr) << (ok ? "" : "FAIL ") << "a list of " << years << " years: 260 questions read "
                                     << "the zone's clock " << read << " times, expected 60 at most\n";
        failures += !ok;
    }
    return failures ? 1 : 0;
}
