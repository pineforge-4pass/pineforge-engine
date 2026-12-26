#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A feed can send the price at which trading stops as one more row. It opens exactly where a part of the hours ends,
// such as noon in 0930-1200,1300-1600 or the end of a night. "It is the print there if no other bar follows before the
// hours open again" (docs/pages/mtf.md), and it belongs to its day. So a chart of days, weeks or months has it, and so
// have a requested day, week and month on every chart, whether the script names them at once or while it runs. If the
// market trades on in the break, none of the rows there is a print, and no day has them. On a chart where such a row
// makes a bar of its own, time("D") has the day on it in the one case and none in the other.
//
// Where a day opens at the close of the one before, as in 1700-1700, trading ends with the week alone. The print there
// is still Friday's. A day of its own would hold nothing but this row, and so would a month that began with it. The one
// chart that gives it such a day is that of single days, in the finished run and in the live one alike.
//
// A live run can't know what follows such a row. If it has been told of closing prints, its days, weeks and months have
// it at each chart bar as those of the finished run have.
//
// test_row_at_the_usual_close has the close of a day, and test_live_run_is_its_backtest the bar that a break cuts
// short. The rows are of 15 minutes and the dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp monday = 1'736'121'600'000;  // 6 January 2025, 0:00 UTC, day 0
constexpr int step = 15, last_day = 30, live_day = 15, january_ends = 25;  // on a Friday
constexpr Stamp at(int day, int minutes) { return monday + day * whole_day + minutes * minute; }

struct Part {
    int opens, closes;  // in minutes of the day, below 0 on the evening before
};
struct Market {
    const char* hours;
    std::vector<Part> parts;       // of each weekday
    bool ends_with_week = false;  // and at no other time
    bool night_apart = false;     // a chart of days takes "every bar" on such hours (docs/pages/mtf.md)
};
const Market comma{"0930-1200,1300-1600", {{570, 720}, {780, 960}}};
const Market joined{"0930-1200U1300-1600", {{570, 720}, {780, 960}}};
const Market evening{"1900-0745,0830-1315", {{-300, 465}, {510, 795}}, false, true};
const Market round_the_clock{"1700-1700", {{-420, 1020}}, true};

struct Row {
    Bar bar;
    int day;
    bool in_break, counts;  // for its day
};
// Over history a print lies in front of each break alone, and on one day in five the market trades on there. A live run
// gets a print at each close.
std::vector<Row> rows_of(const Market& market, bool live) {
    std::vector<Row> rows;
    const auto add = [&](int day, int time, bool in_break, bool counts) {
        const auto k = static_cast<long long>(rows.size() + 1);
        const double price = 1000.0 + static_cast<double>((k * 7919 + k / 7 * 131) % 997);
        rows.push_back({{price, price + 1, price - 1, price + 0.5, 1.0 + static_cast<double>(k % 7), at(day, time)},
                        day, in_break, counts});
    };
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4) continue;
        for (const Part& part : market.parts) {
            for (int time = part.opens; time < part.closes; time += step) add(day, time, false, true);
            const bool ends_day = &part == &market.parts.back();
            if (market.ends_with_week ? day % 7 != 4 : ends_day && !live) continue;
            const bool goes_on = !live && !market.ends_with_week && day % 5 == 3;
            add(day, part.closes, true, !goes_on);
            if (goes_on) add(day, part.closes + step, true, false);
        }
    }
    return rows;
}
std::vector<Bar> bars_of(const std::vector<Row>& rows) {
    std::vector<Bar> bars;
    for (const Row& row : rows) bars.push_back(row.bar);
    return bars;
}

