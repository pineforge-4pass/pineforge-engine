#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The usual hours give each hour of trading a cell. Behind the hours 0900-1130,1230-1500 these cells go on from
// 12:30. A run can be given all of its trading days (symbol_calendar_days), and where its list opens a day at
// 07:00 or at 08:00, that lies inside a cell: in the one of 06:30 or of 07:30. "A day, several days, a week or a
// month ends with the last listed day in it, at that day's close" (docs/pages/timeframes.md). So on a chart of
// them that the run joins from hours the row with which such a day opens is the first one of its chart bar, and
// not the last one of the bar before, which would show a price of the next day. It is the same over history,
// over a range, whose plan counts the same chart bars, and live, where each row is made of a trade. The dates
// and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "0900-1130,1230-1500";
constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr Stamp at(Stamp date, int time) { return (date * 1440 + time) * minute; }

// Several days count from the year's first weekday, Tuesday the 1st of January. Monday the 1st of April opens two
// hours early and begins a "2D", a week and a month. Thursday the 11th opens an hour early and begins a "2D".
constexpr Stamp monday = on(4, 1), thursday = on(4, 11), live_from = on(3, 25);
constexpr int opens(Stamp date) { return date == monday ? 420 : date == thursday ? 480 : 540; }
constexpr int closes = 900;

std::vector<Stamp> weekdays() {
    std::vector<Stamp> dates;
    for (Stamp date = on(1, 1); date < on(6, 1); ++date)
        if ((date + 3) % 7 < 5) dates.push_back(date);
    return dates;
}

// The number of the chart bar that holds a date, the `place`-th one of the year.
Stamp number(const std::string& chart, Stamp date, std::size_t place) {
    if (chart == "1M") return native_calendar::native_civil_date(date).month;
    if (chart == "1W") return (date + 3) / 7;
    return static_cast<Stamp>(place) / (chart == "2D" ? 2 : 1);
}

struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

enum class Way { history, range, live };

bool check(const std::string& chart, Way way) {
    const auto dates = weekdays();
    const auto begins = [&](std::size_t i) { return number(chart, dates[i], i) != number(chart, dates[i - 1], i - 1); };
    // The rows begin and end with whole chart bars, from March on and up to the end of April at the latest.
    std::size_t first = 1, end = dates.size() - 1;
    while (dates[first] < on(3, 1) || !begins(first)) ++first;
    while (dates[end] > on(5, 1) || !begins(end)) --end;

    SessionDates list;
    std::vector<std::int64_t> sessions;
    std::vector<Bar> rows, expected;  // the k-th row trades at 100 + k, with a volume of one
    std::size_t before_range = 0, warmup = 0;
    for (std::size_t i = 0; i < dates.size(); ++i) {
        const Stamp date = dates[i];
        list.emplace_back(at(date, opens(date)), at(date, closes));
        sessions.insert(sessions.end(), {at(date, opens(date)), at(date, closes)});
        if (i < first || i >= end) continue;
        if (date == monday) before_range = expected.size();
        std::vector<int> times;
        for (int time = opens(date); time < 690; time += 60) times.push_back(time);
        times.insert(times.end(), {750, 810, 870});
        for (const int time : times) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, at(date, time)});
            if (time == opens(date) && begins(i)) expected.push_back({price, price, price, price, 0, at(date, time)});
            expected.back().close = price;
            expected.back().volume += 1;
        }
        if (date < live_from) warmup = rows.size();
    }

    const std::string name = "a chart of " + chart
        + (way == Way::range ? " over a range" : way == Way::live ? ", live" : "");
    Script script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(hours);
    bool taken = script.set_symbol_calendar(list);
    pf_selected_plan_result_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    if (way == Way::range) {
        const Stamp start = at(monday, 0), stop = at(dates[end], 0);
        std::vector<pf_bar_t> wire;
        for (const Bar& row : rows) wire.push_back({row.open, row.high, row.low, row.close, row.volume, row.timestamp});
        const pf_selected_plan_request_v1 request{sizeof request, 1, start, stop, rows.front().timestamp, 1000, 1,
                                                  "60", chart.c_str(), "UTC", "UTC", hours};
        const pf_selected_plan_days_v1 days{sizeof days, 1, "", nullptr, 0, nullptr, 0, sessions.data(),
                                            sessions.size() / 2, nullptr, 0};
        const pf_selected_window_config_v1 window{sizeof window, 1, start, stop};
        taken = taken && !pf_plan_selected_primary_with_days_v1(&request, &days, wire.data(), wire.size(), &plan)
            && !plan.status && !strategy_set_selected_window_v1(static_cast<BacktestEngine*>(&script), &window);
    }
    if (way != Way::live) {
        if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
        taken = taken && !script.last_run_status();
    } else {
        taken = taken && script.stream_begin(rows.data(), static_cast<int>(warmup), "60", chart);
        for (auto i = warmup; taken && i < rows.size(); ++i)
            taken = script.stream_push_tick({rows[i].timestamp, i + 1, rows[i].close, 1});
        taken = taken && script.stream_advance_time(at(dates[end - 1], closes + 30)) && script.stream_end(false);
    }
    if (!taken || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run without an error, got '" << script.last_error()
                  << "' and the plan's status " << plan.status << '\n';
        return false;
    }

    bool ok = true;
    const auto compare = [&](const std::string& what, const auto& want, const auto& got) {
        if (want == got) return;
        std::cerr << "FAIL " << name << ", " << what << ": expected " << want << ", got " << got << '\n';
        ok = false;
    };
    compare("the number of chart bars", expected.size(), script.bars.size());
    for (std::size_t i = 0; i < expected.size() && i < script.bars.size(); ++i) {
        const auto bar = "chart bar " + std::to_string(i + 1);
        compare(bar + ", its time", expected[i].timestamp, script.bars[i].timestamp);
        compare(bar + ", its first row", expected[i].open, script.bars[i].open);
        compare(bar + ", its last row", expected[i].close, script.bars[i].close);
        compare(bar + ", the number of its rows", expected[i].volume, script.bars[i].volume);
    }
    if (way != Way::range) return ok;
    compare("the plan's chart bars before the range", before_range, static_cast<std::size_t>(plan.used_script_bars));
    compare("the plan's chart bars in the range", expected.size() - before_range,
            static_cast<std::size_t>(plan.window_script_bars));
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* chart : {"1D", "2D", "1W", "1M"})
        for (const Way way : {Way::history, Way::range, Way::live}) ok &= check(chart, way);
    return ok ? 0 : 1;
}
