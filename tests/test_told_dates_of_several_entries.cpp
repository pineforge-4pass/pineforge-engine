#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// "A date with hours of its own is a trading date with exactly these hours" (docs/pages/timeframes.md), whether the
// market's usual hours stand in one entry or in several. So a date that opens on the evening in front of a day off has
// one bar on a chart of days, and so has a Saturday, which can end its week and its month. "With lookahead off, a chart
// bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md), so it shows nothing of such a
// date before that date's close. This holds on a chart of hours and on one of days that the run joins from them, over
// history and live. A chart of two days counts such dates with all others, from the first one of the year on
// (src/source/multi_day_periods.hpp). The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;

// A date is a day of 2001, whose first one is a Monday, and the clock reads such as 1700. All of it is in UTC.
constexpr Stamp at(int date, int clock) {
    return native_calendar::native_civil_days(2001, 1, date) * 24 * hour + clock / 100 * hour;
}
constexpr int weekday(int date) { return (date - 1) % 7; }  // 0 is a Monday
constexpr int listed(int date) { return date > 31 ? 20010200 + date - 31 : 20010100 + date; }
constexpr int live_from = 22, last_date = 40;  // a Monday and a Friday

struct Piece {
    Stamp opens, closes;
};
using Pieces = std::vector<Piece>;

struct Market {
    const char *name, *hours;
    Pieces (*usual)(int date);  // the trading of a date without hours of its own
};

Pieces by_day(int date) { return {{at(date, 900), at(date, 1600)}}; }
Pieces evening_before(int date) { return {{at(date - 1, 1700), at(date, 1600)}}; }
// A Monday has Friday's evening.
Pieces friday_evening(int date) {
    if (weekday(date)) return evening_before(date);
    return {{at(date - 3, 1700), at(date - 3, 2300)}, {at(date, 900), at(date, 1600)}};
}
Pieces friday_night(int date) {
    const int evening = weekday(date) ? date - 1 : date - 3;
    return {{at(evening, 1700), at(evening + 1, 500)}, {at(date, 900), at(date, 1600)}};
}

const std::vector<Market> markets{
    {"one entry", "1700-1600", evening_before},
    {"an entry by day that ends in June", "0900-1600#20010601/0900-1500", by_day},
    {"an entry that ends in June", "1700-1600#20010601/1700-1500", evening_before},
    {"an entry for Mondays", "1700-1600:3456|1700F3-2300F3,0900-1600:2", friday_evening},
    {"an entry for Mondays, and a night", "1700F-0500U0900-1600:3456|1700F3-0500F2U0900-1600:2", friday_night},
};

struct Told {
    int date;
    const char* hours;
    Pieces trading;
};
struct Scene {
    const char* name;
    std::vector<int> off;
    std::vector<Told> told;
};

const Told saturday{27, "1700F-2300F,0900-1200", {{at(26, 1700), at(26, 2300)}, {at(27, 900), at(27, 1200)}}};
const std::vector<Scene> scenes{
    {"evenings in front of days off", {31, 36},
     {{32, "1700F2-1200F1,1700-1600", {{at(30, 1700), at(31, 1200)}, {at(31, 1700), at(32, 1600)}}},
      {37, "1700F4-0500F3U0900F-1400FU1700F-0500U0900-1400",
       {{at(33, 1700), at(34, 500)}, {at(36, 900), at(36, 1400)}, {at(36, 1700), at(37, 500)},
        {at(37, 900), at(37, 1400)}}}}},
    {"a Saturday that ends a month", {29, 30, 31}, {saturday}},
    {"a Saturday, and a Monday without an evening", {}, {saturday, {29, "0900-1600", {{at(29, 900), at(29, 1600)}}}}},
    {"a Saturday, and a Monday from its evening on", {},
     {saturday, {29, "1700F2-2300F2,0900-1600", {{at(27, 1700), at(27, 2300)}, {at(29, 900), at(29, 1600)}}}}},
    {"a Saturday, and a usual Monday", {}, {saturday}},
    {"a Saturday by day alone", {}, {{27, "0900-1200", {{at(27, 900), at(27, 1200)}}}}},
};

