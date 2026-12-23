#pragma once
#include <algorithm>
#include <string>
#include <cstdint>
#include <limits>
#include <vector>
#include <memory>
#include <optional>
#include <utility>
#include "bar.hpp"
#include <pineforge/detail/feed_projection.hpp>
#include <pineforge/detail/scratch_array.hpp>
#include <pineforge/detail/diagnostic_input.hpp>
#include <pineforge/owned_storage.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/run_failure.hpp>

namespace pineforge {
struct SymInfo;

namespace detail { template<class T> class NativeRows; }
inline constexpr int64_t kSecPerDay = 86400;
inline constexpr int64_t kMsPerDay  = 86400000;
// TradingView measured 2026-11-28: timeframe.in_seconds("1M") = 2628003, "2M" = 5256006, "12M" = 31536036.
inline constexpr int kNominalSecondsPerMonth = 2628003;

// Which of the bars to come only merge into the bucket in progress: each one
// whose successor opens before `until`, while the bucket holds fewer than
// `below` bars with it. No bar when nobody has said so.
struct MergeRange {
    int64_t until = std::numeric_limits<int64_t>::min();
    int below = std::numeric_limits<int>::max();
};

// ─── AggregatedBar ─────────────────────────────────────────────────────────────

struct AggregatedBar {
    Bar bar;
    bool is_complete;
    int sub_bar_count;

