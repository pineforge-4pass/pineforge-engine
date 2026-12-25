#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// "A date with hours of its own is a trading date with exactly these hours" (docs/pages/timeframes.md), and in a run
// that names a day off, here one in June, several days "count every other scheduled day, with or without a bar"
// (docs/pages/public-contract.md). So a pair of dates can begin with a weekday that has no row and end with a date
// whose own hours open before the usual evening of that weekday. The pair opens with those hours then: its first row
// can't lie ahead of it. A pair whose two dates have no row and lose their time to such a date has no bar at all.
//
// With the usual evening for its opening a chart of these pairs stopped at the first row behind that evening: "native
// script interval lookup failed". On a chart within the day time("2D") named an opening behind the bar that asked.
//
// It is so over history, from rows of an hour and from rows of a day, and in a live run. The k-th row trades at k. The
// hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// A time of a day in January 2030, in minutes. The 1st is a Tuesday, and the 15th the eleventh weekday of the year: it
// begins a pair with the 16th, as the 17th does with the 18th, and so on.
constexpr Stamp at(int date, int minutes) {
    return ((native_calendar::native_civil_days(2030, 1, 1) + date - 1) * 1440 + minutes) * minute;
}
constexpr int first_date = 15, last_date = 30;
constexpr bool weekend(int date) { return date % 7 == 5 || date % 7 == 6; }

struct Scene {
    const char* name;
    const char* hours;
    int evening, night_ends, day_opens, closes;  // the usual hours of a date, in minutes
    std::vector<int> quiet;                      // weekdays without a row
    int dated;                                   // the date with hours of its own
    const char* own;
    int own_date, own_opens;                     // when they open
    bool trades(int date) const {
        return !weekend(date) && std::find(quiet.begin(), quiet.end(), date) == quiet.end();
    }
};
const std::vector<Scene> scenes{
    {"a Wednesday without a row", "1700-0100,0900-1500", 1020, 60, 540, 900, {23}, 24, "1600F2-0100F1,0900-1500", 22,
     960},
    {"a Monday without a row", "1500-0500,0845-1345", 900, 300, 525, 825, {21}, 22, "1400F4-0500F3,0845-1345", 18,
     840},
    {"two weekdays without a row", "1700-0100,0900-1500", 1020, 60, 540, 900, {23, 24}, 25,
     "1600F3-0100F2,0900-1500", 22, 960}};

struct Pair {
    Stamp opens, closes;  // the close is that of its last date
    std::size_t last;     // its last row
};
struct Tape {
    std::vector<Bar> rows;
    std::vector<Pair> pairs;
    std::vector<std::size_t> pair_of;  // by row
    std::size_t known = 0;             // the rows ahead of the pair that begins with a quiet weekday
};

// Rows of an hour, or of a day with its opening for the stamp. A day's row trades at the number of its last hour.
Tape tape_of(const Scene& scene, bool days) {
    Tape tape;
    std::size_t hour = 0;
    int place = 0;  // among the weekdays from the first date on
    int open = first_date - 1;  // the weekday before
    bool begun = false;
    for (int date = first_date; date <= last_date; ++date) {
        if (weekend(date)) continue;
        const Stamp usual = at(open, scene.evening);
        const Stamp evening = date == scene.dated ? at(scene.own_date, scene.own_opens) : usual;
        const int night = date == scene.dated ? scene.own_date : open;
        open = date;
        if (place++ % 2 == 0) begun = false;
        if (!scene.trades(date)) continue;
        if (date == scene.dated) tape.known = tape.rows.size();
        if (!begun) tape.pairs.push_back({evening, 0, 0});
        begun = true;
        Bar whole{};
        const auto trade = [&](Stamp from, Stamp until) {
            for (Stamp ms = from; ms < until; ms += 60 * minute) {
                const auto price = static_cast<double>(++hour);
                if (!whole.timestamp) whole = {price, price, price, price, 0, ms};
                whole.high = whole.close = price;
                whole.volume += 1;
                if (days) continue;
                tape.rows.push_back({price, price, price, price, 1, ms});
                tape.pair_of.push_back(tape.pairs.size() - 1);
            }
        };
        trade(evening, at(night + 1, scene.night_ends));
        trade(at(date, scene.day_opens), at(date, scene.closes));
        if (days) {
            tape.rows.push_back(whole);
            tape.pair_of.push_back(tape.pairs.size() - 1);
        }
        tape.pairs.back().last = tape.rows.size() - 1;
        tape.pairs.back().closes = at(date, scene.closes);
    }
    return tape;
}

