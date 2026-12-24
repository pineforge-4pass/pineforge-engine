#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// Behind the last bar the hours and the run's list of days off name the chart's next bars. With a night ahead of the
// day, the night in front of a day off opens the day behind it: "it opens on the trading date before its own, so
// behind a day off on the last one that traded" (docs/pages/timeframes.md). A market whose rows show the nights of
// its Mondays on Sunday's evening has each night right in front of its date
// (test_periods_open_on_the_mondays_evening.cpp). The way there makes no difference: two bars ahead and one back is
// the next bar, as one ahead is. On a daily chart a step back named the evening right in front of the date, in which
// nobody trades behind a day off. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
    bool sunday;                            // the evening of Monday's night, else Friday's
};
constexpr Market markets[]{{"1900-0745,0830-1320", 1140, 1905, 510, 800, true},
                           {"1500-0500,0845-1345", 900, 1740, 525, 825, false}};

struct Step {
    int bars_back, periods_back, bars_on;  // the last one is where both lead to
};
constexpr Step steps[]{{-1, 0, 1}, {-2, 1, 1}, {-3, 2, 1}, {-2, 0, 2}, {-3, 1, 2}};

class LastBar final : public source::PineStrategyHost {
public:
    std::vector<Stamp> read;

private:
    void on_source_bar(const Bar& bar) override {
        read.clear();
        for (const auto& step : steps)
            read.push_back(pine_time_offset(bar.timestamp, step.bars_back, "", "", "", step.periods_back, false));
    }
};

std::string when(Stamp time) {
    if (is_na(time)) return "nothing";
    const auto date = native_calendar::native_civil_date(time / (1440 * minute));
    const auto of_day = time / minute % 1440;
    return std::to_string(date.month) + '-' + std::to_string(date.day) + '/'
        + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}

bool check(const Market& market, const std::vector<Stamp>& off, Stamp last, const std::string& input) {
    const auto trades = [&](Stamp date) {
        return weekday(date) < 5 && std::find(off.begin(), off.end(), date) == off.end();
    };
    const auto night = [&](Stamp date) {
        do --date;
        while (!market.sunday && !trades(date));
        return (date * 1440 + market.evening) * minute;
    };
    std::vector<Bar> rows;
    const auto add = [&](Stamp at) { rows.push_back({1, 1, 1, 1, 1, at}); };
    for (auto date = on(4, 8); date <= last; ++date) {
        if (weekday(date) > 4) continue;
        const auto opens = night(date);
        add(opens);
        if (input == "1D") continue;
        for (int at = 30; at < market.night_end - market.evening; at += 30) add(opens + at * minute);
        for (int at = market.opens; at < market.closes; at += 30) add((date * 1440 + at) * minute);
    }
    LastBar script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    std::string name = std::string("[") + market.hours + ", rows " + input + ", the last day " + when(last * 1440 * minute);
    bool told = true;
    for (const auto date : off) {
        const auto civil = native_calendar::native_civil_date(date);
        told = told && script.add_session_holiday(static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day));
        name += ", off " + when(date * 1440 * minute);
    }
    name += "] ";
    if (told) script.run(rows.data(), static_cast<int>(rows.size()), input, "1D");
    if (!told || script.last_run_status() || !script.last_error().empty() || script.read.size() != std::size(steps)) {
        std::cerr << "NOT COMPARED " << name << "expected a run without an error, got '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < std::size(steps); ++i) {
        auto date = last;
        for (int bar = 0; bar < steps[i].bars_on; ++bar)
            do ++date;
            while (!trades(date));
        if (script.read[i] == night(date)) continue;
        ok = false;
        std::cerr << "FAIL " << name << "time(\"\", bars_back = " << steps[i].bars_back << ", timeframe_bars_back = "
                  << steps[i].periods_back << "): expected " << when(night(date)) << ", got " << when(script.read[i])
                  << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets) {
        for (const char* const input : {"30", "1D"}) {
            // No day off, over a weekend and inside a week.
            ok &= check(market, {}, on(4, 26), input);
            ok &= check(market, {}, on(4, 24), input);
            // A Friday, a Monday, both, and the three around that weekend.
            ok &= check(market, {on(4, 26)}, on(4, 25), input);
            ok &= check(market, {on(4, 29)}, on(4, 26), input);
            ok &= check(market, {on(4, 26), on(4, 29)}, on(4, 25), input);
            ok &= check(market, {on(4, 26), on(4, 29), on(4, 30)}, on(4, 25), input);
        }
    }
    return ok ? 0 : 1;
}
