#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Several days, such as "2D", count the dates that trade. "Once one holiday is given ... list all of the run's:
// requests of two or more days then count every other scheduled day, with or without a bar"
// (docs/pages/public-contract.md). Hours for a single date give no holiday. So a run that is told of an early close
// and of nothing else counts the weekdays by their bars, as it does without a word: a Monday off that nobody told is
// no date, and what trades on the evening in front of it is the next date's. This is recorded. With the early close
// told that Monday counted. Every pair of dates behind it was another one then, and with lookahead a pair showed
// prices from behind its end. A pair is over with its second date, also where a day off that nobody told comes next:
// without lookahead it shows from the last bar of that date on.
//
// "A date with hours of its own is a trading date with exactly these hours" (docs/pages/timeframes.md). So it counts
// with a bar or without, also one that has its night alone, and a Saturday. Beside a named day off a weekday without a
// bar counts, too. The run says so there and nowhere else (weekday_without_bars_counted, docs/pages/report-schema.md).
//
// It is so for time("2D"), for a requested "2D" and for a chart of "2D", over history and in a live run. The rows are
// of an hour, and the k-th one trades at k. The dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// A time of a day in January 2030, in minutes. The 1st is a Tuesday, so Monday the 7th is the fifth weekday of the year
// and begins a pair.
constexpr Stamp at(int date, int minutes) {
    return 1'893'456'000'000 + ((date - 1) * Stamp{1440} + minutes) * minute;
}
constexpr int early_close = 9;  // the date whose early close every run is told

struct Market {
    const char *hours, *early, *by_night;  // the usual ones, those of an early close, and those of a night alone
    int night, night_rows;                 // where a night opens on the evening of the date before, and its rows
    int opens, day_rows, early_rows;       // the same by day
};
constexpr Market markets[]{
    {"1500-0500,0845-1345", "1500-0500,0845-1245", "1500-0500", 900, 14, 525, 5, 4},
    {"1500-0500,0845-1345:23456", "1500-0500,0845-1245", "1500-0500", 900, 14, 525, 5, 4},
    {"1700-0100,0900-1500", "1700-0100,0900-1200", "1700-0100", 1020, 8, 540, 6, 3},
    {"0900-1500", "0900-1200", nullptr, 0, 0, 540, 6, 3}};

struct Scene {
    const char* name;
    std::vector<int> dates;  // those that count, two by two
    int whole, night;        // the dates that are told the usual hours, or their night alone; 0 for none
    int bare;                // a date that has no row
    int off;                 // a named day off
    int quiet;               // the date behind a day off on whose two evenings nobody trades
    int behind;              // the first date behind all this. A live run knows the rows up to its first one by day.
};
// Without Monday the 14th, without Thursday the 17th, or with Saturday the 19th and without Tuesday the 22nd.
const std::vector<int> no_monday{7, 8, 9, 10, 11, 15, 16, 17, 18, 21, 22, 23, 24, 25};
const std::vector<int> no_thursday{7, 8, 9, 10, 11, 14, 15, 16, 18, 21, 22, 23, 24, 25};
const std::vector<int> with_saturday{7, 8, 9, 10, 11, 14, 15, 16, 17, 18, 19, 21, 23, 24, 25, 28};
const std::vector<Scene> scenes{
    {"a Monday off that nobody told", no_monday, 0, 0, 0, 0, 0, 15},
    {"a Monday off that nobody told, without its night", no_monday, 0, 0, 0, 0, 15, 15},
    {"a day off that nobody told, behind the end of a pair", no_thursday, 0, 0, 0, 0, 18, 18},
    {"a told date without a row", no_monday, 17, 0, 17, 0, 0, 18},
    {"a told date with its night alone", no_monday, 0, 17, 0, 0, 0, 18},
    {"a told Saturday", with_saturday, 19, 0, 0, 0, 0, 23},
    {"a named Monday off and a weekday without a row", no_monday, 0, 0, 17, 14, 0, 18}};

struct Read {
    Stamp time;            // time("2D")
    Stamp plain, ahead;    // the opening of a requested "2D" without lookahead and with it
    double over, whole;    // the last price of the first, and over history of the second
};
struct Tape {
    std::vector<Bar> rows;
    std::vector<Read> expected;  // by chart bar
    std::size_t known = 0;
};

