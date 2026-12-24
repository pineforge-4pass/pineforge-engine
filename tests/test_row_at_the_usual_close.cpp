#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Some feeds have one more row that opens exactly at the close: the print of the closing price. "A
// bar that opens exactly at the close of a day is the print there if no other bar follows it before
// the next session. It belongs to the day that ends. If one follows, it is late trading and stays
// out. So does every such bar once the data have shown trading outside the hours: an early bar, or a
// second one behind a close. A live run can't know yet what follows, and takes the bar. If the day
// before had a print, the day waits for its own, and ends with the next bar if none comes"
// (docs/pages/mtf.md). So a chart of five minutes and one of an hour close a day at the same price,
// and time("D") has the day on that bar, too. On a date that closes early the row at the close is the
// print only where the day before ended with one, since a feed without late trading can go on behind
// an early close. And a day has none of the rows behind such a close. If the feed has announced its
// prints, neither matters: "trading outside the hours doesn't matter", and at an early close the row
// is the print, too (docs/pages/mtf.md).
//
// A date that closes early can also be missing in the run's list. Then it has the usual close, and
// its rows stop before that. The row at the early close is one like the others there, and "the value
// comes with the first bar of the next trading day" (docs/pages/timeframes.md). So it is recorded on
// TradingView for three such dates, for a day as well as for the week and the month that end there.
//
// The rows come every five minutes, or every fifteen with a night before the day. Row n closes at
// n + 0.5, counted from 1: so the first day of five-minute rows ends at 78.5, and at 79.5 with its
// print. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

constexpr Stamp on(int year, int month, int date) {
    return native_calendar::native_civil_days(year, month, date);
}
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1

struct Hours {
    std::string text;
    int opens, closes;  // in minutes from the midnight that begins the date
    int step;           // the length of a row
    std::string early;  // the hours of a date that closes early
};
constexpr int early_close = 780;
const Hours by_day{"0930-1600", 570, 960, 5, "0930-1300"}, by_night{"1700-1600", -420, 960, 15, "1700-1300"};

// What each date has from its close on: '-' nothing, 'p' the row at the close alone, 'l' that one
// and two later ones, 'e' the two later ones alone.
struct Case {
    const char* name;
    const char* dates;       // from Monday, 23 March 2026, without the weekends
    std::string early = "";  // the places of those that close early, a digit each
    bool announced = false;  // the caller has said that the feed sends prints
};
constexpr Stamp first_date = on(2026, 3, 23);
// What tells the early closes: hours of the dates' own, a list of all days, or nothing, where the
// run's list names another date alone.
enum class Told { hours, list, nothing };

struct Row {
    Bar bar;
    std::size_t date;  // the place of its date in the case
    int at;            // in minutes from the midnight that begins this date
};

struct Dates {
    std::vector<Stamp> all;
    std::vector<char> kinds;
    std::vector<int> stops, closes;  // where the rows end, and the close by the run's list
    bool announced = false;          // the prints
    bool early(std::size_t date) const { return closes[date] == early_close; }
    bool untold(std::size_t date) const { return stops[date] < closes[date]; }
};
Dates dates_of(const Case& c, const Hours& hours, Told told) {
    Dates dates;
    dates.announced = c.announced;
    Stamp date = first_date;
    for (const char* kind = c.dates; *kind; ++kind, ++date) {
        while (weekday(date) > 5) ++date;
        const char place = static_cast<char>('0' + dates.all.size());
        dates.stops.push_back(c.early.find(place) == std::string::npos ? hours.closes : early_close);
        dates.closes.push_back(told == Told::nothing ? hours.closes : dates.stops.back());
        dates.all.push_back(date);
        dates.kinds.push_back(*kind);
    }
    return dates;
}
bool goes_on(char kind) { return kind == 'l' || kind == 'e'; }

// Whether the rows before a date have shown trading outside the hours. Behind an early close a row can
// still come before the usual one, and that shows nothing.
bool traded_outside(const Dates& dates, std::size_t date) {
    for (std::size_t i = 0; i < date; ++i)
        if (goes_on(dates.kinds[i]) && !dates.early(i)) return true;
    return false;
}

