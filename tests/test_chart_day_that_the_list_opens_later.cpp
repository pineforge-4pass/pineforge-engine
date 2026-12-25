#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// "If a day opens at another time and only the list of all trading days (symbol_calendar_days) says so, the
// bars of a chart that the run joins from shorter ones count from the usual opening on it"
// (docs/pages/timeframes.md). So the first bar of that date shows a time at which, by the list, the day before
// was the last one to open: an hour ahead of a late opening, or the evening before, where that night doesn't
// trade and the date has its day part alone. The bar counts for its own date all the same. With it begin the
// day, the "2D", the week and the month that this date begins, for timeframe.change, time and time_close, and
// time_tradingday names it. So it is over history and live, with a list that goes on and with one that ends
// on this very date. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, day_length = 24 * hour;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }

// Several days count from the year's first trading date, Tuesday the 1st of January. Monday the 1st of April
// begins a "2D", a week and a month, Tuesday the 2nd lies inside all three.
constexpr Stamp list_begins = on(2029, 12, 3), new_year = on(2030, 1, 1), monday = on(2030, 4, 1),
                bars_begin = on(2030, 3, 4), bars_end = on(2030, 4, 12);
constexpr const char* frames[]{"D", "2D", "W", "M"};

struct Setup {
    const char* hours;
    bool night;    // from 17:00 to 01:00 behind the trading date before
    Stamp late;    // the date that opens an hour later, or without its night
    bool ends;     // the list ends with this date, else it goes on behind the bars
    bool live;     // the bars behind the end of the list come live, or else those from Monday the 1st of April on
};

struct Day {
    Stamp date;
    Stamp usual;              // where the usual hours open it
    std::vector<Stamp> rows;  // where its bars of an hour open
    Stamp opens() const { return rows.front(); }
    Stamp closes() const { return rows.back() + hour; }
};

struct Days {
    std::vector<Day> all;
    std::size_t year = 0;  // the place of the year's first date

    explicit Days(const Setup& setup) {
        Stamp before = list_begins - 3;
        for (Stamp date = list_begins; date < on(2030, 6, 1); ++date) {
            if ((date + 3) % 7 > 4) continue;
            if (date == new_year) year = all.size();
            Day day{date, (setup.night ? before * 24 + 17 : date * 24 + 9) * hour, {}};
            for (Stamp at = 17; setup.night && date != setup.late && at < 25; ++at)
                day.rows.push_back((before * 24 + at) * hour);
            for (Stamp at = !setup.night && date == setup.late ? 10 : 9; at < 15; ++at)
                day.rows.push_back((date * 24 + at) * hour);
            all.push_back(std::move(day));
            before = date;
        }
    }
    // A number for the period of frames[frame] that the date at `at` lies in.
    Stamp period(std::size_t frame, std::size_t at) const {
        const Stamp date = all[at].date;
        if (frame == 0) return date;
        if (frame == 1) return static_cast<Stamp>(at - year) / 2;
        if (frame == 2) return (date + 3) / 7;
        return native_calendar::native_civil_date(date).month;
    }
    const Day& first(std::size_t frame, std::size_t at) const {
        while (period(frame, at - 1) == period(frame, at)) --at;
        return all[at];
    }
    const Day& last(std::size_t frame, std::size_t at, bool next = false) const {
        while (period(frame, at + 1) == period(frame, at)) ++at;
        return all[at + (next ? 1 : 0)];
    }
};

struct Chart final : source::PineStrategyHost {
    struct Read {
        Stamp at = 0, trading_day = 0;
        bool changed[4]{};
        Stamp opens[4]{}, closes[4]{};
    };
    std::vector<Read> reads;

    explicit Chart(const Setup& setup) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(setup.hours);
        set_syminfo_type("futures");
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        Read read;
        read.at = bar.timestamp;
        read.trading_day = pine_time_tradingday_calendar(bar.timestamp);
        for (std::size_t i = 0; i < std::size(frames); ++i) {
            read.changed[i] = tf_change(prev_bar_timestamp_, bar.timestamp, frames[i], zone, hours);
            read.opens[i] = pine_time(bar.timestamp, frames[i], "", "", script_tf_, zone, hours);
            read.closes[i] = pine_time_close(bar.timestamp, frames[i], "", "", script_tf_, zone, hours);
        }
        reads.push_back(read);
    }
};

