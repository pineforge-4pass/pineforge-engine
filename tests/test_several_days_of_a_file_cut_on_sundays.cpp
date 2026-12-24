#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A file can cut its days at the midnight of another place, as at 16:00 by the exchange's clock. Where the market opens
// on Sunday's evening, such a file has a short day that begins on the Sunday, a date that the hours leave out. A date
// with a bar is "a day like the others", and "`2D` and longer counts take it in" (docs/pages/mtf.md). So a chart of two
// or three days that the run joins from this file counts six dates a week, anew from the first one of each year, and
// each of its bars holds the days of its own dates. The bar that begins with a Sunday does so, too, and so does the
// first one of data that begin with it. It is the same whether or not the hours name their days, with a close between
// two days and without one, and where the dates with bars count as where the hours do. The dates and the prices are
// made up: the hours count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, day_ms = 24 * hour;
constexpr int closes = 17, cut = 16;  // by the exchange's clock, which is five hours behind UTC
constexpr Stamp local(Stamp date, int at) { return date * day_ms + (at + 5) * hour; }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

// The data begin with the session of a year's first date, a Monday, a Thursday or a Wednesday. The first day of 2029's
// data is a Sunday's. The pairs of 2026 and the threes of 2025 begin with a Sunday.
struct Scene {
    int year, count;
};
constexpr Scene scenes[]{{2029, 2}, {2026, 2}, {2025, 3}};
struct Hours {
    const char* text;
    int opens;  // on the evening before the date
};
constexpr Hours markets[]{{"1800-1700", 18}, {"1800-1700:23456", 18}, {"1700-1700", 17}, {"1700-1700:23456", 17}};

// A day of the file or a bar of the chart.
struct Held {
    Stamp date;       // on which it begins
    int first, last;  // the numbers of its hours
};

std::vector<Held> days_of(Stamp first, int opens) {
    std::vector<Held> days;
    int number = 0;
    for (Stamp date = first; date < first + 40; ++date)
        for (Stamp at = local(date - 1, opens); weekday(date) < 5 && at < local(date, closes); at += hour) {
            const Stamp begins = (at - local(0, cut)) / day_ms;
            ++number;
            if (days.empty() || days.back().date != begins) days.push_back({begins, number, number});
            days.back().last = number;
        }
    return days;
}

// How many dates of its year count in front of this one: each from Monday to Friday, and each Sunday with a bar.
int dates_before(Stamp date, Stamp first_bar) {
    int count = 0;
    for (auto at = native_calendar::native_civil_days(native_calendar::native_civil_date(date).year, 1, 1); at < date;
         ++at)
        count += weekday(at) < 5 || (weekday(at) == 6 && at >= first_bar);
    return count;
}

// The bars of the chart. One that opens ahead of the data is none of them.
std::vector<Held> chart_of(const std::vector<Held>& days, int count) {
    std::vector<Held> bars;
    for (const Held& day : days) {
        if (dates_before(day.date, days.front().date) % count == 0) bars.push_back(day);
        else if (!bars.empty()) bars.back().last = day.last;
    }
    return bars;
}

struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;

private:
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

bool check(const Scene& scene, const Hours& hours, const char* type) {
    const auto chart = std::to_string(scene.count) + "D";
    const auto name = std::string(hours.text) + ", " + type + ", a chart of " + chart + " from the beginning of "
        + std::to_string(scene.year) + " on";
    const auto days = days_of(native_calendar::native_civil_days(scene.year, 1, 1), hours.opens);
    std::vector<Bar> rows;
    for (const Held& day : days) {
        const double open = day.first, close = day.last;
        rows.push_back({open, close, open, close, close - open + 1, local(day.date, cut)});
    }
    Script script;
    script.set_syminfo_timezone("Etc/GMT+5");
    script.set_syminfo_session(hours.text);
    script.set_syminfo_type(type);
    script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    // Nothing tells whether the bar that the data end with goes on.
    const auto wanted = chart_of(days, scene.count);
    const auto text = [](double first, double last) {
        return std::to_string(static_cast<int>(first)) + '-' + std::to_string(static_cast<int>(last));
    };
    for (std::size_t i = 0; i + 1 < wanted.size(); ++i) {
        const auto want = text(wanted[i].first, wanted[i].last);
        const auto got = i < script.bars.size() ? text(script.bars[i].open, script.bars[i].close) : "no bar";
        if (want == got) continue;
        std::cerr << "FAIL [" << name << "] chart bar " << i << ": expected the hours " << want << ", got " << got
                  << (script.last_error().empty() ? "" : ", '" + script.last_error() + "'") << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const Hours& hours : markets)
            for (const char* const type : {"forex", "futures"}) ok &= check(scene, hours, type);
    return ok ? 0 : 1;
}
