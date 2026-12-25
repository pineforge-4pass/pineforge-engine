#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

// With a night apart from the day, as in 1500-0500,0845-1345, a chart of days, weeks or months can end a
// bar with a Saturday that the hours leave out (test_chart_over_a_saturday_behind_a_night.cpp). By the usual
// hours the night in front of it counts for Monday, and the bar would end there. A request goes by the end
// that the chart bar really has: "no script sees a price before its chart has it" (docs/pages/mtf.md). So
// the Saturday's chart bar shows the exchange's own bar of that Saturday and not Monday's, whatever stamp
// these bars have, and a chart's week or month that ends with it does, too. A requested week ends there.
// So it does behind the end of a file of weeks or months, where the rows make them: the exchange's daily
// bars go on and have the Saturday.
// Two days count the Saturday with Monday. They end with Monday's last row, where they end with lookahead,
// and not on the Saturday's chart bar. It is the same where the Saturday's last row is missing, with gaps,
// for a request that the script makes while it runs, where the run is told of the Saturday, for the days
// of another symbol, and in a live run. Where only the rows show the Saturday, it goes on into Monday's bar:
// recorded on TradingView, one daily bar runs from Friday's evening over the Saturday to Monday's close, and
// the new week and the new month open with it. The requests end with that bar.
// The exchange's own weeks, months or quarters can lie beside the chart alone, without its days. Then nobody tells
// the run of the Saturday, and the chart's week ends with Friday. But the file's next bar opens behind the
// Saturday, so its week isn't over yet. The chart bar that ends with that Friday shows the week before, and the
// file's own week comes with the next chart bar. It is the same for a month and for a quarter that end so, and
// where the run joins the chart from the exchange's days.
// expectation corrected: the exchange's own week, with the Saturday's close -> the week before, because that price
// was shown a day early. Sources: a week or a month on file "ends with the last chart bar that these cover, so no
// script sees a price before its chart has it" (docs/pages/mtf.md), and the release 1.16.0, which shows the week
// before on such a chart bar, whether or not the hours name their days.
// If Monday is off there, the Saturday's evening opens Tuesday's bar, and the Saturday's chart bar shows the
// Saturday's own bar. The dates and the prices are made up: a row trades at its number, and a longer bar closes
// with its last row. So are the Saturday's rows by day: within the day TradingView has no bar there, and Monday's
// date is the only one that fits those on both sides.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp local(Stamp date, int minutes) { return ((date * 24 - 8) * 60 + minutes) * minute; }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1

constexpr Stamp first = on(7, 1), last = on(9, 13);  // a Monday and a Friday

struct Hours {
    const char* text;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
};
constexpr Hours markets[]{{"1500-0500,0845-1345", 900, 1740, 525, 825}, {"1700-0100,0900-1500", 1020, 1500, 540, 900}};

struct Weekend {
    const char* name;
    Stamp saturday;
    bool evening;  // its evening trades for Monday. Else Monday has its day part alone.
    bool whole;    // it has its last row
    bool monday = true;  // Monday trades. Else the evening is Tuesday's, and no list says so.
    Stamp from = first;  // the first date of the rows
};
// Friday the 12th of July opens two days, and the 30th of August ends them.
constexpr Weekend weekends[]{{"a Saturday", on(7, 13), false, true},
                             {"a Saturday whose evening trades, too", on(7, 13), true, true},
                             {"a Saturday without its last row", on(7, 13), true, false},
                             {"a Saturday that ends its month", on(8, 31), false, true}};
constexpr Weekend before_a_day_off{"a Saturday whose evening is Tuesday's", on(7, 13), true, true, false};
// The rows have the year's first quarter as well, from its first date on.
constexpr Weekend behind_a_quarter{"a Saturday that ends its quarter", on(6, 29), true, true, true, on(1, 1)};

enum Told { Nothing, OwnHours, AllDays, tellings };
constexpr const char* told_names[]{"nobody says so", "hours of its own", "all trading days listed"};
enum Stamped { at_the_opening, at_midnight, at_midnight_utc, stamps };
constexpr const char* stamp_names[]{"at the opening", "at midnight", "at midnight UTC"};

struct Setup {
    const Weekend& weekend;
    const Hours& hours;
    Told told;
    std::string chart;
    bool live = false;
    Stamped stamped = at_the_opening;  // the exchange's own bars, over history
    bool named = false;                // the hours name their days
    bool rows_alone = false;           // the exchange has none
    bool short_file = false;           // its weeks or months end with the first one
    bool alone = false;                // it has those of the chart's own timeframe alone
    bool by_day = false;               // the run joins the chart from days