bool check(const Setup& setup, const std::string& chart) {
    const Days days(setup);
    const bool of_days = chart == "1D";
    std::vector<std::pair<Stamp, Stamp>> list;
    struct Expected {
        Stamp opens;
        std::size_t day;
    };
    std::vector<Bar> rows;
    std::vector<Expected> bars;
    std::size_t warmup = 0;
    for (std::size_t at = 0; at < days.all.size(); ++at) {
        const Day& day = days.all[at];
        if (!setup.ends || day.date <= setup.late) list.emplace_back(day.opens(), day.closes());
        if (day.date < bars_begin || day.date > bars_end) continue;
        for (const Stamp row : day.rows) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, row});
            // The bars of four hours count from the usual opening of the night and of the day part.
            const Stamp morning = (day.date * 24 + 9) * hour, part = row < morning ? day.usual : morning;
            const Stamp opens = of_days ? day.usual : part + (row - part) / (4 * hour) * (4 * hour);
            if (bars.empty() || bars.back().opens != opens) bars.push_back({opens, at});
        }
        if (!setup.live || (setup.ends ? day.date <= setup.late : day.date < monday)) warmup = rows.size();
    }

    Chart script(setup);
    bool taken = script.set_symbol_calendar(list);
    if (!setup.live) {
        if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
        taken = taken && !script.last_run_status();
    } else {
        taken = taken && script.stream_begin(rows.data(), static_cast<int>(warmup), "60", chart);
        // The list alone doesn't say that the usual bars are missing. The time does.
        for (auto i = warmup; taken && i < rows.size(); ++i)
            taken = script.stream_advance_time(rows[i].timestamp) && script.stream_push_bar(rows[i]);
        taken = taken && script.stream_end(false);
    }
    const auto name = std::string(setup.hours) + (setup.late == monday ? ", Monday" : ", Tuesday")
        + (setup.night ? " without its night" : " an hour late") + (setup.ends ? ", with which the list ends" : "")
        + (setup.live ? ", live" : "") + ", chart " + chart;
    const auto& reads = script.reads;
    if (!taken || !script.last_error().empty() || reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " chart bars and no error, got "
                  << reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    // Tells the first chart bar on which a value is another one.
    const auto compare = [&](const std::string& what, const auto& wanted, const auto& got) {
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const Stamp want = wanted(i), has = got(reads[i]);
            if (want == has) continue;
            std::cerr << "FAIL " << name << ", " << what << " on chart bar " << i + 1 << " of " << bars.size()
                      << ", opened at " << bars[i].opens << ": expected " << want << ", got " << has << '\n';
            ok = false;
            return;
        }
    };
    compare("the bar itself", [&](std::size_t i) { return bars[i].opens; }, [](const auto& read) { return read.at; });
    compare("time_tradingday", [&](std::size_t i) { return days.all[bars[i].day].date * day_length; },
            [](const auto& read) { return read.trading_day; });
    // On a chart within the day the first bar of that date has the usual opening as time("D"), a later one the
    // listed one.
    for (std::size_t frame = of_days ? 0 : 1; frame < std::size(frames); ++frame) {
        const auto of = [&](const char* function) { return function + std::string("(\"") + frames[frame] + "\")"; };
        compare(of("timeframe.change"), [&](std::size_t i) {
            return Stamp{i && days.period(frame, bars[i].day) != days.period(frame, bars[i - 1].day)};
        }, [frame](const auto& read) { return Stamp{read.changed[frame]}; });
        // A day has the opening of its bar. A week and a month have one opening on each of their bars, also on
        // those behind the end of the list. (1.16.0 is no measure for this: on the hours with a night it named the
        // usual evening, Sunday 17:00, on each bar of such a week, also where the list goes on.)
        compare(of("time"), [&](std::size_t i) {
            return frame ? days.first(frame, bars[i].day).opens() : bars[i].opens;
        }, [frame](const auto& read) { return read.opens[frame]; });
        // Within the day a period closes where the next one opens, on a chart of days with its last date.
        compare(of("time_close"), [&](std::size_t i) {
            return of_days ? days.last(frame, bars[i].day).closes() : days.last(frame, bars[i].day, true).opens();
        }, [frame](const auto& read) { return read.closes[frame]; });
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool night : {false, true})
        for (const Stamp late : {monday, monday + 1})
            for (const char* chart : {"1D", "240"}) {
                const char* const hours = night ? "1700-0100,0900-1500" : "0900-1500";
                ok &= check({hours, night, late, false, false}, chart);
                ok &= check({hours, night, late, true, false}, chart);
                ok &= check({hours, night, late, false, true}, chart);
                ok &= check({hours, night, late, true, true}, chart);
            }
    return ok ? 0 : 1;
}