    struct Completion {
        Bar bar;
        int sub_bar_count;
    };
    // At a boundary the main bar is the older completion; the new bucket's input reaches its end.
    bool current_reached_end = false;
    // When present, deliver this completion before the main bar.
    std::optional<Completion> earlier_completion = std::nullopt;
    // Good until the calendar's answers can change (internal::CalendarMark).
    MergeRange merges = {};
};

// Bounded completion state for an authoritative fixed-period series.
// Observations supply the fallback OHLCV; time alone never creates a price.
struct FixedPeriodClock {
    std::optional<int64_t> cursor_ms;
    Bar observed{};
    int observed_count = 0;
};

// ─── TF string helpers ─────────────────────────────────────────────────────────
namespace internal {
// Whether a text names a timeframe: a whole number of minutes, or one of the letters
// S, D, W and M with or without a whole number before it. The number is 1 or more.
// An empty text names the chart's own timeframe.
bool names_timeframe(const std::string& tf);
// Refuse a text that names none.
void require_timeframe(const std::string& tf);
int tf_to_clock_seconds(const std::string& tf);
// A day holds several bars of `tf`. "1440" is intraday, too, but a day holds one.
inline bool tf_is_shorter_than_day(const std::string& tf) {
    const int seconds = tf_to_clock_seconds(tf);
    return seconds > 0 && seconds < kSecPerDay;
}
std::size_t calendar_key_bytes() noexcept;
// The holder owns the spellings. Borrow their parsed calendars only
// while the run that supplied them still holds its calendar store.
struct CalendarBinding {
    struct Minute {
        int64_t number = std::numeric_limits<int64_t>::min();
        int64_t ms = 0;
    };
    std::uint64_t generation = 0;
    const native_calendar::SessionCalendar* zoned = nullptr;
    const native_calendar::SessionCalendar* unzoned = nullptr;
    Minute minutes[8]{};
    CalendarBinding() = default;
    // A checkpoint carries no borrow from the old calendar store.
    CalendarBinding(const CalendarBinding&) noexcept {}
    CalendarBinding& operator=(const CalendarBinding&) noexcept {
        generation = 0;
        zoned = unzoned = nullptr;
        return *this;
    }
};
// Where periods of several weeks or months are counted from. Once: weeks from Monday,
// 1969-12-29, months from January of the year 0. Or in each year: weeks from its first Monday
// (the days before belong to the last period of the year before), months from its January.
enum class WeekCount : unsigned char { from_1969, each_year };
}

/// Convert a TradingView timeframe string to seconds. A bare count is minutes.
/// The D, W and S suffixes count days, weeks and seconds.
/// Month counts use kNominalSecondsPerMonth; one with a leading zero returns -1.
/// Seconds past int: -1 for a D/W/M count, else out_of_range.
/// An empty text returns 0; a text that names no timeframe throws invalid_argument.
int tf_to_seconds(const std::string& tf);

/// Extract the numeric multiplier from a TF string (e.g. "15" -> 15, "D" -> 1).
/// A leading decimal count that cannot fit in int throws std::out_of_range.
inline int tf_multiplier(const std::string& tf) {
    int val = 0;
    for (char c : tf) {
        if (c < '0' || c > '9') break;
        const int digit = c - '0';
        if (val > (std::numeric_limits<int>::max() - digit) / 10) {
            throw coded<std::out_of_range>(RunFailureCode::pine_invalid_argument,
                {{"argument", "timeframe"}, {"rule", "unparseable"}}, "timeframe multiplier out of int range");
        }
        val = val * 10 + digit;
    }
    return val > 0 ? val : 1;
}

inline bool tf_is_daily(const std::string& tf) {
    for (char c : tf) if (detail::input_code(c) == DiagnosticCode::daily) return true;
    return false;
}

inline bool tf_is_intraday(const std::string& tf) {
    const int s = internal::tf_to_clock_seconds(tf);  // "1440" is a day written in minutes
    return s > 0 && s <= kSecPerDay && !tf_is_daily(tf);
}

inline bool tf_is_weekly(const std::string& tf) {
    for (char c : tf) if (detail::input_code(c) == DiagnosticCode::weekly) return true;
    return false;
}

inline bool tf_is_monthly(const std::string& tf) {
    return !tf.empty() && detail::input_code(tf.back()) == DiagnosticCode::monthly;
}

inline bool tf_is_seconds(const std::string& tf) {
    for (char c : tf) if (detail::input_code(c) == DiagnosticCode::seconds) return true;
    return false;
}

/// Whether two bar opens lie in different periods of `tf`. Zero in either time
/// means that it is not known, and then nothing has changed.
bool tf_change(int64_t prev_ms, int64_t curr_ms, const std::string& tf);

/// Compute how many input bars fit into one target bar.
/// Returns positive int for ratio-based, -1 for calendar-based aggregation,
/// -2 if target < input (error).
int tf_ratio(const std::string& input_tf, const std::string& target_tf);

// ─── Auto-detect timeframe from bar timestamps ────────────────────────────────
/// The timeframe of bars is the distance between them: the most frequent one among
/// the first `max_samples`, the shorter one where two are equally frequent.
/// Returns its text (e.g. "30S", "1", "45", "240", "D", "2W", "M").
/// Returns an empty text for fewer than two bars and where the distance is no
/// timeframe or can't be told from another one. Then the caller has to state it.
std::string detect_timeframe(const Bar* bars, int n, int max_samples = 100);

// ─── Calendar boundary detection ───────────────────────────────────────────────

enum class CalendarPeriod { NONE, DAY, WEEK, MONTH };

namespace internal {
struct DaySpan {
    int64_t begin = 0, end = 0, day = 0;
    std::optional<int64_t> week{}, month{};
};

// The open, current print, successor and projected end may name
// different days. Keep only their spans, never the bars themselves.
struct FeedCalendar {
    std::uint64_t generation = 0;
    std::optional<std::string> standalone_root;
    int shift = 0;
    bool trading = false, night_first = false, window_mask = false, masked = false, split = false;
    DaySpan spans[4]{};
    unsigned next = 0;
    struct Close { int64_t first, ms; };
    std::optional<Close> closes[static_cast<unsigned>(CalendarPeriod::MONTH) + 1];
};
struct FeedPeriods {
    FeedCalendar clock;
    std::optional<native_calendar::Timeframe> input, target;
    FeedPeriods() = default;
    FeedPeriods(const FeedPeriods& other) : input(other.input), target(other.target) {}
    FeedPeriods& operator=(const FeedPeriods& other) {
        clock = FeedCalendar{};
        input = other.input;
        target = other.target;
        return *this;
    }
    FeedPeriods(FeedPeriods&&) noexcept = default;
    FeedPeriods& operator=(FeedPeriods&&) noexcept = default;
};
struct FeedCell {
    std::uint64_t generation = 0;
    int64_t from = 0, until = 0, day = 0, ordinal = 0;
    int64_t open = 0, end = 0, completion = 0, grid_end = 0;
    int64_t first = 0;
    std::optional<int64_t> offset;
    const native_calendar::SessionCalendar* active = nullptr;
    signed char roll = 0;  // unused; keeps the size of a TimeframeAggregator
};
}

/// Determine the calendar period for a target TF string.
CalendarPeriod calendar_period_for(const std::string& tf);

/// True for a daily-or-higher chart timeframe ("D", "1D", "2D", "W", "M"):
/// a bar that covers whole session days rather than a time of day (the
/// aggregation path's CALENDAR classification). Intraday timeframes and an
/// empty (undetected) one are false.
inline bool tf_is_daily_or_higher(const std::string& tf) {
    return calendar_period_for(tf) != CalendarPeriod::NONE;
}

/// Check if two timestamps (Unix milliseconds) fall in different calendar periods.
bool crosses_boundary(int64_t prev_ms, int64_t curr_ms, CalendarPeriod period);

/// The session day starts at the first declared open on the exchange clock
/// (SessionCalendar::origin_minutes). For "1800-1700" that is 18:00.
/// Intraday buckets normally count from that open. For marked windows,
/// session_grid_policy::grid_at supplies the window's grid anchor, which
/// can precede the open without moving the first bar before trading starts.
/// With tz="UTC" and session ""/"24x7" these use the same UTC daily grid as the tz-less forms.
bool crosses_boundary(int64_t prev_ms, int64_t curr_ms, CalendarPeriod period,
                      const std::string& tz, const std::string& session);
/// Reads the hours as written: every comma starts a new grid (native_calendar::as_written).
bool tf_change(int64_t prev_ms, int64_t curr_ms, const std::string& tf,
               const std::string& tz, const std::string& session);

// ─── Symbol-clock D/W/M bar anchors ────────────────────────────────────────────
//
// TradingView's daily bar is the SESSION day, not the UTC (nor the local
// calendar) day: OANDA:EURUSD (America/New_York, 1700-1700) opens its daily
// bar at 17:00 ET and its week at Sunday 17:00 ET; NASDAQ:US_EQ_A (0930-1600)
// opens at 09:30 ET Monday..Friday; a 24x7 UTC symbol opens at 00:00 UTC.
// Every chart-level consumer of "the symbol's daily bar" — ta.vwap's default
// anchor, timeframe.change("1D"), time("D")/time_close("D") — has to key on
// this clock, the same one request.security aggregation already uses
// (crosses_boundary / session_period_key). The nominal daily stamp is
// the session open even when the first trade comes later. With tz="UTC"
// and an empty or "24x7" session these use the same epoch math as the
// UTC forms.
//
// Period attribution follows TV's trading-date rule: a session that wraps
// midnight (1700-1700) is the trading day of the date it CLOSES on (the
// bar opening Sunday 17:00 ET is Monday's daily bar), so forex weeks open on
// the Sunday session and a month opens on the session whose close date is
// the 1st. Equity / 24x7 sessions close on their open date, so their weeks
// stay Monday-partitioned and months calendar-partitioned exactly as before.
// Weeks and months group trading days. A served daily feed supplies the dates it covers, then the symbol
// calendar supplies listed dates, then the session: for a break and a night, as native_calendar.hpp says.
/// Ordinal of the session day containing `ms` (days since epoch on the session clock: in a named zone
/// its local date by the UTC date's noon offset, at +12:00 and east too). UTC + no session: ms / kMsPerDay.
int64_t session_day_index(int64_t ms, const std::string& tz,
                          const std::string& session);

namespace internal {
/// Broker trading-day ordinal on the unmerged symbol session clock. A native
/// daily bar may combine holiday sessions, but each session still renews the
/// intraday order budget. This function never reads the native D partition.
int64_t session_trading_day_index(int64_t ms, const std::string& tz,
                                  const std::string& session);
int64_t session_trading_day_index(int64_t ms, const std::string& tz,
                                  const std::string& session, int64_t& until);
} // namespace internal

/// Open (Unix ms) of the symbol's D/W/M bar that contains `ms`: the day
/// stamp of the period's first session day. CalendarPeriod::NONE returns
/// `ms` unchanged.
int64_t session_period_open_ms(int64_t ms, const std::string& tz,
                               const std::string& session,
                               CalendarPeriod period);

/// Open (Unix ms) of the `bucket_sec`-wide intraday bucket that contains
/// `ms` on the symbol's day-stamp-anchored grid: time WITHIN the session
/// day, floored to the bucket width. This is THE
/// intraday HTF grid — request.security's ratio buckets
/// (TimeframeAggregator::bucket_open_ms), tf_change and
/// time("<intraday tf>") / time_close all read it. As recorded on TradingView,
/// time("60") gives 09:30 / 10:30 / .. / 15:30 ET for a 09:30 open, and
/// time("240") gives 09:15 / 13:15 IST for a 09:15 open. With
/// tz="UTC" and session ""/"24x7" the declared origin is UTC midnight;
/// widths dividing 24h also equal the continuous epoch grid. For example,
/// "0930-1200A0900" counts from 09:00 but opens its first hourly bar at
/// 09:30. bucket_sec <= 0 returns `ms`. Under the calling
/// thread's native daily partition for this clock (below), a session-day
/// that opened late -- NativeDayPartition::late_opens -- starts its grid at
/// its own open instead of the day stamp, as tf_change's intraday form does.
/// Inputs before a declared late open fold into its first bucket. This
/// stamp-only seam has no aggregate observation history: a prefix query
/// uses `ms` as its point context and opens there; a post-open query opens
/// at the declared origin. `ms` may itself be a grid label and is not
/// asserted to be a raw first input. Aggregators retain their actual first
/// input separately and supply it to the shared writer for a stable prefix
/// label. Neither a grid label nor first printed data defines a session origin.
/// Every reader resolves the day stamp and the session close at their own local times and counts widths
/// as elapsed time from it, also on a day whose clock skips or repeats an hour.
/// This reader and the end reader take the hours as written: every comma starts a new grid
/// (native_calendar::as_written).
int64_t session_intraday_bucket_open_ms(int64_t ms, int64_t bucket_sec,
                                        const std::string& tz,
                                        const std::string& session);

/// Exclusive end from the SAME intraday boundary writer as the open seam.
/// Normal end = origin + (ordinal + 1) * width, capped at the session-day
/// close (next midnight for 24x7). A late-open prefix shares the first
/// bucket's origin + width end; this needs no observation history.
/// bucket_sec <= 0 returns `ms`. Every comma of the hours starts a new grid here, too.
int64_t session_intraday_bucket_end_ms(int64_t ms, int64_t bucket_sec,
                                       const std::string& tz,
                                       const std::string& session);

/// The session instant a native CALENDAR chart stamp covers. A stamp inside
/// its session (open to exclusive close) returns unchanged. A stamp in the
/// inter-session gap rolls forward to the next session open. For example,
/// a supplied 17:00 stamp in "1800-1700" covers the session opening at 18:00.
/// ""/24x7 sessions have no gap and always return `ms` unchanged.
int64_t session_covered_instant_ms(int64_t ms, const std::string& tz,
                                   const std::string& session);

/// Exclusive close (Unix ms) of the symbol's D/W/M bar that contains `ms`:
/// DAY -> the session's local closing time (16:00 ET on equities, the next
/// 17:00 ET on forex, next midnight on 24x7); WEEK / MONTH -> the open of
/// the next period's first session-day. CalendarPeriod::NONE returns `ms`.
int64_t session_period_close_ms(int64_t ms, const std::string& tz,
                                const std::string& session,
                                CalendarPeriod period);

/// Exclusive close (Unix ms) of the LAST TRADED session-day of the D/W/M
/// bar that contains `ms`: DAY is session_period_close_ms; WEEK / MONTH
/// step back from the period's last day over dates excluded by its weekday
/// mask (weekends when a session has no explicit mask),
/// so an equity week ends Friday 16:00 ET, a month whose last calendar day
/// is a weekend ends on its last Friday, and the forex week ends Friday
/// 17:00 ET (the Friday-open session is Saturday's trading date). A run's listed
/// holidays and dated hours move it too. CalendarPeriod::NONE returns `ms`.
int64_t session_period_last_traded_close_ms(int64_t ms, const std::string& tz,
                                            const std::string& session,
                                            CalendarPeriod period);

// ─── Native daily partition for the CHART symbol's D period ────────────────────
//
// As recorded on TradingView, the D period on a 15-minute futures chart
// follows the exchange's daily bar. Even on a holiday with an early close,
// time("D"), ta.change(time("D")), timeframe.change("1D") and ta.vwap's
// default daily anchor follow the exchange TRADE-DATE daily bars, so the
// 17:00 CT reopen after a US-holiday early close stays inside the D bar that
// opened before the holiday (2025-05-26 Memorial Day evening: the bar
// stamped Sun 05-25 17:00 runs to Tue 05-27 16:00; 06-19 Juneteenth; the Sun
// 07-06 after Independence Day, whose Thu 07-03 17:00 stamp runs to Mon
// 07-07 16:00; 09-01 Labor Day; 11-27 Thanksgiving, to Fri 11-28 12:15;
// 2026-01-19 MLK; 02-16 Presidents' Day) and the Good-Friday-eve session
// (Thu 04-17 17:00 CT, 2025) belongs to the Wed 04-16 17:00 bar that runs to
// the Sun 04-20 reopen. From 2025-04-01 through 2026-05-01, each of the
// 255 D periods began at a timestamp in the daily feed. The intraday
// closes in the feed matched the chart over that interval.
// The nominal session calendar remains the fallback. When
// the run installs TradingView's own daily bars (strategy_set_native_
// security_feed "D") on an intraday chart, the engine builds this partition
// from their stamps -- the same partition request.security "D" evaluators
// take (TimeframeAggregator::set_native_periods) -- and the chart-level
// consumers below read it for the symbol's own clock (tz + session equal to
// the partition's): the D period holding an instant is the native bar whose
// stamp is the latest at or before it; its trade day is the session-day of
// its last chart bar (the merged Memorial-Day bar is Tuesday's); a W / M
// period groups the native days by the nominal week / month of their trade
// day and opens on the group's first stamp, just as in request.security;
// an instant before the first stamp, or at / after the LAST stamp's nominal
// session-day close, keeps the nominal rules. Without an installed partition
// (no native daily feed, a 1D chart, another symbol's clock) every function
// is bit-identical to the nominal session calendar.
//
// The stamps also date where a day OPENED. A stamp later than its
// session-day's day stamp, with no input bar of that session-day before it,
// is the open of a day that traded late (native_late_day_opens), and that
// day's intraday grid starts there: session_intraday_bucket_open_ms and
// tf_change's intraday form read the partition's late_opens, as a request
// evaluator's RATIO aggregator reads the same opens from the daily feed
// (TimeframeAggregator::set_native_day_opens). As recorded on TradingView,
// the late session of 2025-10-21 opens at 13:45 IST. Its one 60-minute
// bar is stamped 13:45. Starting the grid at the usual 09:15 would split
// the session into two bars stamped 13:15 and 14:15.
namespace internal {
// Trade instants are consumed in index order during grouping only.
class TradeInstants {
    std::vector<int64_t> plain_;
    std::shared_ptr<detail::NativeRows<int64_t>> rows_;
public:
    TradeInstants() = default;
    TradeInstants(std::initializer_list<int64_t> rows) : plain_(rows) {}
    TradeInstants(std::vector<int64_t> rows) : plain_(std::move(rows)) {}
    void reserve(std::size_t, const std::string&, ScratchIoPolicy);
    void push_back(int64_t);
    std::size_t size() const noexcept;
    int64_t operator[](std::size_t) const;
};

// Build in encounter order, then publish an immutable range. Capped
// readers share the extent (including its lease), never the builder's
// lifetime. Searches can borrow two adjacent stamps across a page edge.
class PeriodStamps {
    std::vector<int64_t> plain_;
    std::shared_ptr<detail::ScratchArray<int64_t>> extent_;
    std::size_t used_ = 0;
    bool ordered_ = true;
public:
    PeriodStamps() = default;
    PeriodStamps(std::initializer_list<int64_t> rows) : PeriodStamps(std::vector<int64_t>(rows)) {}
    PeriodStamps(std::vector<int64_t> rows) : plain_(std::move(rows)) {
        for (std::size_t i = 1; i < plain_.size(); ++i)
            if (plain_[i] <= plain_[i - 1]) { ordered_ = false; break; }
    }
    bool ordered() const noexcept { return ordered_; }
    void reserve(std::size_t n, const std::string& directory = {}, ScratchIoPolicy io = {}) {
        const auto& memory = detail::StoreMemory::current();
        if (n && memory && memory->limited()) {
            std::vector<int64_t>().swap(plain_);
            used_ = 0;
            extent_ = std::make_shared<detail::ScratchArray<int64_t>>(
                n, memory->limit(detail::Store::calendar), directory, io, detail::Store::calendar);
        } else plain_.reserve(n);
    }
    void push_back(int64_t stamp) {
        if (!empty() && stamp <= back()) ordered_ = false;
        if (!extent_) return plain_.push_back(stamp);
        if (used_ >= extent_->size() || !extent_.unique())
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "invalid period stamp append");
        (*extent_)[used_++] = stamp;
    }
    void clear() noexcept {
        ordered_ = true;
        extent_.reset();
        used_ = 0;
        plain_.clear();
    }
    void discard_pages() const noexcept { if (extent_) extent_->discard_pages(); }
    std::size_t size() const noexcept { return extent_ ? used_ : plain_.size(); }
    bool empty() const noexcept { return !size(); }
    const int64_t* begin() const noexcept {
        static constexpr int64_t empty_range = 0;
        return extent_ ? extent_->data() : plain_.empty() ? &empty_range : plain_.data();
    }
    const int64_t* end() const noexcept { return begin() + size(); }
    int64_t operator[](std::size_t i) const noexcept { return begin()[i]; }
    int64_t front() const noexcept { return (*this)[0]; }
    int64_t back() const noexcept { return (*this)[size() - 1]; }
    bool operator==(const std::vector<int64_t>& other) const {
        return size() == other.size() && std::equal(begin(), end(), other.begin());
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        pineforge::observe_owned_storage(out, plain_);
        if (extent_ && out.claim(extent_.get())) {
            out.metadata(sizeof(*extent_));
            out.payload(extent_->resident_bytes());
        }
    }
};
} // namespace internal