    // Whether only the rows show the Saturday. It is one day with Monday then, if that one trades.
    // expectation corrected: a bar of its own -> Monday's bar, because one daily bar over both dates is recorded.
    bool goes_on() const { return told == Nothing && (live || rows_alone) && weekend.monday; }
    std::string session() const { return std::string(hours.text) + (named ? ":23456" : ""); }
    std::string file() const { return chart.front() == '1' ? chart.substr(1) : chart; }
    std::string name() const {
        return std::string(weekend.name) + ", chart " + chart + (by_day ? " of days, " : ", ") + session() + ", "
            + told_names[told]
            + (live ? ", live" : rows_alone ? ", rows alone" : std::string(", stamped ") + stamp_names[stamped])
            + (short_file ? ", in a file that ends early" : "") + (alone ? ", no days on file" : "");
    }
};

struct Day {
    Stamp date, opens, closes;
    double last;  // the number of its last row
};
struct Tape {
    std::vector<Bar> rows;
    std::vector<Day> days;   // with a week more than the rows have
    std::size_t traded = 0;  // the days with rows
    std::size_t live = 0;    // the first row of the day before the Saturday's own
};

Tape tape_of(const Setup& setup) {
    const auto saturday = setup.weekend.saturday;
    const auto& hours = setup.hours;
    Tape tape;
    const Stamp begins = setup.weekend.from;
    Stamp before = begins - (weekday(begins) == 1 ? 3 : 1);
    for (Stamp date = begins; date <= last + 7; ++date) {
        if ((weekday(date) > 5 && date != saturday) || (date == saturday + 2 && !setup.weekend.monday)) continue;
        const bool night = before != saturday || setup.weekend.evening;
        const auto part = [&](Stamp from, int minutes) {
            for (int at = 0; at < minutes; at += 60) {
                const auto price = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({price, price, price, price, 1, from + at * minute});
            }
        };
        const bool joined = date == saturday + 2 && setup.goes_on();
        if (date == saturday - 1) tape.live = tape.rows.size();
        if (date <= last) {
            const int missing = date == saturday && !setup.weekend.whole ? 60 : 0;
            if (night) part(local(before, hours.evening), hours.night_end - hours.evening);
            part(local(date, hours.opens), hours.closes - hours.opens - missing);
            if (!joined) ++tape.traded;
        }
        const Stamp opens = joined ? tape.days.back().opens
            : night ? local(before, hours.evening) : local(date, hours.opens);
        if (joined) tape.days.pop_back();
        tape.days.push_back({date, opens, local(date, hours.closes), static_cast<double>(tape.rows.size())});
        before = date;
    }
    return tape;
}

// The day, the two days, the week, the month or the quarter that holds a date. Two days count the dates from
// Monday to Friday, from the year's first one on, a Tuesday.
Stamp period_of(const std::string& timeframe, Stamp date) {
    if (timeframe == "2D") {
        Stamp dates = 0;
        for (Stamp day = on(1, 1); day < date; ++day) dates += weekday(day) < 6 ? 1 : 0;
        return dates / 2;
    }
    if (timeframe.back() == 'D') return date;
    if (timeframe.back() == 'W') return date - (weekday(date) - 1);
    const auto civil = native_calendar::native_civil_date(date);
    const int months = timeframe == "3M" ? 3 : 1;
    return native_calendar::native_civil_days(civil.year, civil.month - (civil.month - 1) % months, 1);
}

// The last day of each period that is over with the rows.
std::vector<std::size_t> ends_of(const Tape& tape, const std::string& timeframe) {
    std::vector<std::size_t> ends;
    for (std::size_t i = 0; i < tape.traded; ++i)
        if (period_of(timeframe, tape.days[i].date) != period_of(timeframe, tape.days[i + 1].date)) ends.push_back(i);
    return ends;
}

std::vector<Bar> own_bars(const Tape& tape, const std::string& timeframe, Stamped stamped) {
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < tape.traded; ++i) {
        const auto& day = tape.days[i];
        if (i == 0 || period_of(timeframe, day.date) != period_of(timeframe, tape.days[i - 1].date)) {
            bars.emplace_back();
            bars.back().timestamp = stamped == at_the_opening ? day.opens
                : stamped == at_midnight ? local(day.date, 0) : day.date * 1440 * minute;
        }
        auto& bar = bars.back();
        bar.open = bar.high = bar.low = bar.close = day.last;
        bar.volume = 1;
    }
    return bars;
}

