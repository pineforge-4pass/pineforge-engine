#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// "Elsewhere `time_close` is the end of the bar's last trading" (docs/pages/mtf.md). So on a chart of weeks or months
// that the run joins from shorter rows, time_close("2W") is the close of the last day that trades in these two weeks,
// and time_close("2M") that of the two months.
//
// So it is, too, where the first date of the two was off and nobody has told the run. Then the hours still date the
// chart bar on it. By the rows, or by the exchange's daily bars, this opening lies in the day before, which lasts until
// the next one opens. The two weeks before were taken for those of the bar, and time_close("2W") was the end of the
// bar's own week, a week too early.
//
// The other words speak of the bar's own period as well. As recorded on TradingView, on every one of 275 weekly bars
// timeframe.change("W") is true and time("W") is the bar's own time. On such a bar both named the week before. The
// bar opens its day, too, and the two weeks or months whose first one it is. What the second one of them names as
// their opening isn't compared: nothing is recorded where their first date was off.
//
// Monday, 2 February 2026, begins two weeks, and Monday, 2 March, two weeks and two months. Both are off, and so are
// 26 January, in the middle of two weeks, and 16 and 17 February, one behind the other. The prices are made up.
//
// A longer period than the bar's own can end with such a Monday, as August does with the 31st, and with it two months.
// By the hours the bar opens on that date, still in August, and nobody has told the run otherwise. So on a chart of
// weeks timeframe.change("M") is false on this bar and true on the next one, and time("M") says what it said on the bar
// before. Beside 1500-0500 the bar begins with rows, those of Friday's evening. "The night in front of a day off counts
// for the next date that trades, as recorded on TradingView" (test_saturday_behind_a_night.cpp). That is 1 September,
// and so the bar is one of September. Monday, 1 June, was off as well, and it begins a month: there
// timeframe.change("M") is true.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int date) { return native_calendar::native_civil_days(2026, month, date); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp begins = on(1, 5), ends = on(4, 10);  // the first Monday of the year, and a Friday that ends two weeks
constexpr Stamp off[]{on(1, 26), on(2, 2), on(2, 16), on(2, 17), on(3, 2)};
constexpr Stamp begins_june = on(6, 1), ends_august = on(8, 31);
bool trades(Stamp date) {
    return weekday(date) < 5 && date != begins_june && date != ends_august
        && std::find(std::begin(off), std::end(off), date) == std::end(off);
}

struct Market {
    const char* hours;
    int night, night_rows;  // when the night opens on its evening, in minutes, and its hours; 0 where there is none
    int opens, closes;      // of the day part, in minutes of the date
    bool friday;            // Monday's night is on Friday's evening, else on Sunday's
};
constexpr Market markets[]{{"0930-1600", 0, 0, 570, 960, false},
                           {"1800-1700", 0, 0, -360, 1020, false},
                           {"1900-0745,0830-1320", 1140, 13, 510, 800, false},
                           {"1900-0745,0830-1320:23456", 1140, 13, 510, 800, false},
                           {"1500-0500,0845-1345:23456", 900, 14, 525, 825, true}};

Stamp opening(const Market& market, Stamp date) {
    if (!market.night) return (date * 1440 + market.opens) * minute;
    do --date;
    while (market.friday && !trades(date));
    return (date * 1440 + market.night) * minute;
}
Stamp close_of(const Market& market, Stamp date) { return (date * 1440 + market.closes) * minute; }

// The last date that trades in the period of this one. Two weeks count from the year's first Monday on, two months from
// January on.
Stamp last_of(const std::string& timeframe, Stamp date) {
    Stamp behind;
    if (timeframe.back() == 'W') {
        const Stamp monday = date - weekday(date);
        behind = timeframe == "W" ? monday + 7 : monday - (monday - begins) % 14 + 14;
    } else {
        const int month = native_calendar::native_civil_date(date).month;
        behind = on(timeframe == "M" ? month + 1 : month + 2 - (month - 1) % 2, 1);
    }
    do --behind;
    while (!trades(behind));
    return behind;
}

