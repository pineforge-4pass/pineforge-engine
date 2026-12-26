#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A Friday is off and trades by day all the same, for the Monday behind it. The night ahead of the Friday doesn't
// trade. So the run is told that Monday with hours that begin on the Friday at 08:45, and there it opens: for time() of
// a day, a week and a month on each of its bars, and for time_close() of the week and the month in front of it. "On an
// intraday chart, time_close("W") gives the opening of the next week's first session, and a month closes the same way"
// (docs/pages/mtf.md). Here the Friday is the first of March, so all three open together.
//
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

const std::string hours = "1700-0600,0845-1545:23456";
const char* const told = "0845F3-1545F3,1700F3-0600F2,0845-1545";
constexpr int friday = 60, monday = 63;  // days of the year 2030, whose 60th is Friday, 1 March
constexpr int first = 49, last = 67;     // a Monday and a Friday

// A clock on a day of that year, in UTC.
constexpr Stamp at(int day, int clock) {
    return ((native_calendar::native_civil_days(2029, 12, 31) + day) * 1440 + clock / 100 * 60 + clock % 100) * 60'000;
}
constexpr bool weekend(int day) { return (day - first) % 7 > 4; }
// Where a trading date opens: on the evening of the one before it.
constexpr Stamp opens(int day) {
    if (day == monday) return at(friday, 845);
    return at((day - first) % 7 == 0 ? day - 3 : day - 1, 1700);
}

constexpr const char* units[]{"D", "W", "M"};
struct Clock {
    std::array<Stamp, std::size(units)> opens, closes;
    bool operator==(const Clock& other) const { return opens == other.opens && closes == other.closes; }
};
Clock wanted(int day) {
    const int week = day - (day - first) % 7;
    const bool february = day < friday;
    return {{opens(day), opens(week), february ? opens(32) : opens(monday)},
            {at(day, 1545), opens(week + 7), february ? opens(monday) : opens(91)}};
}
std::string written(const Clock& clock) {
    std::string text;
    for (std::size_t i = 0; i < std::size(units); ++i)
        for (const Stamp time : {clock.opens[i], clock.closes[i]}) {
            const auto minutes = (time - at(0, 0)) / 60'000;
            text += ' ' + std::to_string(minutes / 1440) + '/' + std::to_string(minutes % 1440 / 60 * 100 + minutes % 60);
        }
    return text;
}

struct Script final : source::PineStrategyHost {
    std::vector<Clock> reads;

    Script() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void on_source_bar(const Bar& bar) override {
        Clock clock{};
        for (std::size_t i = 0; i < std::size(units); ++i) {
            const auto &zone = syminfo_.timezone, &session = syminfo_.session, &chart = session_timeframe();
            clock.opens[i] = pine_time(bar.timestamp, units[i], "", "", chart, zone, session);
            clock.closes[i] = pine_time_close(bar.timestamp, units[i], "", "", chart, zone, session);
        }
        reads.push_back(clock);
    }
};
}  // namespace

int main() {
    std::vector<Bar> rows;
    std::vector<int> dates;
    const auto trade = [&](int date, int day, int clock, int count) {
        for (int i = 0; i < count; ++i) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at(day, clock) + i * Stamp{3'600'000}});
            dates.push_back(date);
        }
    };
    for (int day = first; day <= last; ++day) {
        if (weekend(day) || day == friday) continue;
        if (day == monday) trade(day, friday, 845, 7);
        trade(day, (day - first) % 7 == 0 ? day - 3 : day - 1, 1700, 13);
        trade(day, day, 845, 7);
    }
    bool ok = true;
    for (const bool live : {false, true}) {
        Script script;
        const bool ready = script.add_session_holiday(20300301) && script.add_session_correction(20300304, told);
        if (live) {
            std::size_t taken = 25;
            if (script.stream_begin(rows.data(), static_cast<int>(taken), "60", "60"))
                while (taken < rows.size() && script.stream_push_bar(rows[taken])) ++taken;
        } else {
            script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
        }
        const std::string name = live ? "a live run" : "a finished run";
        if (!ready || !script.last_error().empty() || script.reads.size() != rows.size()) {
            std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars, got " << script.reads.size()
                      << ", '" << script.last_error() << "'\n";
            ok = false;
            continue;
        }
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto want = wanted(dates[i]);
            if (script.reads[i] == want) continue;
            std::cerr << "FAIL " << name << ", row " << i << " of day " << dates[i]
                      << ": expected the opening and the close of D, W and M (day/clock)" << written(want) << ", got"
                      << written(script.reads[i]) << '\n';
            ok = false;
            break;
        }
    }
    return ok ? 0 : 1;
}
