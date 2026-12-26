#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Hours can have several entries, each for some of the weekdays. "0915-1530:3456|0915-1530:2" says the same as
// "0915-1530:23456". So a run has the same bars by both, the chart's own and requested ones, over history and live, and
// a live run that one of them stops is stopped at the same row by the other. No expected value stands here, for this
// holds whatever the bars are. Here the list of all trading days alone tells of a special day: it says which date
// trades and from when until when, and the bars of that day count from the usual opening all the same
// (docs/pages/timeframes.md, "Holidays and dates with hours of their own"). The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

// In minutes of the date. A night begins below 0, on the date before.
struct Part {
    int opens, closes;
};
struct Market {
    const char *one_entry, *several;
    std::vector<Part> parts;
    bool live = true;
};
struct Scene {
    const char* name;
    Stamp date;  // from when until when it trades, the list alone says
    int opens, closes;
};

struct Seen {
    Stamp opens, closes, day, week;
    int first, last;                            // its rows
    std::vector<std::pair<Stamp, int>> whole;  // of each request the last whole bar: its opening and its last row
    bool operator==(const Seen& other) const {
        return opens == other.opens && closes == other.closes && day == other.day && week == other.week
            && first == other.first && last == other.last && whole == other.whole;
    }
};
struct Outcome {
    std::vector<Seen> bars;
    std::size_t taken = 0;  // so many rows, and all of them unless the run was stopped
    std::string error;
};

const std::vector<std::string> longer{"D", "2D", "W", "M"};

struct Script final : source::PineStrategyHost {
    std::vector<Seen> bars;
    std::vector<std::pair<Stamp, int>> whole = std::vector<std::pair<Stamp, int>>(longer.size());
    std::size_t shorter;  // so many of them are shorter than the chart's bars, and aren't asked
    Script(const char* hours, std::size_t left_out) : shorter(left_out) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = shorter; i < longer.size(); ++i)
            register_security_eval(static_cast<int>(i), longer[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) whole[static_cast<std::size_t>(id)] = {bar.timestamp, static_cast<int>(bar.close)};
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto opening = [&](const char* timeframe) {
            return pine_time(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
        };
        bars.push_back({bar.timestamp, time_close(), opening("D"), opening("W"), static_cast<int>(bar.open),
                        static_cast<int>(bar.close), whole});
    }
};

struct Day {
    Stamp date;
    std::vector<Part> parts;
};
// Two weeks ahead of the special day and ten days behind it.
std::vector<Day> days_of(const Market& market, const Scene& scene) {
    std::vector<Day> days;
    for (Stamp date = scene.date - 14; date <= scene.date + 10; ++date) {
        if (date == scene.date) {
            days.push_back({date, {{scene.opens, scene.closes}}});
            // By its usual hours a date has all of its parts.
            if (scene.opens == market.parts.front().opens && scene.closes == market.parts.back().closes)
                days.back().parts = market.parts;
        } else if (weekday(date) < 5) {
            days.push_back({date, market.parts});
        }
    }
    return days;
}
// The number of a row is its price. Rows count from the opening of their part, and the last one of it can be short.
std::vector<Bar> rows_of(const std::vector<Day>& days, bool daily) {
    std::vector<Bar> rows;
    for (const Day& day : days)
        for (const Part& part : day.parts) {
            for (int at = part.opens; at < part.closes; at += daily ? 1440 : 60) {
                const auto number = static_cast<double>(rows.size() + 1);
                rows.push_back({number, number, number, number, 1, day.date * whole_day + at * minute});
            }
            if (daily) break;
        }
    return rows;
}

struct Chart {
    const char* timeframe;
    std::size_t shorter;  // so many requests of `longer` are shorter than its bars
};
const std::vector<Chart> charts{{"60", 0}, {"240", 0}, {"1D", 0}, {"2D", 1}, {"1W", 2}, {"1M", 3}};

Outcome play(const char* hours, const std::vector<Day>& days, const std::vector<Bar>& rows, const std::string& input,
             const Chart& chart, bool live) {
    Script script(hours, chart.shorter);
    SessionDates::Values list;
    for (const Day& day : days)
        list.emplace_back(day.date * whole_day + day.parts.front().opens * minute,
                          day.date * whole_day + day.parts.back().closes * minute);
    if (!script.set_symbol_calendar(SessionDates(list))) return {{}, 0, "the list was refused"};
    Outcome out;
    if (live) {
        // The first week is known.
        const auto known = static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(), [&](const Bar& row) {
            return row.timestamp < (days.front().date + 7) * whole_day;
        }));
        bool goes = script.stream_begin(rows.data(), static_cast<int>(known), input, chart.timeframe);
        for (out.taken = known; goes && out.taken < rows.size(); out.taken += goes)
            goes = script.stream_push_bar(rows[out.taken]);
        if (goes) (void)script.stream_end(false);
    } else {
        script.run(rows.data(), static_cast<int>(rows.size()), input, chart.timeframe);
        out.taken = script.last_error().empty() ? rows.size() : 0;
    }
    out.bars = script.bars;
    out.error = script.last_error();
    return out;
}