std::vector<Row> rows_of(const Dates& dates, const Hours& hours) {
    std::vector<Row> rows;
    for (std::size_t i = 0; i < dates.all.size(); ++i) {
        const auto add = [&](int at) {
            const double price = static_cast<double>(rows.size() + 1) + 0.5;
            rows.push_back({{price, price, price, price, 1, (dates.all[i] * 1440 + at) * minute}, i, at});
        };
        const char kind = dates.kinds[i];
        const int stops = dates.stops[i];
        for (int at = hours.opens; at < stops; at += hours.step) add(at);
        if (kind == 'p' || kind == 'l') add(stops);
        if (goes_on(kind))
            for (const int behind : {1, 2}) add(stops + behind * hours.step);
    }
    return rows;
}

// What a request shows: the close of its bar and how many rows that has.
struct Value {
    double close = 0, rows = 0;
    bool operator!=(const Value& other) const { return close != other.close || rows != other.rows; }
};

struct Ask {
    std::string timeframe;
    bool made;  // by the script while it runs, else it is written there
    bool ahead = false;
};
std::string words(const Ask& ask) {
    return ask.timeframe + (ask.made ? ", made while it runs" : ", written in the script")
        + (ask.ahead ? ", lookahead" : "");
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    const Ask& ask;
    Value value;

    Made(source::PineRuntimeSecurityCursor made, const Ask& asked) : cursor(std::move(made)), ask(asked) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || ask.ahead) value = {bar.close, bar.volume};
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Look {
    Stamp opened;
    std::vector<Value> shown;
    Stamp day_open, day_close;  // time("D") and time_close("D")
};

struct Chart final : source::PineStrategyHost {
    const std::vector<Ask>& asks;
    std::vector<std::size_t> written;  // their places in the list
    std::vector<Value> shown;
    std::vector<Look> looks;

    explicit Chart(const std::vector<Ask>& list) : asks(list), shown(list.size()) {
        if (std::any_of(asks.begin(), asks.end(), [](const Ask& ask) { return ask.made; }))
            runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        written.clear();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (asks[i].made) continue;
            register_security_eval(static_cast<int>(written.size()), asks[i].timeframe, input_tf_,
                                   asks[i].ahead, false);
            written.push_back(i);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = written[static_cast<std::size_t>(id)];
        if (complete || asks[i].ahead) shown[i] = {bar.close, bar.volume};
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made) continue;
            const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(ask.timeframe, ask.ahead, false, false, false), ask);
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        looks.push_back({bar.timestamp, shown, pine_time(bar.timestamp, "D", "", "", script_tf_, zone, hours),
                         pine_time_close(bar.timestamp, "D", "", "", script_tf_, zone, hours)});
    }
};

enum class Run { history, bars, trades };

struct ChartBar {
    std::size_t date;
    int opened;           // in minutes from the midnight that begins its date
    bool counts = false;  // for the day
    double close = 0, rows = 0;
};

// The chart's bars, and which of them the day has. `known`: how many dates are there when a live
// run begins.
std::vector<ChartBar> chart_of(const Dates& dates, const std::vector<Row>& rows, const Hours& hours, int length,
                               Run run, std::size_t known) {
    std::vector<ChartBar> bars;
    for (const auto& row : rows) {
        const int opened = hours.opens + (row.at - hours.opens) / length * length;
        if (bars.empty() || bars.back().date != row.date || bars.back().opened != opened)
            bars.push_back({row.date, opened});
        auto& bar = bars.back();
        const char kind = dates.kinds[row.date];
        const int closes = dates.closes[row.date];
        const bool early = dates.early(row.date);
        // The row at the close. A live run doesn't know whether others follow it.
        // expectation corrected: behind late trading only the next row at a close stayed out -> all of
        // them, because a share's bars of four hours from 04:00 on have one bar behind each close, and a
        // requested day has the prices of the regular hours. And one row at an early close counted
        // whatever the day before had -> it needs a print there, because an hour behind such a close was
        // in the day as one row and out of it as twelve.
        const bool lone = kind == 'p' || (run != Run::history && row.date >= known);
        const bool belongs = lone && (dates.announced || (!traded_outside(dates, row.date)
            && (!early || (row.date > 0 && dates.kinds[row.date - 1] == 'p'))));
        bar.counts = opened < closes || (opened == closes && kind != 'e' && belongs);
        // Behind the usual close the day takes the rest of the chart bar that reaches it, too.
        if (early && row.at >= closes && !(row.at == closes && belongs)) continue;
        bar.close = row.bar.close;
        bar.rows += row.bar.volume;
    }
    return bars;
}

