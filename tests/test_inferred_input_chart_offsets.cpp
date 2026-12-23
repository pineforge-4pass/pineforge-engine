#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr auto start = (4 * 24 + 9) * 60 * minute;

struct Chart final : source::PineStrategyHost {
    std::vector<std::int64_t> opens;
    std::int64_t next = 0, prior = 0;
    bool direct = false;

    void on_source_bar(const Bar& bar) override {
        opens.push_back(bar.timestamp);
        if (opens.size() == 1) {
            next = pine_time_offset(bar.timestamp, -1, "", "", "", 0, false);
            direct = scheduler_.next_source_bar(0).has_value();
        } else {
            prior = pine_time_offset(bar.timestamp, 1, "", "", "", 0, false);
        }
    }
};

// Every bar handed in for the chart is one of its bars, also without minutes.
// Only Tuesday and Thursday have some here, and Friday has no bar at all.
bool bars_without_minutes() {
    struct Days final : source::PineStrategyHost {
        std::vector<std::int64_t> opens, next, prior;
        void on_source_bar(const Bar& bar) override {
            opens.push_back(bar.timestamp);
            next.push_back(pine_time_offset(bar.timestamp, -1, "", "", "", 0, false));
            prior.push_back(pine_time_offset(bar.timestamp, 1, "", "", "", 0, false));
        }
    } host;
    constexpr auto day = 24 * 60 * minute;
    const std::vector<std::int64_t> opens{4 * day, 5 * day, 6 * day, 7 * day, 9 * day};
    std::vector<Bar> chart;
    for (const auto open : opens) chart.push_back({10, 10, 10, 10, 1, open});
    const Bar minutes[] = {{10, 10, 10, 10, 1, opens[1] + 9 * 60 * minute},
                           {10, 10, 10, 10, 1, opens[3] + 9 * 60 * minute}};
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    if (host.set_chart_bars(chart.data(), static_cast<int>(chart.size())))
        host.run(minutes, 2, "1", "1D", true);
    if (!host.last_error().empty() || host.opens != opens) {
        std::cerr << "NOT COMPARED: expected 5 daily bars and no error, got " << host.opens.size()
                  << " bars and '" << host.last_error() << "'\n";
        return false;
    }
    bool same = true;
    for (std::size_t i = 0; i < opens.size(); ++i) {
        // Behind the last bar the calendar tells the next day.
        const auto next = i + 1 < opens.size() ? opens[i + 1] : opens[i] + day;
        const auto prior = i ? opens[i - 1] : na<std::int64_t>();
        if (host.next[i] == next && host.prior[i] == prior) continue;
        same = false;
        std::cerr << "FAIL: bar " << i << " of the chart: expected next/prior " << next << '/' << prior
                  << ", got " << host.next[i] << '/' << host.prior[i] << '\n';
    }
    return same;
}
}  // namespace

int main() {
    if (!bars_without_minutes()) return 1;
    // A chart step spans all the minutes in one bar, even with an inferred input clock.
    Bar bars[10];
    for (int i = 0; i < 10; ++i) bars[i] = {10, 10, 10, 10, 1, start + i * minute};
    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("24x7");
    chart.run(bars, 10, "", "5");
    if (!chart.last_error().empty() || chart.opens.size() != 2) {
        std::cerr << "NOT COMPARED: expected 2 bars and no error, got " << chart.opens.size()
                  << " bars and '" << chart.last_error() << "'\n";
        return 1;
    }
    const auto second = start + 5 * minute;
    if (chart.opens[0] != start || chart.opens[1] != second) {
        std::cerr << "NOT COMPARED: expected opens " << start << '/' << second << ", got "
                  << chart.opens[0] << '/' << chart.opens[1] << '\n';
        return 1;
    }
    if (chart.next != second || chart.prior != start || chart.direct) {
        std::cerr << "FAIL: expected next/prior/direct " << second << '/' << start << "/0, got "
                  << chart.next << '/' << chart.prior << '/' << chart.direct << '\n';
        return 1;
    }
    return 0;
}