struct Day {
    int date;
    Pieces trading;
};

std::vector<Day> days_of(const Market& market, const Scene& scene) {
    std::vector<Day> days;
    for (int date = 1; date <= last_date; ++date) {
        const auto told = std::find_if(scene.told.begin(), scene.told.end(),
                                       [&](const Told& one) { return one.date == date; });
        if (told != scene.told.end()) {
            days.push_back({date, told->trading});
            continue;
        }
        if (weekday(date) > 4 || std::find(scene.off.begin(), scene.off.end(), date) != scene.off.end()) continue;
        auto trading = market.usual(date);
        // "A Saturday with hours of its own is a date like the others here: Monday opens on its evening."
        while (!days.empty() && trading.front().opens < days.back().trading.back().closes) {
            trading.front().opens += 24 * hour;
            trading.front().closes += 24 * hour;
        }
        days.push_back({date, trading});
    }
    return days;
}

const char* const asked[]{"D", "W", "M"};
const char* const columns[]{
    "time", "the number of its first hour", "the number of its last hour", "the count of its hours",
    "the last hour of the requested day", "the last hour of the requested week", "the last hour of the requested month",
    "time(\"D\")", "time_close(\"D\")", "time(\"W\")", "time_close(\"W\")", "time(\"M\")", "time_close(\"M\")",
    "time_tradingday"};
using Table = std::vector<std::vector<Stamp>>;
constexpr Stamp not_in_the_data = -1;

// What the bars of the chart hold and what a script reads on them, by the rule alone. On a chart of two days these are
// the bars and the requests, without the times. The last day can be one without its second.
Table by_the_rule(const std::vector<Day>& days, const std::string& chart) {
    const bool daily = chart != "60";
    const auto opens = [&](std::size_t day) { return days[day].trading.front().opens; };
    const auto closes = [&](std::size_t day) { return days[day].trading.back().closes; };
    const auto period = [&](std::size_t day, int unit) {
        const int date = days[day].date;
        return unit == 0 ? date : unit == 1 ? (date - 1) / 7 : date > 31 ? 1 : 0;
    };
    // Whether the day is the last one of its period. The data end with a week and inside a month.
    const auto ends = [&](std::size_t day, int unit) {
        return day + 1 == days.size() ? unit < 2 : period(day, unit) != period(day + 1, unit);
    };
    std::vector<Stamp> through;  // the number of each day's last hour
    for (const auto& day : days) {
        Stamp count = through.empty() ? 0 : through.back();
        for (const auto& piece : day.trading) count += (piece.closes - piece.opens) / hour;
        through.push_back(count);
    }

    Table rows;
    const auto add = [&](std::size_t day, Stamp time, Stamp first, Stamp last, Stamp end) {
        std::vector<Stamp> row{time, first, last, last - first + 1};
        for (int unit = 0; unit < 3; ++unit) {
            auto over = day + 1;
            while (over && !(ends(over - 1, unit) && closes(over - 1) <= end)) --over;
            row.push_back(over ? through[over - 1] : 0);
        }
        for (int unit = 0; unit < 3; ++unit) {
            auto from = day, to = day;
            while (from && period(from - 1, unit) == period(day, unit)) --from;
            while (to + 1 < days.size() && !ends(to, unit)) ++to;
            row.push_back(opens(from));
            // On a chart within the day a week or a month closes where the next one opens.
            row.push_back(!ends(to, unit) ? not_in_the_data
                : daily || !unit          ? closes(to)
                : to + 1 < days.size()    ? opens(to + 1)
                                          : not_in_the_data);
        }
        row.push_back(at(days[day].date, 0));
        rows.push_back(row);
    };
    for (std::size_t day = 0; day < days.size(); ++day) {
        Stamp number = day ? through[day - 1] : 0;
        if (chart == "2D") {
            if (++day == days.size()) break;
            add(day, opens(day - 1), number + 1, through[day], closes(day));
            std::fill(rows.back().begin() + 7, rows.back().end(), not_in_the_data);
            continue;
        }
        if (daily) {
            add(day, opens(day), number + 1, through[day], closes(day));
            continue;
        }
        for (const auto& piece : days[day].trading)
            for (auto time = piece.opens; time < piece.closes; time += hour) {
                ++number;
                add(day, time, number, number, time + hour);
            }
    }
    return rows;
}

