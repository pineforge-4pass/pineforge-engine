#include <pineforge/compat/pine/intraday_cap.hpp>

#include <cstdint>
#include <cstdio>

int main() {
    using pineforge::compat::pine::IntradayCap;
    constexpr std::int64_t minute = 60'000;
    constexpr std::int64_t monday = 1'736'121'600'000; // 2025-01-06 00:00 UTC
    const auto day = [](std::int64_t at, const char* session) {
        return IntradayCap::session_day_key(at, session, "UTC");
    };
    constexpr char session[] = "0900-1130,1230-1500:23456";
    const auto morning = day(monday + (11 * 60 + 15) * minute, session);
    const auto afternoon = day(monday + (12 * 60 + 30) * minute, session);
    const auto next = day(monday + (24 + 9) * 60 * minute, session);
    // Expectation corrected: a number one higher with each opening -> the opening itself.
    constexpr auto opens = monday + 9 * 60 * minute, opens_again = monday + (12 * 60 + 30) * minute,
                   opens_next = opens + 24 * 60 * minute;
    if (morning != opens || afternoon != opens_again || next != opens_next) {
        std::fprintf(stderr, "FAIL risk clock: expected the openings %lld, %lld, %lld, got %lld, %lld, %lld\n",
                     static_cast<long long>(opens), static_cast<long long>(opens_again),
                     static_cast<long long>(opens_next), static_cast<long long>(morning),
                     static_cast<long long>(afternoon), static_cast<long long>(next));
        return 1;
    }
    return 0;
}