struct Chart {
    const char* timeframe;
    const char* own;  // the same one, as a script writes it
    const char* two;
};
constexpr Chart charts[]{{"1W", "W", "2W"}, {"2W", "2W", "2W"}, {"1M", "M", "2M"}};

enum Told { nobody, by_file, as_days_off, by_list };
constexpr const char* ways[]{"nobody tells the days off", "beside the exchange's daily bars", "the days off are told",
                             "with a list of all trading days"};

struct Script final : source::PineStrategyHost {
    const Chart& chart;
    struct Read {
        Stamp of_bar, own, two;  // time_close, time_close() of the chart's timeframe, and that of two
        Stamp at, opens, opens_day, opens_two;  // time, and time() of the chart's timeframe, of a day and of two
        bool changes, two_change;               // timeframe.change() of the chart's timeframe, and of two
    };
    std::vector<Read> reads;

    explicit Script(const Chart& of) : chart(of) {}

private:
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto close = [&](const char* timeframe) {
            return pine_time_close(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
        };
        const auto open = [&](const char* timeframe) {
            return pine_time(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
        };
        const auto changes = [&](const char* timeframe) {
            return tf_change(prev_bar_timestamp_, bar.timestamp, timeframe, zone, hours);
        };
        reads.push_back({time_close(), close(chart.own), close(chart.two), bar.timestamp, open(chart.own), open("D"),
                         open(chart.two), changes(chart.own), changes(chart.two)});
    }
};

// The rows of a date that trades, and the exchange's daily bar.
void trade(const Market& market, Stamp date, std::vector<Bar>& rows, std::vector<Bar>& daily) {
    const Stamp opens = opening(market, date);
    daily.push_back({1, 1, 1, 1, 1, opens});
    const auto add = [&](Stamp at) { rows.push_back({1, 1, 1, 1, 1, at}); };
    for (int hour = 0; hour < market.night_rows; ++hour) add(opens + hour * 60 * minute);
    for (int at = market.opens; at < market.closes; at += 60) add((date * 1440 + at) * minute);
}

std::string when(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto date = native_calendar::native_civil_date(ms / (1440 * minute));
    const auto of_day = ms / minute % 1440;
    return std::to_string(date.month) + '-' + std::to_string(date.day) + ' ' + std::to_string(of_day / 60) + ':'
        + (of_day % 60 < 10 ? "0" : "") + std::to_string(of_day % 60);
}

bool check(const Market& market, const Chart& chart, Told told) {
    std::vector<Bar> rows, daily;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Stamp> bars;  // a date of each chart bar
    // The list goes on behind the data up to the end of the last two months.
    for (Stamp date = begins; date < on(5, 1); ++date) {
        if (!trades(date)) continue;
        list.emplace_back(opening(market, date), close_of(market, date));
        if (date > ends) continue;
        trade(market, date, rows, daily);
        // expectation corrected: the chart bars that begin in the data -> those that end in them, because "where the
        // data end inside a chart bar, that bar is not calculated" (docs/pages/native-engine.md). April has none.
        const Stamp last = last_of(chart.own, date);
        if (last <= ends && (bars.empty() || last_of(chart.own, bars.back()) != last)) bars.push_back(date);
    }
    Script script(chart);
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    bool ready = told != by_list || script.set_symbol_calendar(list);
    if (told == by_file) ready = script.set_native_security_feed("1D", daily.data(), static_cast<int>(daily.size()));
    for (std::size_t i = 0; told == as_days_off && i < std::size(off); ++i) {
        const auto civil = native_calendar::native_civil_date(off[i]);
        const auto date = static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
        ready = ready && script.add_session_holiday(date);
    }
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart.timeframe);
    const auto name = std::string("[") + market.hours + ", chart " + chart.timeframe + ", " + ways[told] + "]";
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " chart bars without an error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const Stamp own = close_of(market, last_of(chart.own, bars[i]));
        const Stamp two = close_of(market, last_of(chart.two, bars[i]));
        const auto same = [&](const std::string& word, Stamp expected, Stamp got) {
            if (expected == got) return;
            ok = false;
            std::cerr << "FAIL " << name << " " << word << " on the bar that ends at " << when(own) << ": expected "
                      << when(expected) << ", got " << when(got) << '\n';
        };
        const auto truth = [&](const std::string& timeframe, bool expected, bool got) {
            if (expected == got) return;
            ok = false;
            std::cerr << "FAIL " << name << " timeframe.change(\"" << timeframe << "\") on the bar that ends at "
                      << when(own) << ": expected " << expected << ", got " << got << '\n';
        };
        const auto& read = script.reads[i];
        same("time_close", own, read.of_bar);
        same(std::string("time_close(\"") + chart.own + "\")", own, read.own);
        same(std::string("time_close(\"") + chart.two + "\")", two, read.two);
        const bool first = i == 0 || last_of(chart.two, bars[i]) != last_of(chart.two, bars[i - 1]);  // of the two
        truth(chart.own, i > 0, read.changes);
        truth(chart.two, i > 0 && first, read.two_change);
        if (i == 0 && std::string(chart.own) == "M") continue;  // the data begin inside this month
        same(std::string("time(\"") + chart.own + "\")", read.at, read.opens);
        same("time(\"D\")", read.at, read.opens_day);
        if (first) same(std::string("time(\"") + chart.two + "\")", read.at, read.opens_two);
    }
    return ok;
}

