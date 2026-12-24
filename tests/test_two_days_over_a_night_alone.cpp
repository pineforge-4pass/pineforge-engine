#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// With hours such as 1500-0500,0845-1345 a trading day opens in the night in front of it. "Rows shorter than a day
// show such a night also where no list names the day off, and the chart's bars that the run joins from them count it
// as a request does: for the next day that trades" (docs/pages/timeframes.md). So a day off that has nothing but its
// night is no date for several days either. Friday, 11 January, is off in the first scene, and its night on
// Thursday's evening trades. The pairs of dates go on from Thursday the 10th to Monday the 14th, and that night opens
// the pair of the 14th and the 15th: for time("2D"), for time_close("2D") and for a requested "2D". This is recorded:
// behind such a Friday off the pair that opens on Thursday's evening holds Monday and Tuesday.
//
// In the second scene Saturday the 19th trades and Monday the 21st is off. "That Saturday begins on Friday's evening",
// also on hours that name their days: "if Monday is off, by the rows or by the run's days off, they are a `D` of
// their own, and the evening behind them is Tuesday's" (docs/pages/mtf.md). So Friday's evening, which these hours
// have for Monday, has a day part behind it. The Saturday counts as a date, and the 19th and the 22nd are a pair.
//
// In the third scene the data begin with Friday's evening in front of three days off, the 7th, the 8th and the 9th.
// This night counts for Thursday the 10th, and none of the three is a date. So the 10th and the 11th are the pair
// behind the 3rd and the 4th. With the three days off counted by the hours the 10th ended a pair that opened behind
// the first rows of its own night, and a chart of these pairs stopped there: "chart period partition does not cover
// its input".
//
// It is so over history, also beside the exchange's own daily bars, and in a live run behind the first row by day
// that follows the day off. A chart within the day names the opening of the next pair as time_close("2D"), a chart of
// days or of these pairs the close of the pair's last date. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// A time of a day in January 2030, in minutes. The 7th is a Monday.
constexpr Stamp at(int date, int minutes) {
    return ((native_calendar::native_civil_days(2030, 1, 1) + date - 1) * 1440 + minutes) * minute;
}
constexpr int night_opens = 900, night_rows = 14, day_opens = 525, day_rows = 5, day_closes = 825;

struct Scene {
    const char* name;
    // The trading dates, the last two without rows. The first four of January lie before them: the first two of the
    // month are a pair, and so are the third and the fourth.
    std::vector<int> dates;
    int behind;  // the first date behind the day off
    Stamp opens(std::size_t day) const { return at(day ? dates[day - 1] : 4, night_opens); }
};
const std::vector<Scene> scenes{
    {"a Friday off with its night", {7, 8, 9, 10, 14, 15, 16, 17, 18, 21, 22}, 14},
    {"a Saturday in front of a Monday off", {7, 8, 9, 10, 11, 14, 15, 16, 17, 18, 19, 22, 23, 24, 25, 28, 29}, 22},
    {"data that begin with the night in front of days off", {10, 11, 14, 15, 16, 17, 18, 21, 22}, 10}};

struct Read {
    Stamp time, close;    // time("2D") and time_close("2D")
    Stamp plain, ahead;   // the opening of a requested "2D" without lookahead and with it
};

struct Tape {
    std::vector<Bar> rows, official;
    std::vector<Read> expected;  // by chart bar
    std::size_t known = 0;       // up to the first row by day behind the day off
};

