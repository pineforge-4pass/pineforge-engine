#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Hours that are written by weekday have a night in front of each day, and Monday's lies on Friday's evening. Behind
// days off a date can open earlier than its weekday does: with the night in front of these days, for that is the one
// that counts for it. The run is told so by hours of its own for the date. A week and a month are made of whole trading
// days. So the week of such a date opens with that night, in the middle of the week before, and that one is over with
// its last day. A month that begins with such a date opens in the month before.
//
// The run makes these weeks and months itself, of days that are stamped at their openings and of rows of an hour. The
// hours, the dates and the prices are made up: each hour trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr char zone[] = "Asia/Dubai";  // four hours ahead of UTC all year
constexpr char hours[] = "1600F-0400,0900-1300:3456|1600F3-0400F2,0900-1300:2";

// A date by its day of June 2031, which begins on a Sunday. Day 31 is 1 July.
constexpr Stamp date(int day) { return native_calendar::native_civil_days(2031, 5, 31) + day; }
constexpr Stamp at(int day, int clock) { return (date(day) * 24 + clock - 4) * hour; }
int name(int day) {
    const auto civil = native_calendar::native_civil_date(date(day));
    return static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
}

constexpr int first_day = 2, last_day = 62;    // a Monday and a Friday, 1 August
constexpr int days_off[]{19, 20, 31, 32};      // a Thursday and a Friday, and the first two dates of July
struct Early {
    int day, ahead;  // so many days the night lies ahead of its date
    const char* hours;
};
constexpr Early early[]{{23, 5, "1600F5-0400F4,0900-1300"}, {33, 3, "1600F3-0400F2,0900-1300"}};

// A trading day, a week or a month, with the numbers of its rows.
struct Held {
    Stamp opens, closes;
    int first, last;
    Bar bar() const {
        const auto low = static_cast<double>(first), high = static_cast<double>(last);
        return {low, high, low, high, high - low + 1, opens};
    }
};

struct Data {
    std::vector<Bar> hourly, daily;
    std::vector<Held> weeks, months;
};
Data make() {
    Data data;
    int week = 0, month = 0;
    for (int day = first_day; day <= last_day; ++day) {
        const int weekday = (day - first_day) % 7;  // 0 is Monday
        bool trades = weekday < 5;
        for (const int off : days_off) trades = trades && day != off;
        if (!trades) continue;
        int ahead = weekday ? 1 : 3;
        for (const auto& one : early)
            if (one.day == day) ahead = one.ahead;
        const int first = static_cast<int>(data.hourly.size()) + 1;
        const auto trade = [&](Stamp from, Stamp to) {
            for (; from < to; from += hour) {
                const auto price = static_cast<double>(data.hourly.size() + 1);
                data.hourly.push_back({price, price, price, price, 1, from});
            }
        };
        trade(at(day - ahead, 16), at(day - ahead + 1, 4));
        trade(at(day, 9), at(day, 13));
        const Held held{at(day - ahead, 16), at(day, 13), first, static_cast<int>(data.hourly.size())};
        data.daily.push_back(held.bar());
        const auto add = [&held](std::vector<Held>& longer, bool begins) {
            if (begins) longer.push_back(held);
            longer.back().closes = held.closes;
            longer.back().last = held.last;
        };
        const int its_week = (day - first_day) / 7 + 1, its_month = name(day) / 100;
        add(data.weeks, its_week != week);
        add(data.months, its_month != month);
        week = its_week;
        month = its_month;
    }
    data.months.pop_back();  // August isn't over, and "an unfinished bar is not calculated" (docs/pages/lifecycle.md)
    return data;
}

class Chart final : public source::PineStrategyHost {
public:
    std::vector<Bar> bars;
    std::vector<Stamp> ends;

    bool play(const std::vector<Bar>& rows, const char* of, const char* timeframe) {
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        bool told = true;
        for (const int day : days_off) told = told && add_session_holiday(name(day));
        for (const auto& one : early) told = told && add_session_correction(name(one.day), one.hours);
        if (told) run(rows.data(), static_cast<int>(rows.size()), of, timeframe);
        return told && last_error().empty();
    }

private:
    void on_source_bar(const Bar& bar) override {
        bars.push_back(bar);
        ends.push_back(pine_time_close(bar.timestamp, "", "", "", session_timeframe(), zone, hours));
    }
};

bool check(const std::vector<Bar>& rows, const char* of, const char* timeframe, const std::vector<Held>& wanted) {
    const auto text = std::string(timeframe) + " made of " + of;
    Chart chart;
    if (!chart.play(rows, of, timeframe) || chart.bars.size() != wanted.size()) {
        std::cerr << "FAIL " << text << ": expected " << wanted.size() << " bars, got " << chart.bars.size() << " and '"
                  << chart.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        const auto want = wanted[i].bar(), got = chart.bars[i];
        if (got.timestamp == want.timestamp && got.open == want.open && got.high == want.high && got.low == want.low
            && got.close == want.close && got.volume == want.volume && chart.ends[i] == wanted[i].closes) continue;
        ok = false;
        std::cerr << "FAIL " << text << ", bar " << i + 1 << ": expected " << want.timestamp << " to "
                  << wanted[i].closes << " with the rows " << want.open << " to " << want.close << ", got "
                  << got.timestamp << " to " << chart.ends[i] << " with " << got.open << " to " << got.close << " and "
                  << got.volume << " in all\n";
    }
    return ok;
}
}  // namespace

int main() {
    const auto data = make();
    bool ok = true;
    ok &= check(data.daily, "1D", "1W", data.weeks);
    ok &= check(data.daily, "1D", "1M", data.months);
    ok &= check(data.hourly, "60", "1W", data.weeks);
    ok &= check(data.hourly, "60", "1M", data.months);
    return ok ? 0 : 1;
}
