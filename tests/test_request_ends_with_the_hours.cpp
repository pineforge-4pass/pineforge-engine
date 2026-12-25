// A request that the script makes while it runs shows a day, a pair of days, a week or a month first
// on the last chart bar inside the hours, whether or not the data has bars before the open or late
// trading. By the clock that begins a day at the open Monday's early bars still lie in the week
// before, but they don't keep it open. One bar alone at the close is the print there and counts for
// its day, so then the period shows first on that bar. Data with bars before the open have no such
// print: there that bar is late trading. The chart has bars of its own, 15 minutes each. The same
// timeframes written in the script show the same.
//
// expectation corrected: with one bar at the close and none before the open the periods showed first
// on the bar of 15:45 -> on the one of 16:00, because "a bar that opens exactly at the close of a day
// is the print there if no other bar follows it before the next session" (docs/pages/mtf.md).
// Version 1.16.0 shows all four there, with that bar in them, where they are written in the script.
// TradingView has no bar at the close itself: its day closes with the price of the closing print. Data
// that carries the print as a bar of its own has the same day only with it.
// usage: test_request_ends_with_the_hours plain|close|early|both|late
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr int width = 15;                // of a chart bar, in minutes
constexpr int opens = 570, closes = 960; // the hours 0930-1600, in minutes of the day
constexpr int behind = 300;              // New York behind UTC in winter, in minutes

// Days since 1970-01-01, and the place of such a day in its week: Monday is 1.
constexpr Stamp on(int year, int month, int date) {
    return native_calendar::native_civil_days(year, month, date);
}
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }

struct Case {
    std::string_view name;
    bool early;  // bars in the 90 minutes before each open
    int late;    // how many bars from each close on
};
constexpr Case cases[]{{"plain", false, 0}, {"close", false, 1}, {"early", true, 0}, {"both", true, 1},
                       {"late", false, 2}};

const std::vector<std::string> timeframes{"W", "M", "2D", "D"};

// Names the period that holds the i-th date. Pairs of days count the dates with bars from
// 1 January on, where the bars begin.
Stamp period(const std::string& timeframe, const std::vector<Stamp>& dates, std::size_t i) {
    if (timeframe == "D") return dates[i];
    if (timeframe == "2D") return static_cast<Stamp>(i / 2);
    if (timeframe == "W") return dates[i] - weekday(dates[i]);
    const auto civil = native_calendar::native_civil_date(dates[i]);
    return static_cast<Stamp>(civil.year * 12 + civil.month);
}

// Shows the volume of the last requested bar, at first none: for each timeframe as the script
// chooses it, and then for each as it is written there.
struct Chart final : source::PineStrategyHost {
    const std::vector<Bar>& bars;
    std::vector<double> shown = std::vector<double>(2 * timeframes.size(), 0);
    std::vector<std::vector<double>> reads;
    std::vector<std::optional<source::PineRuntimeSecurityCursor>> chosen;
    std::uint64_t fed = 0;

    explicit Chart(const std::vector<Bar>& input) : bars(input), chosen(timeframes.size()) {
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < timeframes.size(); ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown[timeframes.size() + static_cast<std::size_t>(id)] = bar.volume;
    }
    void on_source_bar(const Bar&) override {
        // As in a compiled script, such a request takes the bars up to the chart bar's end.
        for (const auto end = runtime_security_frontier(); fed < end; ++fed)
            for (std::size_t i = 0; i < chosen.size(); ++i) {
                if (!chosen[i]) chosen[i].emplace(make_runtime_security_cursor(timeframes[i], false, false, false));
                chosen[i]->feed({bars[fed], fed, fed + 1}, [&](const Bar& bar, bool complete) {
                    if (complete) shown[i] = bar.volume;
                }, [] {});
            }
        reads.push_back(shown);
    }
};

bool check(const Case& c) {
    // From Monday, 1 January 2024, to Tuesday, 6 February. January ends on a Wednesday. A bar in the
    // hours has a share for each day since the first date, one beside them has none.
    std::vector<Stamp> dates;
    for (Stamp date = on(2024, 1, 1); date <= on(2024, 2, 6); ++date)
        if (weekday(date) <= 5) dates.push_back(date);
    const int from = c.early ? opens - 90 : opens, until = closes + c.late * width;
    const int last = c.late == 1 && !c.early ? closes : closes - width;  // the last chart bar that counts
    std::vector<Bar> bars;
    for (const Stamp date : dates)
        for (int at = from; at < until; at += width) {
            const double price = static_cast<double>(bars.size() + 1);
            const double volume = at < opens || at >= closes ? 0 : static_cast<double>(date - dates.front() + 1);
            bars.push_back({price, price, price, price, volume, date * day + (at + behind) * minute});
        }

    Chart chart(bars);
    chart.set_syminfo_type("index");
    chart.set_syminfo_timezone("America/New_York");
    chart.set_syminfo_session("0930-1600");
    chart.run(bars.data(), static_cast<int>(bars.size()), std::to_string(width), std::to_string(width));
    if (chart.last_run_status() || !chart.last_error().empty() || chart.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED [" << c.name << "]: expected status 0 and " << bars.size() << " chart bars, got "
                  << chart.last_run_status() << " and " << chart.reads.size() << ", error='" << chart.last_error()
                  << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t request = 0; request < chart.shown.size(); ++request) {
        const auto& timeframe = timeframes[request % timeframes.size()];
        const bool written = request >= timeframes.size();
        double running = 0, over = 0;
        bool same = true;
        for (std::size_t bar = 0; bar < bars.size() && same; ++bar) {
            const std::size_t i = bar / static_cast<std::size_t>((until - from) / width);
            const int at = from + static_cast<int>(bar % static_cast<std::size_t>((until - from) / width)) * width;
            const Stamp held = period(timeframe, dates, i);
            if (at == from && (i == 0 || period(timeframe, dates, i - 1) != held)) running = 0;
            running += bars[bar].volume;
            // Behind the last date only the day is over.
            const bool ends = i + 1 < dates.size() ? period(timeframe, dates, i + 1) != held : timeframe == "D";
            if (ends && at == last) over = running;
            const double got = chart.reads[bar][request];
            if (got == over) continue;
            const auto date = native_calendar::native_civil_date(dates[i]);
            std::cerr << "FAIL [" << c.name << "] " << timeframe
                      << (written ? ", written in the script" : ", chosen while it runs") << ", on the chart bar of "
                      << date.year << '-' << date.month << '-' << date.day << ' ' << at / 60
                      << (at % 60 ? ":" : ":0") << at % 60 << ": expected the volume " << over << ", got " << got
                      << '\n';
            ok = same = false;
        }
    }
    return ok;
}
}  // namespace

int main(int argc, char** argv) {
    const std::string_view row = argc == 2 ? argv[1] : "";
    for (const auto& c : cases)
        if (c.name == row) return check(c) ? 0 : 1;
    std::cerr << "usage: test_request_ends_with_the_hours plain|close|early|both|late\n";
    return 1;
}