std::int32_t number(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

// What the run knows of its market.
bool tell(source::PineStrategyHost& host, const Setup& setup, const Tape& tape) {
    host.set_syminfo_timezone("Etc/GMT-8");
    host.set_syminfo_session(setup.session());
    host.set_syminfo_type("futures");
    if (setup.told == Nothing) return true;
    if (setup.told == OwnHours) return host.add_session_correction(number(setup.weekend.saturday), setup.hours.text);
    std::vector<SessionDates::value_type> dates;
    for (const auto& day : tape.days) dates.emplace_back(day.opens, day.closes);
    return host.set_symbol_calendar(dates);
}

bool play(source::PineStrategyHost& host, const Setup& setup, const Tape& tape) {
    const auto rows = setup.by_day ? own_bars(tape, "D", at_the_opening) : tape.rows;
    if (!setup.live) {
        host.run(rows.data(), static_cast<int>(rows.size()), setup.by_day ? "1D" : "60", setup.chart);
    } else {
        if (!host.stream_begin(rows.data(), static_cast<int>(tape.live), "60", setup.chart)) return false;
        for (auto i = tape.live; i < rows.size(); ++i)
            if (!host.stream_advance_time(rows[i].timestamp) || !host.stream_push_bar(rows[i])) return false;
        if (!host.stream_end(false)) return false;
    }
    return host.last_run_status() == 0 && host.last_error().empty();
}

struct Request {
    const char* timeframe;  // null: the chart's own
    bool lookahead, gaps;
};
// The last three on a chart of days alone.
constexpr Request requests[]{{"D", false, false}, {"D", false, true}, {nullptr, false, false}, {nullptr, false, true},
                             {"W", false, false}, {"2D", false, false}, {"2D", true, false}};
constexpr std::size_t known = std::size(requests), on_every_chart = 4;

// Each request twice: known before the run, and made during it.
using Read = std::array<double, 2 * known>;

class Chart final : public source::PineStrategyHost {
public:
    std::vector<Read> reads;  // by chart bar

    explicit Chart(const Setup& setup)
        : timeframe_(setup.chart), count_(setup.chart == "1D" ? known : on_every_chart) {
        runtime_contexts().enable_history();
        now_.fill(none);
    }

private:
    std::string timeframe_of(std::size_t request) const {
        return requests[request].timeframe ? requests[request].timeframe : timeframe_;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < count_; ++i)
            register_security_eval(static_cast<int>(i), timeframe_of(i), input_tf_, requests[i].lookahead,
                                   requests[i].gaps);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto request = static_cast<std::size_t>(id);
        if (complete || requests[request].lookahead) now_[request] = bar.close;
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)] = none; }
    void on_source_bar(const Bar&) override {
        for (auto i = made_.size(); i < count_; ++i)
            made_.push_back(make_runtime_security_cursor(timeframe_of(i), requests[i].lookahead, requests[i].gaps,
                                                         false));
        // Each one takes the rows that the run gives this chart bar, and then hears that they are all.
        const auto given = runtime_security_frontier();
        for (std::size_t i = 0; i < count_; ++i) {
            double& value = now_[known + i];
            const auto take = [&](const Bar& bar, bool complete) {
                if (complete || requests[i].lookahead) value = bar.close;
            };
            const auto begin = [&] { if (requests[i].gaps) value = none; };
            for (auto row = fed_; row < given; ++row)
                made_[i].feed({runtime_contexts().row(row).value(), row, row + 1}, take, begin);
            made_[i].feed({{}, given, given, false}, take, begin);
        }
        fed_ = given;
        reads.push_back(now_);
    }

    const std::string timeframe_;
    const std::size_t count_;
    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    Read now_{};
};

// Whether a request is compared here. The count of two days begins before the rows do, and hours of its own
// give the Saturday a number. Live, a pair with lookahead isn't known to its end, and nobody has told that
// the week goes on behind Friday. On hours that name their days and without the exchange's days only the bars
// of the chart's own timeframe know of the Saturday.
bool compared(std::size_t request, const Setup& setup) {
    const auto& asked = requests[request % known];
    if (setup.named || setup.alone) return !asked.timeframe;
    const std::string timeframe = asked.timeframe ? asked.timeframe : setup.chart;
    if (timeframe == "2D") return setup.chart == "1D" && setup.told == Nothing && !(asked.lookahead && setup.live);
    return timeframe != "W" || (setup.chart == "1D" && !setup.live);
}

