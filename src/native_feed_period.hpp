#pragma once

#include <pineforge/native_calendar.hpp>

#include <optional>
#include <string_view>
#include <utility>

namespace pineforge::internal {

using NativeFeedPeriod = std::pair<native_calendar::TimeframeUnit, int>;
inline constexpr NativeFeedPeriod daily_feed_period{native_calendar::TimeframeUnit::Day, 1};

inline NativeFeedPeriod native_feed_period(const native_calendar::Timeframe& tf) noexcept {
    // Keep calendar units distinct. Express whole minutes of seconds in
    // minutes so fixed aliases agree without multiplying a parsed count.
    using Unit = native_calendar::TimeframeUnit;
    if (tf.unit() == Unit::Second && tf.count() % 60 == 0)
        return {Unit::Minute, tf.count() / 60};
    return {tf.unit(), tf.count()};
}

inline std::optional<NativeFeedPeriod> native_feed_period(std::string_view spelling) {
    if (const auto tf = native_calendar::parse_timeframe(spelling))
        return native_feed_period(*tf);
    return std::nullopt;
}

// "D" and "1D" name one timeframe, and so do "60S" and "1". Every bar that a request shows asks for this. The text of
// days, weeks and months ends with a capital letter of its own. So two texts that end differently, one of them with
// such a letter, never name one timeframe. Nor do two counts of minutes that differ: they are digits alone, and each
// count is written in one way. Neither text has to be read then.
inline bool same_timeframe(std::string_view one, std::string_view other) {
    if (one == other) return true;
    if (one.empty() || other.empty()) return false;
    const auto by_calendar = [](char last) { return last == 'D' || last == 'W' || last == 'M'; };
    const auto in_minutes = [](char last) { return last >= '0' && last <= '9'; };
    if (one.back() != other.back() && (by_calendar(one.back()) || by_calendar(other.back()))) return false;
    if (in_minutes(one.back()) && in_minutes(other.back())) return false;
    const auto period = native_feed_period(one);
    return period && period == native_feed_period(other);
}

} // namespace pineforge::internal
