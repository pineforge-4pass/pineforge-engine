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

// A run can be given all of its trading days (symbol_calendar_days). Its list can open a day inside an hour of
// the usual grid. With the hours 0930-1600 an evening that trades alone from 16:00 on opens in the hour of
// 15:30, and a day that begins at 10:00 in the one of 09:30. "Such an evening is that date's own trading"
// (docs/pages/mtf.md), so on a chart of days that the run joins from hours the row that opens a listed day is
// the first one of its bar, and not the last one of the bar before. The same holds for a chart of two days, over
// all bars, over a range, whose plan counts the same chart bars, and live, where each row is made of a trade. The
// dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr Stamp at(Stamp date, int hour, int minutes = 0) { return ((date * 24 + hour) * 60 + minutes) * minute; }

// Several days count from the year's first weekday, Tuesday the 1st of January: by the hours up to the list, and
// by the list from its first day on. Monday the 4th of March has 44 dates before it, so it begins a "2D", and so
// do the second evening and the day that opens late.
constexpr Stamp list_begins = on(3, 1), bars_begin = on(3, 4), range_begins = on(3, 11), bars_end = on(3, 21),
                list_ends = on(3, 29);
constexpr Stamp saturday_evening = on(3, 9), evening = on(3, 13), day_off = on(3, 15), opens_late = on(3, 20);

struct Day {
    Stamp date, opens, closes;
    std::vector<Stamp> rows;  // where its bars of an hour open
};

// The days on the list. What trades on the day off, a Friday, counts for the Monday behind it.
std::vector<Day> listed_days() {
    std::vector<Day> days;
    std::vector<Stamp> before;  // the rows of that day off
    for (Stamp date = list_begins; date <= list_ends; ++date) {
        const bool alone = date == saturday_evening || date == evening;
        if ((date + 3) % 7 > 4 && !alone) continue;
        const Stamp opens = alone ? at(date, 16) : date == opens_late ? at(date, 10) : at(date, 9, 30);
        const Stamp closes = at(date, date == saturday_evening ? 17 : date == evening ? 18 : 16);
        std::vector<Stamp> rows;
        rows.swap(before);
        for (Stamp row = opens; row < closes; row += 60 * minute) rows.push_back(row);
        if (date == day_off) before.swap(rows);
        else days.push_back({date, rows.front(), closes, rows});
    }
    return days;
}

struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

enum class Way { history, range, live };  // live from the first evening on

bool check(std::size_t count, Way way) {
    const bool ranged = way == Way::range;
    SessionDates list;
    std::vector<std::int64_t> sessions;
    std::vector<Bar> rows, expected;  // the k-th row trades at 100 + k, with a volume of one
    std::size_t dates = 0, before_range = 0, warmup = 0;
    for (const Day& day : listed_days()) {
        list.emplace_back(day.opens, day.closes);
        sessions.insert(sessions.end(), {day.opens, day.closes});
        if (day.date < bars_begin || day.date > bars_end) continue;
        for (const Stamp row : day.rows) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, row});
            if (row == day.opens && dates % count == 0) expected.push_back({price, price, price, price, 0, row});
            expected.back().close = price;
            expected.back().volume += 1;
        }
        ++dates;
        if (day.date < range_begins) before_range = expected.size();
        if (day.date < saturday_evening) warmup = rows.size();
    }

    const std::string chart = std::to_string(count) + "D";
    const std::string name = "a chart of " + chart + (ranged ? " over a range" : way == Way::live ? ", live" : "");
    Script script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0930-1600");
    bool taken = script.set_symbol_calendar(list);
    pf_selected_plan_result_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    if (ranged) {
        const Stamp start = at(range_begins, 0), end = at(bars_end + 1, 0);
        std::vector<pf_bar_t> wire;
        for (const Bar& row : rows) wire.push_back({row.open, row.high, row.low, row.close, row.volume, row.timestamp});
        const pf_selected_plan_request_v1 request{sizeof request, 1, start, end, rows.front().timestamp, 1000, 1,
                                                  "60", chart.c_str(), "UTC", "UTC", "0930-1600"};
        const pf_selected_plan_days_v1 days{sizeof days, 1, "", nullptr, 0, nullptr, 0, sessions.data(),
                                            sessions.size() / 2, nullptr, 0};
        const pf_selected_window_config_v1 window{sizeof window, 1, start, end};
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
        taken = taken && script.stream_advance_time(at(bars_end, 16, 30)) && script.stream_end(false);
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
        compare(bar + ", its first row", expected[i].open, script.bars[i].open);
        compare(bar + ", its last row", expected[i].close, script.bars[i].close);
        compare(bar + ", the number of its rows", expected[i].volume, script.bars[i].volume);
    }
    if (!ranged) return ok;
    compare("the plan's chart bars before the range", before_range, static_cast<std::size_t>(plan.used_script_bars));
    compare("the plan's chart bars in the range", expected.size() - before_range,
            static_cast<std::size_t>(plan.window_script_bars));
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const std::size_t count : {1, 2})
        for (const Way way : {Way::history, Way::range, Way::live}) ok &= check(count, way);
    return ok ? 0 : 1;
}