struct NativeDayPartition {
    std::string tz;
    std::string session;
    internal::PeriodStamps stamps;     // native daily stamps, strictly increasing
    detail::FeedProjection<int64_t> trade_day;  // per stamp: session-day ordinal
    detail::FeedProjection<int64_t> week_open;  // per stamp: W group's first stamp
    detail::FeedProjection<int64_t> month_open; // per stamp: M group's first stamp
    int64_t last_bound = 0;            // nominal session-day close of the last stamp, or that stamp
    internal::PeriodStamps late_opens; // the stamps that open their session-day late
    bool empty() const { return stamps.empty(); }
};

/// The native daily stamps that open their session-day LATE: a stamp after
/// the day stamp of the (nominal) session-day holding it and before that
/// day's scheduled close, with no input bar between the day stamp and the
/// stamp -- the day's first trade is the stamp itself, hours after the
/// session template's open (NSE's Muhurat session of 2025-10-21, 13:45 IST).
/// Every other stamp is left out: one at its day stamp (every regular day),
/// one on an earlier session-day (a holiday-merged bar), one at or after
/// its session-day's scheduled close (a venue dating its daily bars at
/// midnight or at the close; an evening session the template does not
/// hold, 18:00 IST on 2024-11-01, whose end it cannot know either), and one
/// the input shows the day already trading before. Strictly increasing, as
/// the stamps; empty for non-increasing stamps. `input_bars` may be null
/// (n_input 0): nothing then contradicts a late stamp.
std::vector<int64_t> native_late_day_opens(const std::string& tz,
                                           const std::string& session,
                                           const std::vector<int64_t>& stamps,
                                           const Bar* input_bars, int n_input);

/// Build the partition for the symbol clock (tz, session) from the native
/// daily stamps and the chart's input bars (the trade instants: the last
/// input bar before the next stamp, bounded by the last stamp's nominal
/// session-day close; the stamp itself when no input bar lies in the
/// period). Returns false -- and leaves `out` empty -- for no stamps or
/// non-increasing stamps.
bool build_native_day_partition(NativeDayPartition& out,
                                const std::string& tz,
                                const std::string& session,
                                const internal::PeriodStamps& stamps,
                                const Bar* input_bars, int n_input, const std::string& scratch_directory = {});

// A listed day is borrowed by address (including day[1] and differences
// between two search results). Keep the installed array stable across
// searches and share its backing with the chart clock.
class SessionDates {
public:
    using value_type = std::pair<int64_t, int64_t>;
    using Values = std::vector<value_type>;
    SessionDates() = default;
    SessionDates(Values days) : plain_(std::move(days)) {}
    SessionDates(std::initializer_list<value_type> days) : plain_(days) {}

    void prepare(std::size_t n, const std::string& directory, ScratchIoPolicy io);
    void emplace_back(int64_t open, int64_t close);
    void admit(const std::string& directory, ScratchIoPolicy io);
    void discard_pages() const noexcept;
    void clear() noexcept { *this = SessionDates{}; }
    std::size_t size() const noexcept { return extent_ ? used_ : plain_.size(); }
    bool empty() const noexcept { return !size(); }
    const value_type* begin() const noexcept;
    const value_type* end() const noexcept { return begin() + size(); }
    const value_type& operator[](std::size_t i) const noexcept { return begin()[i]; }
    const value_type& front() const noexcept { return (*this)[0]; }
    const value_type& back() const noexcept { return (*this)[size() - 1]; }
    bool operator==(const SessionDates& other) const {
        return size() == other.size() && std::equal(begin(), end(), other.begin());
    }
    Values take_values() && {
        if (!extent_) return std::move(plain_);
        return Values(begin(), end());
    }
private:
    struct Extent;
    Values plain_;
    std::shared_ptr<Extent> extent_;
    std::size_t used_ = 0;
};

/// As above, with an inclusive optional cache budget for EACH of the three
/// projection columns. Zero/sub-page budgets read directly from backing.
/// A capped builder shares its immutable stamps with the partition.
/// With the trading days `days` of an exchange calendar ({open, close} real
/// ms, sorted and disjoint), the last stamp, which has no next stamp, takes
/// calendar_trade_instant() as its trade instant; empty `days`: no dating.
bool build_native_day_partition(NativeDayPartition& out,
                                const std::string& tz,
                                const std::string& session,
                                const internal::PeriodStamps& stamps,
                                const Bar* input_bars, int n_input,
                                std::size_t projection_cache_bytes,
                                const std::string& scratch_directory = {},
                                const SessionDates& days = {});

/// The trade instant of a daily stamp under the calendar `days` ({open,
/// close} real ms, sorted and disjoint): the last instant of the first listed
/// day that closes after `stamp` -- the day whose session holds it, or the
/// next one for a stamp between two days (a night window before a non-trading
/// day). `fallback` when no listed day closes after `stamp`.
int64_t calendar_trade_instant(const SessionDates& days,
                               int64_t stamp, int64_t fallback);

struct SessionPeriod {
    int64_t open, close;
};
namespace internal {
// The cells of one time frame between two instants at which the calendar can
// answer otherwise. A period of days, weeks or months is a single cell.
struct BarGrid {
    int64_t from = 0, until = 0;    // the instants it answers for; none at first
    int64_t origin = 0, width = 0;  // cells count from here; no width: one cell
    int64_t first = 0;              // no cell opens before the session
    int64_t cut = 0, end = 0;       // a cell that reaches `cut` closes at `end`

    bool holds(int64_t ms) const { return from <= ms && ms < until; }
    SessionPeriod at(int64_t ms) const {
        if (!width) return {first, end};
        const auto open = origin + (std::min(ms, cut - 1) - origin) / width * width;
        return {std::max(open, first), open + width < cut ? open + width : end};
    }
};
}
int64_t session_close_date(int64_t close, const std::string& tz);
const SessionDates::value_type* dated_session(const SessionDates& dates, int64_t ms);
std::optional<SessionPeriod> dated_period(const SessionDates& dates, int64_t ms,
    const native_calendar::Timeframe& tf, const std::string& tz, const std::string& session);
