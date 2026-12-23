// SPDX-License-Identifier: Apache-2.0
// A run that calculates at every tick of its history, on a date with hours of its own.
//
// Rows that came beside these hours, behind an early close, ahead of a late opening or in a
// break, belong to the chart: each chart bar that has a row is calculated, and nothing is due
// there. The hours of the date still end the chart bar in front of them. With the magnifier
// the walk goes through the late rows, too. The prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

using Stamp = std::int64_t;
constexpr Stamp minute = 60'000;

// A time of day in New York in November 2021, five hours behind UTC. The 26th is a Friday.
constexpr Stamp at(int date, int clock) {
    return (native_calendar::native_civil_days(2021, 11, date) * 1440 + clock / 100 * 60 + clock % 100 + 300) * minute;
}
int clock_of(Stamp ms) {
    const auto minutes = (ms - at(26, 0)) / minute;
    return static_cast<int>(minutes / 60 * 100 + minutes % 60);
}

using Clocks = std::vector<int>;

// The rows of `step` minutes from `from` until before `until`, and `late` behind them.
Clocks rows(int step, int from, int until, const Clocks& late = {}) {
    Clocks clocks;
    for (auto stamp = at(26, from); stamp < at(26, until); stamp += step * minute) clocks.push_back(clock_of(stamp));
    clocks.insert(clocks.end(), late.begin(), late.end());
    return clocks;
}

struct Case {
    const char* name;
    const char* own;  // the hours of Friday the 26th, which trades from 09:30 to 16:00 otherwise
    const char* input_tf;
    const char* chart_tf;
    bool magnified;
    Clocks rows;           // where Friday's rows open
    Clocks opens, closes;  // Friday's chart bars, and what time_close says for each one
};

class Script final : public source::PineStrategyHost {
public:
    struct Read {
        Stamp open, close, named;  // the bar, time_close, and time_close(timeframe.period)
        double price;
    };
    std::vector<Read> reads;

    explicit Script(const char* own) {
        source::PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_type("stock");
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("0930-1600");
        add_session_correction(20211126, own);
    }
    void on_source_bar(const Bar& bar) override {
        const auto& chart = session_timeframe();
        const auto named = pine_time_close(bar.timestamp, chart, "", "", chart, syminfo_.timezone, syminfo_.session);
        reads.push_back({bar.timestamp, time_close(), named, bar.close});
    }
};

std::string text(const Clocks& clocks) {
    std::string out;
    for (const int clock : clocks) out += (out.empty() ? "" : " ") + std::to_string(clock);
    return out.empty() ? "nothing" : out;
}

