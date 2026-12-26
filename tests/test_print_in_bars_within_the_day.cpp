#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A feed can send the last price of a close as a row or a trade of its own, the closing print, stamped at that close.
// It belongs to every bar that has opened before the close and isn't full there: "The chart's last bar in front of such
// a close then waits for the print [...] and holds the print, as in a run over all bars at once. So does a requested
// bar that holds it, also where the print makes a chart bar of its own" (docs/pages/streaming.md). It is so at the
// close of a day, an early one too, and in front of a break, over which the bars count on (`U`) or not. It doesn't
// matter whether a date tells its own hours, a list of all trading days does, or both, nor whether the run is finished
// or live, and whether the live run gets rows or single trades. No request has the price of a print before the print
// has come. A date can begin with the short session of a day off in front of it, two evenings ahead. Its own evening
// begins the count anew then, as any part behind a comma does, and the print belongs to the last bar of that count.
//
// What each chart bar shows is counted here from the rows alone. A bar of so many minutes has the rows that its count
// gives it, from where the count begins. If it is full at the very close, the print is the first row of the next bar. A
// chart bar shows the last requested bar that has all of its rows by then and ends no later than the chart bar. Where
// the count goes on over a break, the bar in front of it "keeps its full length" (docs/pages/mtf.md), a requested one
// and the chart's. A bar of the print alone isn't asked for before the hours open again: no page says when it shows.
//
// test_requests_behind_an_early_close has a market that trades on behind such a close, where the row at the close is no
// print, and test_print_in_front_of_a_break the days, weeks and months. The rows are of 15 minutes. The dates and the
// prices are made up: 141300 is the price of the 14th at 13:00.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int step = 15;                    // the minutes of a row
constexpr int monday = 23'895;              // 4 June 2035 in days from 1 January 1970, day 0
constexpr int live_day = 9, last_day = 15;
constexpr bool is_quiet(int day) { return day == 11 || day == 14; }  // nobody trades right in front of its last print
constexpr Stamp at(int day, int minutes) { return (Stamp{monday + day} * 1440 + minutes) * minute; }

struct Part {
    int opens, closes;  // in minutes of the day, below 0 on an evening before it
};
struct Own {
    int day;            // with hours of its own
    const char* hours;  // or "off"
    std::vector<Part> parts;
};
struct Market {
    const char* hours;
    std::vector<Part> parts;
    std::vector<Own> own;
    int counts_from = 0;  // if the count of the bars goes on over the break, the minute at which it begins
    const std::vector<Part>& parts_on(int day) const {
        for (const Own& date : own)
            if (date.day == day) return date.parts;
        return parts;
    }
};
// Who tells the hours of those dates.
enum class Told { hours, list, both, nobody };
enum class Way {
    finished,
    untold,    // finished, and only the rows show that these are prints
    live,
    trades,    // live by single trades
    own_bars,  // the same, and the history has the chart's own bars instead of rows
};
struct Run {
    const Market& market;
    Told told;
    Way way;
    const char* chart;
    bool by_trades() const { return way == Way::trades || way == Way::own_bars; }
};
std::string name_of(const Run& run) {
    const char* const tells[]{"each date by its hours", "all dates by a list", "each date by its hours and a list",
                              "no date told"};
    const char* const ways[]{"finished", "finished, prints not announced", "live", "live by single trades",
                             "live by single trades behind the chart's own bars"};
    return std::string(run.market.hours) + ", " + tells[static_cast<int>(run.told)] + ", chart \"" + run.chart
        + "\", " + ways[static_cast<int>(run.way)];
}

