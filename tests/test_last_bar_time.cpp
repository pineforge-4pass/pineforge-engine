#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

// last_bar_time is the opening of the last chart bar that is calculated: the
// value that time has on that bar. A chart built from finer bars does not end
// with the time of its last finer bar. The dates and prices are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000, hour = 60 * minute, day = 24 * hour;
constexpr std::int64_t monday = 4 * day;  // 5 January 1970

std::vector<Bar> bars_of(std::int64_t first, std::int64_t last, std::int64_t step) {
    std::vector<Bar> bars;
    for (auto open = first; open <= last; open += step) bars.push_back({100, 100, 100, 100, 1, monday + open});
    return bars;
}

struct Chart final : source::PineStrategyHost {
    std::vector<std::int64_t> time, last;
    std::int64_t told = -1;  // the first bar with barstate.islast

    explicit Chart(const char* session = "24x7") {
        set_syminfo_timezone("UTC");
        set_syminfo_session(session);
    }
    void on_source_bar(const Bar& bar) override {
        time.push_back(bar.timestamp - monday);
        last.push_back(last_bar_time_ - monday);
        if (barstate_islast_ && told < 0) told = time.back();
    }
    void play(const std::vector<Bar>& bars, const char* input, const char* chart, bool magnified = false) {
        run(bars.data(), static_cast<int>(bars.size()), input, chart, magnified);
    }
};

// `opens` is the opening of the last chart bar, in milliseconds from Monday on.
bool expect(const char* name, const Chart& chart, std::int64_t opens) {
    if (!chart.last_error().empty() || chart.time.empty() || chart.time.back() != opens) {
        std::cerr << "NOT COMPARED " << name << ": expected a last bar at " << opens / minute
                  << " and no error, got ";
        if (chart.time.empty()) std::cerr << "no bar";
        else std::cerr << chart.time.back() / minute;
        std::cerr << ", '" << chart.last_error() << "'\n";
        return false;
    }
    for (const auto last : chart.last) {
        if (last == opens) continue;
        std::cerr << "FAIL " << name << ": expected last_bar_time " << opens / minute << ", got " << last / minute
                  << " (minutes from Monday on)\n";
        return false;
    }
    return true;
}

constexpr auto quarter = 15 * minute, eleven = 23 * hour;

// One-minute bars from 23:00 to `until` on a 15-minute chart, with or without the chart's own bars.
bool minutes_until(const char* name, std::int64_t until, std::int64_t opens, bool own_bars = false) {
    Chart chart;
    const auto own = bars_of(eleven, eleven + 3 * quarter, quarter);
    if (own_bars && !chart.set_chart_bars(own.data(), static_cast<int>(own.size()))) return expect(name, chart, opens);
    chart.play(bars_of(eleven, until, minute), "1", "15", own_bars);
    return expect(name, chart, opens);
}

// The input of 16:00 makes a bar of its own, and that one is told to be the last.
bool print_at_the_close() {
    Chart chart("0930-1600");
    chart.play(bars_of(15 * hour, 16 * hour, minute), "1", "15");
    if (!expect("a print at the close", chart, 16 * hour)) return false;
    if (chart.told == 16 * hour) return true;
    std::cerr << "FAIL a print at the close: expected barstate.islast from 960 on, got " << chart.told / minute
              << " (minutes from Monday on)\n";
    return false;
}

bool daily_chart() {
    Chart chart;
    chart.play(bars_of(0, 2 * day + 23 * hour, hour), "60", "1D");
    return expect("a daily chart", chart, 2 * day);
}

// The daily bars of this market have the time 17:00, an hour before trading begins.
bool dated_by_a_feed() {
    Chart chart("1800-1700");
    auto bars = bars_of(18 * hour, day + 16 * hour, hour);
    const auto second = bars_of(day + 18 * hour, 2 * day + 16 * hour, hour);
    bars.insert(bars.end(), second.begin(), second.end());
    const auto daily = bars_of(17 * hour, day + 17 * hour, day);
    if (chart.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size())))
        chart.play(bars, "60", "1D");
    return expect("a day that a feed dates", chart, day + 17 * hour);
}

// From 1 January on the bars open on the 1st, 4th, 7th and 10th.
bool three_days() {
    Chart chart;
    chart.play(bars_of(0, 7 * day, day), "1D", "3D");
    return expect("a chart of three days", chart, 5 * day);
}

// The bar of 23:45 is cut by the start of the range, so it is the last one before it, and it runs
// ("a bar that opens before T is a warm-up bar", docs/pages/public-contract.md).
bool cut_by_a_range() {
    Chart chart;
    pf_selected_window_config_v1 range{};
    range.struct_size = sizeof range;
    range.version = 1;
    range.start_ms = monday + eleven + 50 * minute;
    range.end_ms = monday + 2 * day;
    if (strategy_set_selected_window_v1(static_cast<pf_strategy_t>(&chart), &range) == 0)
        chart.play(bars_of(eleven, eleven + 3 * quarter, quarter), "15", "15");
    return expect("a last bar that a range cuts", chart, eleven + 3 * quarter);
}

// The history ends inside the bar of 23:45, and the live bars complete it.
bool live_run() {
    Chart chart;
    const auto bars = bars_of(eleven, eleven + 59 * minute, minute);
    constexpr int history = 51;
    bool taken = chart.stream_begin(bars.data(), history, "1", "15");
    for (std::size_t i = history; taken && i < bars.size(); ++i) taken = chart.stream_push_bar(bars[i]);
    return expect("a live run", chart, eleven + 3 * quarter);
}
}  // namespace

int main() {
    const bool results[] = {
        minutes_until("finer bars", eleven + 59 * minute, eleven + 3 * quarter),
        minutes_until("finer bars that end inside a bar", eleven + 50 * minute, eleven + 2 * quarter),
        minutes_until("a last bar without finer bars", eleven + 44 * minute, eleven + 3 * quarter, true),
        minutes_until("a last bar with some of its finer bars", eleven + 50 * minute, eleven + 3 * quarter, true),
        print_at_the_close(),
        daily_chart(),
        dated_by_a_feed(),
        three_days(),
        cut_by_a_range(),
        live_run(),
    };
    for (const bool ok : results)
        if (!ok) return 1;
    return 0;
}
