#include <pineforge/source/pine_strategy_host.hpp>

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
}  // namespace

int main() {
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
