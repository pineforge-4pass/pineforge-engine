#include <pineforge/pineforge.h>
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
constexpr Stamp wed = 1'893'542'400'000;  // 2030-01-02 UTC

struct Reader final : source::PineStrategyHost {
    struct Row { Stamp at, weekly_close; };
    std::vector<Row> rows;

    void on_source_bar(const Bar& bar) override {
        const auto close = pine_time_close(bar.timestamp, "W", "", "", session_timeframe(),
                                           syminfo_.timezone, syminfo_.session);
        rows.push_back({bar.timestamp, close});
    }
};
}  // namespace

int main() {
    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session("0930-1600:23456");
    const int rc = strategy_add_syminfo_session_correction(
        static_cast<pineforge::BacktestEngine*>(&reader), 20300104, "0930-1300");
    if (rc != 0) {
        std::cerr << "NOT COMPARED: expected correction result 0, got " << rc << '\n';
        return 1;
    }
    constexpr Stamp first = wed + 9 * hour + hour / 2;
    pineforge::Bar bars[] = {{43, 43, 43, 43, 1, first}, {44, 44, 44, 44, 1, first + 7 * day}};
    reader.run(bars, 2, "D", "D");
    if (reader.last_run_status() || !reader.last_error().empty() || reader.rows.size() != 2) {
        std::cerr << "NOT COMPARED: expected status 0, no error, 2 bars; got "
                  << reader.last_run_status() << ", '" << reader.last_error() << "', "
                  << reader.rows.size() << " bars\n";
        return 1;
    }
    for (std::size_t i = 0; i < reader.rows.size(); ++i) {
        if (reader.rows[i].at != bars[i].timestamp) {
            std::cerr << "NOT COMPARED: expected bar " << bars[i].timestamp
                      << ", got " << reader.rows[i].at << '\n';
            return 1;
        }
    }

    // Rule: each day keeps its own dated entry; made-up dates and prices
    constexpr Stamp want[] = {wed + 2 * day + 13 * hour, wed + 9 * day + 16 * hour};
    bool failed = false;
    for (std::size_t i = 0; i < reader.rows.size(); ++i) {
        if (reader.rows[i].weekly_close != want[i]) {
            std::cerr << "FAIL at " << reader.rows[i].at << ": expected time_close(\"W\") "
                      << want[i] << ", got " << reader.rows[i].weekly_close << '\n';
            failed = true;
        }
    }
    return failed ? 1 : 0;
}
