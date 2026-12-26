#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Without the setting for closing prints "a live run goes on with a trade that is stamped at a close, and with such a
// bar of the chart's own timeframe. It names the first one in the warning `live_input_at_a_close`"
// (docs/pages/streaming.md). With the setting at 1 it names the first one in front of a break inside the trading day, on
// every chart, and none at a day's last close (the same page). At 2 the feed sends one in front of each break as well,
// and the run names none. It is silent where hours go on behind their close, where
// nothing closes at that time, where such a bar is refused, and over history. The hours, the dates and the prices are
// made up.
// A chart of longer bars refuses such a bar, but not round the clock, as on 1700-1700. There it opens the chart's next
// bar, or comes behind Friday's last one of the week, and the run names it, too. It isn't a bar of the weekend then.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Day 0 is Monday, 5 February 2035. All times are in UTC, in minutes from midnight. The rows are of 15 minutes.
constexpr int length = 15, tuesday = 20350206;
constexpr Stamp at(int day, int minutes) {
    return ((native_calendar::native_civil_days(2035, 2, 5) + day) * 1440 + minutes) * 60'000;
}

struct Part {
    int opens, closes;
};
enum class Feed { bars, trades, history };
enum class Told { nothing, short_tuesday, long_tuesday };

struct Row {
    std::string hours = "0930-1600", chart = "15";
    std::vector<int> days{0, 1, 2, 3};    // the first one is the history, and of the last one comes the first bar
    std::vector<Part> parts{{570, 960}};  // when each day trades
    std::vector<Part> on_tuesday;         // the same for Tuesday, if it is another
    bool prints = true;                   // the feed has one at the end of each part
    bool at_breaks = true;                // or only at the end of the day's last one
    int announced = 0;                    // what the run knows of them, its closing_prints
    int behind = 0;                       // a trade there comes so many milliseconds later
    Feed feed = Feed::bars;
    Told told = Told::nothing;
};

struct Script final : source::PineStrategyHost {
    std::size_t calculated = 0;
    bool taken = true;

    explicit Script(const Row& row) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
        if (row.announced) set_syminfo_metadata("closing_prints", row.announced);
        if (row.told == Told::short_tuesday) taken = add_session_correction(tuesday, "0930-1300");
        if (row.told != Told::long_tuesday) return;
        SessionDates listed;
        for (int day = 0; day < 4; ++day) listed.emplace_back(at(day, 570), at(day, day == 1 ? 1020 : 960));
        taken = set_symbol_calendar(std::move(listed));
    }

private:
    void on_source_bar(const Bar&) override { ++calculated; }
};

struct Input {
    Stamp time;
    bool print;
};
// Monday is the history. Tuesday, Wednesday and the first bar of Thursday come live, or the `days` of the row.
std::vector<Input> inputs_of(const Row& row, int place) {
    std::vector<Input> inputs;
    const int day = row.days[static_cast<std::size_t>(place)];
    const auto& parts = place == 1 && !row.on_tuesday.empty() ? row.on_tuesday : row.parts;
    for (const Part& part : parts) {
        for (int time = part.opens; time < part.closes; time += length) {
            inputs.push_back({at(day, time), false});
            if (place == 3) return inputs;
        }
        if (row.prints && place > 0 && (row.at_breaks || &part == &parts.back()))
            inputs.push_back({at(day, part.closes), true});
    }
    return inputs;
}

