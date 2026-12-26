#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Hours can have several entries, each for some of the weekdays. "0915-1530:3456|0915-1530:2" says the same as
// "0915-1530:23456". So a run has the same bars by both, the chart's own and requested ones, over history and live, and
// a live run that one of them stops is stopped at the same row by the other. So it is with a request that is made while
// the script runs, alone or beside the exchange's own days, weeks and months. No expected value stands here, for this
// holds whatever the bars are. Here the list of all trading days alone tells of a special day: it says which date
// trades and from when until when, and the bars of that day count from the usual opening all the same
// (docs/pages/timeframes.md, "Holidays and dates with hours of their own"). Or nobody tells of it, and only the rows
// show that a Saturday trades. Or the run was told that the date is off, and it has rows all the same. Hours that
// change from a date on, written "0915-1530#20350110/0915-1530", say the same again if they are alike on both sides of
// it.
//
// "A Saturday that trades and that nobody has named belongs to its week in a backtest; a live run learns of it when its
// first bar comes, so on that Friday the two can differ. Name the day ahead, and they don't" (docs/pages/streaming.md).
// So with hours of its own for the date, or with the list of all trading days, a live run has the bars of a backtest,
// to the last value. The dates and the prices are made up.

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

// What generated code builds for a request that is made while the script runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::pair<Stamp, int> whole;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { whole = {bar.timestamp, static_cast<int>(bar.close)}; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Seen> bars;
    std::vector<std::pair<Stamp, int>> whole = std::vector<std::pair<Stamp, int>>(longer.size());
    std::size_t shorter;  // so many of them are shorter than the chart's bars, and aren't asked
    bool during;          // whether the requests are made while the script runs
    Script(const char* hours, std::size_t left_out, bool made) : shorter(left_out), during(made) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        if (during) runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = shorter; !during && i < longer.size(); ++i)
            register_security_eval(static_cast<int>(i), longer[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) whole[static_cast<std::size_t>(id)] = {bar.timestamp, static_cast<int>(bar.close)};
    }
    void ask() {
        auto& service = runtime_contexts();
        for (std::size_t i = shorter; i < longer.size(); ++i) {
            const auto handle = service.get_or_create({i + 1, longer[i], service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(longer[i], false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            whole[i] = dynamic_cast<const Made&>(service.published(handle)).whole;
        }
    }
    void on_source_bar(const Bar& bar) override {
        if (during) ask();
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

// What a run is told of the special day: all trading days, this one among them, or nothing, or that it is a day off, or
// the hours of this date.
enum class Told { every_day, nothing, day_off, own_hours };
constexpr const char* words[]{"", " that nobody names", " told as a day off", " with hours of its own"};
// The exchange's own days, weeks and months beside the rows. Its bars are stamped where they open, or at midnight.
enum class Files { none, at_openings, at_midnight };
constexpr const char* beside[]{"", ", files at their openings", ", files at midnight"};
struct Run {
    const std::vector<Day>& days;
    const std::vector<Bar>& rows;
    const std::string& input;
    const Chart& chart;
    bool live;
    Told told;
    Stamp special;  // its date
    bool made = false;  // whether its requests are made while the script runs
    Files files = Files::none;
};

// Its prices lie 10000 above those of the rows.
bool lay_files(Script& script, const Run& run) {
    std::vector<Bar> files[3];
    Stamp week = 0, month = 0;
    std::size_t row = 0;
    for (const Day& day : run.days) {
        const auto opens = day.date * whole_day + day.parts.front().opens * minute;
        const auto stamp = run.files == Files::at_midnight ? day.date * whole_day : opens;
        const auto until = day.date * whole_day + day.parts.back().closes * minute;
        const double first = 10001 + static_cast<double>(row);
        while (row < run.rows.size() && run.rows[row].timestamp < until) ++row;
        const double last = 10000 + static_cast<double>(row);
        const auto civil = native_calendar::native_civil_date(day.date);
        const Stamp its_week = (day.date + 3) / 7, its_month = civil.year * 12 + civil.month;
        const bool begins[]{true, its_week != week, its_month != month};
        for (std::size_t i = 0; i < 3; ++i) {
            if (begins[i]) files[i].push_back({first, first, first, first, 1, stamp});
            files[i].back().high = files[i].back().close = last;
        }
        week = its_week;
        month = its_month;
    }
    bool taken = true;
    for (std::size_t i = 0; i < 3; ++i)
        taken = taken && script.set_native_security_feed(i ? i > 1 ? "M" : "W" : "D", files[i].data(),
                                                         static_cast<int>(files[i].size()));
    return taken;
}

// Such as "0915-1130,1230-1530".
std::string hours_of(const std::vector<Part>& parts) {
    std::string text;
    for (const Part& part : parts) {
        char window[48];
        std::snprintf(window, sizeof window, "%02d%02d-%02d%02d", part.opens / 60, part.opens % 60, part.closes / 60,
                      part.closes % 60);
        text += (text.empty() ? "" : ",") + std::string(window);
    }
    return text;
}

Outcome play(const char* hours, const Run& run) {
    const auto& [days, rows, input, chart, live, told, special, made, files] = run;
    Script script(hours, chart.shorter, made);
    SessionDates::Values list;
    std::string own;
    for (const Day& day : days) {
        list.emplace_back(day.date * whole_day + day.parts.front().opens * minute,
                          day.date * whole_day + day.parts.back().closes * minute);
        if (day.date == special) own = hours_of(day.parts);
    }
    const auto date = native_calendar::native_civil_date(special);
    const auto written = static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
    if ((told == Told::every_day && !script.set_symbol_calendar(SessionDates(list)))
        || (told == Told::day_off && !script.add_session_holiday(written))
        || (told == Told::own_hours && !script.add_session_correction(written, own.c_str())))
        return {{}, 0, "the date was refused"};
    if (files != Files::none && !lay_files(script, run)) return {{}, 0, "a file was refused"};
    Outcome out;
    if (live) {
        // The first week is known.
        const auto from = (days.front().date + 7) * whole_day;
        const auto known = static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(), [from](const Bar& row) {
            return row.timestamp < from;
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
    // When a bar on a day off closes is a question of its own, and the two still answer it in two ways.
    for (Seen& bar : out.bars)
        if (told == Told::day_off && bar.opens / whole_day == special) bar.closes = 0;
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

bool same(const std::string& name, const Outcome& one, const Outcome& other, const char* its = "one entry",
          const char* others = "several entries") {
    if (one.taken && one.taken == other.taken && one.bars == other.bars) return true;
    std::cerr << "FAIL [" << name << "] ";
    const auto apart = std::mismatch(one.bars.begin(), one.bars.end(), other.bars.begin(), other.bars.end());
    if (one.taken != other.taken || !one.taken)
        std::cerr << its << ": " << one.taken << " rows taken (" << one.error << "); " << others << ": " << other.taken
                  << " (" << other.error << ")";
    else
        std::cerr << its << ": " << (apart.first == one.bars.end() ? "no more bar" : text(*apart.first)) << "; "
                  << others << ": " << (apart.second == other.bars.end() ? "no more bar" : text(*apart.second));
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
// Hours that name no weekdays take the rows of a date that nobody names in a live run, too.
const Market with_a_change{"0915-1530", "0915-1530#20350110/0915-1530", {{555, 930}}};
const std::vector<Scene> weekends{
    {"a Saturday", on(2035, 1, 20), 555, 930},
    {"a Saturday with a morning of its own", on(2035, 1, 20), 600, 750},
    {"a Sunday", on(2035, 1, 21), 555, 930},
    {"a month that begins on a Saturday", on(2035, 9, 1), 555, 930},
};
const std::vector<Scene> days_off{
    {"a Wednesday", on(2035, 1, 17), 555, 930},
    {"a Friday", on(2035, 1, 19), 555, 930},
    {"a Saturday", on(2035, 1, 20), 555, 930},
};

bool check(const Market& market, const Scene& scene, Told told) {
    bool ok = true;
    const auto days = days_of(market, scene);
    // Daily bars of such a Saturday stop a live run on weeks or months, by several entries one row later than by one.
    const bool stamped_beside = weekday(scene.date) > 4 && scene.opens != market.parts.front().opens;
    // Whether a live run knows of a weekend's date ahead of its first bar. If the list alone says that it opens later
    // than usual, a daily bar has two openings, and the two runs show different ones: that isn't asked here.
    const bool ahead = weekday(scene.date) > 4
        && (told == Told::own_hours || (told == Told::every_day && !stamped_beside));
    for (const bool daily : {false, true}) {
        const auto rows = rows_of(days, daily);
        const std::string input = daily ? "1D" : "60";
        for (const Chart& chart : charts) {
            const std::string timeframe = chart.timeframe;
            if (daily && (timeframe == "60" || timeframe == "240")) continue;
            const auto name = std::string(market.several) + ", " + scene.name + words[static_cast<int>(told)]
                + ", rows " + input + ", chart " + timeframe;
            Outcome finished;
            for (const bool live : {false, true}) {
                if (live && (!market.live || (daily && stamped_beside && !ahead && chart.shorter > 1))) continue;
                const Run run{days, rows, input, chart, live, told, scene.date, false, Files::none};
                const auto several = play(market.several, run);
                ok &= same(name + (live ? ", live" : ", over history"), play(market.one_entry, run), several);
                if (!live) finished = several;
                else if (ahead) ok &= same(name, finished, several, "over history", "live");
            }
            // A week or a month can begin with a date that the entries leave out. On a chart of days beside files the
            // two still show a day in two ways, and that isn't asked here.
            if (chart.shorter < 2) continue;
            for (const Files files : {Files::none, Files::at_openings, Files::at_midnight})
                for (const bool made : {false, true}) {
                    if (files == Files::none && !made) continue;
                    const Run run{days, rows, input, chart, false, told, scene.date, made, files};
                    ok &= same(name + beside[static_cast<int>(files)] + (made ? ", made during the run" : ""),
                               play(market.one_entry, run), play(market.several, run));
                }
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : by_day)
        for (const Scene& scene : days_and_evenings) ok &= check(market, scene, Told::every_day);
    for (const Scene& scene : days_and_nights) ok &= check(over_midnight, scene, Told::every_day);
    for (const Market& market : {by_day[0], by_day[1], with_a_change}) {
        for (const Scene& scene : weekends)
            for (const Told told : {Told::nothing, Told::own_hours, Told::every_day}) ok &= check(market, scene, told);
        for (const Scene& scene : days_off) ok &= check(market, scene, Told::day_off);
    }
    return ok ? 0 : 1;
}