// The same for a caller that has found the listed `day` of `ms` already. `grid`
// takes the answers for later instants, as far as they are known without
// another question; it stays empty where they are not. `whole_bars` asks for the end
// that time_close shows. Where U joins a night and a day, a pause inside a longer day
// then cuts no bar. Else a bar ends there with its trading, where a request has it.
std::optional<SessionPeriod> dated_period(const SessionDates& dates, const SessionDates::value_type& day,
    int64_t ms, const native_calendar::Timeframe& tf, const std::string& tz, const std::string& session,
    internal::BarGrid* grid = nullptr, bool whole_bars = false);
// The end of the bar that holds `ms`, as above, with such a `grid`.
int64_t session_intraday_bucket_end_ms(int64_t ms, int64_t bucket_sec, const std::string& tz,
                                       const std::string& session, internal::BarGrid& grid);

namespace internal {
// What an answer of the calendar rests on beside the instant: the engine call,
// the lists of days and of single dates, the openings that the bars have shown
// and the days of a daily feed. Within an engine call a list only grows, so its
// owner and its length tell it.
struct CalendarMark {
    std::uint64_t generation = 0;  // 0 outside an engine call, where nothing is kept
    const void* owners[5]{};
    std::size_t lengths[8]{};

    bool operator==(const CalendarMark& other) const {
        return generation == other.generation
            && std::equal(std::begin(owners), std::end(owners), other.owners)
            && std::equal(std::begin(lengths), std::end(lengths), other.lengths);
    }
};

// What the calendar has answered for the last bars of one request.
struct KeptPeriods {
    CalendarMark mark;
    const SessionDates::value_type* day = nullptr;  // the listed day found last
    BarGrid target, input;
    BarGrid excluded;  // inputs left out because their period opened before the data
    MergeRange merges;

    // An answer given under another mark is no longer good.
    void under(const CalendarMark& now) {
        if (now.generation && mark == now) return;
        *this = KeptPeriods{};
        mark = now;
    }
    // The listed day of `ms`: the last one, the one after it, or a search.
    const SessionDates::value_type* day_of(const SessionDates& dates, int64_t ms) {
        const auto holds = [ms](const auto& row) { return row.first <= ms && ms < row.second; };
        if (day && holds(*day)) return day;
        if (day && day + 1 != dates.end() && holds(day[1])) return ++day;
        const auto* found = dated_session(dates, ms);
        if (found) day = found;
        return found;
    }
};
}

/// Index of the native period holding `ms` under `p`: -1 before the first
/// stamp and at / after `last_bound`.
int native_day_partition_index(const NativeDayPartition& p, int64_t ms);

/// The calling thread's active chart partition, read by session_day_index /
/// session_period_open_ms / session_period_close_ms /
/// session_period_last_traded_close_ms / crosses_boundary (and so by
/// tf_change, the symbol-clock pine_time forms and ta::VWAP's session
/// anchor) whenever their (tz, session) equal the partition's. nullptr (the
/// default) leaves every rule nominal. set_ returns the previous pointer;
/// BacktestEngine::run installs its chart partition through
/// NativeDayPartitionScope for exactly the run's bar loop.
const NativeDayPartition* set_active_native_day_partition(const NativeDayPartition* p);
const NativeDayPartition* active_native_day_partition();

class NativeDayPartitionScope {
public:
    explicit NativeDayPartitionScope(const NativeDayPartition* p)
        : prev_(set_active_native_day_partition(p)) {}
    ~NativeDayPartitionScope() { set_active_native_day_partition(prev_); }
    NativeDayPartitionScope(const NativeDayPartitionScope&) = delete;
    NativeDayPartitionScope& operator=(const NativeDayPartitionScope&) = delete;
private:
    const NativeDayPartition* prev_;
};

// Feature probe: the chart-level native daily partition above exists.
#define PINEFORGE_HAS_NATIVE_DAY_PARTITION_V1 1

// ─── TimeframeAggregator ───────────────────────────────────────────────────────

struct NativeCloseConfirmation {
    bool confirm = false;
    bool daily_input = false;
    // Round the clock, a period under stamps of its own waits for its scheduled
    // close, also where early closes complete.
    bool waits_round_the_clock = false;
    // A week or a month is dated by its first day with a bar, unless a list of dates names its opening.
    bool dated_by_first_bar = true;
    bool waits_behind_the_close = false;  // the last bar of the hours takes a known input behind their close
    // The close of its day, for a finer input whose chart bar is the last whole one of a
    // day that begins at night (internal::last_chart_slot_close).
    std::optional<int64_t> slot_close = std::nullopt;
};

class TimeframeAggregator {
public:
    /// Default: passthrough mode (no aggregation).
    TimeframeAggregator();

    /// Ratio-based: every `ratio` input bars produce one output bar.
    explicit TimeframeAggregator(int ratio);

    /// Calendar-based: aggregate until a day, week group (W/nW), or month boundary.
    TimeframeAggregator(const std::string& target_tf,
                        const std::string& input_tf);

    /// Calendar/ratio aggregation anchored on a symbol clock. tz is the Pine
    /// syminfo.timezone (exchange tz); session the Pine session string
    /// ("0930-1600", "24x7", ...). Defaults reproduce the UTC/24x7 forms
    /// bit-for-bit, so every existing construction site compiles unchanged.
    /// Hours of several windows give the bars of a run: windows joined by a
    /// comma lie on one grid (native_calendar::parse_session), and the hours
    /// end a bar that they cut (set_hours_end_bars).
    TimeframeAggregator(const std::string& target_tf,
                        const std::string& input_tf,
                        const std::string& tz,
                        const std::string& session = "");

    /// The same with the hours read as written: every comma starts a new grid,
    /// and set_hours_end_bars begins false.
    TimeframeAggregator(const std::string& target_tf,
                        const std::string& input_tf,
                        const std::string& tz,
                        const std::string& session, native_calendar::AsWritten);

    /// Feed one input bar. Returns aggregation state.
    AggregatedBar feed(const Bar& input_bar);

    /// feed() with the NEXT input bar's timestamp when known.
    /// A historical run holds its whole feed. CALENDAR mode
    /// completes a D/W/M bucket on the input whose chart bar's close reaches
    /// the period's close as the session template knows it, and a bucket no
    /// input reached completes on the next period's first input. Without a
    /// dated session, the next input can identify the last chart bar of
    /// a session that ends early, unless the period has to keep its
    /// nominal close (see set_early_close_completes).
    /// A fixed intraday bucket can also close early on the last input of a
    /// session-day, and at a session break if it ends at or before the
    /// reopen or its known successor is at or beyond its end; otherwise it
    /// can still take input after the break. PASSTHROUGH ignores the
    /// successor. Leave the optional empty where the successor is not known.
    AggregatedBar feed(const Bar& input_bar, std::optional<int64_t> next_input_ms);

    /// feed(bar, next_input_ms) with the CALLING chart bar's nominal close
    /// when known: the close of the chart bar this
    /// input bar belongs to -- the input bar's own end on a single-feed run,
    /// the calendar chart bar's session close on the split-feed path, where
    /// a finer auxiliary slice advances the request. A fixed bucket can close
    /// on its last input when this close reaches the bucket end and the
    /// successor leaves the bucket. A D/W/M bucket that keeps its nominal
    /// close and is left open by the last input can still complete if the calling
    /// chart bar reaches the period's close. Otherwise it waits for the
    /// next period's first input. A daily chart bar keeps its nominal close
    /// on a day whose prints stop early, so it completes that day, the week
    /// ending that day and the month's last day, while the 15-minute bar
    /// that ends the same prints falls short and waits (lazy-close rows on
    /// a daily chart beside their 15-minute controls: measured).
    /// With a native partition, `confirmation` can require the scheduled close
    /// there too: the calling close, else a daily input's session close, else the bar's end.
    AggregatedBar feed(const Bar& input_bar, std::optional<int64_t> next_input_ms,
                       std::optional<int64_t> calling_close_ms,
                       const NativeCloseConfirmation& confirmation = {});

    /// Internal evaluator entry: retain the parsed input and target periods
    /// where the feed above cannot state them: an input with no fixed duration
    /// (a month) or a target that is a calendar multiple. One period from
    /// fixed-duration bars, and an installed native partition, keep that feed.
    /// Several days without a partition come here from it: they are counted
    /// from 1 January. Either path uses the same confirmation value.
    AggregatedBar feed(const Bar& input_bar, std::optional<int64_t> next_input_ms,
                       std::optional<int64_t> calling_close_ms, const std::string& input_tf,
                       const std::string& target_tf,
                       const NativeCloseConfirmation& confirmation = {});

    /// The three forms above with plain numbers. There zero means that the time
    /// is not known, on either side of the Unix epoch; an optional can hold the
    /// instant 0.
    AggregatedBar feed(const Bar& input_bar, int64_t next_input_ms) {
        return feed(input_bar, known(next_input_ms));
    }
    AggregatedBar feed(const Bar& input_bar, int64_t next_input_ms, int64_t calling_close_ms,
                       const NativeCloseConfirmation& confirmation = {}) {
        return feed(input_bar, known(next_input_ms), known(calling_close_ms), confirmation);
    }
    AggregatedBar feed(const Bar& input_bar, int64_t next_input_ms, int64_t calling_close_ms,
                       const std::string& input_tf, const std::string& target_tf,
                       const NativeCloseConfirmation& confirmation = {}) {
        return feed(input_bar, known(next_input_ms), known(calling_close_ms), input_tf, target_tf,
                    confirmation);
    }