// Names the period that holds a date.
Stamp period(const std::string& timeframe, Stamp date) {
    if (timeframe == "D") return date;
    if (timeframe == "W") return date - weekday(date) + 1;
    const auto civil = native_calendar::native_civil_date(date);
    const Stamp month = static_cast<Stamp>(civil.year) * 12 + static_cast<Stamp>(civil.month) - 1;
    return timeframe == "3M" ? month / 3 : month;
}

// What each chart bar shows of the request.
std::vector<Value> expected(const Dates& dates, const std::vector<ChartBar>& bars, Run run, std::size_t known,
                            const Ask& ask) {
    // The chart bar that ends each date: the last one that it has. A live one waits for its print
    // where the date before had one, and without it the first bar of the next date ends it. That
    // bar also ends a date whose rows stop before its close.
    std::vector<std::size_t> ends(dates.all.size(), bars.size());
    for (std::size_t i = 0; i < bars.size(); ++i)
        if (bars[i].counts) ends[bars[i].date] = i;
    for (std::size_t date = 0; date < dates.all.size(); ++date) {
        const bool waits = run != Run::history && date >= known && dates.kinds[date - 1] == 'p'
            && !traded_outside(dates, date) && !dates.untold(date - 1)
            && bars[ends[date]].opened < dates.closes[date];
        if (waits || dates.untold(date)) ++ends[date];
    }

    std::vector<Value> want(bars.size());
    Value value;
    Stamp name = std::numeric_limits<Stamp>::min();
    std::size_t begun = 0;
    for (std::size_t date = 0, i = 0; date < dates.all.size(); ++date) {
        const Stamp now = period(ask.timeframe, dates.all[date]);
        if (now != name) {
            value = {};
            name = now;
            begun = i;
        }
        for (; i < bars.size() && bars[i].date == date; ++i)
            if (bars[i].counts) value = {bars[i].close, value.rows + bars[i].rows};
        const bool over = date + 1 < dates.all.size()
            ? period(ask.timeframe, dates.all[date + 1]) != name : ask.timeframe == "D";
        if (ask.ahead ? !over && date + 1 < dates.all.size() : !over) continue;
        std::fill(want.begin() + static_cast<std::ptrdiff_t>(ask.ahead ? begun : ends[date]), want.end(), value);
    }
    return want;
}

