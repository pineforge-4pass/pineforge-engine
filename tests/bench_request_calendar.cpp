// Time an intraday request feed. Count only the engine's TZDIR reads;
// elapsed time is for comparison, not the verdict.
#include <pineforge/timeframe.hpp>
#include "../src/timezone.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>

namespace {
constexpr int bars = 262144;
constexpr std::int64_t start_ms = 1'704'067'200'000LL;
thread_local unsigned reads = 0;
}

extern "C" char* __real_getenv(const char*);
extern "C" char* __wrap_getenv(const char* name) {
    if (std::strcmp(name, "TZDIR") == 0) ++reads;
    return __real_getenv(name);
}

int main() {
    // A second run on the same thread must consult the environment again,
    // even when the parsed calendar is still resident.
    for (int run = 1; run <= 2; ++run) {
        pineforge::TimeframeAggregator request("4", "1", "UTC", "24x7");
        reads = 0;
        const auto start = std::chrono::steady_clock::now();
        {
            const pineforge::tz_util::ZoneRestoreScope scope;
            for (int i = 0; i < bars; ++i) {
                const auto time = start_ms + i * 60'000LL;
                const auto result = request.feed({1, 2, 0, 1, 1, time});
                const auto open = time - (i % 4) * 60'000LL;
                const int count = i % 4 + 1;
                if (result.bar.timestamp != open || result.sub_bar_count != count
                    || result.is_complete != (count == 4)) {
                    std::cerr << "NOT COMPARED bar=" << i << " open=" << result.bar.timestamp
                              << '/' << open << " count=" << result.sub_bar_count << '/' << count
                              << " complete=" << result.is_complete << '/' << (count == 4) << '\n';
                    return 1;
                }
            }
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const auto observed = reads;
        std::cout << "REQUEST_CALENDAR run=" << run << " bars=" << bars
                  << " ns_per_bar=" << std::chrono::duration<double, std::nano>(elapsed).count() / bars
                  << " TZDIR_reads=" << observed << "/1\n";
        if (observed != 1) return 1;
    }
}