bool check(const Setup& setup) {
    const auto tape = tape_of(setup);
    auto bars = ends_of(tape, setup.chart);
    // Without the exchange's days the chart bar ends with the Friday, and the Saturday is in the next one.
    if (setup.alone)
        for (auto& end : bars)
            if (tape.days[end].date == setup.weekend.saturday) --end;
    Chart chart(setup);
    bool taken = tell(chart, setup, tape);
    for (const auto& own : {std::string("D"), setup.file()}) {
        if (setup.live || setup.rows_alone) break;
        if (setup.alone && own == "D") continue;
        auto feed = own_bars(tape, own, setup.stamped);
        if (setup.short_file && own != "D") feed.resize(1);
        taken = taken && chart.set_native_security_feed(own, feed.data(), static_cast<int>(feed.size()));
    }
    taken = taken && play(chart, setup, tape);
    if (!taken || chart.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << setup.name() << ": expected " << bars.size()
                  << " chart bars without an error, got " << chart.reads.size() << " and '" << chart.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < 2 * known; ++request) {
        const auto& asked = requests[request % known];
        if (!compared(request, setup)) continue;
        const std::string timeframe = asked.timeframe ? asked.timeframe : setup.chart;
        const auto ends = ends_of(tape, timeframe);
        for (std::size_t i = timeframe == "2D" ? 5 : 0; i < bars.size(); ++i) {
            // Without lookahead the last one that is over with the chart bar, with it the one that holds it.
            const auto over = std::upper_bound(ends.begin(), ends.end(), bars[i]);
            double want = none;
            if (asked.lookahead) want = tape.days[*std::lower_bound(ends.begin(), ends.end(), bars[i])].last;
            else if (over != ends.begin() && !(asked.gaps && i > 0 && over[-1] <= bars[i - 1]))
                want = tape.days[over[-1]].last;
            const double got = chart.reads[i][request];
            if (got == want || (std::isnan(got) && std::isnan(want))) continue;
            std::cerr << "FAIL " << setup.name() << ", \"" << timeframe << '"'
                      << (asked.lookahead ? " with lookahead" : "") << (asked.gaps ? " with gaps" : "")
                      << (request < known ? "" : ", made during the run") << ", on the chart bar that ends on "
                      << number(tape.days[bars[i]].date) << ": expected the last row " << want << ", got " << got
                      << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// The days of another symbol that trades on the same dates, without gaps and with them.
struct Beside final : source::PineStrategyHost {
    std::vector<std::array<double, 2>> reads;  // by chart bar

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int gaps : {0, 1})
            register_security_eval(gaps, "TEST:OTHER", "D", input_tf_, false, gaps == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)] = none; }
    void on_source_bar(const Bar&) override { reads.push_back(now_); }

    std::array<double, 2> now_{none, none};
};

bool check_beside(const Setup& setup) {
    const auto tape = tape_of(setup);
    const auto bars = ends_of(tape, setup.chart);
    const auto days = own_bars(tape, "D", at_the_opening);
    std::vector<Stamp> closes;
    for (std::size_t i = 0; i < tape.traded; ++i) closes.push_back(tape.days[i].closes);
    Beside chart;
    const bool taken = tell(chart, setup, tape) && chart.set_symbol_facts("TEST:OTHER", "timezone", "Etc/GMT-8")
        && chart.set_symbol_facts("TEST:OTHER", "session", setup.hours.text)
        && chart.set_symbol_feed("TEST:OTHER", "D", days.data(), closes.data(), static_cast<int>(days.size()))
        && play(chart, setup, tape);
    if (!taken || chart.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << setup.name() << ", beside another symbol: expected " << bars.size()
                  << " chart bars without an error, got " << chart.reads.size() << " and '" << chart.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (const std::size_t gaps : {0, 1})
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto& day = tape.days[bars[i]];
            const double got = chart.reads[i][gaps];
            if (got == day.last) continue;
            std::cerr << "FAIL " << setup.name() << ", another symbol's \"D\"" << (gaps ? " with gaps" : "")
                      << ", on the chart bar that ends on " << number(day.date) << ": expected the last row "
                      << day.last << ", got " << got << '\n';
            ok = false;
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& hours : markets)
        for (const bool rows_alone : {false, true})
            ok &= check({before_a_day_off, hours, Nothing, "1D", false, at_the_opening, true, rows_alone});
    const auto check_alone = [&](const Weekend& weekend, const Hours& hours, const char* chart) {
        for (const bool named : {false, true})
            for (const bool by_day : {false, true})
                ok &= check({weekend, hours, Nothing, chart, false, at_the_opening, named, false, false, true, by_day});
    };
    for (const auto& hours : markets) check_alone(behind_a_quarter, hours, "3M");
    for (const auto& weekend : weekends)
        for (const auto& hours : markets) {
            for (const char* const chart : {"1W", "1M"}) check_alone(weekend, hours, chart);
            for (int told = Nothing; told < tellings; ++told) {
                const auto said = static_cast<Told>(told);
                for (const std::string chart : {"1D", "1W", "1M"}) {
                    for (int stamped = at_the_opening; stamped < stamps; ++stamped)
                        for (const bool short_file : {false, true})
                            if (!short_file || (said == Nothing && chart != "1D"))
                                ok &= check({weekend, hours, said, chart, false, static_cast<Stamped>(stamped), false,
                                             false, short_file});
                    ok &= check_beside({weekend, hours, said, chart, false, at_the_opening, false, true});
                }
                ok &= check({weekend, hours, said, "1D", true});
            }
        }
    return ok ? 0 : 1;
}