bool check(const Case& c, const Hours& hours, int length, Run run, const std::vector<Ask>& asks,
           Told told = Told::hours) {
    constexpr std::size_t known = 2;  // dates that a live run begins with
    const auto dates = dates_of(c, hours, told);
    const auto rows = rows_of(dates, hours);
    const auto bars = chart_of(dates, rows, hours, length, run, known);
    std::vector<Bar> input;
    for (const auto& row : rows) input.push_back(row.bar);
    const std::string step = std::to_string(hours.step), chart = std::to_string(length);
    const auto opening = [&](const ChartBar& bar) { return (dates.all[bar.date] * 1440 + bar.opened) * minute; };

    Chart host(asks);
    host.set_syminfo_type("index");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours.text);
    // The data begin long before the rows, so the first week, month and quarter count.
    host.set_syminfo_metadata("security_range_start_ms", static_cast<double>((first_date - 100) * 1440 * minute));
    if (c.announced) host.set_syminfo_metadata("closing_prints", 1);
    bool played = true;
    if (told == Told::nothing) {
        played = host.add_session_holiday(20260101);
    } else if (told == Told::list) {
        SessionDates list;
        for (Stamp date = first_date - 100; date < first_date + 40; ++date) {
            const auto place = std::find(dates.all.begin(), dates.all.end(), date);
            const bool early = place != dates.all.end()
                && dates.early(static_cast<std::size_t>(place - dates.all.begin()));
            if (weekday(date) <= 5)
                list.emplace_back((date * 1440 + hours.opens) * minute,
                                  (date * 1440 + (early ? early_close : hours.closes)) * minute);
        }
        played = host.set_symbol_calendar(list);
    } else {
        for (std::size_t date = 0; date < dates.all.size(); ++date) {
            if (!dates.early(date)) continue;
            const auto civil = native_calendar::native_civil_date(dates.all[date]);
            const Stamp day = static_cast<Stamp>(civil.year) * 10'000 + static_cast<Stamp>(civil.month) * 100
                + static_cast<Stamp>(civil.day);
            played = played && host.add_session_correction(static_cast<std::int32_t>(day), hours.early.c_str());
        }
    }
    if (run == Run::history) {
        host.run(input.data(), static_cast<int>(input.size()), step, chart);
    } else {
        std::size_t begun = 0;
        while (rows[begun].date < known) ++begun;
        played = played && host.stream_begin(input.data(), static_cast<int>(begun), step, chart);
        std::uint64_t number = 0;
        for (auto i = begun; played && i < input.size(); ++i) {
            // The caller says that nothing more traded where the rows stop before the close.
            const auto before = rows[i - 1].date;
            if (rows[i].date != before && dates.untold(before))
                played = host.stream_advance_time((dates.all[before] * 1440 + dates.closes[before]) * minute);
            // One trade for each row, half a second behind its opening.
            played = played && (run == Run::bars ? host.stream_push_bar(input[i])
                : host.stream_push_tick({input[i].timestamp + 500, ++number, input[i].close, 1}));
        }
        const Stamp end = input.back().timestamp + hours.step * minute;
        if (run == Run::trades) played = played && host.stream_advance_time(end);
        played = played && host.stream_end(false);
    }
    const std::string name = std::string(c.name) + (c.early.empty() ? "" : ", early closes at " + c.early) + ", "
        + hours.text + ", chart " + chart
        + (run == Run::bars ? ", live" : run == Run::trades ? ", live by trades" : "")
        + (told == Told::list ? ", a list of all days" : told == Told::nothing ? ", not in the list" : "")
        + (c.announced ? ", announced prints" : "") + (asks.size() == 1 ? ", alone" : "");
    // The last chart bar isn't calculated where rows are missing at its end.
    bool same = host.looks.size() == bars.size() || host.looks.size() + 1 == bars.size();
    for (std::size_t i = 0; same && i < host.looks.size(); ++i) same = host.looks[i].opened == opening(bars[i]);
    if (!played || host.last_run_status() || !host.last_error().empty() || !same) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars.size() << " chart bars without an error, got "
                  << host.looks.size() << ", status " << host.last_run_status() << ", error '" << host.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    const auto where = [&](std::size_t i) {
        const auto date = native_calendar::native_civil_date(opening(bars[i]) / (1440 * minute));
        const int at = static_cast<int>(opening(bars[i]) / minute % 1440);
        return std::to_string(date.year) + '-' + std::to_string(date.month) + '-' + std::to_string(date.day) + ' '
            + std::to_string(at / 60) + (at % 60 < 10 ? ":0" : ":") + std::to_string(at % 60);
    };
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const auto want = expected(dates, bars, run, known, asks[request]);
        std::size_t i = 0;
        while (i < host.looks.size() && !(host.looks[i].shown[request] != want[i])) ++i;
        if (i == host.looks.size()) continue;
        const auto& got = host.looks[i].shown[request];
        std::cerr << "FAIL [" << name << "] " << words(asks[request]) << ", chart bar " << where(i)
                  << ": expected close " << want[i].close << " of " << want[i].rows << " rows, got " << got.close
                  << " of " << got.rows << '\n';
        ok = false;
    }
    for (std::size_t i = 0; i < host.looks.size(); ++i) {
        const auto& look = host.looks[i];
        const Stamp date = dates.all[bars[i].date] * 1440;
        const Stamp opens = bars[i].counts ? (date + hours.opens) * minute : na<Stamp>();
        const Stamp closes = bars[i].counts ? (date + dates.closes[bars[i].date]) * minute : na<Stamp>();
        if (look.day_open == opens && look.day_close == closes) continue;
        std::cerr << "FAIL [" << name << "] time(\"D\") and time_close(\"D\"), chart bar " << where(i) << ": expected "
                  << opens << " and " << closes << ", got " << look.day_open << " and " << look.day_close << '\n';
        ok = false;
        break;
    }
    return ok;
}
}  // namespace