bool check(const Case& c) {
    // Each row is higher than the one before it.
    std::vector<Bar> bars;
    const auto add = [&](Stamp open) {
        const double price = 100.0 + 10.0 * static_cast<double>(bars.size());
        bars.push_back({price, price + 4, price - 3, price + 1, 1, open});
    };
    const auto usual_day = [&](int date) {
        const auto step = std::atoi(c.input_tf) * minute;
        for (auto stamp = at(date, 930); stamp < at(date, 1600); stamp += step) add(stamp);
    };
    usual_day(24);
    const auto friday = bars.size();
    for (const int clock : c.rows) add(at(26, clock));
    const auto monday = bars.size();
    usual_day(29);

    Script script(c.own);
    script.run(bars.data(), static_cast<int>(bars.size()), c.input_tf, c.chart_tf, c.magnified);
    if (script.last_run_status() != 0 || !script.last_error().empty()) {
        std::printf("FAIL %s: expected a run without an error, got '%s'\n", c.name, script.last_error().c_str());
        return false;
    }

    bool ok = true;
    const auto same = [&](const char* what, const Clocks& got, const Clocks& expected) {
        if (got == expected) return;
        std::printf("FAIL %s: %s %s, expected %s\n", c.name, what, text(got).c_str(), text(expected).c_str());
        ok = false;
    };
    Clocks opens, closes, named;
    std::size_t chart_bars = 0;
    Stamp before = 0;
    for (const auto& read : script.reads) {
        if (read.open == before) continue;
        before = read.open;
        ++chart_bars;
        if (read.open < at(26, 0) || read.open >= at(27, 0)) continue;
        opens.push_back(clock_of(read.open));
        closes.push_back(clock_of(read.close));
        named.push_back(clock_of(read.named));
    }
    same("Friday's chart bars open at", opens, c.opens);
    same("they close at", closes, c.closes);
    same("by the chart's timeframe they close at", named, c.closes);

    // The last row of a chart bar has its highest price and its close. Both are visited.
    for (std::size_t i = friday; i < monday; ++i) {
        std::size_t k = 0;
        while (k + 1 < c.opens.size() && at(26, c.opens[k + 1]) <= bars[i].timestamp) ++k;
        const bool last = i + 1 == monday
            || (k + 1 < c.opens.size() && at(26, c.opens[k + 1]) <= bars[i + 1].timestamp);
        if (!last || !ok) continue;
        bool high = false;
        double close = 0;
        for (const auto& read : script.reads) {
            if (read.open != at(26, c.opens[k])) continue;
            high = high || read.price == bars[i].high;
            close = read.price;
        }
        if (high && close == bars[i].close) continue;
        std::printf("FAIL %s: the row of %d, high %g and close %g: the high was %s, the last price of its bar %g\n",
                    c.name, clock_of(bars[i].timestamp), bars[i].high, bars[i].close, high ? "visited" : "left out",
                    close);
        ok = false;
    }

    const auto& coverage = script.history_tick_coverage();
    if (coverage.size() != chart_bars) {
        std::printf("FAIL %s: %zu bars in the report, expected %zu\n", c.name, coverage.size(), chart_bars);
        ok = false;
    }
    for (const auto& row : coverage) {
        if (row.reason.empty() && row.bodies == row.actual_points && row.actual_points == row.required_points) continue;
        std::printf("FAIL %s: the bar of %lld has %d calculations at %d of %d points, and the reason '%s'\n", c.name,
                    static_cast<long long>(row.chart_open_ms.value_or(0)), row.bodies.value_or(0), row.actual_points,
                    row.required_points, row.reason.c_str());
        ok = false;
    }
    return ok;
}

}  // namespace

int main() {
    const Clocks hours{930, 1030, 1130, 1230, 1330}, hour_ends{1030, 1130, 1230, 1300, 1430};
    const Case cases[]{
        {"an hour behind an early close", "0930-1300", "60", "60", false, hours, hours, hour_ends},
        {"quarters behind an early close", "0930-1300", "15", "15", false, {1230, 1245, 1300, 1330},
         {1230, 1245, 1300, 1330}, {1245, 1300, 1315, 1345}},
        {"hours made from quarters", "0930-1300", "15", "60", false, rows(15, 930, 1300, {1300, 1330}), hours, hour_ends},
        {"hours with the magnifier", "0930-1300", "1", "60", true, rows(10, 930, 1300, {1305, 1330, 1333}), hours,
         hour_ends},
        // The magnifier's bars last ten minutes here, and the close cuts one in two.
        {"a close inside a smaller bar", "0930-1245", "1", "60", true, rows(10, 930, 1245, {1247, 1330}), hours,
         {1030, 1130, 1230, 1245, 1430}},
        {"a day with the magnifier", "0930-1300", "15", "1D", true, rows(15, 930, 1300, {1300, 1330}), {930}, {1300}},
        {"a day of late rows alone", "0930-1000", "30", "1D", false, {1030, 1100}, {930}, {1000}},
        {"rows ahead of a late opening", "1030-1600", "15", "60", false, [] {
             auto clocks = rows(15, 1030, 1600);
             clocks.insert(clocks.begin(), {930, 1000});
             return clocks;
         }(), {930, 1030, 1130, 1230, 1330, 1430, 1530}, {1030, 1130, 1230, 1330, 1430, 1530, 1600}},
        {"a row in a break", "0930-1100,1300-1600", "30", "30", false, {930, 1000, 1030, 1130, 1300, 1330},
         {930, 1000, 1030, 1130, 1300, 1330}, {1000, 1030, 1100, 1200, 1330, 1400}},
    };
    bool ok = true;
    for (const auto& c : cases) ok &= check(c);
    return ok ? 0 : 1;
}
