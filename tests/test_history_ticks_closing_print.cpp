#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// A run that calculates at every tick of its history, on data with closing prints: one more bar
// each day, stamped at the close itself. "A batch lays it into the chart's bar that holds this
// time. On a chart of half hours that is a bar of its own." (docs/pages/native-engine.md). So the
// chart has the same bars as in a run that calculates once a bar, and each of them is calculated
// at its open, its two extremes and its close. The hours and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// UTC. Day 0 is a Monday.
constexpr Stamp at(int day, int hhmm) {
    return ((native_calendar::native_civil_days(2035, 2, 5) + day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Case {
    const char* name;
    const char* hours;
    int step;                  // minutes of one input
    const char* chart;
    std::vector<int> prints;   // at which times of a day trading ends, and one more bar comes
    std::vector<int> opens;    // a day's last bars of the chart from the hour before the first print on
    bool magnified = false;
};

// Each input has a price of its own, and a print stands out.
std::vector<Bar> inputs_of(const Case& c) {
    std::vector<Bar> out;
    for (int day = 0; day != 2; ++day) {
        const auto print = [&](Stamp time) {
            return std::any_of(c.prints.begin(), c.prints.end(), [&](int clock) { return at(day, clock) == time; });
        };
        for (auto time = at(day, 930); time <= at(day, 1600); time += c.step * minute) {
            // The hours of a case with two prints have a break between the first one and 13:00.
            if (c.prints.size() == 2 && time > at(day, c.prints[0]) && time < at(day, 1300)) continue;
            const double price = 100.0 + static_cast<double>(out.size() % 50) + (print(time) ? 200.0 : 0.0);
            out.push_back({price, price + 3, price - 2, price + 1, 1, time});
        }
    }
    return out;
}

class Script final : public source::PineStrategyHost {
public:
    struct Read {
        Stamp chart;
        double price;
    };
    std::vector<Read> reads;

    Script(const Case& c, bool every_tick) {
        source::PineStrategyConfig config;
        if (every_tick) {
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
            config.src_series_active = true;
        }
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session(c.hours);
    }

private:
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.timestamp, bar.close}); }
};

// The bars of the chart, each with the prices that it was calculated at.
struct ChartBar {
    Stamp open;
    std::vector<double> prices;
};
std::vector<ChartBar> chart_of(const Script& script) {
    std::vector<ChartBar> out;
    for (const auto& read : script.reads) {
        if (out.empty() || out.back().open != read.chart) out.push_back({read.chart, {}});
        out.back().prices.push_back(read.price);
    }
    return out;
}

std::string text(Stamp time) {
    char out[32];
    const auto minutes = (time - at(0, 0)) / minute;
    std::snprintf(out, sizeof out, "%s %02d:%02d", minutes < 1440 ? "Monday" : "Tuesday",
                  static_cast<int>(minutes / 60 % 24), static_cast<int>(minutes % 60));
    return out;
}