    // A dated interval supplies both the bucket label and its last scheduled close.
    AggregatedBar feed(const Bar& bar, const SessionPeriod& period, int64_t horizon);

    // The time frames of a request and of its input. A text is read once and
    // again only after a change of its spelling.
    const internal::FeedPeriods& request_frames(const std::string& target, const std::string& input);
    // The widths this aggregator was made with, in seconds.
    int64_t target_seconds() const { return target_seconds_; }
    int64_t input_seconds() const { return input_seconds_; }

    // Whether the next bar only merges, when the one after it opens at `next`.
    bool merges(const MergeRange& range, int64_t next) const {
        return next < range.until && sub_bar_count_ + 1 < range.below;
    }
    // How many bars in a row can merge before the one that fills the bucket.
    std::size_t room(const MergeRange& range) const {
        return sub_bar_count_ + 1 < range.below ? static_cast<std::size_t>(range.below - 1 - sub_bar_count_) : 0;
    }
    // The merge alone, for a bar in such a range. Hands out the bucket so far.
    const Bar& merge(const Bar& bar) {
        merge_into_current(bar);
        return current_bar_;
    }
    // The same for `count` bars, one after the other.
    const Bar& merge(const Bar* bars, std::size_t count);
    // The bars in the bucket in progress.
    int merged_bars() const { return sub_bar_count_; }

    bool supports_fixed_completion() const;
    void observe_fixed(FixedPeriodClock&, const Bar&) const;
    // The caller supplies an accepted, session-clipped completion horizon.
    // A later input/session cannot complete a bucket beyond that horizon.
    // `input_ms` names the accepted input that horizon closes, once it has
    // been observed, and `next_input_ms` its accepted successor, if known.
    // With them the session-day's last input completes, AT
    // that horizon, the bucket it was observed into: feed()'s exchange
    // early-close rule, under the same early_close_completes() gate. They
    // never move the horizon and are not clock state.
    std::optional<AggregatedBar> next_fixed_completion(
        FixedPeriodClock&, int64_t horizon_ms,
        int64_t input_ms = 0, std::optional<int64_t> next_input_ms = std::nullopt) const;
    std::optional<AggregatedBar> next_fixed_completion(
        FixedPeriodClock&, int64_t horizon_ms, int64_t input_ms, std::optional<int64_t> next_input_ms,
        const SessionDates* dates) const;
    // As a plain number the successor is not known where it is zero.
    std::optional<AggregatedBar> next_fixed_completion(
            FixedPeriodClock& clock, int64_t horizon_ms, int64_t input_ms, int64_t next_input_ms) const {
        return next_fixed_completion(clock, horizon_ms, input_ms, known(next_input_ms));
    }

    /// Current in-progress bar.
    Bar current() const;

    /// Merge another print of the current input without advancing the input count.
    Bar revise_current(const Bar& print) noexcept;

    /// RATIO (fixed intraday target) only: whether the bucket in progress
    /// holds sub-bars no completion has emitted yet -- the tail of a chart
    /// bar whose last sub-bars never reached the bucket's count, real end
    /// or session close (the 21:57Z 3m bucket of OANDA:XAUUSD's Thanksgiving
    /// 2025-11-26 session holds only the 21:59Z minute). CALENDAR and
    /// PASSTHROUGH answer false; so does a count-only ratio with no
    /// wall-clock width.
    bool has_pending_partial() const;

    /// Finalize the pending partial bucket exactly as feed() finalizes a
    /// bucket -- the sub-bars it holds ARE the bucket -- and return it
    /// complete. As recorded on TradingView, a chart bar's close reveals
    /// its last intrabar even if that intrabar contains only one minute
    /// of data. A request.security evaluator served by a finer feed
    /// therefore calls this when its calling chart bar
    /// completes. The bucket is emitted once: the next boundary resets it
    /// without re-emitting (current_emitted_complete), and a later sub-bar
    /// of the same bucket merges without completing it again, as after any
    /// early completion. Without a pending partial nothing changes and the
    /// current bar is returned incomplete.
    AggregatedBar complete_pending_partial();

    /// Opt in to both completions from this result before feeding another input.
    AggregatedBar complete_boundary_input(const AggregatedBar& previous) {
        if (!previous.current_reached_end) return previous;
        AggregatedBar current = complete_pending_partial();
        if (!current.is_complete) return previous;
        current.earlier_completion = AggregatedBar::Completion{
            previous.bar, previous.sub_bar_count};
        return current;
    }

    /// has_pending_partial and complete_pending_partial for days, weeks and months
    /// as well: for a caller that knows the period to be over although its last
    /// input never came.
    bool has_pending_bucket() const;
    AggregatedBar complete_pending_bucket();

    /// Last completed aggregated bar.
    Bar last_completed() const;

    /// Whether aggregation is active (non-passthrough).
    bool is_active() const;

    /// The D/W/M period a CALENDAR aggregator buckets on; NONE for RATIO
    /// and PASSTHROUGH.
    CalendarPeriod calendar_period() const;

    /// TradingView's own period partition for a CALENDAR aggregator, from
    /// the native request.security feed of the aggregated timeframe: the
    /// stamps (Unix ms, strictly increasing) are the exchange's native bars'
    /// opens, and trade_instants[k] is an instant inside the session-day the
    /// k-th native bar COMPLETES on -- its last input bar (the stamp itself
    /// when no input bar falls in the period), the trade date TradingView
    /// files the bar under. Installed, they replace the nominal session
    /// calendar as the period key: an input bar belongs to the native bar
    /// whose stamp is the latest at or before it, so a D period is exactly
    /// that native bar's span. As recorded on TradingView, a futures session
    /// that pauses at 12:00 CT and reopens at 17:00 on a holiday (Labor Day,
    /// Thanksgiving, Independence Day) has no daily stamp of its own. It is
    /// part of the next trade date's bar. For example, Tuesday's bar runs
    /// from Sun 08-31 17:00 to Tue 09-02 15:45. No D period closes at the
    /// pause or opens at the reopen. A gap in the feed within a native day
    /// does not close the period either. A W / M
    /// period groups the native days by the week group or month of their
    /// trade date (the holiday session belongs to the next trade date, so to
    /// its week). bar_label_ms is the stamp of the bar's native period,
    /// bucket_open_ms the group's first stamp, period_changes compares
    /// those, and feed(bar, next_input_ms) completes the running bucket on
    /// the last input bar before the next native stamp. The partition covers
    /// the feed: an input bar before the first stamp keeps the nominal key,
    /// and so does one at or after the LAST stamp's nominal period close
    /// (the full weekly group for nW, otherwise the close of feed_period --
    /// DAY for a daily feed), since without a next stamp nothing proves the
    /// last native bar reaches further; a chart day the feed does not hold
    /// stays a nominal session-day bucket with no native bar to substitute.
    /// Empty vectors (the default) leave every nominal rule bit-identical;
    /// RATIO / PASSTHROUGH ignore the call. Mismatched sizes or
    /// non-increasing stamps install nothing.
    void set_native_periods(const internal::PeriodStamps& stamps,
                            const internal::TradeInstants& trade_instants,
                            CalendarPeriod feed_period,
                            const std::string& directory = {});

    /// A period partition generated on demand rather than stored: what
    /// set_native_period_source installs where set_native_periods installs
    /// stamps, for a partition whose stamps would grow with the feed (one per
    /// N trading dates of an N-day request). The aggregator asks it exactly
    /// what it asks of stored stamps -- the latest period opening at or before
    /// an instant -- and keeps nothing of the answers. The source owns its
    /// memory bound, and its answers do not depend on the order of the
    /// questions.
    class PeriodSource {
    public:
        virtual ~PeriodSource() = default;
        /// The open of the latest period at or before `ms`; false before the
        /// first period. `last` says that period is the final one.
        virtual bool stamp_at(int64_t ms, int64_t& stamp, bool& last) = 0;
        /// The final period's open; of a source that goes on, the last one planned.
        virtual int64_t last_stamp() const = 0;
        /// How many period opens the source holds in memory right now.
        virtual std::size_t stamps_held() const = 0;
        /// Observe this shared source's allocation (including its control
        /// ownership) and all owned descendants in the caller's common walk.
        /// Implementations must use actual allocation requests/capacities and
        /// shared identities, without querying, restarting or warming the source.
        /// Borrowed feeds are excluded. The shared allocation covers the
        /// source's inline object; do not add sizeof(*this) again.
        /// Legacy sources have unknown allocation/control ownership.
        virtual void observe_owned_storage(OwnedStorage& out) const {
            out.incomplete(OwnedStorageUnsupported::opaque_type);
        }
        // Older stamp-only sources remain valid for security aggregation.
        // A chart partition additionally supplies its adjacent opens.
        virtual bool period_bounds(int64_t, int64_t&, int64_t&) { return false; }
        // A live row comes at this time. Told before anybody asks where it belongs.
        // True if its date moves an opening that the source has told.
        virtual bool note_live(int64_t) { return false; }
    };

    /// Install a DAY partition from `source`: each period's group open is its
    /// stamp, as set_native_periods leaves a DAY partition's, and the last
    /// period reaches at least its nominal close. It replaces a stored
    /// partition, as a later set_native_periods replaces the source. Returns
    /// false -- and leaves no native partition -- for a null source or an
    /// aggregator that is not CALENDAR on DAY. The source must stay valid for
    /// every question the run asks of this aggregator.
    bool set_native_period_source(std::shared_ptr<PeriodSource> source);

