#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Hours can write a Monday as one piece from Friday's evening on, as in 1800-1730:3456|1800F3-1730:2. By them the
// midnight of the Saturday in between lies in the Monday's day. The run was told that this Saturday trades, with hours
// of its own from Friday's evening on, and when the Monday behind it opens. A bar of the exchange that is stamped at
// that midnight, to give its date, is the Saturday's all the same. So the week and the month that end with the Saturday
// last up to its close: on a chart of hours beside such days, with or without such weeks and months, and on a chart of
// these days.
//
// The hours, the dates and the prices are made up. Each row trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "1800-1730:3456|1800F3-1730:2";
constexpr Stamp minute = 60'000;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // day 0, a Monday, in UTC
constexpr int last_day = 120, saturday = 89;                               // 31 March

struct Row {
    Bar bar;
    int day;  // for which it counts
};

// The rows of an hour. Nobody trades on the weekend, but for this one Saturday.
std::vector<Row> hourly() {
    std::vector<Row> rows;
    const auto add = [&](int day, int on, int from, int until) {
        for (int time = from; time < until; time += 60) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({{price, price, price, price, 1, ((january + on) * 1440 + time) * minute}, day});
        }
    };
    for (int day = 0; day <= last_day; ++day) {
        const int weekday = day % 7;  // Monday is 0
        if (weekday > 0 && weekday < 5) add(day, day - 1, 1080, 1440 + 1050);
        if (weekday && day != saturday) continue;
        if (day != saturday + 2) add(day, weekday ? day - 1 : day - 3, 1080, 1380);
        add(day, day, 480, 1050);
    }
    return rows;
}

const std::vector<std::string> units{"1D", "1W", "1M"};
int period_of(std::size_t unit, int day) {
    return unit == 0 ? day : unit == 1 ? day / 7 : native_calendar::native_civil_date(january + day).month;
}

// The exchange's bars of these rows, each stamped at the midnight of its first date.
std::vector<Row> by_date(std::size_t unit) {
    std::vector<Row> bars;
    for (const Row& row : hourly()) {
        if (bars.empty() || period_of(unit, bars.back().day) != period_of(unit, row.day)) {
            bars.push_back(row);
            bars.back().bar.timestamp = (january + row.day) * 1440 * minute;
            continue;
        }
        bars.back().bar.close = bars.back().bar.high = row.bar.close;
        bars.back().bar.volume += 1;
    }
    return bars;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<double>> shown;  // by the requests for weeks and months on each chart bar
    bool taken;

    Script() : known_(2) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        taken = add_session_correction(20350331, "1800F-2300F,0800-1730")
            && add_session_correction(20350402, "0800-1730");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < 2; ++id) register_security_eval(id, id ? "1M" : "1W", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(known_); }

private:
    std::vector<double> known_;
};

struct Scene {
    const char *name, *chart;
    std::size_t files;  // so many of the days, weeks and months are on file
};
constexpr Scene scenes[]{{"hours beside days", "60", 1},
                         {"hours beside days, weeks and months", "60", 3},
                         {"a chart of the days", "1D", 0}};

bool check(const Scene& scene) {
    const auto rows = scene.files ? hourly() : by_date(0);
    std::vector<Bar> bars;
    for (const Row& row : rows) bars.push_back(row.bar);
    Script script;
    for (std::size_t unit = 0; unit < scene.files; ++unit) {
        std::vector<Bar> file;
        for (const Row& row : by_date(unit)) file.push_back(row.bar);
        script.taken = script.taken
            && script.set_native_security_feed(units[unit], file.data(), static_cast<int>(file.size()));
    }
    script.run(bars.data(), static_cast<int>(bars.size()), scene.chart, scene.chart);
    if (!script.taken || !script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "FAIL [" << scene.name << "]: " << script.shown.size() << " chart bars of " << rows.size() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t unit = 1; unit < units.size(); ++unit) {
        double want = 0;  // the close of the last week or month that is over
        // What is over with the last row depends on the ones that aren't there.
        for (std::size_t i = 0; i + 1 < rows.size(); ++i) {
            if (period_of(unit, rows[i].day) != period_of(unit, rows[i + 1].day)) want = rows[i].bar.close;
            const auto got = script.shown[i][unit - 1];
            if (got == want) continue;
            std::cerr << "FAIL [" << scene.name << "] " << units[unit] << " on row " << i + 1
                      << ", which counts for day " << rows[i].day << ": expected the close " << want << ", got " << got
                      << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes) ok &= check(scene);
    return ok ? 0 : 1;
}
