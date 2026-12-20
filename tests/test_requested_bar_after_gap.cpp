#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <iostream>
#include <optional>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr auto day = 1440 * minute;
constexpr auto start = 4 * day + 9 * 60 * minute;

bool check(const char* target, const char* session, std::int64_t only, std::int64_t after,
           std::optional<std::int64_t> caller_end = std::nullopt) {
    TimeframeAggregator bars(target, "15", "UTC", session);
    const auto feed = [&](std::int64_t time, double price, std::optional<std::int64_t> next,
                          std::optional<std::int64_t> end = std::nullopt) {
        const Bar bar{price, price, price, price, 1, time};
        return bars.feed(bar, next, end, "15", target, NativeCloseConfirmation{true});
    };
    const auto first = feed(start, 10, start + 15 * minute);
    const auto second = feed(start + 15 * minute, 20, only);
    if (first.is_complete || second.is_complete || second.sub_bar_count != 2) {
        std::cerr << "NOT COMPARED " << target << ": expected completions/count 0/0/2, got "
                  << first.is_complete << '/' << second.is_complete << '/' << second.sub_bar_count << '\n';
        return false;
    }

    // The only input in the next period finishes both bars, oldest first.
    const auto pair = feed(only, 30, after, caller_end);
    const auto& prior = pair.earlier_completion;
    if (!prior || prior->bar.close != 20 || prior->sub_bar_count != 2
        || !pair.is_complete || pair.bar.close != 30 || pair.sub_bar_count != 1
        || bars.last_completed().close != 30) {
        std::cerr << "FAIL " << target << ": expected 20 (2 inputs) then 30 (1), got ";
        if (prior) std::cerr << prior->bar.close << " (" << prior->sub_bar_count << ") then ";
        std::cerr << pair.bar.close << " (" << pair.sub_bar_count << "), complete="
                  << pair.is_complete << ", last=" << bars.last_completed().close << '\n';
        return false;
    }
    const auto next = feed(after, 40, std::nullopt);
    if (next.is_complete || next.earlier_completion || next.bar.close != 40) {
        std::cerr << "FAIL " << target << ": expected only a forming 40, got " << next.bar.close
                  << ", complete=" << next.is_complete << ", prior=" << bool(next.earlier_completion) << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    // A later session establishes the early end of the hour. The calendar
    // periods end at midnight on the last input's own clock.
    const bool hour = check("60", "0900-1600", start + 60 * minute, start + day);
    const bool daily = check("D", "24x7", 6 * day - 15 * minute, 6 * day);
    const bool two_days = check("2D", "24x7", 8 * day - 15 * minute, 8 * day);
    // Only the first quarter of the final hour traded. The chart reaches midnight.
    const bool caller = check("D", "24x7", 6 * day - 60 * minute, 6 * day, 6 * day);
    return hour && daily && two_days && caller ? 0 : 1;
}
