#include <pineforge/run_failure.hpp>
#include <pineforge/timeframe.hpp>

#include <cerrno>
#include <cstdint>
#include <limits>
#include <optional>
#include <system_error>

namespace {

constexpr std::int64_t midnight = 106751991167LL * 86'400'000;

// Which of the two inputs, midnight and `second`, falls off the clock: 1 or 2, 0 for
// neither and -1 for any other refusal.
int refused_input(const char* session, std::int64_t second) {
    pineforge::TimeframeAggregator days("D", "60", "UTC", session);
    int input = 0;
    try {
        for (const std::int64_t open : {midnight, second}) {
            ++input;
            days.feed({1, 1, 1, 1, 1, open});
        }
    } catch (const std::system_error& error) {
        const bool off_the_clock = error.code() == std::error_code(EOVERFLOW, std::generic_category())
            && pineforge::classify_run_failure(error).code
                == pineforge::RunFailureCode::engine_unclassified_error;
        return off_the_clock ? input : -1;
    }
    return 0;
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
    if (refused_input("", midnight + 7 * hour) != 2) return 2;
    // expectation corrected: 2 -> 1, because the bar that opens the day is asked whether
    // it ends it, too, and that takes tomorrow's time.
    if (refused_input("0000-0600", midnight + hour) != 1) return 3;
    return 0;
}
