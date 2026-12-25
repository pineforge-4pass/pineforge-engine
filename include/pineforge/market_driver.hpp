#pragma once

#include <pineforge/bar.hpp>
#include <pineforge/native_calendar.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace pineforge {
inline namespace native_run_spec_v4 { struct NativeRunSpec; }
inline namespace native_driver_v5 {

// Semantic versions hashed into native continuation identity.
inline constexpr const char* kNativeDriverSemanticVersion = "native-driver/v5";
inline constexpr const char* kNativeConsumerSemanticVersion = "native-consumer/v14";
inline constexpr const char* kNativeCalendarSemanticVersion = "native-calendar/v1";

/// Where a driver point's price came from. Confirmed is a confirmed input bar's
/// own label; ObservedPrint a realtime tick; the two ModeledOHLC values and
/// AfterCalculationClose are the modeled waypoints of a confirmed bar's path;
/// CarriedOpen is a quiet tradable interval's carried last price; PartialFinalized
/// a partially finalized observed slot; Calculation the script calculation point
/// itself; CurrentExecution a synchronous execute_current. A host reads it off
/// NativeDecisionContext::coordinate and never has to infer it.
enum class NativePriceProvenance : std::uint8_t {
    Confirmed = 0,
    ObservedPrint = 1,
    ModeledOHLCOpen = 2,
    ModeledOHLCClose = 3,
    CarriedOpen = 4,
    AfterCalculationClose = 5,
    PartialFinalized = 6,
    Calculation = 7,
    CurrentExecution = 8,
};

/// Which leg of a modeled OHLC walk a point sits on. None is a discrete point (a
/// calculation, an observed print); Open, High, Low and Close are the waypoints,
/// in the order NativeRunSpec::path_order resolves. A margin check point's
/// cursor.point.path_phase is the waypoint the check was taken at.
enum class NativePathPhase : std::uint8_t {
    None = 0,
    Open = 1,
    High = 2,
    Low = 3,
    Close = 4,
};

/// How a script interval or a higher-timeframe bucket was closed. Confirmed means its own last
/// contributing bar closed it. LazyComplete seals the available aggregate when an input reveals a
/// close without a closing feed bar, when a live run on bars is told that a script interval's
/// trading is over, or at an opted-in batch horizon for one. A session-clipped bucket is Confirmed
/// when its own last feed bar reaches the close. PartialFinalized marks a forming observed slot
/// finalized at stream end; no path produces SessionShortened.
/// Delivered on NativeTimeframeBarContext::completion or calculation coordinates.
enum class NativeCompletionKind : std::uint8_t {
    Confirmed = 0,
    LazyComplete = 1,
    SessionShortened = 2,
    PartialFinalized = 3,
};

/// Everything the kernel knows about WHERE a point is, as one owning value: its
/// event ordinal, the script interval index, the named input interval index,
/// the nominal and scheduled-eligible opens,
/// the last traded close, the next period and next input opens, the effective time
/// the account converts and hashes at, the source price time, and the three
/// classifications above. A host reads it through NativeDecisionContext; mutating
/// a copy cannot move the consumer's floor, matching time or after-calculation
/// coordinate.
struct NativeCoordinate {
    uint64_t ordinal = 0;
    int interval_index = 0;
    // The script-bar coordinate is the public index above.  Aggregated runs
    // retain the input slot that supplied this point here for hosts that need
    // to inspect input cadence; it occupies the former alignment padding and
    // does not change the v19 C++ layout.
    int input_interval_index = 0;
    int64_t open_ms = 0;
    int64_t eligible_open_ms = 0;
    int64_t last_traded_close_ms = 0;
    int64_t next_period_open_ms = 0;
    int64_t next_input_open_ms = 0;
    int64_t effective_time_ms = 0;
    int64_t source_price_time_ms = 0;
    NativePriceProvenance provenance = NativePriceProvenance::Confirmed;
    NativePathPhase path_phase = NativePathPhase::None;
    NativeCompletionKind completion = NativeCompletionKind::Confirmed;
    // Distribution sample: 1..4 name the last script waypoint reached (O through C),
    // 5 means its place is unknown. Negate at a sub-bar open; zero means no sample.
    std::int8_t distribution_point = 0;
};

/// One point the driver produced: its coordinate, the raw price before slippage or
/// any grid, the provider's sequence for an observed print (nullopt otherwise),
/// and whether the point is a matching point, an excursion sample, or both.
/// Recorded in the event history as the NativeEventKind::Driver rows
/// native_events() returns.
struct NativeDriverPoint {
    NativeCoordinate coordinate;
    double raw_price = 0.0;
    std::optional<uint64_t> sequence;
    bool matching = false;
    bool excursion = false;
};

// Generic facts about the retained intrabar driver.  They let a host project
// run diagnostics without consulting a source scheduler or borrowing driver
// state. Counts are cumulative for the run except the two current-script-bar
// shape fields.
struct NativeDriverStatistics {
    bool intrabar_path_enabled = false;
    int sub_bars_per_script_bar = 1;
    int samples_per_sub_bar = 0;
    uint64_t sub_bars_processed = 0;
    uint64_t sample_ticks_processed = 0;
};

// Presentation snapshot, read by const reference while the callback runs. Take
// a copy to change it or to keep it: nothing done to a copy moves the consumer's
// decision floor, matching time, or after-calculation coordinate.
struct NativeDecisionContext {
    NativeCoordinate coordinate;
    int64_t decision_floor_ms = 0;
    native_calendar::NativeInterval input_interval{};
    native_calendar::NativeInterval script_interval{};
    // A non-magnified run is the one-element intrabar path.  The sub-bar
    // timestamp is deliberately separate from the script label: execution
    // ledgers use the former while script-time policy uses the latter.
    int sub_index = 0;
    int sub_count = 1;
    bool is_terminal_sub_bar = true;
    // Session-day facts of the script bar under delivery, read off the run's
    // own calendar (NativeRunSpec::session / ::timezone) and session day
    // (native_calendar::session_day_at: the cycle that rolls at the first
    // window's start — an overnight session is one day across local midnight,
    // and the night before a weekend ends one). Every callback of the bar
    // carries the same four: its open, its sub-bars and ticks, its
    // calculation, and every fill and recalculation on it.
    //   in_session         in session at the bar's label, or at its interval's
    //                      first eligible instant when later (a break's reopen).
    //   opens_session_day  in session after a day boundary, also at the next
    //                      eligible grid open inside a clipped opening bar's nominal width.
    //   closes_session_day in session before a day boundary, also on that clipped
    //                      opening bar if the overlapping cell reaches the day's close.
    // "The bar before / after" is the one the run holds — the batch input or
    // stream warmup, live the last bar that came — and otherwise the calendar's
    // previous or next eligible input slot, across declared breaks. At the run's
    // own edges nothing is held: its first bar opens its session day, and a
    // batch's final bar closes it (complete input); a stream reads on.
    //   closes_session_day_open_ended
    //                      closes_session_day for a run whose input goes on
    //                      past it: a batch's final bar, which nothing held
    //                      follows, is judged by the calendar's next eligible
    //                      input slot, exactly as a stream's bar is, instead of by the
    //                      run's end. Every other bar reads closes_session_day.
    //                      It is what a host that recomputes a batch whose
    //                      last input is still forming reads for that bar.
    // A bar at or above the session-day grain (D, W, M) holds whole session
    // days: all four are true. Derived per point from the calendar, the label
    // and the run's input, they are presentation, not state, and fold into no
    // digest. They sit in what was this struct's padding, so no member moved.
    bool in_session = false;
    bool opens_session_day = false;
    bool closes_session_day = false;
    bool closes_session_day_open_ended = false;
    int64_t sub_bar_open_ms = 0;
    int64_t script_bar_open_ms = 0;
    NativeDriverStatistics driver_statistics{};
};

/// Whether a bar can be admitted at all: finite positive OHLC with
/// high >= max(open, close) and low <= min(open, close), and a finite nonnegative
/// volume. A run's NativeFeedTolerance may relax the positivity and the volume
/// half; this is the strict predicate those bits are measured against. By default
/// it is also what refuses a bar of an auxiliary feed (InvalidAuxiliaryFeedBar).
bool native_bar_structurally_valid(const Bar& bar) noexcept;

/// The same rule in a run that sets BatchStructuralBars: the sign of the prices is
/// free, and NaN is a volume that the feed does not have. In every run a series' own
/// bars of a period that the input does not divide evenly are asked this, too.
bool native_signed_bar_structurally_valid(const Bar& bar) noexcept;

/// A finished live bar, and a bar appended to an auxiliary feed, is taken when a run
/// over history takes it as a bar of the chart.
bool native_live_bar_structurally_valid(const NativeRunSpec& spec, const Bar& bar) noexcept;

// Confirmed-bar labels admitted by v9: the immutable nominal slot origin
// and the scheduled clipped eligible opening. Both identify one slot key
// `interval.open_ms`. Mid-slot and other off-grid timestamps are refused.
inline bool native_confirmed_bar_label_admitted(
        const native_calendar::NativeInterval& interval, int64_t timestamp) noexcept {
    return timestamp == interval.open_ms || timestamp == interval.eligible_open_ms;
}

// Canonical exclusive completion of a confirmed input slot. Source-price
// time remains a separate fact (bar.timestamp / last print).
inline int64_t native_canonical_input_completion(
        const native_calendar::NativeInterval& interval) noexcept {
    return interval.next_period_open_ms;
}

// ---------------------------------------------------------------------------
// Shared pure input preflight (host + runner)
//
// Exact signature the runner worker should bind:
//   NativeInputPreflightResult
//   preflight_native_inputs(const NativeRunSpec& spec,
//                           const Bar* bars,
//                           int n,
//                           NativeInputPolicy policy);
//
// Calendar-aware, allocation of diagnostic text is the caller's job.
// No host reset, callback, identity mutation, high-water change, or
// decision-floor change. Parses the spec's session/timezone/input_tf
// on each call. Batch may be sparse; StreamWarmup refuses missing
// in-session bars after a closed gap by walking next_input_open_ms
// through interval_containing (Fri 16 -> Mon 11 cannot skip Mon 09:30).
// FeedWarmup is a StreamWarmup with a feed's own labels: a bar of days,
// weeks or months opens with any trading day of its period.
// Warmup complete-script policy is NOT decided here.
// ---------------------------------------------------------------------------
enum class NativeInputPolicy : std::uint8_t {
    Batch = 0,
    StreamWarmup = 1,
    FeedWarmup = 2,
};

/// Why a bar array was refused before the run touched anything. NullArray and
/// InvalidCount are the argument shape; StructuralInvalid is
/// native_bar_structurally_valid; Unaligned and OffGridLabel are the slot label;
/// NotStrictlyIncreasing and OverlappingSlot the ordering; InSessionGap a missing
/// in-session slot, which only a stream warmup refuses; CalendarFailure a calendar
/// the spec's own timezone and session could not resolve. A preflight refusal
/// leaves the host Ready or Running and does NOT raise the decision floor.
enum class NativeInputPreflightError : std::uint16_t {
    None = 0,
    NullArray = 1,
    InvalidCount = 2,
    StructuralInvalid = 3,
    Unaligned = 4,
    OffGridLabel = 5,
    NotStrictlyIncreasing = 6,
    OverlappingSlot = 7,
    InSessionGap = 8,
    CalendarFailure = 9,
    TimestampDeltaOverflow = 10,
};

/// What preflight_native_inputs answers: the error and the first offending bar's
/// index, or -1 when the refusal is not about one bar. ok() and the explicit
/// operator bool are the success reads.
struct NativeInputPreflightResult {
    NativeInputPreflightError error = NativeInputPreflightError::None;
    int index = -1;  // first offending bar, or -1 when not index-specific

    constexpr bool ok() const noexcept {
        return error == NativeInputPreflightError::None;
    }
    constexpr explicit operator bool() const noexcept { return ok(); }
};

/// Judge a whole bar array against a run spec before any of it is consumed, under
/// NativeInputPolicy::Batch (sparse input is admitted; missing in-session slots
/// are legal) or ::StreamWarmup (every provided slot must be a complete confirmed
/// interval and an in-session gap is refused). Every public begin runs it first,
/// which is why an invalid array leaves the lifecycle where it was instead of
/// failing the host.
NativeInputPreflightResult preflight_native_inputs(
        const NativeRunSpec& spec,
        const Bar* bars,
        int n,
        NativeInputPolicy policy);
/// The same with the spec's hours read as written: every comma starts a new grid
/// (native_calendar::parse_session).
NativeInputPreflightResult preflight_native_inputs(
        const NativeRunSpec& spec,
        const Bar* bars,
        int n,
        NativeInputPolicy policy,
        native_calendar::AsWritten);

/// The calendar of a run: the hours and the zone of its spec, and its count of
/// several weeks or months. The hours are read as written: when a program configures
/// its run, the text says already where a comma joins two windows. Absent when the
/// hours or the zone cannot be read.
std::optional<native_calendar::SessionCalendar> run_calendar(const NativeRunSpec& spec);

}  // inline namespace native_driver_v5
}  // namespace pineforge
