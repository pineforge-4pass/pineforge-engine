#include <pineforge/run_failure.hpp>
#include <pineforge/timeframe.hpp>

#include <cerrno>
#include <cstdint>
#include <limits>
#include <optional>
#include <system_error>

namespace {

constexpr std::int64_t midnight = 106751991167LL * 86'400'000;

bool refuses_projection(const char* session, std::int64_t second) {
    pineforge::TimeframeAggregator days("D", "60", "UTC", session);
    days.feed({1, 1, 1, 1, 1, midnight});
    try {
        days.feed({1, 1, 1, 1, 1, second});
    } catch (const std::system_error& error) {
        return error.code() == std::error_code(EOVERFLOW, std::generic_category())
            && pineforge::classify_run_failure(error).code
                == pineforge::RunFailureCode::engine_unclassified_error;
    }
    return false;
}

} // namespace

int main() {
    constexpr std::int64_t hour = 3'600'000;
    // A confirmed first input can reach midnight even when its own end is off the clock.
    pineforge::TimeframeAggregator single("900", "450");
    if (!single.feed({1, 1, 1, 1, 1, midnight - 60'000}, std::nullopt, std::nullopt,
                     pineforge::NativeCloseConfirmation{true}).is_complete) return 6;
    // The last cell starts four hours before midnight and cannot outlive its day.
    if (pineforge::session_intraday_bucket_end_ms(midnight - 4 * hour, 20 * 3600,
                                                  "UTC", "24x7") != midnight) return 1;
    if (pineforge::session_intraday_bucket_end_ms(0, std::numeric_limits<std::int64_t>::max(),
                                                  "UTC", "") != 24 * hour) return 4;
    // The last input crosses midnight too. Only its relation to the end matters.
    pineforge::TimeframeAggregator cells("1200", "500");
    cells.feed({1, 1, 1, 1, 1, midnight - 4 * hour});
    if (!cells.feed({1, 1, 1, 1, 1, midnight - hour}).is_complete) return 5;
    // The next hour falls off the clock. In the shorter session only tomorrow does.
    if (!refuses_projection("", midnight + 7 * hour)) return 2;
    if (!refuses_projection("0000-0600", midnight + hour)) return 3;
    return 0;
}
