// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <ctime>
#include <dlfcn.h>
#include <iostream>

namespace {
std::size_t conversions = 0;
}

// Count civil date decompositions, including those inside inlined lookups.
extern "C" std::tm* gmtime_r(const std::time_t* seconds, std::tm* out) noexcept {
    static const auto real = reinterpret_cast<decltype(&::gmtime_r)>(dlsym(RTLD_NEXT, "gmtime_r"));
    ++conversions;
    return real(seconds, out);
}

int main() {
    using namespace pineforge;
    const auto day = native_calendar::native_civil_days(2024, 1, 31);
    const auto start = (day * 1440 + 14 * 60) * 60000;
    TimeframeAggregator month("M", "1", "UTC", "0930-1600:23456");
    conversions = 0;
    for (int i = 0; i < 120; ++i) {
        const double p = 100 + i;
        const Bar bar{p, p + 2, p - 1, p + 1, 1, start + i * 60000};
        const auto result = month.feed(bar, std::nullopt, std::nullopt, "1", "M");
        if (result.sub_bar_count != i + 1 || result.is_complete != (i == 119)
            || result.bar.open != 100 || result.bar.high != p + 2 || result.bar.low != 99
            || result.bar.close != p + 1 || result.bar.volume != i + 1) {
            std::cerr << "FAIL: input " << i << ", bars " << result.sub_bar_count << '/' << i + 1
                      << ", complete " << result.is_complete << '/' << (i == 119) << '\n';
            return 1;
        }
    }
    if (!conversions) {
        std::cerr << "NOT COMPARED: date conversions 0, expected a positive count\n";
        return 1;
    }
    // Only the label, the current and following day, and the monthly
    // close need dates. No further conversion is due for each minute.
    if (conversions > 16) {
        std::cerr << "FAIL: month boundary conversions " << conversions << "/16\n";
        return 1;
    }
}
