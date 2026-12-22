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
constexpr Stamp first = 1'893'542'400'000;  // Wednesday 2030-01-02 00:00 UTC

struct Reader final : source::PineStrategyHost {
    struct Reading {
        Stamp open;
        Stamp daily_close;
    };
    std::vector<Reading> readings;

    void on_source_bar(const Bar& bar) override {
        const auto close = pine_time_close(bar.timestamp, "D", "", "", session_timeframe(),
                                           syminfo_.timezone, syminfo_.session);
        readings.push_back({bar.timestamp, close});
    }
};
}  // namespace

int main() {
    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session("0930-1600");
    auto* handle = static_cast<pineforge::BacktestEngine*>(&reader);
    const int d1 = strategy_add_syminfo_session_correction(handle, 20300102, "0930-1300");
    const int d3 = strategy_add_syminfo_session_correction(handle, 20300104, "0930-1300");
    if (d1 != 0 || d3 != 0) {
        std::cerr << "NOT COMPARED: expected correction results 0/0, got " << d1 << '/' << d3 << '\n';
        return 1;
    }

    // Identical morning bars on all three days: the feed does not supply the close.
    std::vector<pineforge::Bar> bars;
    for (Stamp midnight : {first, first + day, first + 2 * day}) {
        bars.push_back({10, 10, 10, 10, 1, midnight + 9 * hour + hour / 2});
        bars.push_back({10, 10, 10, 10, 1, midnight + 10 * hour});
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
        if (rows[i].open != bars[i].timestamp) {
            std::cerr << "NOT COMPARED: expected bar at " << bars[i].timestamp
                      << ", got " << rows[i].open << '\n';
            return 1;
        }
    }

    // Rule: each day keeps its own dated entry; made-up dates and prices
    constexpr Stamp want[] = {first + 13 * hour, first + day + 16 * hour, first + 2 * day + 13 * hour};
    bool failed = false;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto d = i / 2;
        if (rows[i].daily_close != want[d]) {
            std::cerr << "FAIL D" << d + 1 << " at " << rows[i].open << ": time_close(\"D\")"
                      << " expected " << want[d] << ", got " << rows[i].daily_close << '\n';
            failed = true;
        }
    }
    return failed ? 1 : 0;
}
