#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// Behind the last bar of a file time() with a negative bars_back names the bars that come next. On a market with a
// night in front of the day the hours put the night of a Monday on Friday's evening. One such as that of corn trades
// it on Sunday's, and its rows show it (test_periods_open_on_the_mondays_evening.cpp). So the next bars are those that
// a longer file has there: over a weekend, beside a listed day off, and where the file ends in such a night. A step
// back from there is the bar before it. Inside the file no bar is missing. So there the next bar is the next one at
// hand, also where the run lists a day off and counts the missing bars by the hours (docs/pages/timeframes.md), and a
// step back from it is this one. test_step_back_over_days_off.cpp asks the same on a chart of days. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int step = 30;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
    bool sunday;                            // the evening of Monday's night, else Friday's
};
constexpr Market markets[]{{"1900-0745,0830-1320:23456", 1140, 1905, 510, 800, true},
                           {"1900-0745U0830-1320:23456", 1140, 1905, 510, 800, true},
                           {"1900-0745,0830-1320", 1140, 1905, 510, 800, true},
                           {"1500-0500,0845-1345:23456", 900, 1740, 525, 825, false},
                           {"1500-0500,0845-1345", 900, 1740, 525, 825, false}};

struct Case {
    const char* name;
    std::vector<Stamp> off;  // the days off that the run lists
    Stamp last;              // the last date of the file
    int night_rows = 0;      // how many rows it has of the night of the next one
};

// So many bars ahead, and so many back from there.
struct Asked {
    int ahead, back;
};
constexpr Asked asked[]{{1, 0}, {2, 0}, {3, 0}, {2, 1}, {3, 1}};

struct Script final : source::PineStrategyHost {
    std::vector<Stamp> opens, closes;  // on the last chart bar
    Stamp bar_opens = 0;
    std::vector<std::array<Stamp, 3>> bars;  // each chart bar, the next one from it, and the one before that one

    void on_source_bar(const Bar& bar) override {
        opens.clear();
        closes.clear();
        bar_opens = bar.timestamp;
        bars.push_back({bar.timestamp, pine_time_offset(bar.timestamp, -1, "", "", "", 0, false),
                        pine_time_offset(bar.timestamp, -1, "", "", "", 1, false)});
        for (const auto& [ahead, back] : asked) {
            opens.push_back(pine_time_offset(bar.timestamp, -ahead, "", "", "", back, false));
            closes.push_back(pine_time_offset(bar.timestamp, -ahead, "", "", "", back, true));
        }
    }
};

// A time as the month, the date and the clock, such as 4-14/1900.
std::string when(Stamp time) {
    if (is_na(time)) return "nothing";
    const auto date = native_calendar::native_civil_date(time / (1440 * minute));
    const auto of_day = time / minute % 1440;
    return std::to_string(date.month) + '-' + std::to_string(date.day) + '/'
        + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}

bool check(const Market& market, const Case& c, int chart) {
    const auto trades = [&](Stamp date) {
        return weekday(date) < 5 && std::find(c.off.begin(), c.off.end(), date) == c.off.end();
    };
    const auto night = [&](Stamp date) {
        const bool friday = weekday(date) == 0 && !market.sunday;
        return ((date - (friday ? 3 : 1)) * 1440 + market.evening) * minute;
    };
    auto next = c.last;
    do ++next;
    while (!trades(next));

    std::vector<Bar> rows;
    const auto add = [&](Stamp at) { rows.push_back({1, 1, 1, 1, 1, at}); };
    for (auto date = on(4, 8); date <= c.last; ++date) {
        if (!trades(date)) continue;
        for (int at = 0; at < market.night_end - market.evening; at += step) add(night(date) + at * minute);
        for (int at = market.opens; at < market.closes; at += step) add((date * 1440 + at) * minute);
    }
    for (int row = 0; row < c.night_rows; ++row) add(night(next) + row * step * minute);
    const Stamp first = night(next) + c.night_rows * step * minute;  // of the bars that come next

    Script script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    bool told = true;
    for (const auto date : c.off) {
        const auto civil = native_calendar::native_civil_date(date);
        told &= script.add_session_holiday(static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day));
    }
    if (told) script.run(rows.data(), static_cast<int>(rows.size()), std::to_string(step), std::to_string(chart));
    const auto name = std::string("[") + market.hours + ", " + c.name + ", chart " + std::to_string(chart)
        + ", from the bar of " + when(script.bar_opens) + "] ";
    if (!told || !script.last_error().empty() || script.opens.size() != std::size(asked)
        || script.bar_opens + chart * minute < rows.back().timestamp + step * minute) {
        std::cerr << "NOT COMPARED " << name << "expected a run up to the row of " << when(rows.back().timestamp)
                  << ", got '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t at = 0; at + 1 < script.bars.size(); ++at) {
        const auto [itself, ahead, before] = script.bars[at];
        const Stamp next_one = script.bars[at + 1][0];
        if (ahead == next_one && before == itself) continue;
        ok = false;
        std::cerr << "FAIL " << name << "inside the file, from " << when(itself) << ": expected the next bar at "
                  << when(next_one) << " and this one before it, got " << when(ahead) << " and "
                  << when(before) << '\n';
        break;  // the other weekends say the same
    }
    for (std::size_t i = 0; i < std::size(asked); ++i) {
        const Stamp opens = first + (asked[i].ahead - asked[i].back - 1) * chart * minute;
        const Stamp closes = opens + chart * minute;
        if (script.opens[i] == opens && script.closes[i] == closes) continue;
        ok = false;
        std::cerr << "FAIL " << name << asked[i].ahead << " ahead, " << asked[i].back << " back: expected "
                  << when(opens) << " to " << when(closes) << ", got " << when(script.opens[i]) << " to "
                  << when(script.closes[i]) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    const std::vector<Case> cases{
        {"a night inside the week", {}, on(4, 24)},
        {"a weekend", {}, on(4, 26)},
        {"a weekend, and the file ends in the night behind it", {}, on(4, 26), 4},
        {"a Friday off", {on(4, 26)}, on(4, 25)},
        {"a Monday off", {on(4, 29)}, on(4, 26)},
        {"a Friday and a Monday off", {on(4, 26), on(4, 29)}, on(4, 25)},
        {"a Wednesday off", {on(4, 24)}, on(4, 23)},
        {"a Thursday off, and all of the next week", {on(4, 18)}, on(4, 26)},
    };
    bool ok = true;
    for (const Market& market : markets)
        for (const Case& c : cases)
            for (const int chart : {30, 60}) ok &= check(market, c, chart);
    return ok ? 0 : 1;
}