struct Row {
    int day;
    Stamp time, from, to;  // when it opens, and where the count of its bars begins and ends
    Stamp behind;          // where the day goes on after its part, or the next one begins
    bool print;
    double price;
};
// Behind each part comes its print, but none where a holiday's session halts in the middle of a trading day. A live run
// that gets rows would stop at the one that a quiet day lacks.
std::vector<Row> rows_of(const Run& run) {
    std::vector<Row> rows;
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4) continue;
        const auto& parts = run.market.parts_on(day);
        for (const Part& part : parts) {
            const Part count = run.market.counts_from ? Part{run.market.counts_from, parts.back().closes} : part;
            const bool last = part.closes == parts.back().closes, quiet = last && is_quiet(day);
            const bool prints = last || run.market.parts.size() > 1;
            const Stamp behind = last ? at(day + 1, run.market.parts.front().opens) : at(day, parts.back().opens);
            for (int time = part.opens; time < part.closes + (prints ? step : 0); time += step)
                if (!quiet || run.way == Way::live || time != part.closes - step)
                    rows.push_back({day, at(day, time), at(day, count.opens), at(day, count.closes), behind,
                                    time == part.closes, (4.0 + day) * 10'000 + time / 60 * 100 + time % 60});
        }
    }
    return rows;
}

struct Made {
    std::size_t first, last;  // its rows
    Stamp opens, ends;
    bool print_alone;
};
std::vector<Made> bars_of(const std::vector<Row>& rows, int minutes) {
    const Stamp length = minutes * minute;
    std::vector<Made> bars;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Row& row = rows[i];
        const Stamp opens = row.time - (row.time - row.from) % length;
        if (bars.empty() || opens != bars.back().opens) bars.push_back({i, i, opens, 0, false});
        auto& bar = bars.back();
        bar.last = i;
        bar.print_alone = row.print && bar.first == i;
        bar.ends = std::min(opens + length, bar.print_alone ? row.behind : row.to);
    }
    return bars;
}
std::vector<Made> days_of(const std::vector<Row>& rows) {
    std::vector<Made> days;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (days.empty() || rows[days.back().last].day != rows[i].day) days.push_back({i, i, rows[i].time, 0, false});
        days.back().last = i;
        days.back().ends = rows[i].to;
    }
    return days;
}
// One input for each of these bars, up to the opening of a day.
std::vector<Bar> inputs_of(const std::vector<Row>& rows, const std::vector<Made>& bars, Stamp until) {
    std::vector<Bar> inputs;
    for (const Made& bar : bars) {
        if (bar.opens >= until) break;
        const double open = rows[bar.first].price, close = rows[bar.last].price;
        inputs.push_back({open, close, open, close, static_cast<double>(bar.last - bar.first + 1), bar.opens});
    }
    return inputs;
}

struct Script final : source::PineStrategyHost {
    const std::vector<std::string>& asks;
    std::vector<std::vector<Bar>> reads;  // at each chart bar: itself, the requests named at once, and those of the run

    explicit Script(const std::vector<std::string>& timeframes) : asks(timeframes), now_(2 * timeframes.size()) {
        set_syminfo_timezone("UTC");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size(); ++i)
            register_security_eval(static_cast<int>(i), asks[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) now_[static_cast<std::size_t>(id)] = bar;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        if (made_.empty()) {
            made_.reserve(asks.size());
            for (const auto& timeframe : asks)
                made_.push_back(make_runtime_security_cursor(timeframe, false, false, false));
        }
        const std::uint64_t given = runtime_security_frontier();
        for (std::size_t i = 0; i < made_.size(); ++i) {
            const auto take = [&](const Bar& requested, bool whole) {
                if (whole) now_[asks.size() + i] = requested;
            };
            const auto begin = [] {};
            for (std::uint64_t row = next_row_; row < given; ++row)
                made_[i].feed({runtime_contexts().row(row).value(), row, row + 1}, take, begin);
            made_[i].feed({{}, given, given, false}, take, begin);
        }
        next_row_ = given;
        reads.push_back({bar});
        reads.back().insert(reads.back().end(), now_.begin(), now_.end());
    }

private:
    std::vector<Bar> now_;
    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t next_row_ = 0;
};

bool tell(Script& script, const Run& run, const std::vector<Row>& rows) {
    script.set_syminfo_session(run.market.hours);
    if (run.way != Way::untold) script.set_syminfo_metadata("closing_prints", run.market.parts.size() > 1 ? 2 : 1);
    if (run.told != Told::list)
        for (const Own& date : run.market.own)
            if (!(date.parts.empty() ? script.add_session_holiday(20350604 + date.day)
                                     : script.add_session_correction(20350604 + date.day, date.hours))) return false;
    if (run.told == Told::hours || run.told == Told::nobody) return true;
    SessionDates days;
    for (const Made& day : days_of(rows)) days.emplace_back(day.opens, day.ends);
    return script.set_symbol_calendar(days);
}

