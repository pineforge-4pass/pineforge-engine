// #1524: night_leg_first answers from the session's windows. A two-window list
// declared night window first gets its trading days whether or not it is one of
// the recorded lists, and a day mask does not change them. A recorded list is
// asserted against the stamps two_leg_trading_day_stamps documents (each trading
// day's session-day stamp, here its session open); the unrecorded list only
// against the recorded list of the same structure, moved by the shift of its
// windows.
#include <pineforge/bar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kDay = 1440 * kMinute;
constexpr std::int64_t kTuesday = 1704153600000LL;  // 2024-01-02 00:00 UTC

constexpr std::int64_t at(int hhmm, int day = 0) {
    return kTuesday + day * kDay + (hhmm / 100 * 60 + hhmm % 100) * kMinute;
}

int failures = 0;

void expect(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

// Bars inside the night window and the day window of every list below:
// Tuesday 18:00, Wednesday 09:00, Wednesday 18:00 and Thursday 09:00 UTC.
std::vector<std::int64_t> trading_days(const std::string& session) {
    std::vector<pineforge::Bar> bars;
    for (const std::int64_t ms : {at(1800), at(900, 1), at(1800, 1), at(900, 2)}) {
        bars.push_back(pineforge::Bar{1, 1, 1, 1, 1, ms});
    }
    const auto stamps = pineforge::internal::two_leg_trading_day_stamps(
        "UTC", session, bars.data(), static_cast<int>(bars.size()));
    return std::vector<std::int64_t>(stamps.begin(), stamps.end());
}

// Two trading days, each opened by a night window and holding the day window
// after it, and the next session-day's stamp that bounds them: the session
// open on Tuesday, Wednesday and Thursday.
std::vector<std::int64_t> opens_at(int hhmm) {
    return {at(hhmm), at(hhmm, 1), at(hhmm, 2)};
}
}  // namespace

int main() {
    struct Recorded {
        const char* windows;
        int open;
    };
    const Recorded recorded[] = {{"1725-0500,0845-1345", 1725}, {"1725-0500,0845-1346", 1725},
                                 {"1500-0500,0845-1345", 1500}, {"1500-0500,0845-1346", 1500}};
    for (const Recorded& list : recorded) {
        const std::string windows = list.windows;
        for (const std::string& session : {windows, windows + ":23456"}) {
            expect(trading_days(session) == opens_at(list.open), session + ": its trading days");  // engine rule, not measured
        }
    }

    // 1700-0435,0820-1320 is 1725-0500,0845-1345 with every window 25 minutes
    // earlier: the same trading days, each stamp 25 minutes earlier. This row
    // asserts a parse fact of the session string (the first window wraps
    // midnight, so the night leg comes first), not a market value.
    std::vector<std::int64_t> earlier = trading_days("1725-0500,0845-1345");
    for (std::int64_t& stamp : earlier) stamp -= 25 * kMinute;
    for (const std::string session : {"1700-0435,0820-1320", "1700-0435,0820-1320:23456"}) {
        expect(!earlier.empty() && trading_days(session) == earlier,
               session + ": the trading days of 1725-0500,0845-1345, 25 minutes earlier");
    }
    return failures == 0 ? 0 : 1;
}
