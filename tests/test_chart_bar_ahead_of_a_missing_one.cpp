#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A run on finer rows can have the chart's own bars beside them (strategy_set_chart_bars). With the bar
// magnifier on, one of these without a row is played as it is. The next bar with rows can be missing among
// those handed in. The run joins it from its rows, and the one ahead of it still has none: it stays on the
// chart with its own prices. The same holds where the list of bars ends with it and the rows go on. Hours,
// days stamped at their opening or at midnight, and weeks. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp monday = 1'736'121'600'000;  // 6 January 2025, 0:00 UTC, day 0
constexpr int opens = 570, closes = 960;     // 09:30 and 16:00, in minutes

constexpr Stamp at(int day, int minutes) { return monday + (day * Stamp{1440} + minutes) * minute; }

// A chart bar: from one time to another, its stamp where it is handed in, whether it has rows and
// whether it is handed in.
struct Slot {
    Stamp from, until, stamp;
    bool rows = true, handed_in = true;
};

struct Host final : source::PineStrategyHost {
    std::vector<Bar> chart;

    Host() {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
    }
    void on_source_bar(const Bar& bar) override { chart.push_back(bar); }
};

int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

bool trades(Stamp ms) {
    const auto minutes = (ms - monday) / minute;
    return minutes / 1440 % 7 < 5 && minutes % 1440 >= opens && minutes % 1440 < closes;
}

// Each row has its number as its price, and each bar handed in one from 1001 on.
bool check(const std::string& name, const std::string& chart, int width, const std::vector<Slot>& slots) {
    std::vector<Bar> rows, own, want;
    for (const auto& slot : slots) {
        const auto first = rows.size();
        for (Stamp open = slot.from; slot.rows && open < slot.until; open += width * minute) {
            const double price = static_cast<double>(rows.size() + 1);
            if (trades(open)) rows.push_back({price, price, price, price, 1, open});
        }
        const double price = 1001 + static_cast<double>(own.size());
        if (slot.handed_in) own.push_back({price, price, price, price, 1, slot.stamp});
        if (slot.handed_in) want.push_back(own.back());
        else want.push_back({rows[first].open, rows.back().high, rows[first].low, rows.back().close,
                             static_cast<double>(rows.size() - first), slot.from});
    }
    Host host;
    const bool taken = host.set_chart_bars(own.data(), count(own));
    if (taken) host.run(rows.data(), count(rows), std::to_string(width), chart, true);
    if (!taken || !host.last_error().empty() || host.chart.size() != want.size()) {
        std::cerr << "FAIL [" << name << "]: expected " << want.size() << " chart bars without an error, got "
                  << host.chart.size() << ", '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < want.size(); ++i) {
        const Bar &got = host.chart[i], &expected = want[i];
        if (got.timestamp == expected.timestamp && got.open == expected.open && got.close == expected.close) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] bar " << i << ": expected " << expected.open << " to " << expected.close
                  << " at " << expected.timestamp << ", got " << got.open << " to " << got.close << " at "
                  << got.timestamp << '\n';
    }
    return ok;
}

// The bar at `quiet` has no rows. Those from `missing` on, so many of them, are not handed in.
bool check(const std::string& name, const std::string& chart, int width, std::vector<Slot> slots, std::size_t quiet,
           std::size_t missing, std::size_t lacks) {
    slots[quiet].rows = false;
    for (std::size_t i = missing; i < std::min(slots.size(), missing + lacks); ++i) slots[i].handed_in = false;
    return check(name, chart, width, slots);
}
}  // namespace

int main() {
    std::vector<Slot> hours, days, dated, weeks;
    for (const int day : {0, 1})
        for (int open = opens; open < closes; open += 60)
            hours.push_back({at(day, open), std::min(at(day, open + 60), at(day, closes)), at(day, open)});
    for (int day = 0; day < 12; ++day) {
        if (day % 7 > 4) continue;
        days.push_back({at(day, opens), at(day, closes), at(day, opens)});
        dated.push_back({at(day, opens), at(day, closes), at(day, 0)});
    }
    for (int week = 0; week < 4; ++week)
        weeks.push_back({at(7 * week, opens), at(7 * week + 4, closes), at(7 * week, opens)});

    bool ok = true;
    // The next one is missing, is there, is missing with the one behind it, and all that follow are missing.
    for (const std::size_t lacks : {1, 0, 2, 100}) {
        const std::string text = ", " + (lacks > 2 ? std::string("all") : std::to_string(lacks)) + " missing behind it";
        ok &= check("an hour without rows" + text, "60", 15, hours, 9, 10, lacks);
        ok &= check("the last hour of a day without rows" + text, "60", 15, hours, 6, 7, lacks);
        ok &= check("a day without rows" + text, "1D", 30, days, 3, 4, lacks);
        ok &= check("a day without rows, stamped at midnight" + text, "1D", 30, dated, 3, 4, lacks);
        ok &= check("a week without rows" + text, "1W", 30, weeks, 1, 2, lacks);
    }
    return ok ? 0 : 1;
}