// What a chart of weeks says of the month, and of two of them.
bool check_months(const Market& market, Told told) {
    static constexpr Chart chart{"1W", "M", "2M"};
    std::vector<Bar> rows, daily;
    std::vector<Stamp> bars;  // the date with which each chart bar begins: Monday, by the hours or by its night's rows
    for (Stamp date = on(5, 25); date <= on(9, 18); ++date) {
        if (trades(date)) trade(market, date, rows, daily);
        if (weekday(date) != 0) continue;
        bars.push_back(date);
        while (market.friday && !trades(bars.back())) ++bars.back();
    }
    Script script(chart);
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    const bool ready = told != by_file
        || script.set_native_security_feed("1D", daily.data(), static_cast<int>(daily.size()));
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart.timeframe);
    const auto name = std::string("[") + market.hours + ", months on a chart of weeks, " + ways[told] + "]";
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " chart bars without an error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    const auto month_of = [](Stamp date) { return native_calendar::native_civil_date(date).month; };
    bool ok = true;
    for (std::size_t i = 1; i < bars.size(); ++i) {
        const auto &read = script.reads[i], &before = script.reads[i - 1];
        const int month = month_of(bars[i]), last = month_of(bars[i - 1]);
        const auto fail = [&](const char* word, const std::string& expected, const std::string& got) {
            ok = false;
            std::cerr << "FAIL " << name << " " << word << " on the bar of " << when(bars[i] * 1440 * minute)
                      << ": expected " << expected << ", got " << got << '\n';
        };
        const auto truth = [&](const char* word, bool expected, bool got) {
            if (expected != got) fail(word, std::to_string(expected), std::to_string(got));
        };
        truth("timeframe.change(\"M\")", month != last, read.changes);
        truth("timeframe.change(\"2M\")", (month - 1) / 2 != (last - 1) / 2, read.two_change);
        // The first bar of a month can name its own time, so the second one isn't compared with it.
        if (i > 1 && month == month_of(bars[i - 2]) && read.opens != before.opens)
            fail("time(\"M\")", when(before.opens), when(read.opens));
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets) {
        for (const auto& chart : charts)
            for (const auto told : {nobody, by_file, as_days_off, by_list}) ok &= check(market, chart, told);
        for (const auto told : {nobody, by_file}) ok &= check_months(market, told);
    }
    return ok ? 0 : 1;
}
