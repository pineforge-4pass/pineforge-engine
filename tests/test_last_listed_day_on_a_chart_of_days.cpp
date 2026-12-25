#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// On hours of a night and a day part the night in front of days off counts for the date behind them. A list of
// all trading days (symbol_calendar_days) says so: that date opens with the night, and a chart of days that the
// run joins from hours has one bar for both. The list's last date is such a date like every other. The chart is
// the same whether the list goes on behind it, ends with it, or ends with it together with the bars that the run
// begins with, while the next dates come live. "Dates after the last listed day have the usual hours"
// (docs/pages/timeframes.md). The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }

struct Case {
    const char* name;
    std::vector<Stamp> off;
    Stamp last;  // the first date behind them, on which the list can end
};
const std::vector<Case> cases{{"Thursday off", {on(3, 28)}, on(3, 29)},
                              {"Monday off", {on(4, 1)}, on(4, 2)},
                              {"Thursday and Friday off", {on(3, 28), on(3, 29)}, on(4, 1)}};

enum Way { list_goes_on, list_ends, bars_end_too, live };
constexpr const char* way_names[]{"the list goes on", "the list ends", "the list and the bars end",
                                  "the list ends and the next dates come live"};

struct Day {
    Stamp opens = 0, closes = 0;
    Stamp last_row = 0, rows = 0;  // the number of its last row, and how many it has
};

// What the script sees on each chart bar: the bar, timeframe.change, time and time_close of "D", and `time`
// inside request.security of "D" with lookahead.
struct Read {
    Day bar;
    bool changed = false;
    Stamp time = 0, requested = 0;
};

struct Chart final : source::PineStrategyHost {
    std::vector<Read> reads;

    Chart() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1700-0100,0900-1500");
        set_syminfo_type("futures");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { requested_ = bar.timestamp; }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto at = bar.timestamp;
        reads.push_back({{at, pine_time_close(at, "D", "", "", script_tf_, zone, hours), static_cast<Stamp>(bar.close),
                          static_cast<Stamp>(bar.volume)},
                         tf_change(prev_bar_timestamp_, at, "D", zone, hours),
                         pine_time(at, "D", "", "", script_tf_, zone, hours), requested_});
    }
    Stamp requested_ = 0;
};

bool check(const Case& one, Way way) {
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Bar> rows;
    std::vector<Day> days;  // the chart's bars
    std::size_t warmup = 0;
    Stamp before = on(3, 4) - 3;
    for (Stamp date = on(3, 4); date < on(5, 1); ++date) {
        if ((date + 3) % 7 > 4 || std::count(one.off.begin(), one.off.end(), date)) continue;
        const Stamp opens = (before * 24 + 17) * hour, closes = (date * 24 + 15) * hour;
        before = date;
        if (way == list_goes_on || date <= one.last) list.emplace_back(opens, closes);
        // Four dates follow the last one of the list.
        if (date > (way == bars_end_too ? one.last : one.last + 6)) continue;
        for (Stamp row = opens; row < closes; row += hour) {
            // The night ends at 01:00, and the day part begins at 09:00.
            if (row >= opens + 8 * hour && row < closes - 6 * hour) continue;
            const auto number = static_cast<double>(rows.size() + 1);
            rows.push_back({number, number, number, number, 1, row});
        }
        days.push_back({opens, closes, static_cast<Stamp>(rows.size()), 14});
        if (way != live || date <= one.last) warmup = rows.size();
    }

    Chart script;
    bool taken = script.set_symbol_calendar(list);
    if (way != live) {
        if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", "1D");
        taken = taken && !script.last_run_status();
    } else {
        taken = taken && script.stream_begin(rows.data(), static_cast<int>(warmup), "60", "1D");
        for (auto i = warmup; taken && i < rows.size(); ++i) taken = script.stream_push_bar(rows[i]);
        taken = taken && script.stream_end(false);
    }
    const auto name = std::string(one.name) + ", " + way_names[way];
    if (!taken || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run, got '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = script.reads.size() == days.size();
    if (!ok) std::cerr << "FAIL " << name << ": expected " << days.size() << " chart bars, got "
                       << script.reads.size() << '\n';
    // Tells the first chart bar on which a value is another one.
    const auto compare = [&](const char* what, const auto& wanted, const auto& got) {
        for (std::size_t i = 0; i < std::min(days.size(), script.reads.size()); ++i) {
            const Stamp want = wanted(i), has = got(script.reads[i]);
            if (want == has) continue;
            std::cerr << "FAIL " << name << ", " << what << " on chart bar " << i + 1 << ", opened at "
                      << days[i].opens << ": expected " << want << ", got " << has << '\n';
            ok = false;
            return;
        }
    };
    const auto opens = [&](std::size_t i) { return days[i].opens; };
    compare("the opening", opens, [](const Read& read) { return read.bar.opens; });
    compare("the last row", [&](std::size_t i) { return days[i].last_row; },
            [](const Read& read) { return read.bar.last_row; });
    compare("the number of rows", [&](std::size_t i) { return days[i].rows; },
            [](const Read& read) { return read.bar.rows; });
    compare("timeframe.change(\"D\")", [](std::size_t i) { return Stamp{i > 0}; },
            [](const Read& read) { return Stamp{read.changed}; });
    compare("time(\"D\")", opens, [](const Read& read) { return read.time; });
    compare("time_close(\"D\")", [&](std::size_t i) { return days[i].closes; },
            [](const Read& read) { return read.bar.closes; });
    compare("time in request.security(\"D\")", opens, [](const Read& read) { return read.requested; });
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Case& one : cases)
        for (const Way way : {list_goes_on, list_ends, bars_end_too, live}) ok &= check(one, way);
    return ok ? 0 : 1;
}