bool play(Script& script, const Run& run, const std::vector<Row>& rows, const std::vector<Made>& chart) {
    const auto whole = bars_of(rows, step);  // the rows themselves
    const auto everything = inputs_of(rows, whole, at(last_day + 1, 0));
    const auto of_rows = std::to_string(step);
    if (run.way == Way::finished || run.way == Way::untold) {
        script.run(everything.data(), static_cast<int>(everything.size()), of_rows, run.chart);
        return script.last_error().empty();
    }
    // The first live row lies inside a bar of most charts. By trades a run has to begin where a chart bar opens.
    const Stamp begins = at(live_day, run.by_trades() ? run.market.parts.front().opens : 630);
    const bool own = run.way == Way::own_bars;
    const auto history = inputs_of(rows, own ? chart : whole, begins);
    bool taken = script.stream_begin(history.data(), static_cast<int>(history.size()), own ? run.chart : of_rows,
                                     run.chart);
    std::uint64_t number = 0;
    for (std::size_t i = 0; taken && i < rows.size(); ++i) {
        const Row& row = rows[i];
        if (row.time < begins) continue;
        if (!run.by_trades()) {
            taken = script.stream_push_bar(everything[i]);
            continue;
        }
        const int trades = row.print ? 1 : 4;
        for (int trade = 0; taken && trade < trades; ++trade)
            taken = script.stream_push_tick({row.time + trade * minute, ++number, row.price, 1.0 / trades});
        taken = taken && script.stream_advance_time(row.time + (row.print ? 0 : step * minute));
    }
    return taken && script.stream_end(false);
}

// How many values are wrong. It names the first one of the chart, of the requests named at once and of those that the
// script makes.
int wrong_values(const Run& run) {
    static const std::vector<std::string> all{"15", "30", "45", "60", "90", "120", "180", "240", "300"};
    std::vector<std::string> asks;
    const int width = std::atoi(run.chart);
    const auto rows = rows_of(run);
    const auto chart = bars_of(rows, width);
    std::vector<std::vector<Made>> made;
    for (const auto& timeframe : all) {
        const int asked = std::atoi(timeframe.c_str());
        // The chart's own bars hold no part of a bar.
        if (run.way == Way::own_bars && asked % width != 0) continue;
        asks.push_back(timeframe);
        made.push_back(bars_of(rows, asked));
    }
    asks.push_back("1D");
    made.push_back(days_of(rows));

    Script script(asks);
    const bool played = tell(script, run, rows) && play(script, run, rows, chart);
    const auto got = script.reads.size();
    // The rows can end inside the last chart bar. A live run doesn't show it.
    if (!played || got > chart.size() || got + 1 < chart.size()) {
        std::cerr << "FAIL [" << name_of(run) << "]: expected a run over " << chart.size() << " chart bars, got " << got
                  << ", and it says '" << script.last_error() << "'\n";
        return 1;
    }
    int wrong = 0;
    bool named[3]{};  // the chart itself, the requests named at once, and those made during the run
    for (std::size_t i = 0; i < got; ++i) {
        const Made& now = chart[i];
        for (std::size_t j = 0; j < script.reads[i].size(); ++j) {
            const Made* want = &now;
            if (j > 0) {
                const auto& its = made[(j - 1) % asks.size()];
                const auto behind = std::partition_point(its.begin(), its.end(), [&now](const Made& one) {
                    return one.last <= now.last;
                });
                if (behind != its.begin() && std::prev(behind)->print_alone && std::prev(behind)->last == now.last)
                    continue;
                const auto next = std::partition_point(its.begin(), behind, [&now](const Made& one) {
                    return one.ends <= now.ends;
                });
                want = next == its.begin() ? nullptr : &*std::prev(next);
            }
            const Bar& is = script.reads[i][j];
            const double price = want ? rows[want->last].price : 0;
            const double count = want ? static_cast<double>(want->last - want->first + 1) : 0;
            if (is.close == price && is.volume == count) continue;
            ++wrong;
            bool& told = named[(j > 0) + (j > asks.size())];
            if (told) continue;
            told = true;
            std::cerr << "FAIL [" << name_of(run) << "]: the chart bar that opens with "
                      << static_cast<int>(rows[now.first].price) << " shows as "
                      << (j == 0 ? "itself" : '"' + asks[(j - 1) % asks.size()] + '"')
                      << (j > asks.size() ? ", requested during the run," : "") << " a bar of " << is.volume
                      << " rows that closes with " << static_cast<int>(is.close) << ", expected " << count
                      << " rows and " << static_cast<int>(price) << '\n';
        }
    }
    return wrong;
}
}  // namespace