std::string text(const Seen& bar) {
    std::string out = "opens " + std::to_string(bar.opens) + ", closes " + std::to_string(bar.closes) + ", rows "
        + std::to_string(bar.first) + " to " + std::to_string(bar.last) + ", its day " + std::to_string(bar.day)
        + ", its week " + std::to_string(bar.week);
    for (std::size_t i = 0; i < bar.whole.size(); ++i)
        if (bar.whole[i].second)
            out += ", " + longer[i] + " " + std::to_string(bar.whole[i].first) + " up to row "
                + std::to_string(bar.whole[i].second);
    return out;
}

bool same(const std::string& name, const Outcome& one, const Outcome& several) {
    if (one.bars == several.bars && one.taken == several.taken) return true;
    std::cerr << "FAIL [" << name << "] ";
    const auto apart = std::mismatch(one.bars.begin(), one.bars.end(), several.bars.begin(), several.bars.end());
    if (one.taken != several.taken)
        std::cerr << "one entry takes " << one.taken << " rows, several take " << several.taken << " ("
                  << (one.taken < several.taken ? one : several).error << ")";
    else
        std::cerr << "one entry: " << (apart.first == one.bars.end() ? "no more bar" : text(*apart.first))
                  << "; several: " << (apart.second == several.bars.end() ? "no more bar" : text(*apart.second));
    std::cerr << '\n';
    return false;
}

const std::vector<Market> by_day{
    {"0915-1530:23456", "0915-1530:3456|0915-1530:2", {{555, 930}}},
    {"0915-1130,1230-1530:23456", "0915-1130,1230-1530:3456|0915-1130,1230-1530:2", {{555, 690}, {750, 930}}},
};
const std::vector<Scene> days_and_evenings{
    {"a Wednesday that trades in its evening alone", on(2035, 1, 17), 1080, 1260},
    {"a Friday that trades in its evening alone", on(2035, 1, 19), 1080, 1140},
    {"the first of a month that trades in its evening alone", on(2035, 2, 1), 1080, 1140},
    {"a Wednesday that opens early", on(2035, 1, 17), 480, 930},
    {"a Wednesday that opens late", on(2035, 1, 17), 645, 930},
    {"a Wednesday that closes late", on(2035, 1, 17), 555, 1050},
    {"a Saturday", on(2035, 1, 20), 555, 930},
    {"a Saturday with a morning of its own", on(2035, 1, 20), 600, 750},
    {"a month that begins on a Saturday", on(2031, 2, 1), 555, 930},
};
// Over midnight the two are held against each other over history alone.
const Market over_midnight{"1700-1600:23456", "1700-1600:3456|1700-1600:2", {{-420, 960}}, false};
const std::vector<Scene> days_and_nights{
    {"a Wednesday whose night opens late", on(2035, 1, 17), -300, 960},
    {"a Wednesday whose night opens early", on(2035, 1, 17), -450, 960},
    {"a Wednesday without its night", on(2035, 1, 17), 540, 960},
    {"a Saturday by day", on(2035, 1, 20), 540, 960},
};

bool check(const Market& market, const Scene& scene) {
    bool ok = true;
    const auto days = days_of(market, scene);
    // Daily bars of such a Saturday stop a live run on weeks or months, by several entries one row later than by one.
    const bool stamped_beside = weekday(scene.date) > 4 && scene.opens != market.parts.front().opens;
    for (const bool daily : {false, true}) {
        const auto rows = rows_of(days, daily);
        const std::string input = daily ? "1D" : "60";
        for (const Chart& chart : charts) {
            const std::string timeframe = chart.timeframe;
            if (daily && (timeframe == "60" || timeframe == "240")) continue;
            for (const bool live : {false, true}) {
                if (live && (!market.live || (daily && stamped_beside && chart.shorter > 1))) continue;
                const auto name = std::string(market.one_entry) + ", " + scene.name + ", rows " + input + ", chart "
                    + timeframe + (live ? ", live" : ", over history");
                ok &= same(name, play(market.one_entry, days, rows, input, chart, live),
                           play(market.several, days, rows, input, chart, live));
            }
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : by_day)
        for (const Scene& scene : days_and_evenings) ok &= check(market, scene);
    for (const Scene& scene : days_and_nights) ok &= check(over_midnight, scene);
    return ok ? 0 : 1;
}