Tape tape_of(const Scene& scene, const std::string& chart) {
    const bool days = chart != "60", pairs = chart == "2D";
    const auto& dates = scene.dates;
    Tape tape;
    Stamp over = na<Stamp>();  // the opening of the last pair that is over
    for (std::size_t day = 0; day + 2 < dates.size(); ++day) {
        const auto pair = day / 2 * 2;
        Bar whole{};
        const auto trade = [&](Stamp time, bool last) {
            const auto price = static_cast<double>(tape.rows.size() + 1);
            if (!whole.timestamp) whole = {price, price, price, price, 0, time};
            whole.high = whole.close = price;
            whole.volume += 1;
            tape.rows.push_back({price, price, price, price, 1, time});
            if (last && day % 2) over = scene.opens(pair);
            if (days && (!last || (pairs && day == pair))) return;
            tape.expected.push_back({scene.opens(pair),
                                     days ? at(dates[pair + 1], day_closes) : scene.opens(pair + 2), over,
                                     scene.opens(pair)});
        };
        for (int row = 0; row < night_rows; ++row) trade(scene.opens(day) + row * 60 * minute, false);
        for (int row = 0; row < day_rows; ++row) {
            trade(at(dates[day], day_opens + row * 60), row + 1 == day_rows);
            if (dates[day] == scene.behind && !row) tape.known = tape.rows.size();
        }
        tape.official.push_back(whole);
    }
    return tape;
}

struct Script final : source::PineStrategyHost {
    std::vector<Read> reads;
    Stamp shown[2]{na<Stamp>(), na<Stamp>()};

    explicit Script(const std::string& hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {false, true}) register_security_eval(ahead, "2D", input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id) shown[id] = bar.timestamp;
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        reads.push_back({pine_time(bar.timestamp, "2D", "", "", script_tf_, zone, hours),
                         pine_time_close(bar.timestamp, "2D", "", "", script_tf_, zone, hours), shown[0], shown[1]});
    }
};

// A time as the day of January and the clock, such as 10/1500.
std::string when(Stamp time) {
    if (is_na(time)) return "na";
    const auto minutes = (time - at(0, 0)) / minute, of_day = minutes % 1440;
    return std::to_string(minutes / 1440) + '/' + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}
std::string text(const Read& read) {
    return when(read.time) + " to " + when(read.close) + ", requested " + when(read.plain) + ", with lookahead "
        + when(read.ahead);
}

// With `finer` the run's rows are the exchange's daily bars, and the hourly ones lie beside them as a finer file. The
// daily bar of the 14th opens with the night of the day off then. By its stamp it was the 11th, and by the hourly rows
// the 14th: two dates with one opening. So time_close("2D") was the close of each bar itself.
bool check(const Scene& scene, const std::string& hours, const std::string& chart, bool official, bool live,
           bool finer = false) {
    const auto tape = tape_of(scene, chart);
    const auto& rows = tape.rows;
    Script script(hours);
    bool taken = !official || script.set_native_security_feed("D", tape.official.data(),
                                                              static_cast<int>(tape.official.size()));
    if (finer) taken = script.set_aux_security_feed(rows.data(), static_cast<int>(rows.size()), "60");
    if (taken && finer) {
        script.run(tape.official.data(), static_cast<int>(tape.official.size()), "1D", chart);
    } else if (live) {
        taken = taken && script.stream_begin(rows.data(), static_cast<int>(tape.known), "60", chart);
        for (auto i = tape.known; taken && i < rows.size(); ++i) taken = script.stream_push_bar(rows[i]);
        taken = taken && script.stream_end(false);
    } else if (taken) {
        script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
    }
    const auto name = std::string(scene.name) + ", " + hours + ", chart " + chart
        + (official ? ", the exchange's daily bars" : "") + (live ? ", live" : "")
        + (finer ? ", hourly rows beside daily ones" : "");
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
    return !wrong;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const std::string hours : {"1500-0500,0845-1345:23456", "1500-0500,0845-1345"})
            for (const std::string chart : {"60", "1D", "2D"}) {
                ok &= check(scene, hours, chart, false, false);
                ok &= check(scene, hours, chart, false, true);
                // A live run takes no bars of the exchange.
                ok &= check(scene, hours, chart, true, false);
            }
    for (const std::string hours : {"1500-0500,0845-1345:23456", "1500-0500,0845-1345"})
        ok &= check(scenes.front(), hours, "1D", false, false, true);
    return ok ? 0 : 1;
}