int main() {
    // Four dates of each have hours of their own. The first one closes as usual and the others early, the last two of
    // them in the live part of the run. In the last market two dates are off, and the ones behind them close as usual.
    const std::vector<Part> one{{570, 960}}, two{{570, 720}, {780, 960}}, morning{{570, 720}}, noon{{570, 780}};
    const std::vector<Part> up_to_1415{{570, 720}, {780, 855}}, up_to_1430{{570, 720}, {780, 870}};
    const std::vector<Part> evening{{-420, 960}}, two_evenings{{-1860, -720}, {-420, 960}};
    const std::vector<Market> markets{
        {"0930-1600", one,
         {{2, "0930-1600", one}, {3, "0930-1245", {{570, 765}}}, {10, "0930-1300", noon}, {14, "0930-1300", noon}}},
        {"0930-1200,1300-1600", two,
         {{2, "0930-1200,1300-1600", two}, {3, "0930-1200,1300-1415", up_to_1415}, {10, "0930-1200", morning},
          {14, "0930-1200,1300-1430", up_to_1430}}},
        {"0930-1200U1300-1600", two,
         {{2, "0930-1200U1300-1600", two}, {3, "0930-1200U1300-1415", up_to_1415}, {10, "0930-1200", morning},
          {14, "0930-1200U1300-1430", up_to_1430}}, 570},
        {"0930-1200A0900U1300-1600", two,
         {{2, "0930-1200A0900U1300-1600", two}, {3, "0930-1200A0900U1300-1415", up_to_1415},
          {10, "0930-1200A0900", morning}, {14, "0930-1200A0900U1300-1430", up_to_1430}}, 540},
        {"1700-1600", evening,
         {{1, "off", {}}, {2, "1700F2-1200F1,1700-1600", two_evenings}, {10, "off", {}},
          {11, "1700F2-1200F1,1700-1600", two_evenings}}}};
    int runs = 0, unlike = 0, values = 0;
    const auto count = [&](const Run& run) {
        const int wrong = wrong_values(run);
        ++runs;
        unlike += wrong > 0;
        values += wrong;
    };
    for (const Market& market : markets)
        for (const char* const chart : {"15", "30", "45", "60", "90", "120", "300"})
            for (const Told told : {Told::hours, Told::list, Told::both}) {
                // A list alone has one long day there and no second evening.
                if (told == Told::list && market.parts.front().opens < 0) continue;
                for (const Way way : {Way::finished, Way::untold, Way::live, Way::trades})
                    count({market, told, way, chart});
                // With a U a chart bar can open in the break, and nothing says how the exchange stamps it.
                // NOT ASKED YET: 300 minutes from 9:30 on end at 14:30, where one of these days closes, though the
                // chart's bar stops at the break. A request made during such a run gives that day out at noon.
                const bool ends_there = market.parts.size() > 1 && std::atoi(chart) == 300;
                if (!market.counts_from && !ends_there) count({market, told, Way::own_bars, chart});
            }
    // Without such dates a finished run knows for each part of a day at once that no print comes inside it. The morning
    // has two chart bars of 75 minutes or one of 150, and the day two of 195. Bars of 45 don't end with them there: the
    // last one waits for the print.
    for (Market market : markets) {
        market.own.clear();
        for (const char* const chart : {"15", "30", "45", "60", "75", "90", "120", "150", "195", "300"})
            for (const Way way : {Way::finished, Way::untold}) count({market, Told::nobody, way, chart});
    }
    std::cout << runs << " runs, " << unlike << " of them wrong in " << values << " values\n";
    return unlike ? 1 : 0;
}