const std::string units = "DWM";
std::string name_of(char unit) { return std::string("1") + unit; }
std::string units_on(const std::string& chart) {
    const auto place = units.find(chart.back());
    return place == units.npos ? units : units.substr(place);
}
// The days, the weeks or the months of the rows that count, or of all of them.
std::vector<Bar> expected(const std::vector<Row>& rows, char unit, bool all_rows) {
    const auto period = [&](int day) { return unit == 'D' ? day : unit == 'W' ? day / 7 : day > january_ends ? 1 : 0; };
    std::vector<Bar> all;
    int newest = -1;
    for (const Row& row : rows) {
        if (!row.counts && !all_rows) continue;
        if (period(row.day) != newest) {
            newest = period(row.day);
            all.push_back(row.bar);
            continue;
        }
        Bar& bar = all.back();
        bar.high = std::max(bar.high, row.bar.high);
        bar.low = std::min(bar.low, row.bar.low);
        bar.close = row.bar.close;
        bar.volume += row.bar.volume;
    }
    return all;
}

struct Script final : source::PineStrategyHost {
    std::vector<Bar> own;                  // the chart's bars
    std::vector<Stamp> day_opens;          // time("D") on each of them
    std::vector<std::vector<Bar>> whole;   // each requested bar that is over: named at once, then while the run goes on
    std::vector<std::vector<Bar>> newest;  // at each chart bar the last one of each request

    Script(const Market& market, const std::string& chart, bool told)
        : asked_(units_on(chart)), day_opens_shown_(chart == "15") {
        whole.resize(2 * asked_.size());
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        // The data begin long before the rows, so the first month counts.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>(at(-100, 0)));
        if (told) set_syminfo_metadata("closing_prints", 1);
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asked_.size(); ++i)
            register_security_eval(static_cast<int>(i), name_of(asked_[i]), input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool over) override {
        if (over) take(static_cast<std::size_t>(id), bar);
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        request_during_the_run();
        own.push_back(bar);
        if (day_opens_shown_)
            day_opens.push_back(pine_time(bar.timestamp, "1D", "", "", script_tf_, syminfo_.timezone,
                                          syminfo_.session));
        std::vector<Bar> last;
        for (const auto& bars : whole) last.push_back(bars.empty() ? Bar{} : bars.back());
        newest.push_back(std::move(last));
    }

private:
    void take(std::size_t place, const Bar& bar) {
        auto& bars = whole[place];
        if (bars.empty() || bars.back().timestamp != bar.timestamp) bars.push_back(bar);
        else bars.back() = bar;
    }
    // A script that works its timeframes out asks for each of them here.
    void request_during_the_run() {
        if (made_.empty()) {
            made_.reserve(asked_.size());
            for (const char unit : asked_)
                made_.push_back(make_runtime_security_cursor(name_of(unit), false, false, false));
        }
        const std::uint64_t given = runtime_security_frontier();
        for (std::size_t i = 0; i < made_.size(); ++i) {
            const auto publish = [&](const Bar& bar, bool over) {
                if (over) take(asked_.size() + i, bar);
            };
            const auto begin = [] {};
            for (std::uint64_t row = next_row_; row < given; ++row)
                made_[i].feed({runtime_contexts().row(row).value(), row, row + 1}, publish, begin);
            made_[i].feed({{}, given, given, false}, publish, begin);
        }
        next_row_ = given;
    }

    std::string asked_;
    bool day_opens_shown_;
    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t next_row_ = 0;
};

bool alike(const Bar& one, const Bar& other) {
    return one.open == other.open && one.high == other.high && one.low == other.low && one.close == other.close
        && one.volume == other.volume;
}
std::string words(const Bar& bar) {
    return "high " + std::to_string(bar.high) + ", low " + std::to_string(bar.low) + ", close "
        + std::to_string(bar.close) + ", volume " + std::to_string(bar.volume);
}
std::string when(Stamp time) {
    if (is_na(time)) return "na";
    const auto minutes = (time - monday) / minute + 1440, clock = minutes % 1440;
    return "day " + std::to_string(minutes / 1440 - 1) + ", " + std::to_string(clock / 60)
        + (clock % 60 < 10 ? ":0" : ":") + std::to_string(clock % 60);
}
bool say(const Market& market, const std::string& chart, bool live, const std::string& what) {
    std::cerr << "FAIL [" << market.hours << ", chart \"" << chart << '"' << (live ? ", live" : "") << "]: " << what
              << '\n';
    return false;
}

