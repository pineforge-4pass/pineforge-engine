#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// "Where the list opens a day before its usual hours do, in the pause behind the last close, that day opens there, also
// behind a day off" (docs/pages/timeframes.md). The hours here open a date on the evening before, so Wednesday's first
// rows lie on a Tuesday that the run is told of as off. Wednesday is one bar with all of its rows: on a chart of days,
// in a "2D" that begins with it, and in a request for "D" on a chart of an hour. With hours of two parts these rows
// also lie beside the slots, which the hours count on from 08:30. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp new_year = on(1, 1), monday = on(3, 10), tuesday = monday + 1, wednesday = monday + 2;

// The usual hours of a date, in minutes from the midnight before it, and how much earlier Wednesday opens.
struct Market {
    const char* hours;
    int opens, night_ends, day_opens, closes;
    int early;
};
constexpr Market markets[]{{"1800-1700:23456", 1080, 2460, 2460, 2460, 60},
                           {"1900-0745,0830-1320:23456", 1140, 1905, 1950, 2240, 180}};

// A bar: when it opens, the number of its last row, and how many rows it has.
struct Day {
    Stamp opens, last_row, rows;
};

struct Chart final : source::PineStrategyHost {
    std::vector<Day> bars, days;  // the chart's own, and those of the request

    explicit Chart(const char* hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
    }

private:
    static Day of(const Bar& bar) {
        return {bar.timestamp, static_cast<Stamp>(bar.close), static_cast<Stamp>(bar.volume)};
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) days.push_back(of(bar));
    }
    void on_source_bar(const Bar& bar) override { bars.push_back(of(bar)); }
};

// Rows of an hour from Monday to Friday, without the Tuesday. The list has all trading days of half a year. Without the
// 2nd of January the pairs of dates begin one date later.
bool check(const Market& market, const std::string& timeframe, bool later) {
    const std::size_t dates = timeframe == "2D" ? 2 : 1;  // in a bar
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Bar> rows;
    std::vector<Day> wanted;
    std::size_t place = 0, held = 0;
    for (Stamp date = new_year; date < on(7, 1); ++date) {
        if ((date + 3) % 7 > 4 || date == tuesday || (later && date == new_year + 1)) continue;
        const Stamp midnight = (date - 1) * 1440;
        const int opens = market.opens - (date == wednesday ? market.early : 0);
        list.emplace_back((midnight + opens) * minute, (midnight + market.closes) * minute);
        const bool begins = place++ % dates == 0;
        if (date < monday || date > monday + 4) continue;
        if (begins || wanted.empty()) {
            // Only whole bars are compared.
            if (!wanted.empty() && held < dates) wanted.pop_back();
            wanted.push_back({list.back().first, 0, 0});
            held = begins ? 0 : dates;
            if (!begins) wanted.back().rows = -1;  // it began before the rows
        }
        ++held;
        for (int at = opens; at < market.closes; at += 60) {
            if (at >= market.night_ends) at = std::max(at, market.day_opens);
            const auto number = static_cast<double>(rows.size() + 1);
            rows.push_back({number, number, number, number, 1, (midnight + at) * minute});
            if (wanted.back().rows >= 0) ++wanted.back().rows;
        }
        wanted.back().last_row = static_cast<Stamp>(rows.size());
    }
    if (held < dates) wanted.pop_back();
    if (wanted.front().rows < 0) wanted.erase(wanted.begin());

    Chart chart(market.hours);
    const bool taken = chart.add_session_holiday(20310311) && chart.set_symbol_calendar(list);
    if (taken) chart.run(rows.data(), static_cast<int>(rows.size()), "60", timeframe);
    const auto& bars = timeframe == "60" ? chart.days : chart.bars;
    const auto name = std::string(market.hours) + (timeframe == "60" ? ", the request for \"D\" on a chart of 60"
        : ", a chart of " + timeframe) + (later ? ", one date later" : "");
    if (!taken || !chart.last_error().empty() || bars.empty()) {
        std::cerr << "FAIL " << name << ": expected bars and no error, got " << bars.size() << " and '"
                  << chart.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const Day& want : wanted) {
        const auto got = std::find_if(bars.begin(), bars.end(),
                                      [&](const Day& bar) { return bar.opens >= want.opens; });
        if (got != bars.end() && got->opens == want.opens && got->last_row == want.last_row && got->rows == want.rows)
            continue;
        ok = false;
        std::cerr << "FAIL " << name << ": expected a bar of " << want.rows << " rows up to row " << want.last_row
                  << ", opened at " << want.opens << ", got ";
        if (got == bars.end()) std::cerr << "none\n";
        else std::cerr << got->rows << " up to row " << got->last_row << ", opened at " << got->opens << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const char* timeframe : {"1D", "60"}) ok &= check(market, timeframe, false);
        for (const bool later : {false, true}) ok &= check(market, "2D", later);
    }
    return ok ? 0 : 1;
}
