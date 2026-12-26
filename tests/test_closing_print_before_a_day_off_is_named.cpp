#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Round the clock a day off would open at the very close of the trading day in front of it, so a closing print there
// has the time of both. It is the last price of the day that ends, "but the run also takes it for the opening of the
// next trading day, of its week and its month" (docs/pages/report-schema.md). So the run names the first such print in
// the warning `closing_print_before_day_off`: over history as it begins, by its rows, where no other one lies on the
// day off, and live as the print comes, if the feed has announced its prints. It is silent without a print, on a day
// off that trades, with a Monday off, and on hours with a pause between two days.
//
// THE WARNING STANDS ONLY AS LONG AS THIS IS SO. The test also holds what the warning says: time("D") behind the day
// off is the print's, and so is the time of that day's own bar on a chart of days. When the next trading day opens with
// its own first row, these checks turn red. Then the warning goes, and this test with it.
//
// The rows are of 15 minutes. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr int step = 15, closes = 1020;  // each date trades up to 17:00
constexpr int monday = 20'010;           // 14 October 2024 in days from 1 January 1970
constexpr int first_date = monday - 14, last_date = monday + 11;
constexpr Stamp at(int date, int minutes) { return date * whole_day + minutes * minute; }  // by UTC

struct Scene {
    const char* name;
    const char* hours;
    int off;                  // the run is told that this date is off
    const char* told;         // the day and the time that the run names
    int opens = -420;         // in minutes of the date, below 0 on the evening before it
    int monday_opens = -420;
    bool print = true;        // the rows have one at each close behind which nothing trades
    bool off_trades = false;  // the market trades on that date all the same
    int live_from = 0;        // the rows of this date and of all later ones come live. At 0 all rows are history
    const char* chart = "60";
    bool trades(int date) const { return (date + 3) % 7 < 5 && (date != off || off_trades); }
    int opening(int date) const { return (date + 3) % 7 == 0 ? monday_opens : opens; }
};
constexpr const char *one = "1700-1700", *named = "1700-1700:23456", *two = "1700-1700:3456|1700F-1700:2";
constexpr const char *later_monday = "1700-1700:3456|1715F-1700:2", *paused = "1800-1700";
constexpr int wednesday = monday + 2, friday = monday + 4;
constexpr const char *on_tuesday = "2024-10-15 17:00", *on_thursday = "2024-10-17 17:00";

std::vector<Bar> rows_of(const Scene& scene) {
    std::vector<Bar> rows;
    for (int date = first_date; date <= last_date; ++date) {
        if (!scene.trades(date)) continue;
        const int until = closes + (scene.print && !scene.trades(date + 1) ? 1 : 0);
        for (int time = scene.opening(date); time < until; time += step) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at(date, time)});
        }
    }
    return rows;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<Stamp, Stamp>> bars;  // the time of each chart bar, and time("D") on it
    bool taken = false;                         // the day off

    explicit Script(const Scene& scene) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.hours);
        if (scene.live_from) set_syminfo_metadata("closing_prints", 1);
        taken = add_session_holiday(20241014 + scene.off - monday);
    }

private:
    void on_source_bar(const Bar& bar) override {
        bars.emplace_back(bar.timestamp, pine_time(bar.timestamp, "1D", "", "", script_tf_, syminfo_.timezone,
                                                   syminfo_.session));
    }
};

std::string named_by(Script& script) {
    std::string out;
    const auto all = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    for (const auto& warning : all.items) {
        if (warning.at("code").text() != "closing_print_before_day_off") continue;
        const auto& args = warning.at("args");
        out += args.at("first_day").text() + ' ' + args.at("first_time").text();
        if (args.at("hint").text().find("Leave all closing prints out") == std::string::npos) out += ", no way out";
    }
    return out;
}

bool check(const Scene& scene) {
    const auto say = [&](const std::string& what) {
        std::cerr << "FAIL [" << scene.name << "]: " << what << '\n';
        return false;
    };
    const auto rows = rows_of(scene);
    const auto width = std::to_string(step);
    const Stamp print = at(scene.off - 1, closes);
    Script script(scene);
    if (!script.taken) return say("the run doesn't take the day off");
    bool goes = true;
    if (scene.live_from) {
        auto row = std::find_if(rows.begin(), rows.end(), [&](const Bar& one_row) {
            return one_row.timestamp >= at(scene.live_from, scene.opening(scene.live_from));
        });
        goes = script.stream_begin(rows.data(), static_cast<int>(row - rows.begin()), width, scene.chart);
        for (; goes && row != rows.end(); ++row) {
            if (row->timestamp <= print && !named_by(script).empty()) return say("the warning is ahead of the print");
            goes = script.stream_push_bar(*row);
        }
    } else {
        script.run(rows.data(), static_cast<int>(rows.size()), width, scene.chart);
        goes = script.last_error().empty();
    }
    if (!goes) return say("it stops: " + script.last_error());
    if (const auto told = named_by(script); told != scene.told)
        return say("the run names '" + told + "', expected '" + scene.told + "'");
    if (scene.off_trades) return true;

    // On the first chart bar of the next trading day time("D") is the print's with the warning, else its own opening.
    // On a chart of days that bar is the day itself, and it opens there, too.
    int next = scene.off + 1;
    while (!scene.trades(next)) ++next;
    const Stamp opens = at(next, scene.opening(next)), want = *scene.told ? print : opens;
    const Stamp from = scene.chart == std::string("1D") ? want : opens;
    const auto bar = std::find_if(script.bars.begin(), script.bars.end(),
                                  [&](const auto& one_bar) { return one_bar.first >= from; });
    if (bar == script.bars.end()) return say("no chart bar behind the day off");
    if (bar->second == want) return true;
    return say("time(\"D\") behind the day off lies " + std::to_string((bar->second - want) / minute)
               + " minutes behind " + (*scene.told ? "the print" : "the day's own opening"));
}
}  // namespace

int main() {
    std::vector<Scene> scenes{
        {"history, a Friday off", one, friday, on_thursday},
        {"history, the hours name their days", named, friday, on_thursday},
        {"history, hours in two entries, a Wednesday off", two, wednesday, on_tuesday},
        {"history, a Monday that opens later", later_monday, friday, on_thursday, -420, -405},
        {"history, a Monday off", named, monday, ""},
        {"history, a pause between two days", paused, friday, "", -360, -360},
    };
    const auto add = [&](const char* name, const char* told, auto change) {
        Scene scene{name, named, friday, told};
        change(scene);
        scenes.push_back(scene);
    };
    add("history, no print", "", [](Scene& scene) { scene.print = false; });
    add("history, the day off trades", "", [](Scene& scene) { scene.off_trades = true; });
    add("live, the print comes live", on_thursday, [](Scene& scene) { scene.live_from = monday; });
    add("live, the print lies in the history", on_thursday, [](Scene& scene) { scene.live_from = monday + 7; });
    // expectation corrected: the run stops at Monday's first row -> it goes on, because the print opens the bar of the
    // next trading day ("the opening of the next trading day", docs/pages/report-schema.md), and that day's own rows
    // belong to this bar, too.
    add("live, a chart of days", on_thursday, [](Scene& scene) {
        scene.live_from = monday;
        scene.chart = "1D";
    });
    bool ok = true;
    for (const Scene& scene : scenes) ok &= check(scene);
    return ok ? 0 : 1;
}