Bar flat_at(Stamp time) {
    const double price = 100.0 + static_cast<double>(time / 900'000 % 7);
    return {price, price, price, price, 1, time};
}

// Whether the run takes all of it, except for a print that a longer chart has to refuse if nobody has announced it.
// Round the clock it takes that one, too.
bool play(Script& script, const Row& row) {
    if (!script.taken) return false;
    std::vector<Bar> known;
    for (const auto& input : inputs_of(row, 0)) known.push_back(flat_at(input.time));
    std::vector<Input> live;
    for (const int place : {1, 2, 3})
        for (const auto& input : inputs_of(row, place)) live.push_back(input);
    if (row.feed == Feed::history) {
        for (const auto& input : live) known.push_back(flat_at(input.time));
        script.run(known.data(), static_cast<int>(known.size()), "15", row.chart);
        return script.last_error().empty();
    }
    if (!script.stream_begin(known.data(), static_cast<int>(known.size()), "15", row.chart)) return false;
    std::uint64_t number = 0;
    for (const auto& input : live) {
        const Bar bar = flat_at(input.time);
        bool goes = true;
        if (row.feed == Feed::trades) {
            // Two trades in each bar, and one for a print.
            const auto time = input.print ? input.time + row.behind : input.time;
            goes = script.stream_push_tick({time, ++number, bar.close, 1});
            if (!input.print) goes &= script.stream_push_tick({input.time + 420'000, ++number, bar.close + 1, 1});
        } else if (input.print && row.chart != "15" && !row.announced && row.hours != "1700-1700") {
            const std::string words = "set closing_prints in the run's settings";
            goes = !script.stream_push_bar(bar) && script.last_error().find(words) != std::string::npos;
        } else {
            goes = script.stream_push_bar(bar);
        }
        if (!goes) return false;
    }
    return true;
}

std::string named_by(Script& script) {
    std::string out;
    const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    for (const auto& warning : told.items) {
        const auto code = warning.at("code").text();
        if (code == "bars_in_no_chart_bar") out += "a bar beside the chart: ";
        if (code != "live_input_at_a_close" && code != "bars_in_no_chart_bar") continue;
        const auto& args = warning.at("args");
        out += args.at("first_day").text() + ' ' + args.at("first_time").text() + ", " + args.at("hint").text();
    }
    return out;
}

// expectation corrected: "leave one in front of a break inside that day out of the feed" -> the value 2, because the
// setting has a word for a feed that sends such prints (docs/pages/report-schema.md).
// expectation corrected: "1" -> "1 (in pineforge-live the word last)", because on hours with a break pineforge-live
// asks for one of the two words and refuses 1 (runner/README.md, "Warmup and feeds").
// expectation corrected: "2" -> "2 (there the word all)", because that is the other word (the same place).
constexpr const char* hint =
    ", If this is a closing print, set closing_prints in the run's settings: 1 (in pineforge-live the word last) if the"
    " feed sends one at the last close of each trading day, 2 (there the word all) if it sends one in front of each"
    " break inside that day as well. If the feed stamps each bar at its end, stamp it at its opening. If trading goes"
    " on behind this close, leave out what comes then or give the run the longer hours. Otherwise requested bars, and"
    " with them trades, can differ from those of a run over history.";
constexpr const char* hint_with_the_setting =
    ", This print lies in front of a break inside the trading day. If the feed sends one there each time, set"
    " closing_prints to 2 (in pineforge-live the word all), else leave this one out of the feed. Otherwise requested"
    " bars, and with them trades, can differ from those of a run over history.";
}  // namespace

int main() {
    // Each part is a week here, from Sunday's evening to Friday's close, and has a print of its own at that close.
    const auto weeks_round_the_clock = [](Row& row, const char* chart) {
        row.hours = "1700-1700";
        row.parts = {{-420, 4 * 1440 + 1020}};
        row.days = {0, 7, 14, 21};
        row.chart = chart;
    };
    struct Case {
        const char* name;
        std::function<void(Row&)> change;
        std::string first;           // the day and the time that the run names, or nothing
        std::size_t calculated = 0;  // so many chart bars, or 0 where nobody asks
    };
    const std::vector<Case> cases{
        // A day has 26 bars and one of the print. Thursday's bar is over at once, and one of trades still goes on.
        {"bars at the close", [](Row&) {}, "2035-02-06 16:00", 26 + 27 + 27 + 1},
        {"trades at the close", [](Row& row) { row.feed = Feed::trades; }, "2035-02-06 16:00", 26 + 27 + 27},
        // "A trade in the minute behind the close counts, too, for that of an auction comes a moment later"
        // (docs/pages/report-schema.md).
        {"trades two seconds behind the close", [](Row& row) {
            row.feed = Feed::trades;
            row.behind = 2'000;
        }, "2035-02-06 16:00"},
        {"bars at the closes of two parts", [](Row& row) {
            row.hours = "0930-1200,1300-1600";
            row.parts = {{570, 720}, {780, 960}};
        }, "2035-02-06 12:00"},
        {"a bar at an early close that the run lists", [](Row& row) {
            row.told = Told::short_tuesday;
            row.on_tuesday = {{570, 780}};
        }, "2035-02-06 13:00"},
        {"round the clock, a bar at Friday's close", [&](Row& row) { weeks_round_the_clock(row, "15"); },
         "2035-02-16 17:00"},
        {"round the clock, a bar at Friday's close on a chart of an hour",
         [&](Row& row) { weeks_round_the_clock(row, "60"); }, "2035-02-16 17:00"},
        {"round the clock, a bar at Friday's close on a chart of days",
         [&](Row& row) { weeks_round_the_clock(row, "1D"); }, "2035-02-16 17:00"},
        {"round the clock, a bar at Friday's close on a chart of weeks",
         [&](Row& row) { weeks_round_the_clock(row, "1W"); }, "2035-02-16 17:00"},

        // With the setting, in front of a break inside the day.
        {"the run knows of the prints, a bar at noon", [](Row& row) {
            row.announced = 1;
            row.hours = "0930-1200,1300-1600";
            row.parts = {{570, 720}, {780, 960}};
        }, "2035-02-06 12:00"},
        {"the run knows of the prints, a trade at noon", [](Row& row) {
            row.announced = 1;
            row.hours = "0930-1200,1300-1600";
            row.parts = {{570, 720}, {780, 960}};
            row.feed = Feed::trades;
        }, "2035-02-06 12:00"},
        {"the run knows of the prints, a bar at noon on a chart of an hour", [](Row& row) {
            row.announced = 1;
            row.hours = "0930-1200,1300-1600";
            row.parts = {{570, 720}, {780, 960}};
            row.chart = "60";
        }, "2035-02-06 12:00"},
        // Friday's day ends at 13:45. The night behind it is Monday's.
        {"the run knows of the prints, a bar at the end of a Friday's night", [](Row& row) {
            row.announced = 1;
            row.hours = "1500-0500,0845-1345";
            row.parts = {{525, 825}, {900, 1740}};
            row.days = {3, 4, 7, 8};
        }, "2035-02-10 05:00"},
        {"the run knows of prints in front of breaks, too", [](Row& row) {
            row.announced = 2;
            row.hours = "0930-1200,1300-1600";
            row.parts = {{570, 720}, {780, 960}};
            row.chart = "60";
        }, ""},

        {"none at the close", [](Row& row) { row.prints = false; }, ""},
        {"the run knows of the prints, bars", [](Row& row) { row.announced = 1; }, ""},
        {"the run knows of the prints, trades", [](Row& row) {
            row.announced = 1;
            row.feed = Feed::trades;
        }, ""},
        {"the run knows of the prints, none at noon", [](Row& row) {
            row.announced = 1;
            row.hours = "0930-1200,1300-1600";
            row.parts = {{570, 720}, {780, 960}};
            row.at_breaks = false;
        }, ""},
        {"the run knows of the prints and of an early close", [](Row& row) {
            row.announced = 1;
            row.told = Told::short_tuesday;
            row.on_tuesday = {{570, 780}};
        }, ""},
        {"hours that go on for a minute", [](Row& row) {
            row.hours = "0930-1600E0930-1601";
            row.feed = Feed::trades;
        }, ""},
        {"a listed day that goes on", [](Row& row) {
            row.told = Told::long_tuesday;
            row.on_tuesday = {{570, 1020}};
            row.prints = false;
            row.feed = Feed::trades;
        }, ""},
        {"round the clock", [](Row& row) {
            row.hours = "24x7";
            row.parts = {{0, 1440}};
            row.prints = false;
        }, ""},
        {"the next day opens at the close", [](Row& row) {
            row.hours = "1700-1700";
            row.parts = {{0, 1440}};
            row.prints = false;
        }, ""},
        {"a chart of an hour refuses such a bar", [](Row& row) { row.chart = "60"; }, ""},
        {"over history", [](Row& row) { row.feed = Feed::history; }, ""},
    };
    bool ok = true;
    for (const auto& one : cases) {
        Row row;
        one.change(row);
        Script script(row);
        if (!play(script, row)) {
            std::cerr << "NOT COMPARED [" << one.name << "]: expected a run to its end, got '" << script.last_error()
                      << "' behind " << script.calculated << " chart bars\n";
            ok = false;
            continue;
        }
        const auto want = one.first.empty() ? "" : one.first + (row.announced ? hint_with_the_setting : hint);
        const auto got = named_by(script);
        if (got != want) {
            std::cerr << "FAIL [" << one.name << "]: expected " << (want.empty() ? "nothing" : want) << ", got "
                      << (got.empty() ? "nothing" : got) << '\n';
            ok = false;
        }
        if (one.calculated && script.calculated != one.calculated) {
            std::cerr << "FAIL [" << one.name << "]: expected " << one.calculated << " chart bars, got "
                      << script.calculated << '\n';
            ok = false;
        }
    }
    return ok ? 0 : 1;
}