bool check(const Case& c) {
    const auto inputs = inputs_of(c);
    const int magnifier = c.magnified ? 1 : -1;
    Script once(c, false), ticks(c, true);
    for (auto* script : {&once, &ticks}) {
        script->run(inputs.data(), static_cast<int>(inputs.size()), std::to_string(c.step), c.chart, magnifier);
        if (script->last_run_status() == 0 && script->last_error().empty()) continue;
        std::printf("FAIL %s, %s: expected a run without an error, got '%s'\n", c.name,
                    script == &once ? "once a bar" : "at every tick", script->last_error().c_str());
        return false;
    }

    bool ok = true;
    const auto want = chart_of(once), got = chart_of(ticks);
    if (want.size() != got.size()) {
        std::printf("FAIL %s: %zu bars of the chart at every tick, expected %zu as once a bar\n", c.name, got.size(),
                    want.size());
        return false;
    }
    for (std::size_t i = 0; i < want.size(); ++i) {
        // The last of the ticks is the bar's close, and the other run reads that alone.
        if (got[i].open == want[i].open && got[i].prices.back() == want[i].prices.back()
            && (c.magnified ? got[i].prices.size() >= 4 : got[i].prices.size() == 4)) continue;
        std::printf("FAIL %s: bar %zu of the chart opens on %s and has %zu calculations up to %g, expected %s and %s up to %g\n",
                    c.name, i + 1, text(got[i].open).c_str(), got[i].prices.size(), got[i].prices.back(),
                    text(want[i].open).c_str(), c.magnified ? "4 or more" : "4", want[i].prices.back());
        ok = false;
    }

    // Both days have the bars that the hours give, and the prints are in the right ones.
    for (int day = 0; day != 2; ++day)
        for (const int open : c.opens) {
            const auto found = std::find_if(got.begin(), got.end(), [&](const auto& bar) { return bar.open == at(day, open); });
            const auto next = std::find_if(c.opens.begin(), c.opens.end(), [&](int other) { return other > open; });
            const bool holds = std::any_of(c.prints.begin(), c.prints.end(), [&](int print) {
                return open <= print && (next == c.opens.end() || print < *next);
            });
            if (found != got.end() && (found->prices.back() > 300) == holds) continue;
            std::printf("FAIL %s: expected a bar of the chart on %s that closes %s\n", c.name,
                        text(at(day, open)).c_str(), holds ? "with the closing print" : "without one");
            ok = false;
        }

    const auto& rows = ticks.history_tick_coverage();
    if (rows.size() != got.size()) {
        std::printf("FAIL %s: %zu bars in the report, expected %zu\n", c.name, rows.size(), got.size());
        return false;
    }
    for (const auto& row : rows) {
        if (row.reason.empty() && row.bodies == row.actual_points && row.actual_points == row.required_points) continue;
        std::printf("FAIL %s: the bar of %s has %d calculations at %d of %d points, and the reason '%s'\n", c.name,
                    text(row.chart_open_ms.value_or(0)).c_str(), row.bodies.value_or(0), row.actual_points,
                    row.required_points, row.reason.c_str());
        ok = false;
    }
    return ok;
}

constexpr char by_day[] = "0930-1600:23456";
constexpr char with_break[] = "0930-1130,1300-1600:23456";
}  // namespace

int main() {
    const Case cases[]{
        // The close cuts the chart's last bar, which holds the print.
        {"hours made from minutes", by_day, 1, "60", {1600}, {1430, 1530}},
        // The chart's bars end at the close, and the print has a bar for itself.
        {"half hours made from fives", by_day, 5, "30", {1600}, {1500, 1530, 1600}},
        {"the chart's own bars", by_day, 5, "5", {1600}, {1550, 1555, 1600}},
        // 10:30 to 11:30 is a whole bar, and 90 minutes from 11:00 on are cut by the break.
        {"a print in front of a break", with_break, 5, "60", {1130, 1600}, {1030, 1130, 1300, 1400, 1500, 1600}},
        {"a break inside a bar's hours", with_break, 5, "90", {1130, 1600}, {1100, 1300, 1430, 1600}},
        {"a day", by_day, 5, "1D", {1600}, {930}},
        // Where the inputs are the smaller bars themselves, the print is one of them, unless the
        // break has ended the chart's bar.
        {"45 minutes with the magnifier", by_day, 5, "45", {1600}, {1445, 1530}, true},
        {"half hours with the magnifier", by_day, 5, "30", {1600}, {1500, 1530, 1600}, true},
        {"45 minutes with the magnifier and a break", with_break, 5, "45", {1130, 1600},
         {1100, 1300, 1345, 1430, 1515, 1600}, true},
        // Where the smaller bars are made from inputs, it is in none of them.
        {"hours with the magnifier, made from minutes", by_day, 1, "60", {1600}, {1430, 1530}, true},
        {"half hours with the magnifier, made from minutes", by_day, 1, "30", {1600}, {1500, 1530, 1600}, true},
        {"90 minutes with the magnifier and a break", with_break, 5, "90", {1130, 1600}, {1100, 1300, 1430, 1600}, true},
        {"quarters with the magnifier", by_day, 1, "15", {1600}, {1530, 1545, 1600}, true},
    };
    bool ok = true;
    for (const auto& c : cases) ok &= check(c);
    return ok ? 0 : 1;
}