    /// Period opens this aggregator holds in memory: the stamps and group
    /// opens of a stored partition, what the source holds for a generated one.
    std::size_t native_period_stamps_held() const;

    /// Observe external ownership only; the containing runtime root counts
    /// this aggregator's inline storage. Use one walk for all runtime roots
    /// to deduplicate shared sources. Never queries or mutates a source.
    void observe_owned_storage(OwnedStorage& out) const noexcept;

    /// A RATIO aggregator's late day opens, from the installed native daily
    /// feed (native_late_day_opens over the evaluator's input): each opens a
    /// session-day that traded later than its day stamp, and the intraday
    /// grid of that session-day starts at it instead of the stamp -- the
    /// keys feed() splits on, bucket_open_ms and bar_label_ms alike.
    /// As recorded on TradingView, the four 15m bars of the late session
    /// on 2025-10-21 form one "60" bucket stamped 13:45 IST. Using the
    /// usual 09:15 day stamp would produce two buckets (13:15, 14:15)
    /// and shift every later index by one. Every other session-day
    /// keeps the day-stamp grid bit for bit. Empty (the default) changes
    /// nothing; CALENDAR / PASSTHROUGH and a count-only ratio ignore the
    /// call; non-increasing opens install nothing.
    void set_native_day_opens(const internal::PeriodStamps& late_opens);

    /// Whether an installed native daily feed keys this aggregator's
    /// buckets: its period partition (CALENDAR, set_native_periods or
    /// set_native_period_source) or late day opens (RATIO,
    /// set_native_day_opens).
    bool has_native_periods() const {
        return !native_stamps_.empty() || native_source_ != nullptr
            || !native_late_opens_.empty();
    }

    /// Whether a period of this aggregator takes several days.
    bool several_days() const {
        return cal_period_ == CalendarPeriod::DAY && periods_->target && periods_->target->count() > 1;
    }

    /// Whether the installed partition counts several trading days to a period.
    bool counts_days() const { return has_native_periods() && several_days(); }

    /// For daily, weekly and monthly periods, use the session template
    /// to decide which input completes the period, including when the
    /// last session closes early. A period completes on the input whose
    /// chart bar's close reaches the period's close as the session template
    /// knows it, and a period no input reached completes on the next
    /// period's first input. The template's close is the close of the
    /// period's last scheduled session. With a dated roster that is the
    /// last listed session's dated close: an early close the roster carries
    /// is that day's close; a day the roster omits is closed, so when the
    /// calendar closes Friday, Thursday completes the week; a listed day
    /// without a print still belongs to the period, so when Friday was
    /// scheduled but had no bar, the next week's first input completes it.
    /// Without a roster, a session's last input can establish the close
    /// when the next input belongs to a later period: with `on` a day
    /// ends where its data end, otherwise the period keeps its nominal
    /// close. The caller sets the value. Where the hours end each bar of
    /// a request, `on` holds only for an input after which that end is
    /// no longer ahead (close_ahead).
    /// Neither a gap inside the period nor the end of the feed establishes
    /// a short day. Native stamps establish which inputs belong together;
    /// they do not supply a dated close. Fixed intraday buckets use
    /// their own session-final rule in feed_ratio_mode and
    /// next_fixed_completion.
    void set_early_close_completes(bool on) { early_close_completes_ = on; }
    bool early_close_completes() const { return early_close_completes_; }

    /// What becomes of a bar within the day when trading stops inside its cell
    /// of the grid, for the day or for a break that outlasts the cell. True: it
    /// completes on the last input of the hours, whatever prints next, and what
    /// is left of the cell is a bar of its own, dated by the close. False: an
    /// input behind the close still belongs to the bar of its cell. A bar that
    /// goes on behind a break ends, under true, with the last input before the
    /// break when the next input is known to lie behind the bar. Set it before
    /// the first input.
    void set_hours_end_bars(bool on) { hours_end_bars_ = on; }
    bool hours_end_bars() const { return hours_end_bars_; }

    /// Whether the bar that holds the input at `ms` still ends after `end_ms`,
    /// the end of the chart bar that holds the input. A bar within a day ends
    /// by its width or where the hours of the day cut it, days, weeks and
    /// months with the last day that trades. The symbol's lists give the close
    /// of the days they name, the usual hours that of the others. On hours
    /// that begin at night the last whole slot reaches the close of its day.
    bool close_ahead(int64_t ms, int64_t end_ms) const;

    /// Where a period of several weeks or months is counted from. By default each count
    /// runs on over the years. Set it before set_native_periods and the first input.
    void set_week_count(internal::WeekCount count) { week_count_ = count; }
    internal::WeekCount week_count() const { return week_count_; }

    NativeCloseConfirmation native_period_confirmation(
            const std::string& target, const std::string& input, bool confirmed) const {
        const auto daily = [](const std::string& text) {
            const auto code = detail::input_code(text);
            return code == DiagnosticCode::daily || code == DiagnosticCode::one_day;
        };
        return {
            confirmed && mode_ == Mode::CALENDAR
                && (cal_period_ != CalendarPeriod::DAY || daily(target)),
            daily(input)
        };
    }
    bool requires_native_period_close(const NativeCloseConfirmation& c) const {
        return c.confirm && (!native_stamps_.empty() || native_source_ != nullptr);
    }

    /// CALENDAR: whether `prev_ms` and `curr_ms` lie in different periods
    /// of this aggregator -- different native periods / W-M groups when
    /// native periods are installed, crosses_boundary on the nominal
    /// session calendar otherwise. RATIO with late day opens installed:
    /// whether they have different (session-day, bucket-ordinal) keys. Any other
    /// RATIO, and PASSTHROUGH: false.
    bool period_changes(int64_t prev_ms, int64_t curr_ms) const;

    /// Open (Unix ms) of the target-TF bucket an input bar stamped `ms`
    /// belongs to, on the aggregator's anchor clock (syminfo tz + session):
    /// CALENDAR -> session_period_open_ms of the bar's D/W/M period (the
    /// forex week opens Sunday 17:00 ET, its month on the session whose
    /// close date is the 1st); RATIO -> session_intraday_bucket_open_ms,
    /// the day-stamp-anchored grid bucket (the same key feed() splits on
    /// and time("<intraday tf>") reads), from its own late day opens
    /// (set_native_day_opens) rather than a thread's partition; PASSTHROUGH, or a
    /// count-only ratio with no wall-clock width, -> `ms` itself.
    /// A late-open first bucket uses the retained first actual prefix input
    /// while that bucket is held; without that observation, `ms` is point
    /// context, as in session_intraday_bucket_open_ms. Queries never
    /// advance aggregation state and may be made before feeding a bar.
    int64_t bucket_open_ms(int64_t ms) const;
    /// The same, and up to when it stands for later inputs while the calendar
    /// can't answer otherwise (internal::CalendarMark). `until` is no later
    /// than `ms` where that is not known. A period of days, weeks or months is
    /// asked twice for it, which pays when more inputs of the day follow.
    int64_t bucket_open_ms(int64_t ms, int64_t& until) const;
    /// The same, and the openings for later instants as far as the hours tell
    /// them without another question. `grid` stays empty where they do not, and
    /// for periods of days, weeks or months.
    int64_t bucket_open_ms(int64_t ms, internal::BarGrid& grid) const;

    /// Timestamp of the bar that starts with the input at `ms`.
    /// RATIO uses bucket_open_ms, the session grid opening, even if the
    /// first trade came later. A declared late opening uses the retained
    /// first input instead. PASSTHROUGH returns `ms`.
    ///
    /// CALENDAR uses the bucket opening for daily bars and the native
    /// stamp where a feed supplies one. When the run lists days off or
    /// changes to trading hours, a single week or month opens on its first
    /// trading day, even if no chart bar starts that day.
    /// Without a list the D/W/M bar is dated by its first TRADED session-day:
    /// the first input identifies the day, and its session sets the time.
    /// For example, if the first bar of a week trades on Tuesday, the
    /// week is stamped with the opening of Tuesday's session.
    int64_t bar_label_ms(int64_t ms) const;

    /// Bounds when an installed late open shifts the intraday grid, otherwise
    /// no override. Use the bucket's first contributor even if aggregation has
    /// already advanced: a prefix can move its label without moving its end.
    std::optional<SessionPeriod> late_open_period(int64_t first_ms, const SessionDates& dates) const;

private:
    enum class Mode { PASSTHROUGH, RATIO, CALENDAR };

    Mode mode_ = Mode::PASSTHROUGH;
    int ratio_ = 1;                    // input-bar ratio, or weeks per calendar bucket
    CalendarPeriod cal_period_ = CalendarPeriod::NONE; // for CALENDAR mode
    int64_t target_seconds_ = 0;       // wall-clock seconds for RATIO boundary detection
    int64_t input_seconds_ = 0;        // input bar duration (seconds), when known
    std::string anchor_tz_ = "UTC";    // syminfo.timezone (exchange clock)
    std::string anchor_session_;       // syminfo.session ("" or "24x7" = none)
    // Derived from this holder's immutable clock. Copies own their
    // cursors; a new run discards the old calendar borrows on first use.
    mutable internal::CalendarBinding calendar_;
    internal::FeedCell cell_;
    std::optional<internal::FeedPeriods> periods_;

