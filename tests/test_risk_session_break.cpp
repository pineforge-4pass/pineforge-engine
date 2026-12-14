#include <pineforge/compat/pine/intraday_cap.hpp>

#include <cstdint>
#include <cstdio>

int main() {
    using pineforge::compat::pine::IntradayCap;
    constexpr std::int64_t minute = 60'000;
    constexpr std::int64_t monday = 1'736'121'600'000; // 2025-01-06 00:00 UTC
    const auto day = [](std::int64_t at, const char* session) {
        return IntradayCap::risk_day({at, session, "UTC"}).key;
    };
    constexpr char session[] = "0900-1130,1230-1500:23456";
    if (!IntradayCap::has_timed_session(session) ||
        IntradayCap::has_timed_session("0900-1130,bad:23456")) {
        std::fprintf(stderr, "FAIL risk clock: only a complete window list is timed\n");
        return 1;
    }
    // Kept at the earlier value: no TradingView reading yet.
    const auto morning = day(monday + (11 * 60 + 15) * minute, session);
    const auto afternoon = day(monday + (12 * 60 + 30) * minute, session);
    const auto next = day(monday + (24 + 9) * 60 * minute, session);
    if (afternoon != morning + 1 || next != afternoon + 1) {
        std::fprintf(stderr, "FAIL risk clock: expected one step per open, got %lld, %lld, %lld\n",
                     static_cast<long long>(morning), static_cast<long long>(afternoon),
                     static_cast<long long>(next));
        return 1;
    }
    return 0;
}