int main() {
    // The first quarter ends on the seventh of these dates, a Tuesday, and the first week on the fifth.
    const Case every{"a print on every date", "pppppppppppp"};
    const Case mixed{"prints and late trading by turns", "pl-pppplpl-p"};
    const Case other{"late trading before the quarter's last print", "-pel-eplepp-"};
    const Case every_early{every.name, every.dates, "4"}, mixed_early{mixed.name, mixed.dates, "26"};
    const Case other_early{other.name, other.dates, "236"};
    // One row at an early close where the day before had none at its own: an hour of trading can look so.
    const Case alone_early{"one row at an early close alone", "---p--p-----", "36"};
    // From a date with late trading on the rows at the close stay out.
    const Case live{"live prints and late trading", "ppplppp-----"}, live_early{live.name, live.dates, "247"};

    const std::vector<std::string> timeframes{"D", "W", "M", "3M"};
    std::vector<Ask> asks, behind;  // `behind`: without lookahead
    for (const auto& timeframe : timeframes) {
        for (const bool made : {false, true}) {
            asks.push_back({timeframe, made});
            asks.push_back({timeframe, made, true});
            behind.push_back({timeframe, made});
        }
    }
    // The hour from 15:30 on also holds late trading from 16:00 on. Which quarter takes that on a
    // quarter's last day is no question of the print.
    const auto asked = [&](const Case* c, const Hours* hours, int length) {
        auto list = asks;
        if (length == 60 && hours == &by_day && (c == &mixed || c == &other))
            list.erase(std::remove_if(list.begin(), list.end(),
                                      [](const Ask& ask) { return ask.timeframe == "3M"; }), list.end());
        return list;
    };
    bool ok = true;
    for (const auto* hours : {&by_day, &by_night}) {
        for (const auto* c : {&every, &mixed, &other, &every_early, &mixed_early, &other_early, &alone_early}) {
            for (const int length : {hours->step, 60}) {
                const auto list = asked(c, hours, length);
                ok &= check(*c, *hours, length, Run::history, list);
                // Alone it can be a series of the engine itself, which knows nothing of the script.
                for (const auto& ask : list)
                    if (!ask.made && !ask.ahead) ok &= check(*c, *hours, length, Run::history, {ask});
            }
        }
        for (const auto run : {Run::bars, Run::trades})
            for (const auto* c : {&live, &live_early, &alone_early})
                ok &= check(*c, *hours, hours->step, run, behind);
    }
    for (const auto* c : {&mixed, &mixed_early, &other_early, &alone_early})
        ok &= check(*c, by_day, by_day.step, Run::history, asks, Told::list);
    for (const auto* hours : {&by_day, &by_night}) {
        for (Case c : {mixed, mixed_early, other_early, alone_early}) {
            c.announced = true;
            ok &= check(c, *hours, hours->step, Run::history, asks);
            for (const auto& ask : asks)
                if (!ask.made && !ask.ahead) ok &= check(c, *hours, hours->step, Run::history, {ask});
        }
    }
    // One row at the early close of a Wednesday, of a Friday and of the quarter's last date.
    const Case untold{"early closes that the list doesn't name", "--p-p-p-----", "246"};
    for (const int length : {by_day.step, 60})
        ok &= check(untold, by_day, length, Run::history, asks, Told::nothing);
    for (const auto run : {Run::bars, Run::trades})
        ok &= check(untold, by_day, by_day.step, run, behind, Told::nothing);
    return ok ? 0 : 1;
}