    // Native period partition (set_native_periods): the stamps, and per
    // stamp the open of the W / M group it belongs to (the stamp itself
    // for DAY). Empty unless a native feed installed them.
    internal::PeriodStamps native_stamps_;
    internal::PeriodStamps native_group_open_;
    int64_t native_last_bound_ = 0;   // nominal close of the last stamp's period
    // The same partition generated rather than stored (set_native_period_source);
    // native_stamps_ is empty while a source is installed.
    std::shared_ptr<PeriodSource> native_source_;
    // RATIO: the late day opens the grid starts from (set_native_day_opens).
    internal::PeriodStamps native_late_opens_;
    // set_early_close_completes: the next-input-bar completion applies.
    bool early_close_completes_ = true;
    bool hours_end_bars_ = false;  // set_hours_end_bars
    internal::WeekCount week_count_ = internal::WeekCount::from_1969;

    Bar current_bar_{};
    // RAW first input stamp, captured before current_bar_ is grid-labeled.
    // Fixed size; merges/completion preserve it, new buckets replace it,
    // and ordinary value copies of the aggregator carry it with the bar.
    int64_t observed_first_ms_ = 0;
    Bar last_completed_bar_{};
    int sub_bar_count_ = 0;
    bool has_completed_ = false;
    bool current_emitted_complete_ = false;

    // A time given as a plain number.
    static std::optional<int64_t> known(int64_t ms) {
        return ms ? std::optional<int64_t>(ms) : std::nullopt;
    }
    void reset_current(const Bar& bar, int64_t label);
    void merge_into_current(const Bar& bar);
    // Index of the native period holding `ms` (-1 before the first stamp).
    int native_index(int64_t ms) const;
    std::optional<int64_t> counted_day_close(int64_t ms, std::optional<int64_t> next_input_ms) const;
    // Open of the generated partition's period holding `ms`; false where
    // native_index would answer -1.
    bool native_source_period(int64_t ms, int64_t& stamp) const;
};

namespace internal {
/// tf_change of two known times. The instant 0 is one like any other.
bool timeframe_changes(int64_t prev_ms, int64_t curr_ms, const std::string& tf,
                       const std::string& tz, const std::string& session);

/// Compare the intraday bucket keys of two known timestamps on the symbol clock.
bool intraday_bucket_changes(int64_t prev_ms, int64_t curr_ms, int secs,
                             const std::string& tz, const std::string& session);
/// Up to where the instants from `ms` on surely have its key; `ms` where each has to be compared.
int64_t intraday_bucket_until(int64_t ms, int secs, const std::string& tz, const std::string& session);

/// The trading-day stamps of a chart whose session days begin with a night apart from their day
/// parts (session_grid_policy::night_leg_first), from the chart's own bars: what
/// BacktestEngine::prepare_chart_day_partition builds the chart's day partition from when the run
/// has no native daily feed. A trading day opens with a night and holds the day parts that
/// follow it, however many, on whatever date they trade: a night before a weekend or a holiday
/// belongs to the next trading day. A day part with no night before it opens its own trading
/// day. Each stamp is its session-day's day stamp, so no stamp is a late open. The last one only
/// ends the last day: a night with no day part yet, or the next session-day. Empty on others.
PeriodStamps two_leg_trading_day_stamps(const std::string& tz, const std::string& session,
                                       const Bar* bars, int n, const std::string& directory = {});

// The dates supplied for the symbol being evaluated. A nested evaluation
// borrows its own calendar and returns the previous one when it finishes.
using TradingSessions = SessionDates;
// What the calendar answered for the last stretches of time. A symbol lists few
// dates, so one answer holds for all the bars between two of them.
struct KeptAnswers {
    struct Stretch {
        int64_t from = 0, until = 0;
        bool holds(int64_t ms) const { return from <= ms && ms < until; }
    };
    // No date between these two is listed, and nothing is for an instant of `time`.
    struct Quiet {
        Stretch time;
        int64_t before = 0, after = 0;
    };
    // The answers end with the engine call, with the zone data and with these
    // lists: hours of single dates, holidays, days on file.
    std::uint64_t generation = 0;
    const void* lists[3]{};
    std::size_t sizes[3]{};
    Quiet quiet[8]{};
    unsigned next = 0;
    // A window of the hours, or a day on file, without a listed date.
    Stretch window;
    // The session days of the last instants.
    FeedCalendar clock;
};
// The session day of the bars at hand. In `time` every instant has the same
// openings of its day, its week and its month: who finds one of them out leaves
// it here for the bars to come.
struct KeptDay {
    KeptAnswers::Stretch time;
    bool longer = false;              // its week and its month are known to stay, too
    std::optional<int64_t> opens[3];  // of the day, the week and the month
    // The trading date has a time of its own: an average asks for nothing else.
    KeptAnswers::Stretch dated;
    int64_t date = 0;                 // in days since the epoch
    int64_t asked = 0;                // the instant whose date was asked for last
};
// What the bars tell about openings that the hours leave open. Each row is a
// trading date and the start of its first window with bars, in order of dates.
struct EarlyOpenings {
    // The trading days that began with trading on a listed holiday.
    SessionDates holidays;
    // Set for hours that open on both evenings beside a weekend, when the bars
    // are intraday: only those show which evening trades.
    bool evenings = false;
    // Which of the two evenings trades: a row for the first Monday they show and
    // one for each Monday after which it is the other evening. The last row up to
    // a date answers for it, so a market that keeps to one evening has one row.
    SessionDates weekends;
    // The last Monday whose evening the bars have shown.
    int64_t last_weekend = std::numeric_limits<int64_t>::min();
    // The symbol's hours. An owner that sets them keeps the answers for this
    // symbol from one bar to the next.
    const native_calendar::SessionCalendar* hours = nullptr;
    mutable KeptAnswers answers;
};
// Whether the usual hours put both instants into one session day. False where a
// day partition or several entries decide that.
bool shares_session_day(int64_t a, int64_t b, const std::string& tz, const std::string& session,
                        FeedCalendar& clock);
// session_period_open_ms, and until when every instant from `ms` on has the same
// answer: `ms` itself where that is not known. `clock` serves one symbol.
int64_t period_open_until(int64_t ms, const std::string& tz, const std::string& session,
                          CalendarPeriod period, FeedCalendar& clock, int64_t& until);
int session_trading_date_shift_days(const std::string& session);
// The trading date of a day on file, read from its close: the local date of its
// last instant, or a later one that all windows of the hours count from.
int64_t session_trading_date(int64_t close, const std::string& tz, const std::string& session);
int64_t partition_day_close_ms(const NativeDayPartition& days, std::size_t index);
// The close of the day of `ms` when that day begins with a night apart and its last whole
// chart bar holds `ms`: less than another bar of this width is left behind it.
std::optional<int64_t> last_chart_slot_close(int64_t ms, int64_t chart_seconds, const std::string& tz,
                                             const std::string& session);
class TradingCalendarScope {
public:
    // The answers are kept with the openings. A scope that must not read those
    // names them as `keeper` instead.
    TradingCalendarScope(const NativeDayPartition* daily, const TradingSessions* days,
                         const SymInfo* symbol, const EarlyOpenings* openings = nullptr,
                         const EarlyOpenings* keeper = nullptr);
    ~TradingCalendarScope();
    TradingCalendarScope(const TradingCalendarScope&) = delete;
    TradingCalendarScope& operator=(const TradingCalendarScope&) = delete;
    const NativeDayPartition* daily_feed() const { return daily_; }
    int64_t trading_day_ms(int64_t ms) const;
    // The trading date (days since the epoch) of the day on file that holds
    // `ms`: a served daily feed dates the bars it covers, the symbol calendar
    // the others. Empty when no day on file holds `ms`; trading_day_ms then
    // reads the session.
    std::optional<int64_t> held_trading_date(int64_t ms) const;
    // held_trading_date of the scope in force on the calling thread, when that
    // scope keys this clock (the same zone and session). Every value that
    // restarts with the trading day reads it first and keeps its own day for
    // a bar it leaves empty.
    static std::optional<int64_t> held_in_force(int64_t ms, const std::string& tz,
                                                const std::string& session);
    // That date, or the one of the session day that holds `ms`.
    static int64_t date_in_force(int64_t ms, const std::string& tz, const std::string& session);
    // The session day of `ms` under the scope in force. Null for the first bar of
    // a date, and where the calendar has to be asked for every bar. For the
    // `date_alone` it is the record as it stands: `dated` tells when its date holds.
    static KeptDay* kept_day(int64_t ms, const std::string& tz, const std::string& session,
                             bool date_alone = false);
    // An input with a dated session supplies its bounds even to a read
    // that passes only a timestamp. Outside that session the usual clock applies.
    void bind_input_day(SessionPeriod day) { input_day_ = day; }
    static std::optional<int64_t> input_date(int64_t ms);
    static std::optional<SessionPeriod> input_day(int64_t ms, const std::string& tz,
                                                  const std::string& session);
    // Whether the symbol in force lists days: holidays, hours of single dates or
    // all of its trading days.
    static bool lists_days(const std::string& tz, const std::string& session);
    // Whether it has holidays or hours of single dates, which corrected_day reads.
    static bool corrects_days(const std::string& tz, const std::string& session);
    // What these lists say about one trading date: when its session ends, or that
    // it has none. Its own hours and a holiday come first. The list of all trading
    // days then answers from its first date to its last one. Empty where none does.
    struct FiledDate {
        bool trades;
        int64_t close;
    };
    static std::optional<FiledDate> filed_day(int64_t ms, int64_t date, const std::string& tz,
                                              const std::string& session);
    // A date with hours of its own is a trading date with exactly these hours,
    // also when it is listed as off. Trading on any other date that is off
    // belongs to the next trading date.
    // An instant that the recurring hours file under another date is `carried`
    // to this one. `bounds` are the date's own hours; `hours` are those that
    // hold the instant itself, which keeps its own time.
    struct CorrectedDay {
        const std::string& hours;
        SessionPeriod bounds;
        int64_t date;
        bool carried;
        // An instant of the date under its own and under the recurring hours,
        // for a table that knows no moved instants.
        int64_t filed_at;
        // Hours that name days before the evening before are read for their
        // date alone: whether one of these windows holds the instant.
        std::optional<bool> held;
        // With hours of its own a date can have several sessions, one after
        // each comma: where the last one that began by the instant opened, or
        // the first one for an earlier bar of the date.
        std::optional<int64_t> session_open;