struct Read {
    Stamp time, close;  // time("2D") and time_close("2D")
    Stamp plain, ahead;  // the opening of a requested "2D" without lookahead and with it
    double price;        // the close of the first
};
struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;
    std::vector<Read> reads;
    Bar shown[2]{};

    explicit Script(const std::string& hours) {
        for (Bar& bar : shown) bar = {na<double>(), na<double>(), na<double>(), na<double>(), 0, na<Stamp>()};
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {false, true}) register_security_eval(ahead, "2D", input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id) shown[id] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        bars.push_back(bar);
        reads.push_back({pine_time(bar.timestamp, "2D", "", "", script_tf_, zone, hours),
                         pine_time_close(bar.timestamp, "2D", "", "", script_tf_, zone, hours), shown[0].timestamp,
                         shown[1].timestamp, shown[0].close});
    }
};

// A time as the day of January and the clock, such as 10/1500.
std::string when(Stamp time) {
    if (is_na(time)) return "na";
    const auto minutes = (time - at(0, 0)) / minute, of_day = minutes % 1440;
    return std::to_string(minutes / 1440) + '/' + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}
std::string number(double price) { return is_na(price) ? "na" : std::to_string(static_cast<int>(price)); }

enum class Run { History, Live };

bool check(const Scene& scene, const std::string& hours, const std::string& input, const std::string& chart, Run run) {
    const auto tape = tape_of(scene, input == "1D");
    const auto& rows = tape.rows;
    Script script(hours);
    bool taken = script.add_session_correction(20300100 + scene.dated, scene.own)
        && script.add_session_holiday(20300603);
    if (taken && run == Run::Live) {
        taken = script.stream_begin(rows.data(), static_cast<int>(tape.known), input, chart);
        for (auto i = tape.known; taken && i < rows.size(); ++i) taken = script.stream_push_bar(rows[i]);
        taken = taken && script.stream_end(false);
    } else if (taken) {
        script.run(rows.data(), static_cast<int>(rows.size()), input, chart);
    }
    // One line for each chart bar: its own time and last price, and what the script reads there.
    std::vector<std::string> want, got;
    const auto line = [](const Bar& bar, const Read& read) {
        return when(bar.timestamp) + " up to " + number(bar.close) + ", time " + when(read.time) + " to "
            + when(read.close) + ", requested " + when(read.plain) + " up to " + number(read.price)
            + ", with lookahead " + when(read.ahead);
    };
    const bool pairs = chart == "2D";
    // The last pair is followed by the one that opens on the evening of the last date.
    const auto next = [&](std::size_t pair) {
        return pair + 1 < tape.pairs.size() ? tape.pairs[pair + 1].opens : at(last_date, scene.evening);
    };
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto place = tape.pair_of[i];
        const auto& pair = tape.pairs[place];
        const bool last = i == pair.last;
        if (pairs && !last) continue;
        const auto* const over = last ? &pair : place ? &tape.pairs[place - 1] : nullptr;
        Bar bar = rows[i];
        if (pairs) bar.timestamp = pair.opens;
        want.push_back(line(bar, {pair.opens, pairs ? pair.closes : next(place), over ? over->opens : na<Stamp>(),
                                  pair.opens, over ? rows[over->last].close : na<double>()}));
    }
    for (std::size_t i = 0; i < script.bars.size(); ++i) got.push_back(line(script.bars[i], script.reads[i]));

    const auto name = std::string(scene.name) + ", " + hours + ", a chart of " + chart + " from rows of " + input
        + (run == Run::Live ? ", live" : "");
    if (!taken || !script.last_error().empty()) {
        std::cerr << "FAIL " << name << ": stopped behind " << got.size() << " of " << want.size() << " bars with '"
                  << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0, first = 0;
    for (std::size_t i = 0; i < std::max(want.size(), got.size()); ++i) {
        const bool same = i < want.size() && i < got.size() && want[i] == got[i];
        if (!same && !wrong++) first = i;
    }
    if (!wrong) return true;
    std::cerr << "FAIL " << name << ": " << wrong << " bars, the first is bar " << first << ": expected "
              << (first < want.size() ? want[first] : "none") << "; got " << (first < got.size() ? got[first] : "none")
              << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes) {
        for (const char* days : {":23456", ""}) {
            const auto hours = std::string(scene.hours) + days;
            for (const char* chart : {"60", "2D"})
                for (const Run run : {Run::History, Run::Live}) ok &= check(scene, hours, "60", chart, run);
            ok &= check(scene, hours, "1D", "2D", Run::History);
        }
    }
    return ok ? 0 : 1;
}