class Script final : public source::PineStrategyHost {
public:
    Table reads;

    Script(const Market& market, const Scene& scene) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        for (const int date : scene.off) add_session_holiday(listed(date));
        for (const auto& told : scene.told) add_session_correction(listed(told.date), told.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < 3; ++id) register_security_eval(id, asked[id], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown_[id] = static_cast<Stamp>(bar.close);
    }
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        std::vector<Stamp> row{time, static_cast<Stamp>(bar.open), static_cast<Stamp>(bar.close),
                               static_cast<Stamp>(bar.volume), shown_[0], shown_[1], shown_[2]};
        for (const std::string frame : asked) {
            row.push_back(pine_time(time, frame, "", "", chart, zone, hours));
            row.push_back(pine_time_close(time, frame, "", "", chart, zone, hours));
        }
        row.push_back(pine_time_tradingday_calendar(time));
        reads.push_back(row);
    }

    Stamp shown_[3]{};
};

std::string written(Stamp value) {
    if (is_na(value)) return "na";
    if (value < at(-9, 0)) return std::to_string(value);
    const auto hours = (value - at(-9, 0)) / hour;
    return std::to_string(hours % 24) + ":00 on date " + std::to_string(hours / 24 - 9);
}

// Every value that differs is named once, with its first bar.
bool check(const Market& market, const Scene& scene, const std::string& chart, bool live) {
    const auto days = days_of(market, scene);
    std::vector<Bar> bars;
    std::size_t history = 0;
    for (const auto& day : days) {
        if (day.date == live_from) history = bars.size();
        for (const auto& piece : day.trading)
            for (auto time = piece.opens; time < piece.closes; time += hour) {
                const auto number = static_cast<double>(bars.size() + 1);
                bars.push_back({number, number, number, number, 1, time});
            }
    }

    Script script(market, scene);
    bool taken = true;
    if (live) {
        taken = script.stream_begin(bars.data(), static_cast<int>(history), "60", chart);
        for (auto i = history; taken && i < bars.size(); ++i) taken = script.stream_push_bar(bars[i]);
        taken = taken && script.stream_end(false);
    } else {
        script.run(bars.data(), static_cast<int>(bars.size()), "60", chart);
    }

    const auto where = std::string(scene.name) + ", " + market.name + ", a chart of " + chart + (live ? ", live" : "");
    const auto want = by_the_rule(days, chart);
    if (chart == "2D" && days.size() % 2 && script.reads.size() == want.size() + 1) script.reads.pop_back();
    bool ok = taken && script.last_error().empty() && script.reads.size() == want.size();
    if (!ok)
        std::cerr << "FAIL " << where << ": expected " << want.size() << " bars, got " << script.reads.size() << " '"
                  << script.last_error() << "'\n";
    for (std::size_t column = 0; column < std::size(columns); ++column)
        for (std::size_t i = 0; i < want.size() && i < script.reads.size(); ++i) {
            const auto expected = want[i][column], got = script.reads[i][column];
            if (got == expected || expected == not_in_the_data) continue;
            std::cerr << "FAIL " << where << ", " << columns[column] << ", first on bar " << i + 1 << " at "
                      << written(script.reads[i][0]) << ": expected " << written(expected) << ", got " << written(got)
                      << '\n';
            ok = false;
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& scene : scenes)
        for (const auto& market : markets)
            for (const char* const chart : {"60", "D", "2D"})
                for (const bool live : {false, true}) ok &= check(market, scene, chart, live);
    return ok ? 0 : 1;
}