Tape tape_of(const Market& market, const Scene& scene, bool pairs, bool live) {
    struct Pair {
        Stamp opens;
        double last;
    };
    std::vector<Pair> made;
    std::vector<std::pair<std::size_t, bool>> row_of;  // the pair of each row, and whether that ends with it
    Tape tape;
    for (std::size_t i = 0; i < scene.dates.size(); ++i) {
        const int date = scene.dates[i], before = i ? scene.dates[i - 1] : 4;
        const bool quiet = date == scene.quiet;
        const Stamp opens = market.night_rows ? at(quiet ? date - 1 : before, market.night) : at(date, market.opens);
        if (i % 2 == 0) made.push_back({opens, 0});
        if (date == scene.bare) continue;
        const auto trade = [&](Stamp from, int count) {
            for (int row = 0; row < count; ++row) {
                const auto k = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({k, k, k, k, 1, from + row * 60 * minute});
                row_of.emplace_back(i / 2, false);
                made.back().last = k;
            }
        };
        // Monday the 21st has only its day behind the Saturday. It ends a pair, so its opening is not compared.
        if (!quiet && before != 19) trade(opens, market.night_rows);
        if (date == scene.behind) tape.known = tape.rows.size() + 1;
        if (date != scene.night)
            trade(at(date, market.opens), date == early_close ? market.early_rows : market.day_rows);
        row_of.back().second = i % 2 != 0;
    }
    for (std::size_t k = 0; k < tape.rows.size(); ++k) {
        const auto [place, ends] = row_of[k];
        const Pair& pair = made[place];
        if (pairs && tape.rows[k].close != pair.last) continue;
        const Pair* const over = pairs || ends ? &pair : place ? &made[place - 1] : nullptr;
        tape.expected.push_back({pair.opens, over ? over->opens : na<Stamp>(), pair.opens, over ? over->last : 0,
                                 live ? 0 : pair.last});
    }
    return tape;
}

struct Script final : source::PineStrategyHost {
    std::vector<Read> reads;
    const bool live;
    Bar shown[2]{};

    Script(const Market& market, bool streams) : live(streams) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {false, true}) register_security_eval(ahead, "2D", input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id) shown[id] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        const auto opened = [](const Bar& one) { return one.volume > 0 ? one.timestamp : na<Stamp>(); };
        reads.push_back({pine_time(bar.timestamp, "2D", "", "", script_tf_, syminfo_.timezone, syminfo_.session),
                         opened(shown[0]), opened(shown[1]), shown[0].close, live ? 0 : shown[1].close});
    }
};

// A time as the day of January and the clock, such as 10/1500.
std::string when(Stamp time) {
    if (is_na(time)) return "na";
    const auto minutes = (time - at(0, 0)) / minute, of_day = minutes % 1440;
    return std::to_string(minutes / 1440) + '/' + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}
std::string text(const Read& read) {
    return "time " + when(read.time) + ", requested " + when(read.plain) + " up to "
        + std::to_string(static_cast<int>(read.over)) + ", with lookahead " + when(read.ahead) + " up to "
        + std::to_string(static_cast<int>(read.whole));
}

bool check(const Market& market, const Scene& scene, const std::string& chart, bool live) {
    const auto tape = tape_of(market, scene, chart == "2D", live);
    const auto& rows = tape.rows;
    const std::string hours = market.hours, usual = hours.substr(0, hours.find(':'));
    Script script(market, live);
    bool taken = script.add_session_correction(20300100 + early_close, market.early);
    if (scene.whole) taken = script.add_session_correction(20300100 + scene.whole, usual.c_str()) && taken;
    if (scene.night) taken = script.add_session_correction(20300100 + scene.night, market.by_night) && taken;
    if (scene.off) taken = script.add_session_holiday(20300100 + scene.off) && taken;
    if (taken && live) {
        taken = script.stream_begin(rows.data(), static_cast<int>(tape.known), "60", chart);
        for (auto i = tape.known; taken && i < rows.size(); ++i) taken = script.stream_push_bar(rows[i]);
        taken = taken && script.stream_end(false);
    } else if (taken) {
        script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
    }
    const auto name = std::string(scene.name) + ", " + hours + ", chart " + chart + (live ? ", live" : "");
    if (!taken || script.last_run_status() != 0 || !script.last_error().empty()
        || script.reads.size() != tape.expected.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << tape.expected.size() << " bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    std::string first;
    for (std::size_t i = 0; i < tape.expected.size(); ++i) {
        const auto want = text(tape.expected[i]), got = text(script.reads[i]);
        if (want != got && !wrong++) first = std::to_string(i) + ": expected " + want + "; got " + got;
    }
    if (wrong) std::cerr << "FAIL [" << name << "] " << wrong << " bars, the first is bar " << first << '\n';
    // Only a run over history has this warning.
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const bool warned = said.find("weekday_without_bars_counted") != std::string::npos;
    const bool counted = scene.bare != 0 && !live;
    if (warned != counted)
        std::cerr << "FAIL [" << name << "] expected " << (counted ? "the" : "no")
                  << " warning of a weekday without a bar, got " << said << '\n';
    return !wrong && warned == counted;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Scene& scene : scenes) {
            // Without a night the Monday off is the same in both scenes, and no date has one alone.
            if (!market.night_rows && (scene.quiet == 15 || scene.night)) continue;
            for (const std::string chart : {"60", "2D"})
                for (const bool live : {false, true}) ok &= check(market, scene, chart, live);
        }
    return ok ? 0 : 1;
}