bool over_history(const Market& market, const std::string& chart) {
    const auto fail = [&](const std::string& what) { return say(market, chart, false, what); };
    const auto rows = rows_of(market, false);
    const auto bars = bars_of(rows);
    Script script(market, chart, false);
    script.run(bars.data(), static_cast<int>(bars.size()), std::to_string(step), chart);
    if (!script.last_error().empty()) return fail("the run stops: " + script.last_error());

    // The last bar of the data can still be open.
    const bool of_days = units.find(chart.back()) != units.npos;
    const auto compare = [&](const std::string& name, const std::vector<Bar>& got, char unit) {
        const auto want = expected(rows, unit, of_days && market.night_apart);
        if (got.size() > want.size() || got.size() + 1 < want.size())
            return fail(name + " has " + std::to_string(got.size()) + " bars, expected " + std::to_string(want.size()));
        for (std::size_t i = 0; i < got.size(); ++i)
            if (!alike(got[i], want[i]))
                return fail(name + ", bar " + std::to_string(i) + ": " + words(got[i]) + ". Expected "
                            + words(want[i]));
        return true;
    };
    bool ok = true;
    const auto asked = units_on(chart);
    if (of_days) ok &= compare("the chart", script.own, chart.back());
    for (std::size_t i = 0; i < script.whole.size(); ++i) {
        const char unit = asked[i % asked.size()];
        ok &= compare('"' + name_of(unit) + (i < asked.size() ? "\"" : "\", requested while the run goes on,"),
                      script.whole[i], unit);
    }
    if (chart != std::to_string(step)) return ok;
    const auto looks = script.day_opens.size();
    if (looks != rows.size())
        return fail(std::to_string(looks) + " chart bars, expected " + std::to_string(rows.size()));
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Row& row = rows[i];
        const Stamp want = row.counts ? at(row.day, market.parts.front().opens) : na<Stamp>();
        const Stamp got = script.day_opens[i];
        if (row.in_break && got != want && !(is_na(got) && is_na(want)))
            return fail("time(\"D\") on " + when(row.bar.timestamp) + " is " + when(got) + ", expected " + when(want));
    }
    return ok;
}

bool told_live(const Market& market, const std::string& chart) {
    const auto fail = [&](const std::string& what) { return say(market, chart, true, what); };
    const auto rows = rows_of(market, true);
    const auto bars = bars_of(rows);
    const auto known = static_cast<std::size_t>(
        std::find_if(rows.begin(), rows.end(), [](const Row& row) { return row.day == live_day; }) - rows.begin());
    Script finished(market, chart, true), live(market, chart, true);
    finished.run(bars.data(), static_cast<int>(bars.size()), std::to_string(step), chart);
    bool goes = live.stream_begin(bars.data(), static_cast<int>(known), std::to_string(step), chart);
    for (std::size_t i = known; goes && i < bars.size(); ++i) goes = live.stream_push_bar(bars[i]);
    if (!goes || !live.stream_end(false)) return fail("the live run stops: " + live.last_error());

    // The rows can end inside the last chart bar. Only the finished run shows it.
    const auto all = finished.newest.size(), got = live.newest.size();
    if (got == 0 || (all != got && all != got + 1))
        return fail(std::to_string(got) + " chart bars, expected " + std::to_string(all));
    const auto asked = units_on(chart);
    for (std::size_t i = 0; i < got; ++i)
        for (std::size_t j = 0; j < live.newest[i].size(); ++j) {
            const Bar &want = finished.newest[i][j], &is = live.newest[i][j];
            if (!alike(want, is) || want.timestamp != is.timestamp)
                return fail('"' + name_of(asked[j % asked.size()]) + "\" on " + when(finished.own[i].timestamp) + ": "
                            + words(is) + ". The finished run has " + words(want));
        }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market* const market : {&comma, &joined, &evening, &round_the_clock})
        for (const char* const chart : {"15", "45", "60", "1D", "1W"})
            if (chart != std::string("1D") || !market->ends_with_week) ok &= over_history(*market, chart);
    for (const Market* const market : {&comma, &joined, &evening, &round_the_clock})
        for (const char* const chart : {"15", "45", "60", "1D"}) ok &= told_live(*market, chart);
    return ok ? 0 : 1;
}
