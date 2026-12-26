#include <pineforge/engine.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/native_run_spec.hpp>
#include "native_calendar_memo.hpp"
#include "trading_day_of_row.hpp"

#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace pineforge {
inline namespace native_driver_v5 {

namespace {

// The open and the close lie between the low and the high, so they are finite
// when those two are. A NaN fails every comparison.
bool finite_bar_prices_and_shape(const Bar& bar) noexcept {
    constexpr double most = std::numeric_limits<double>::max();
    return bar.low >= -most && bar.high <= most
        && bar.low <= bar.open && bar.open <= bar.high
        && bar.low <= bar.close && bar.close <= bar.high;
}

bool valid_volume(const Bar& bar) noexcept {
    return bar.volume >= 0.0 && bar.volume <= std::numeric_limits<double>::max();
}

// What the feed of a run lets its bars hold, asked once for all of them.
struct BarRule {
    bool below_zero, at_zero;

    BarRule(const NativeRunSpec& spec, NativeInputPolicy policy) noexcept
        : below_zero(native_feed_accepts_signed_prices(spec.legacy_tolerance)),
          at_zero(policy != NativeInputPolicy::Batch
                  && native_feed_tolerance_enabled(
                      spec.legacy_tolerance, NativeFeedTolerance::WarmupNonNegativeOHLC)) {}

    // By default a chart also wants prices above zero. Once the shape is
    // valid, the low bounds all four. A feed that can go below zero can also
    // have no volume.
    bool allows(const Bar& bar) const noexcept {
        return finite_bar_prices_and_shape(bar)
            && (bar.low > 0.0 || below_zero || (at_zero && bar.low == 0.0))
            && (valid_volume(bar) || (below_zero && std::isnan(bar.volume)));
    }
};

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
    return BarRule(spec, NativeInputPolicy::Batch).allows(bar);
}

static NativeInputPreflightResult preflight_on(
        const std::optional<native_calendar::SessionCalendar>& parsed_session,
        const SessionCorrections& own_hours,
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
    const BarRule rule(spec, policy);
    if (canonical) {
        // This preflight's own memo of the session parsed above: the few
        // session days the input spans are resolved once, not once per bar.
        native_calendar::SessionDayMemo memo;
        memo.own_hours(*parsed_session, own_hours);
        std::int64_t previous_open = 0;
        // The openings that follow the last bar at one length without a gap
        // (IntervalStretch): the next one, and up to when there are any.
        constexpr std::int64_t none = std::numeric_limits<std::int64_t>::min();
        std::int64_t next_open = 0, length = 0, through = none;
        SymInfo symbol;
        const bool weeks = native_calendar::weeks_or_months(*parsed_tf);
        if (weeks || policy != NativeInputPolicy::Batch) {
            symbol = listed_days(spec, *parsed_session);
            symbol.session_corrections = own_hours;
        }
        // A feed stamps its days, weeks and months as its source does: where they open or where the day part begins, at
        // a midnight, or at a close. Each is held against the hours by the opening of the day for which it stands.
        std::optional<internal::RowStamps> of_feed;
        bool in_place = false;  // whether the row in front is (RowOpening)
        if (policy == NativeInputPolicy::FeedWarmup && parsed_tf->is_calendar()) {
            const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
            of_feed = internal::row_stamps(bars, static_cast<std::size_t>(n), calendar_period_for(spec.input_tf),
                                           symbol.timezone, symbol.session);
        }
        const auto opening_of = [&](std::int64_t stamp) -> internal::RowOpening {
            // A bar of days can have the usual opening of a date with hours of its own.
            const auto named = native_calendar::named_opening(*parsed_session, *parsed_tf, stamp, memo);
            if (!of_feed || named != stamp) return {named, true};
            const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
            return internal::opening_of_row(stamp, *of_feed, symbol.timezone, symbol.session);
        };
        for (int i = 0; i < n; ++i) {
            const Bar& bar = bars[i];
            if (!rule.allows(bar)) {
                out.error = NativeInputPreflightError::StructuralInvalid;
                out.index = i;
                return out;
            }
            // A bar at the next one of them passes every check below.
            if (!of_feed && bar.timestamp == next_open && next_open <= through) {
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
            const auto row = opening_of(bar.timestamp);
            const auto opens = row.opens;
            const bool behind_place = std::exchange(in_place, row.in_place);
            auto stretch = native_calendar::interval_stretch(
                *parsed_session, *parsed_tf, *parsed_tf, opens, memo);
            if (!stretch) {
                out.error = NativeInputPreflightError::Unaligned;
                out.index = i;
                return out;
            }
            auto& interval = stretch->interval;
            // Before a Monday a bar can be stamped on either evening. It is one bar.
            if (parsed_tf->is_calendar() && (i == 0 || previous_open != interval.open_ms))
                (void)native_calendar::open_with_input(*parsed_session, nullptr, of_feed ? opens : bar.timestamp,
                                                       interval, memo);
            // A week or a month can open with trading on a listed day off, before its own dates.
            if (const auto early = weeks ? native_calendar::early_chart_bar(*parsed_session, symbol, *parsed_tf,
                                                                            opens, memo) : std::nullopt) {
                const auto opened = native_calendar::interval_containing(*parsed_session, *parsed_tf, *parsed_tf,
                                                                         opens, *early, memo);
                if (opened) *stretch = {*opened, opens, opens};
            }
            if (of_feed ? behind_place && !row.in_place : !native_confirmed_bar_label_admitted(interval, opens)) {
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
                                                             interval.eligible_open_ms, memo)
                    && !(spec.closing_prints && native_calendar::closing_print_follows(
                             *parsed_session, symbol, *parsed_tf, previous_open, bar.timestamp, memo))) {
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
        if (!rule.allows(bar)) {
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

static std::optional<native_calendar::SessionCalendar> count_as(
        const NativeRunSpec& spec, std::optional<native_calendar::SessionCalendar> calendar) {
    if (calendar && spec.restart_periods_each_year) calendar = calendar->restarting_periods_each_year();
    return calendar;
}

std::optional<native_calendar::SessionCalendar> run_calendar(const NativeRunSpec& spec) {
    return count_as(spec, native_calendar::parse_session(spec.session, spec.timezone,
                                                         native_calendar::as_written));
}

NativeInputPreflightResult preflight_native_inputs(
        const NativeRunSpec& spec,
        const Bar* bars,
        int n,
        NativeInputPolicy policy) {
    // A run joins the windows of a single date like those of the usual hours.
    auto own_hours = spec.session_corrections;
    for (auto& day : own_hours) day.second = native_calendar::joined_windows(std::move(day.second));
    return preflight_on(count_as(spec, native_calendar::parse_session(spec.session, spec.timezone)),
                        own_hours, spec, bars, n, policy);
}

NativeInputPreflightResult preflight_native_inputs(
        const NativeRunSpec& spec,
        const Bar* bars,
        int n,
        NativeInputPolicy policy,
        native_calendar::AsWritten) {
    return preflight_on(run_calendar(spec), spec.session_corrections, spec, bars, n, policy);
}

std::string warmup_gap_text(const char* words, const char* outside, const NativeRunSpec& spec,
                            std::int64_t previous, std::int64_t next) {
    const auto calendar = run_calendar(spec);
    const auto tf = native_calendar::parse_timeframe(spec.input_tf);
    if (!calendar || !tf) return words;
    native_calendar::SessionDayMemo memo;
    memo.own_hours(*calendar, spec.session_corrections);
    const auto missing = native_calendar::missing_bar(*calendar, listed_days(spec, *calendar), *tf, previous, next,
                                                      memo);
    return native_calendar::gap_text(words, outside, *calendar, *tf, missing, next, memo, false);
}

}  // inline namespace native_driver_v5
}  // namespace pineforge