        bool trades_at(int64_t ms, const std::string& tz) const;
        // Where the date's own hours stop trading after `ms`, if that is before
        // `until` and no other of its sessions begins until then. Empty also
        // where the recurring hours hold the instant.
        std::optional<int64_t> stops_before(int64_t until, int64_t ms, const std::string& tz) const;
    };
    static std::optional<CorrectedDay> corrected_day(int64_t ms, const std::string& tz,
                                                     const std::string& session,
                                                     std::optional<int64_t> trading_date = std::nullopt);
    // The bar that holds `ms`, by the hours of a day that the run lists: a
    // date with hours of its own, else a day on the list of all trading days.
    // Bars within the day count from its opening, as time_close shows them. A week or a month
    // closes with its last day, which only the list of all days names. Empty on
    // every other day, for trading outside the day's hours and for several
    // days, weeks or months. `grid` takes the answers for later instants of a
    // day on the list; it stays empty on a date with hours of its own.
    static std::optional<SessionPeriod> listed_bar(int64_t ms, const std::string& timeframe,
                                                   const std::string& tz, const std::string& session,
                                                   BarGrid* grid = nullptr);
    static std::optional<int64_t> listed_close(int64_t ms, const std::string& timeframe,
                                               const std::string& tz, const std::string& session) {
        const auto bar = listed_bar(ms, timeframe, tz, session);
        return bar ? std::optional<int64_t>(bar->close) : std::nullopt;
    }
    // A time around `ms` in which corrected_day has no answer. Empty when
    // that is not known without a search.
    static KeptAnswers::Stretch quiet_around(int64_t ms, const std::string& tz,
                                             const std::string& session);
    // Up to when an instant keeps the bounds that corrected_day gives for `ms`
    // and the opening that early_open gives. corrected_day has been asked for
    // `ms` before. `ms` itself where nothing is known.
    static int64_t unchanged_until(int64_t ms, const std::string& tz, const std::string& session);
    // Whether a period on this clock is counted by exactly these days.
    static bool counts_by(const TradingSessions& dates, const std::string& tz, const std::string& session);
    // What the answers for a request over `dates` rest on just now.
    static CalendarMark mark(const TradingSessions& dates);
    // Until when, from `ms` on, the lists give each instant the same answer
    // for a period of this unit. `ms` where that is not known.
    static int64_t settled_until(int64_t ms, const std::string& tz, const std::string& session,
                                 CalendarPeriod unit);
    // The opening of the trading day that holds `ms` when it began with
    // trading on a listed holiday; `filed` is corrected_day's answer. Without
    // bars to ask, the window that holds `ms` is the first one known. Hours of
    // the date's own lead where they name an earlier opening.
    static std::optional<int64_t> early_open(int64_t ms, const std::string& tz,
                                             const std::string& session,
                                             const std::optional<CorrectedDay>& filed);
    // Whether `ms` lies on a day that the symbol lists as off, and no bar has
    // shown that it trades: then no bar opens there.
    static bool day_off(int64_t ms, const std::string& tz, const std::string& session);
    // The trading date of a bar that corrected_day answers for, and of every
    // other bar in a trading day that began on a listed holiday.
    static std::optional<int64_t> filed_date(int64_t ms, const std::string& tz,
                                             const std::string& session);
    // A week or month opens with its first trading day: at `open`, or before
    // it when that day began on a holiday.
    static int64_t early_period_open(int64_t ms, int64_t first_date, int64_t open,
                                     const std::string& tz, const std::string& session);
    // The opening of the first day that trades in a period of days, weeks or
    // months. By the usual hours that is `open`, and the next period begins at
    // `until`. A date with hours of its own opens with them. A day off gives way
    // to the next date that trades, unless the bars show trading on it.
    static int64_t first_traded_open(int64_t open, int64_t until, const std::string& tz,
                                     const std::string& session);
    // Hours that open on both evenings beside a weekend answer Friday's as the
    // `open` of a day, a week or a month. Sunday's instead, when the bars show
    // that this one trades and `ms` does not lie before it.
    static int64_t evening_open(int64_t ms, int64_t open, const std::string& tz,
                                const std::string& session);
    // Whether `ms` lies in the one of those evenings that does not trade.
    static bool evening_shut(int64_t ms, const std::string& tz, const std::string& session);
    // Read the openings from the bars, one search for each holiday and for each
    // evening beside a weekend, and from a bar that has just come.
    static void find_early_openings(const SymInfo& symbol, const Bar* bars, std::size_t n,
                                    EarlyOpenings& openings);
    static void note_early_opening(int64_t ms, const SymInfo& symbol, EarlyOpenings& openings);
    // Whether a bar that opens at `ms` counts for a day: always under the word
    // "extended" and after count_every_bar, else when the hours hold it.
    static bool holds_chart_open(int64_t ms, const std::string& tz, const std::string& session);
    // Until when, from `ms` on, holds_chart_open says yes as it has just done
    // for `ms`. `ms` itself where that is not known.
    static int64_t chart_open_until(int64_t ms, const std::string& tz, const std::string& session);
    void count_every_bar() { every_bar_ = true; }
    // Whether the scope in force on the calling thread was told to, or none is in force.
    static bool every_bar_counts();
    // Whether both bars belong to one session day of the usual hours, with no
    // day on file and nothing listed. False also where nothing is kept.
    bool within_one_day(int64_t a, int64_t b) const;
    // The symbol of the scope in force on the calling thread, when that scope
    // keys this clock (the same zone and session); null otherwise.
    static const SymInfo* symbol_in_force(const std::string& tz, const std::string& session);
    // The list of all trading days in that scope, null without one.
    static const TradingSessions* days_in_force();
    // The hours that the run gives a trading date: its own, else those of the
    // list of all trading days. `usual_close` is when the usual hours end that
    // date, the close itself where they have no session. Empty where neither
    // names the date.
    struct ListedDay {
        SessionPeriod bounds;
        int64_t usual_close;
    };
    static std::optional<ListedDay> listed_day(int64_t date, const std::string& tz,
                                               const std::string& session);
    // Borrow the symbol's own lists, without a daily feed or its openings.
    static TradingCalendarScope scheduled(const std::string& tz, const std::string& session);
private:
    friend struct TradingPeriod;
    bool matches(const std::string& tz, const std::string& session) const;
    // What the owner of the openings keeps for this symbol, empty after a change
    // of anything it depends on. Null outside a run and without such an owner.
    KeptAnswers* kept_answers() const;
    const TradingCalendarScope* previous_;
    const NativeDayPartition* daily_;
    const TradingSessions* days_;
    const SymInfo* symbol_;
    const EarlyOpenings* openings_;
    const EarlyOpenings* keeper_;
    std::optional<SessionPeriod> input_day_;
    bool every_bar_ = false;
};

struct TradingPeriod {
    int64_t first_date;  // First trading-date month or week boundary, in epoch days.
    int64_t open;
    std::optional<int64_t> last_close, next_open;
    // A supplied roster can override a nominal week or month at any input.
    static bool has_dates(const std::string& tz, const std::string& session);
    // The rows in force where no dates are supplied and the chart's own bars date its days.
    // Their last stamp only ends the last day that those bars show.
    static const NativeDayPartition* charted_days(const std::string& tz, const std::string& session);
    // Whether the date that the usual hours open at `open` is on file. A day of
    // the feed that joins several dates counts for each of them.
    static bool on_file(int64_t open, const std::string& tz, const std::string& session);
    static std::optional<TradingPeriod> at(int64_t ms, const std::string& tz,
                                           const std::string& session,
                                           CalendarPeriod unit, int count = 1);
    static std::optional<TradingPeriod> at(int64_t ms, const std::string& tz,
                                           const std::string& session, CalendarPeriod unit,
                                           int count, const TradingSessions* dates,
                                           WeekCount weeks = WeekCount::each_year);
    // The same for a bar between the days on the list of all trading days, as an
    // early or a late one: its week or month opens with the first day listed there.
    static std::optional<TradingPeriod> around(int64_t ms, const std::string& tz,
                                               const std::string& session,
                                               CalendarPeriod unit, int count);
    // For a symbol that lists days: only when a list of days changes the last
    // traded endpoint, or the chart's own bars date the days (charted_days).
    static std::optional<int64_t> dated_close(int64_t ms, const std::string& tz,
                                               const std::string& session, CalendarPeriod unit,
                                               int count = 1, WeekCount weeks = WeekCount::each_year);
    // The same for any bar of days, weeks or months. The bar after it opens at `next_open`.
    static std::optional<int64_t> dated_close(int64_t ms, int64_t next_open, const std::string& tz,
                                               const std::string& session);
};
} // namespace internal

} // namespace pineforge
