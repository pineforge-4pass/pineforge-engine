#include <pineforge/pineforge.h>
#include <pineforge/engine.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000;
constexpr Stamp day = 24 * hour;
constexpr Stamp first = 1'893'542'400'000 - 12 * hour;  // 2030-01-02 00:00 at UTC+12

struct Reader final : source::PineStrategyHost {
    struct Reading {
        Stamp bar;
        Stamp daily_open;
    };
    std::vector<Reading> readings;

    void on_source_bar(const Bar& bar) override {
        readings.push_back({bar.timestamp, pine_time(bar.timestamp, "D", "", "", session_timeframe(),
                                                    syminfo_.timezone, syminfo_.session)});
    }
};
}  // namespace

int main() {
    Reader reader;
    reader.set_syminfo_timezone("Etc/GMT-12");
    reader.set_syminfo_session("0930-1600");
    auto* handle = static_cast<pineforge::BacktestEngine*>(&reader);
    const int result = strategy_add_syminfo_session_correction(handle, 20300103, "1100-1600");
    if (result != 0) {
        std::cerr << "NOT COMPARED: expected correction result 0, got " << result << '\n';
        return 1;
    }

    // 11:30 and 12:00 straddle UTC midnight but belong to the same local date.
    std::vector<pineforge::Bar> bars;
    for (Stamp midnight : {first, first + day, first + 2 * day}) {
        bars.push_back({10, 10, 10, 10, 1, midnight + 11 * hour + hour / 2});
        bars.push_back({10, 10, 10, 10, 1, midnight + 12 * hour});
    }
    reader.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    const auto& rows = reader.readings;
    if (reader.last_run_status() || !reader.last_error().empty() || rows.size() != bars.size()) {
        std::cerr << "NOT COMPARED: expected status 0, no error and " << bars.size()
                  << " bars, got " << reader.last_run_status() << ", '" << reader.last_error()
                  << "' and " << rows.size() << " bars\n";
        return 1;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (rows[i].bar != bars[i].timestamp) {
            std::cerr << "NOT COMPARED: expected bar at " << bars[i].timestamp
                      << ", got " << rows[i].bar << '\n';
            return 1;
        }
    }

    // Rule: each day keeps its own dated entry; made-up dates and prices
    constexpr Stamp regular =first + 9 * hour + hour / 2;
    constexpr Stamp want[] = {regular, first + day + 11 * hour, regular + 2 * day};
    bool failed = false;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto d = i / 2;
        if (rows[i].daily_open != want[d]) {
            std::cerr << "FAIL D" << d + 1 << " at " << rows[i].bar << ": time(\"D\") expected "
                      << want[d] << ", got " << rows[i].daily_open << '\n';
            failed = true;
        }
    }
    return failed ? 1 : 0;
}
