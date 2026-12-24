#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The chart's own weeks or months are handed in beside its days, and the requests read a finer feed. "A week or a month
// that you hand in can have any stamp inside the first day that the file has for it, such as midnight of its date, or
// the evening on which the market opens it" (docs/pages/mtf.md). In these markets the night of a Monday trades on
// Friday's evening. If the first date of a week or a month is a day off, that night belongs to the date behind it, and
// if the Friday ahead of a month is off, Thursday's evening does. By the hours the days of these nights are over before
// the midnight with which the bar comes in. A list of all trading days says where they end, but for one scene, in which
// nobody has told the run. "The bar opens then, and `time` says so" (the same page). So each chart bar opens with its
// night and reads the last row of its own dates, and none from behind them. The dates and the prices are made up: the
// rows of the feed count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000;
constexpr Stamp date_of(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }

struct Market {
    const char *hours, *zone;
    int ahead;  // of UTC, in minutes, as the next four count from the midnight of a date
    int night, night_ends, day, day_ends;
    int row_minutes;
};
constexpr Market weekly{"1500-0500,0845-1345", "Asia/Taipei", 480, 900, 1740, 525, 825, 60};
constexpr Market monthly{"1700-0100,0900-1500:23456", "UTC", 0, 1020, 1500, 540, 900, 30};

struct Scene {
    const char* name;
    const Market& market;
    bool of_months, listed;
    Stamp first, last, off;  // the dates of the data, the first one a Monday, and the weekday off
};
constexpr Scene scenes[]{
    {"weeks, a Monday off", weekly, false, true, date_of(1, 7), date_of(2, 8), date_of(1, 14)},
    {"weeks, a Monday off that nobody told", weekly, false, false, date_of(1, 7), date_of(2, 8), date_of(1, 14)},
    {"weeks, the last Monday off", weekly, false, true, date_of(1, 7), date_of(2, 8), date_of(2, 4)},
    {"months, the Friday ahead of one off", monthly, true, true, date_of(5, 20), date_of(9, 13), date_of(6, 28)},
    {"months, the first Monday of one off", monthly, true, true, date_of(5, 20), date_of(9, 13), date_of(7, 1)},
};

struct Chart {
    Bar bar;
    Stamp date;  // its first one
    int last;    // the number of its last row
};
struct Data {
    std::vector<Bar> days, feed;
    std::vector<Chart> chart;
    SessionDates list;
};
Data data_of(const Scene& scene) {
    Data out;
    const Market& market = scene.market;
    const auto at = [&](Stamp date, int minutes) { return (date * 1440 + minutes - market.ahead) * minute; };
    Stamp before = scene.first - 3, held = -1;
    for (Stamp date = scene.first; date <= scene.last; ++date) {
        if ((date - scene.first) % 7 >= 5 || date == scene.off) continue;
        const double first = static_cast<double>(out.feed.size() + 1);
        const auto trade = [&](Stamp on, int from, int until) {
            for (int minutes = from; minutes < until; minutes += market.row_minutes) {
                const double number = static_cast<double>(out.feed.size() + 1);
                out.feed.push_back({number, number, number, number, 1, at(on, minutes)});
            }
        };
        const Stamp opens = at(before, market.night);
        trade(before, market.night, market.night_ends);
        trade(date, market.day, market.day_ends);
        const double last = static_cast<double>(out.feed.size());
        const Bar day{first, last, first, last, last - first + 1, opens};
        out.days.push_back(day);
        out.list.emplace_back(opens, at(date, market.day_ends));
        const Stamp period = scene.of_months ? native_calendar::native_civil_date(date).month
                                             : (date - scene.first) / 7;
        if (std::exchange(held, period) != period) out.chart.push_back({day, date, 0});
        Bar& bar = out.chart.back().bar;
        bar.high = bar.close = last;
        bar.volume = last - bar.open + 1;
        out.chart.back().last = static_cast<int>(last);
        before = date;
    }
    return out;
}

struct Script final : source::PineStrategyHost {
    int shown = 0;                              // the last row of the requested bar
    std::vector<std::pair<Stamp, int>> reads;  // with the time of the chart bar

    explicit Script(const Market& market) : asked_(std::to_string(market.row_minutes * 2)) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
    }

private:
    const std::string asked_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown = static_cast<int>(bar.close);
    }
    void on_source_bar(const Bar&) override { reads.emplace_back(current_bar_.timestamp, shown); }
};

bool check(const Scene& scene, bool at_midnight) {
    const auto data = data_of(scene);
    const auto name = std::string(scene.name) + ", handed in at " + (at_midnight ? "midnight" : "the opening");
    std::vector<Bar> own;
    for (const Chart& one : data.chart) {
        own.push_back(one.bar);
        if (at_midnight) own.back().timestamp = (one.date * 1440 - scene.market.ahead) * minute;
    }
    Script script(scene.market);
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    if ((!scene.listed || script.set_symbol_calendar(data.list))
        && script.set_aux_security_feed(data.feed.data(), count(data.feed), std::to_string(scene.market.row_minutes))
        && script.set_chart_bars(own.data(), count(own)))
        script.run(data.days.data(), count(data.days), "1D", scene.of_months ? "1M" : "1W");
    bool ok = script.last_error().empty() && script.reads.size() == data.chart.size();
    if (!ok)
        std::cerr << "FAIL [" << name << "]: expected " << data.chart.size() << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
    for (std::size_t i = 0; i < std::min(script.reads.size(), data.chart.size()); ++i) {
        const Chart& expected = data.chart[i];
        const auto [time, last] = script.reads[i];
        if (time == expected.bar.timestamp && last == expected.last) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] chart bar " << i << ": expected time " << expected.bar.timestamp
                  << " and row " << expected.last << ", got " << time << " and row " << last << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const bool at_midnight : {false, true}) ok &= check(scene, at_midnight);
    return ok ? 0 : 1;
}
