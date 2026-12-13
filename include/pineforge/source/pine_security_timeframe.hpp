#pragma once

#include <pineforge/native_calendar.hpp>

#include <cmath>
#include <cstdint>
#include <string>

namespace pineforge::source {

inline const std::string& series_end_key() {
    static const std::string key = "series_end_ms";
    return key;
}

// The range includes its end. Compare the requested candle's open, so
// later inputs can finish that candle without starting another one.
inline bool past_request_end(std::int64_t open_ms, double end_ms,
                             const std::string& chart_tf, const std::string& requested_tf) {
    if (!std::isfinite(end_ms) || open_ms <= end_ms) return false;
    const auto chart = native_calendar::parse_timeframe(chart_tf);
    const auto requested = native_calendar::parse_timeframe(requested_tf);
    return chart && requested && native_calendar::compatibility(*chart, *requested).pairing
        == native_calendar::TimeframePairing::ScriptFiner;
}

inline bool same_calendar_timeframe(const native_calendar::Timeframe& requested,
                                    const native_calendar::Timeframe& chart) noexcept {
    return requested.is_calendar() && chart.is_calendar()
        && requested.unit() == chart.unit() && requested.count() == chart.count();
}

}  // namespace pineforge::source
