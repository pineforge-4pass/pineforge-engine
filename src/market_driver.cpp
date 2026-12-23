#include <pineforge/engine.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/native_run_spec.hpp>
#include "native_calendar_memo.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace pineforge {
inline namespace native_driver_v5 {

namespace {

bool finite_bar_prices_and_shape(const Bar& bar) noexcept {
    if (!std::isfinite(bar.open)) return false;
    if (!std::isfinite(bar.high)) return false;
    if (!std::isfinite(bar.low)) return false;
    if (!std::isfinite(bar.close)) return false;
    if (bar.low > std::min(bar.open, bar.close)) return false;
    if (bar.high < std::max(bar.open, bar.close)) return false;
    return true;
}

bool valid_volume(const Bar& bar) noexcept {
    return std::isfinite(bar.volume) && bar.volume >= 0.0;
}

bool preflight_bar_structurally_valid(const NativeRunSpec& spec, const Bar& bar,
                                      NativeInputPolicy policy) noexcept {
    if (native_feed_accepts_signed_prices(spec.legacy_tolerance)) {
        // Any finite price, and a volume that can be missing.
        return native_signed_bar_structurally_valid(bar);
    }
    if (policy != NativeInputPolicy::Batch
        && native_feed_tolerance_enabled(
            spec.legacy_tolerance, NativeFeedTolerance::WarmupNonNegativeOHLC)) {
        return finite_bar_prices_and_shape(bar) && bar.low >= 0.0 && valid_volume(bar);
    }
    return native_bar_structurally_valid(bar);
}

bool legacy_tolerant_slot_labels(const NativeRunSpec& spec) noexcept {
    return spec.slot_label_policy == NativeSlotLabelPolicy::FeedTolerant;
}

bool timestamp_delta_overflows(std::int64_t previous, std::int64_t current) noexcept {
    return previous < 0
        && current > std::numeric_limits<std::int64_t>::max() + previous;
}

// The hours and the dates that the run lists, as a look for a missing bar reads them.
SymInfo listed_days(const NativeRunSpec& spec, const native_calendar::SessionCalendar& calendar) {
    SymInfo symbol;
    symbol.timezone = calendar.timezone();
    symbol.session = calendar.literal();
    symbol.session_corrections = spec.session_corrections;
    symbol.session_holidays = spec.session_holidays;
    return symbol;
}

}  // namespace

bool native_bar_structurally_valid(const Bar& bar) noexcept {
    // Once the shape is valid, the low bounds all four prices.
    return finite_bar_prices_and_shape(bar) && valid_volume(bar) && bar.low > 0.0;
}

bool native_signed_bar_structurally_valid(const Bar& bar) noexcept {
    return finite_bar_prices_and_shape(bar) && (valid_volume(bar) || std::isnan(bar.volume));
}

bool native_live_bar_structurally_valid(const NativeRunSpec& spec, const Bar& bar) noexcept {
    return preflight_bar_structurally_valid(spec, bar, NativeInputPolicy::Batch);
}

NativeInputPreflightResult preflight_native_inputs(
        const NativeRunSpec& spec,
        const Bar* bars,
        int n,
        NativeInputPolicy policy) {
    NativeInputPreflightResult out;
    if (n < 0) {
        out.error = NativeInputPreflightError::InvalidCount;
        return out;
    }
    if (n > 0 && bars == nullptr) {
        out.error = NativeInputPreflightError::NullArray;
        return out;
    }
    auto parsed_session = run_calendar(spec);
    if (!parsed_session) {
        out.error = NativeInputPreflightError::CalendarFailure;
        return out;
    }
    // Canonical native hosts retain the base driver's refusal ordering:
    // calendar parsing first, then every bar's structural/interval/label/
    // monotonic/overlap checks in order.  The compatibility policy keeps its
    // intentionally narrower raw-label preflight below.
    const bool canonical = !spec.timeframe_undetected
        && !legacy_tolerant_slot_labels(spec);
    std::optional<native_calendar::Timeframe> parsed_tf;
    if (canonical) {
        parsed_tf = native_calendar::parse_timeframe(spec.input_tf);
        if (!parsed_tf) {
            out.error = NativeInputPreflightError::CalendarFailure;
            return out;
        }
    }
    if (canonical) {
        // This preflight's own memo of the session parsed above: the few
        // session days the input spans are resolved once, not once per bar.
        native_calendar::SessionDayMemo memo;
        std::int64_t previous_open = 0;
        // The openings that follow the last bar at one length without a gap
        // (IntervalStretch): the next one, and up to when there are any.
        constexpr std::int64_t none = std::numeric_limits<std::int64_t>::min();
        std::int64_t next_open = 0, length = 0, through = none;
        SymInfo symbol;
        if (policy != NativeInputPolicy::Batch) symbol = listed_days(spec, *parsed_session);
        for (int i = 0; i < n; ++i) {
            const Bar& bar = bars[i];
            if (!preflight_bar_structurally_valid(spec, bar, policy)) {
                out.error = NativeInputPreflightError::StructuralInvalid;
                out.index = i;
                return out;
            }
            // A bar at the next one of them passes every check below.
            if (bar.timestamp == next_open && next_open <= through) {
                previous_open = next_open;
                next_open += length;
                continue;
            }
            if (i > 0
                && timestamp_delta_overflows(bars[i - 1].timestamp, bar.timestamp)) {
                out.error = NativeInputPreflightError::TimestampDeltaOverflow;
                out.index = i;
                return out;
            }
            const auto stretch = native_calendar::interval_stretch(
                *parsed_session, *parsed_tf, *parsed_tf, bar.timestamp, memo);
            if (!stretch) {
                out.error = NativeInputPreflightError::Unaligned;
                out.index = i;
                return out;
            }
            const auto& interval = stretch->interval;
            if (!native_confirmed_bar_label_admitted(interval, bar.timestamp)
                && (policy != NativeInputPolicy::FeedWarmup || parsed_tf->is_fixed()
                    || !native_calendar::opens_a_day(*parsed_session, symbol, bar.timestamp, memo))) {
                out.error = NativeInputPreflightError::OffGridLabel;
                out.index = i;
                return out;
            }
            if (i > 0) {
                const std::int64_t earlier = bars[i - 1].timestamp;
                if (bar.timestamp <= earlier) {
                    out.error = NativeInputPreflightError::NotStrictlyIncreasing;
                    out.index = i;
                    return out;
                }
                if (interval.open_ms <= previous_open) {
                    out.error = NativeInputPreflightError::OverlappingSlot;
                    out.index = i;
                    return out;
                }
                // The slot's first traded instant, whichever of its two labels the bar has.
                if (policy != NativeInputPolicy::Batch
                    && !native_calendar::follows_without_gap(*parsed_session, symbol, *parsed_tf, previous_open,
                                                             interval.eligible_open_ms, memo)) {
                    out.error = NativeInputPreflightError::InSessionGap;
                    out.index = i;
                    return out;
                }
            }
            previous_open = interval.open_ms;
            length = stretch->length_ms;
            next_open = previous_open + length;
            through = length > 0 ? stretch->through_ms : none;
        }
        return out;
    }
    for (int i = 0; i < n; ++i) {
        const Bar& bar = bars[i];
        if (!preflight_bar_structurally_valid(spec, bar, policy)) {
            out.error = NativeInputPreflightError::StructuralInvalid;
            out.index = i;
            return out;
        }
        if (i > 0) {
            const std::int64_t previous = bars[i - 1].timestamp;
            if (bar.timestamp <= previous) {
                out.error = NativeInputPreflightError::NotStrictlyIncreasing;
                out.index = i;
                return out;
            }
            // An int64 delta overflow is structural on every branch: the
            // legacy source scheduler refused it (ab9714be
            // pine_scheduler.cpp:64-66) and the source route always runs
            // this tolerant branch (A39(12) P1-23 corrected).
            if (timestamp_delta_overflows(previous, bar.timestamp)) {
                out.error = NativeInputPreflightError::TimestampDeltaOverflow;
                out.index = i;
                return out;
            }
        }
    }
    return out;
}

std::optional<native_calendar::SessionCalendar> run_calendar(const NativeRunSpec& spec) {
    auto calendar = native_calendar::parse_session(spec.session, spec.timezone);
    if (calendar && spec.restart_periods_each_year) calendar = calendar->restarting_periods_each_year();
    return calendar;
}

std::string warmup_gap_text(const char* words, const NativeRunSpec& spec, std::int64_t previous,
                            std::int64_t next) {
    const auto calendar = run_calendar(spec);
    const auto tf = native_calendar::parse_timeframe(spec.input_tf);
    if (!calendar || !tf) return words;
    native_calendar::SessionDayMemo memo;
    const auto missing = native_calendar::missing_bar(*calendar, listed_days(spec, *calendar), *tf, previous, next,
                                                      memo);
    return native_calendar::gap_text(words, *calendar, *tf, missing, memo, false);
}

}  // inline namespace native_driver_v5
}  // namespace pineforge
