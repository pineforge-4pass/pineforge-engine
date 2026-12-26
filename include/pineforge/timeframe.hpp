#pragma once
#include <algorithm>
#include <string>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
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
    bool counted = false;  // the bucket only counts these bars: it takes no price and no volume of them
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
// Where a file stamps its days, weeks or months (row_stamps): at the close of each one itself, as a share's days
// at 16:00, at the close of the day in front of it, as Monday's on the Sunday, at the last close in front of it, as
// Monday's on the Friday, or at another time. Days that lie on the date in front of their own count as stamped at the
// close of that one, for the next day that trades: a last close, too (stamped_a_day_ahead). Days that lie behind the
// close of their own date count as stamped at that close (stamped_behind_their_closes).
enum class RowStamps : unsigned char { plain, own_close, close_before, last_close };
// Finer bars of the same symbol, in their order, each `ms` long. Bars of a day have no such length: they are zero long
// here, and `stamps` says where each of them is stamped.
struct FinerBars {
    const Bar* bars = nullptr;
    std::size_t count = 0;
    int64_t ms = 0;
    RowStamps stamps = RowStamps::plain;
};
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
/// Ordinal of the session day that opened last at `ms`: the local date it opens on, in days since the
/// epoch, also beside a clock change and at +12:00 and east. UTC + no session: ms / kMsPerDay.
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
    int64_t last_bound = 0;            // close of the last stamp's day, or that stamp
    internal::PeriodStamps late_opens; // the stamps that open their session-day late
    bool empty() const { return stamps.empty(); }
};

/// The native daily stamps that open their session-day LATE: a stamp after
/// the day stamp of the (nominal) session-day holding it and before that
/// day's scheduled close, with no input bar between the day stamp and the
/// stamp -- the day's first trade is the stamp itself, hours after the
/// session template's open (NSE's Muhurat session of 2025-10-21, 13:45 IST).
/// Every other stamp is left out: one at its day stamp (every regular day) or
/// at the regular opening of a symbol in force that trades early and late, too,
/// one on an earlier session-day (a holiday-merged bar), one at or after its
/// session-day's scheduled close (a venue dating its daily bars at midnight or
/// at the close; an evening session the template does not hold, 18:00 IST on
/// 2024-11-01, whose end it cannot know either), one the input shows the
/// day already trading before, and one at a time of day at which most of these
/// days trade before their stamp, as in a file cut at 18:00 beside 1700-1700.
/// Strictly increasing, as the stamps; empty for
/// non-increasing stamps. Without `input_bars` nothing contradicts a late stamp.
std::vector<int64_t> native_late_day_opens(const std::string& tz,
                                           const std::string& session,
                                           const std::vector<int64_t>& stamps,
                                           const Bar* input_bars, int n_input);

/// Build the partition for the symbol clock (tz, session) from the native
/// daily stamps and the chart's input bars (the trade instants: the last
/// input bar before the next stamp, bounded by the close of the last stamp's
/// day; the stamp itself when no input bar lies in the period). That day is
/// the session-day of the stamp, or for a night the one of the day part that
/// the input shows behind it. Returns false -- and leaves `out` empty -- for
/// no stamps or non-increasing stamps.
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
    // Whether the run has rows from ahead of the first of these days. The hours date those, and the week, the month or
    // the longer bar in which the list begins opens with them (TradingPeriod::at).
    bool rows_ahead() const noexcept { return rows_ahead_; }
    void set_rows_ahead(bool ahead) noexcept { rows_ahead_ = ahead; }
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
    bool rows_ahead_ = false;
};

/// As above, with an inclusive optional cache budget for EACH of the three
/// projection columns. Zero/sub-page budgets read directly from backing.
/// A capped builder shares its immutable stamps with the partition.
/// With the trading days `days` of an exchange calendar ({open, close} real
/// ms, sorted and disjoint), the last stamp, which has no next stamp, takes
/// calendar_trade_instant() as its trade instant, and so does the one on whose
/// listed day the input ends, and those behind it; empty `days`: no dating.
/// `file` has the exchange's bars as they stand in it, those of the first
/// stamps. One of them can have been laid on another opening
/// (internal::opened_rows): its stamp there says the bar's date, if it lies at
/// midnight. A file that has all of its bars at these stamps says it with the
/// next one. That dates the last bar, and a bar in or before which the input
/// ends. With `whole_days` the chart's bars are days or longer. Such a bar
/// holds a date that the hours leave out together with the next one that they
/// name, and so does the last bar on file, if its stamp says nothing else.
/// So does a day behind the end of the file, on any chart. The last bar can
/// open with the session of a holiday, ahead of its own date, on which the
/// hours open at `last_date` then.
bool build_native_day_partition(NativeDayPartition& out,
                                const std::string& tz,
                                const std::string& session,
                                const internal::PeriodStamps& stamps,
                                const Bar* input_bars, int n_input,
                                std::size_t projection_cache_bytes,
                                const std::string& scratch_directory = {},
                                const SessionDates& days = {},
                                const std::vector<Bar>* file = nullptr,
                                bool whole_days = false,
                                std::optional<int64_t> last_date = std::nullopt);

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
// another question; it stays empty where they are not. Within the day a longer day has
// the hours of each of its dates, and no bar in between.
std::optional<SessionPeriod> dated_period(const SessionDates& dates, const SessionDates::value_type& day,
    int64_t ms, const native_calendar::Timeframe& tf, const std::string& tz, const std::string& session,
    internal::BarGrid* grid = nullptr);
// The end of the bar that holds `ms`, as above, with such a `grid`.
int64_t session_intraday_bucket_end_ms(int64_t ms, int64_t bucket_sec, const std::string& tz,
                                       const std::string& session, internal::BarGrid& grid);

namespace internal {
// Where a row that a run is given ends. `slot` is the cell on the grid of the hours that holds its
// stamp, from its opening to the end of its trading. A row that opens with the slot ends with it,
// also before a break or an early close. Any other row within a day has a grid of its own, like one
// of an hour from the full hour on beside hours from 09:30: it ends its length behind its stamp, and
// no list and no hours cut it. One of a day or longer can be stamped before the session that it
// stands for, as at midnight, and it ends with that session.
int64_t row_end(int64_t stamp, const SessionPeriod& slot, const native_calendar::Timeframe& tf,
                const std::string& tz, const std::string& session);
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
    // Inputs left out: their period opened before the data, or none is in progress and they lie
    // beside the regular hours.
    BarGrid excluded;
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
/// Up to when the instants from `ms` on have that index, `ms` itself without one.
int64_t native_day_partition_until(const NativeDayPartition& p, int64_t ms);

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

    /// Calendar-based: aggregate until a day, or one or several weeks or months end.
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
    // Whether an input of the timeframe `input` lasts from `ms` until `next_ms`. No as well where `input` isn't the
    // text that was read last.
    bool reaches(int64_t ms, int64_t next_ms, const std::string& input) const;
    // The widths this aggregator was made with, in seconds.
    int64_t target_seconds() const { return target_seconds_; }
    int64_t input_seconds() const { return input_seconds_; }
    // Whether each input lasts a day or longer. That of a month has no width in seconds.
    bool takes_whole_days() const {
        return input_seconds_ >= kSecPerDay || (periods_ && periods_->input && periods_->input->is_calendar());
    }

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
    // Counts bars of which the bucket takes no price and no volume.
    const Bar& count_bars(std::size_t count) {
        sub_bar_count_ += static_cast<int>(count);
        return current_bar_;
    }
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
    /// The stamp of the first input of the current bar, which can open later than the bar's label says.
    int64_t first_input_ms() const { return observed_first_ms_; }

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
    /// period groups the native days by the weeks or months of their
    /// trade date, one or as many as its timeframe counts (the holiday
    /// session belongs to the next trade date, so to its week).
    /// bar_label_ms and bucket_open_ms are the stamp of the bar's native
    /// period, for a W / M period the first one of its group, also where no
    /// input bar lies in that day. period_changes compares
    /// those, and feed(bar, next_input_ms) completes the running bucket on
    /// the last input bar before the next native stamp. The partition covers
    /// the feed: an input bar before the first stamp keeps the nominal key,
    /// and so does one behind the LAST trade instant, at or after the close of
    /// its nominal period (its day, its week or month, or all of them that the
    /// timeframe counts), since without a next stamp
    /// nothing proves the last native bar reaches further; a chart day the feed does not hold
    /// stays a nominal session-day bucket with no native bar to substitute.
    /// Empty vectors (the default) leave every nominal rule bit-identical;
    /// RATIO / PASSTHROUGH ignore the call. Mismatched sizes or
    /// non-increasing stamps install nothing.
    /// `evenings` are those of the stamps that aren't on file. One is the first input of a date that trades behind its
    /// hours alone, which tell its week and its month. One with an instant of its own opens a chart bar inside a day.
    void set_native_periods(const internal::PeriodStamps& stamps,
                            const internal::TradeInstants& trade_instants,
                            CalendarPeriod feed_period,
                            const std::string& directory = {},
                            const std::vector<int64_t>& evenings = {});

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
        // The opening of the first date that trades behind the day which ends at this stamp. A day's row that
        // is stamped at the end of its day counts for that date. Empty for the rows of any other file, and
        // where the rows alone tell the dates: each row has one of its own then.
        virtual std::optional<int64_t> traded_behind(int64_t) const { return std::nullopt; }
        // A live row comes at this time. Told before anybody asks where it belongs.
        // True if its date moves an opening that the source has told.
        virtual bool note_live(int64_t) { return false; }
        // The last trading date that counts in the period at this time, in days since 1970-01-01, where the bars tell
        // the dates. The hours know a weekday off behind it as well. Empty where the hours tell them.
        virtual std::optional<int64_t> last_date(int64_t) { return std::nullopt; }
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

    /// How many days, weeks or months one of its periods takes.
    int period_count() const { return periods_ && periods_->target ? periods_->target->count() : 1; }

    /// Up to when the instants from `ms` on lie in the same period of the installed
    /// partition. `ms` itself where it holds none for it.
    int64_t native_index_until(int64_t ms) const;

    /// Whether the installed partition counts several trading days to a period.
    bool counts_days() const { return has_native_periods() && several_days(); }

    /// Whether its weeks or months follow the exchange's own bars (set_native_periods).
    /// Such a bar holds what the exchange traded. So chart bars at the hours' times
    /// of day belong to it on every date, also on a Saturday that the hours leave
    /// out, and it isn't over before the last one of them.
    bool holds_every_date() const {
        return cal_period_ >= CalendarPeriod::WEEK && has_native_periods();
    }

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

    /// Where the run's bars of a day or longer are stamped, as at their own close, a share's at 16:00
    /// (internal::row_stamps). Set it before the first input.
    void set_row_stamps(internal::RowStamps stamps) { row_stamps_ = stamps; }
    internal::RowStamps row_stamps() const { return row_stamps_; }

    /// Whether several days count an input that is stamped at its day's close for that day, as a chart
    /// bar of several days does, and not for the next one that trades. Set it before the first input.
    void set_days_by_own_date(bool on) { days_by_own_date_ = on; }
    bool days_by_own_date() const { return days_by_own_date_; }

    /// Whether the run has laid its days on the openings of the dates that their stamps name, to join its chart from
    /// them. A short one, such as a Sunday's evening, lies a whole day ahead of the session with which it counts then.
    /// Set it before set_native_periods and the first input.
    void set_days_laid(bool on) { days_laid_ = on; }
    /// From when on a day with this stamp counts for a week or a month (internal::TradingPeriod::with_next_session).
    int64_t with_next_session(int64_t stamp, int64_t instant) const;

    /// The days, weeks or months themselves where the prices show that each of the exchange's bars holds what trades
    /// from its stamp up to the next one (internal::periods_on_file), whatever the hours and the lists count as a day.
    /// An input in one of them belongs to it, and the last such input ends it. Any other input has the period that it
    /// has without them, from the end of the last bar on file at the earliest. Null for none. Set it before the first
    /// input. `all_on_file`: these are all bars of the file, one behind the other. Else single ones (late_ends), and
    /// behind the last of them the file goes on.
    void set_own_periods(std::shared_ptr<const SessionDates> periods, bool all_on_file = true) {
        own_periods_ = std::move(periods);
        all_on_file_ = all_on_file;
    }
    bool has_own_periods() const { return own_periods_ != nullptr; }
    /// The file can begin inside the data. By the list of all trading days (`listed`), or else by the hours, its first
    /// day, week or month can open ahead of it then. In the middle of a session the file begins with a part of one, and
    /// so its first bar also has what trades there, from the first row of the run (`from`) on. Ahead of a file that
    /// begins with an opening of the hours this is a period of its own. A row of a day or longer doesn't tell it: its
    /// stamp can lie hours ahead of its trading.
    void open_with_rows_ahead(int64_t from, const SessionDates& listed);
    /// The one of them that holds the instant `ms`, or null.
    const SessionDates::value_type* own_period(int64_t ms) const {
        return own_periods_ ? dated_session(*own_periods_, ms) : nullptr;
    }
    /// Where a period opens whose first input is at `ms`, if the lists or the hours open it at `open`. One of the own
    /// periods can hold that time and end ahead of the input. Then this one opens behind it: where the file ends, or
    /// with the input's day if that is only a single bar of it.
    int64_t opens_behind_own(int64_t open, int64_t ms) const;

    /// The list of all trading days as the exchange's own file cuts them (internal::days_cut_by_file), for a day,
    /// a week or a month with the prices of that file. Null where both agree. Set it before the first input.
    void set_cut_days(std::shared_ptr<const SessionDates> days) { cut_days_ = std::move(days); }
    const SessionDates* cut_days() const { return cut_days_.get(); }
    /// The days that tell in which one an input lies: those, or `listed`, the list itself. An input of a day or
    /// longer has the time of a day on that list.
    const SessionDates& days_on(const SessionDates& listed) const {
        return cut_days_ && !listed.empty() && input_seconds_ < kSecPerDay ? *cut_days_ : listed;
    }

    /// When the input behind a day stamped so is due: at the close of the next day that
    /// trades. The day ends at its stamp, so where no later input is known this one tells
    /// whether a week or a month goes on, as it will once it has come. Nothing for every
    /// other input and for a period of days.
    std::optional<int64_t> next_due(int64_t stamp, const std::string& input_tf) const;

    /// Whether the bar that holds the input at `ms` still ends after `end_ms`,
    /// the end of the chart bar that holds the input. A bar within a day ends
    /// by its width or where the hours of the day cut it, days, weeks and
    /// months with the last day that trades. The symbol's lists give the close
    /// of the days they name, the usual hours that of the others. On hours
    /// that begin at night the last whole slot reaches the close of its day.
    bool close_ahead(int64_t ms, int64_t end_ms) const;

    /// Whether a chart bar that opens at `chart_open_ms` still counts for the
    /// bar that holds its input at `ms`. A bar takes whole chart bars, up to the
    /// one that reaches its end. On a date that the run ends at another time than
    /// the usual hours a chart bar can open behind that end, and then it comes too
    /// late (internal::TradingCalendarScope::passed_close). All others count.
    bool takes(int64_t ms, int64_t chart_open_ms) const;

    /// Whether the input at `ms` lies on a date that the exchange's daily bars
    /// leave out, so that none of these days, weeks or months holds it
    /// (internal::TradingPeriod::left_out).
    bool leaves_out(int64_t ms) const;

    /// Whether the exchange's own days, by which this aggregator of days goes, have no bar of the
    /// date of the input at `ms`. If that date trades in the evening alone, no requested day holds it
    /// (internal::TradingCalendarScope::evening_until).
    bool lacks_date(int64_t ms) const;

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
    /// native periods are installed, different groups of several weeks or
    /// months, crosses_boundary on the nominal session calendar otherwise.
    /// RATIO with late day opens installed: whether they have different
    /// (session-day, bucket-ordinal) keys. Any other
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
    /// CALENDAR uses the bucket opening for daily bars, and for every bar
    /// where a feed supplies native stamps. When the run lists days off or
    /// changes to trading hours, a week or month opens on its first trading
    /// day, even if no chart bar starts that day. So do several of them that
    /// each year counts anew (set_week_count).
    /// Without a list the D/W/M bar is dated by its first TRADED session-day:
    /// the first input identifies the day, and its session sets the time.
    /// For example, if the first bar of a week trades on Tuesday, the
    /// week is stamped with the opening of Tuesday's session.
    /// An input longer than a day can open behind that day, as a month can
    /// begin inside a week. There the hours name the first trading day. Only
    /// a week that begins the period itself names it by its own opening.
    int64_t bar_label_ms(int64_t ms) const;
    /// Whether inputs at these two instants join one bar. Their labels can differ all the same, where one of them
    /// trades ahead of the opening that the hours give this bar.
    bool holds_both(int64_t one, int64_t other) const;

    /// Whether each input of a day or longer counts by its date: in weeks, in months
    /// and in several trading days that an installed partition counts.
    bool dates_inputs() const {
        return mode_ == Mode::CALENDAR && (cal_period_ >= CalendarPeriod::WEEK || counts_days());
    }

    /// The instant at which such a period reads an input stamped `ms`. An input
    /// of a day or longer is read in the session that its stamp stands for
    /// (internal::TradingPeriod::labelled): a stamp at midnight carries only a date,
    /// and that date's session can open later. feed(), the questions about a bucket
    /// above and close_ahead() read each stamp so. A stamp at the close of its
    /// session, every other input, and one for a bar of a day or less, is read as it
    /// is, and so is for several days a stamp at which the hours still trade, unless
    /// the list of all trading days holds its date. `input_tf` names the timeframe of
    /// an input that this aggregator was not made for.
    /// Where the days meet, a closing print shorter than a day is read at the last
    /// instant of the day that it ends (internal::TradingCalendarScope::instant_in_day).
    int64_t input_instant_ms(int64_t ms) const;
    int64_t input_instant_ms(int64_t ms, const std::string& input_tf) const;

    /// Whether the bars are days, weeks or months on hours where a day opens at the close
    /// of the one before, as in 1700-1700.
    bool days_meet() const {
        return mode_ == Mode::CALENDAR && !prints_apart_ && (days_meet_ ? *days_meet_ : hours_meet());
    }
    /// There a chart of single days gives such a print a bar of its own. A request for those
    /// days has the chart's bars. Set it before the first input.
    void leave_prints_apart() { prints_apart_ = true; }
    bool prints_apart() const { return prints_apart_; }

    /// The instant of the input behind the one that is stamped `ms`: `next`, or null where none is known. A Sunday's
    /// short day in a file that cuts its days at a midnight and the Monday behind it count from one opening
    /// (internal::TradingPeriod::with_next_session). Behind the first of the two that session goes on, so a month whose
    /// last day is the Monday isn't over with the Sunday.
    std::optional<int64_t> behind_short_day(int64_t ms, std::optional<int64_t> next,
                                            const std::string& input_tf) const;

    /// Bounds when an installed late open shifts the intraday grid, otherwise
    /// no override. Use the bucket's first contributor even if aggregation has
    /// already advanced: a prefix can move its label without moving its end.
    std::optional<SessionPeriod> late_open_period(int64_t first_ms, const SessionDates& dates) const;

private:
    enum class Mode { PASSTHROUGH, RATIO, CALENDAR };

    Mode mode_ = Mode::PASSTHROUGH;
    int ratio_ = 1;                    // input-bar ratio, or weeks or months per calendar bucket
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
    // Those of the stamps that aren't on file (the evenings of set_native_periods). Mostly empty.
    std::vector<int64_t> native_evenings_;
    // RATIO: the late day opens the grid starts from (set_native_day_opens).
    internal::PeriodStamps native_late_opens_;
    // set_early_close_completes: the next-input-bar completion applies.
    bool early_close_completes_ = true;
    bool hours_end_bars_ = false;  // set_hours_end_bars
    internal::RowStamps row_stamps_ = internal::RowStamps::plain;  // set_row_stamps
    bool days_by_own_date_ = false;  // set_days_by_own_date
    bool days_laid_ = false;         // set_days_laid
    bool prints_apart_ = false;      // leave_prints_apart
    mutable std::optional<bool> days_meet_;  // what the hours say, once days_meet has asked them
    bool hours_meet() const;
    std::shared_ptr<const SessionDates> own_periods_;  // set_own_periods
    bool all_on_file_ = true;                          // whether these are all bars of the file
    std::shared_ptr<const SessionDates> cut_days_;  // set_cut_days
    internal::WeekCount week_count_ = internal::WeekCount::from_1969;

    Bar current_bar_{};
    // RAW first input stamp, captured before current_bar_ is grid-labeled.
    // Fixed size; merges/completion preserve it, new buckets replace it,
    // and ordinary value copies of the aggregator carry it with the bar.
    int64_t observed_first_ms_ = 0;
    Bar last_completed_bar_{};
    int sub_bar_count_ = 0;
    bool current_emitted_complete_ = false;

    // A time given as a plain number.
    static std::optional<int64_t> known(int64_t ms) {
        return ms ? std::optional<int64_t>(ms) : std::nullopt;
    }
    void reset_current(const Bar& bar, int64_t label);
    void merge_into_current(const Bar& bar);
    // Index of the native period holding `ms` (-1 before the first stamp).
    int native_index(int64_t ms) const;
    // bucket_open_ms and bar_label_ms for a time in none of the exchange's own periods (own_period), by the native
    // stamps or the calendar. These can open a period inside the last bar on file. It begins where that one ends then.
    // Where the own periods are only single bars of the file, the last of them isn't its end (opens_behind_own).
    int64_t counted_open_ms(int64_t ms) const;
    int64_t counted_label_ms(int64_t ms) const;
    int64_t behind_own_periods(int64_t open) const {
        const auto* const own = all_on_file_ ? own_period(open) : nullptr;
        return own && own == &own_periods_->back() ? own->second : open;
    }
    // Whether an evening that the feed lacks opens the period of the input at `ms`, or the next one.
    bool evening_begins_period(int64_t ms) const;
    // The same for a night on file that the hours count for the period before. By the hours and the lists the period
    // of that input opens at `opens`, and the next one at `next`.
    bool night_begins_period(int64_t ms, int64_t opens, std::optional<int64_t> next) const;
    std::optional<int64_t> counted_day_close(int64_t ms, std::optional<int64_t> next_input_ms) const;
    // close_ahead for any instant, also one that is not the end of an input.
    bool closes_after(int64_t ms, int64_t end_ms) const;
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
/// day where the hours open it, a Monday's before the weekend. The list of the scope in force
/// comes first: a night for which it names an earlier date than that of the day part is a day of
/// its own, and a date with hours of its own opens with them. A date that goes on into the next one
/// (TradingPeriod::goes_into) opens the trading day of that one. Beside a file (`by_file`) it keeps a
/// stamp of its own, since the bars there say which of them holds it. Hours of several entries take
/// their days from the list of trading days that has seen these bars. The last stamp only ends the
/// last day: a night with no day part yet, or the next session-day. Empty on others.
PeriodStamps two_leg_trading_day_stamps(const std::string& tz, const std::string& session, const Bar* bars,
                                       int n, const std::string& directory = {}, bool by_file = false);

// Where the run's rows go on behind the last bar of an official file, which opens at `last`: the
// openings of the later days, weeks or months (`unit`, as the file's bars), as these rows show them.
// All that they show if no bar lies before them.
// A date opens one if a row of it lies in the hours, or if it trades behind them alone (late_alone_until).
// Beside early and late trading a row has to lie in the regular ones, as the exchange's own bars have it.
// Rows of a day are the days themselves (`row_unit`).
// `listed` is the list of all trading days, and `file_stamp` as for build_native_day_partition. A date
// that goes on into the next one (TradingPeriod::ExtraDay) opens that one's bar, but no week or month if
// the exchange's daily bars, `daily`, have one of its own for it (opens_between).
std::vector<int64_t> openings_behind(std::optional<int64_t> last, CalendarPeriod unit, const std::string& tz,
                                     const std::string& session, const SessionDates& listed,
                                     const Bar* rows, int n, CalendarPeriod row_unit,
                                     const std::string& scratch_directory,
                                     std::optional<int64_t> file_stamp = std::nullopt,
                                     const std::vector<Bar>* daily = nullptr);

// Beside rows of weeks or months, in hours with a night apart from the day. Such a night counts for the next date that
// trades, also behind a day off with which a week or a month ends. Where nobody has told the run of that day off, the
// hours count the night for it, and so the exchange's bar that opens there for the row before its own. The files tell
// it: a daily bar is of the date in whose evening the next one opens, unless the row before closes with it, and no week
// or month has two bars. It is the same on any hours in a file that stamps each bar at the last close in front of it:
// there a bar ends where the next one is stamped, and the row that it opens tells it from one that ends at its stamp.
// `bars` are those of the file, each of a `unit` or of `several` of them and stamped where it opens. If one is of the
// week or the month of the next row, `opened` gets all of them, and that one with the opening of the row. In a file of
// last closes with bars as long as the rows it is the same for each of them. Else it stays empty, and so it does for
// bars of several days. The rows, each of `row_unit`, stand at their openings. Gives these openings, each with the
// stamp that the bar had.
std::vector<std::pair<int64_t, int64_t>> open_with_next_row(
    const std::vector<Bar>& bars, std::vector<Bar>& opened, CalendarPeriod unit, int several, const Bar* rows,
    std::size_t count, CalendarPeriod row_unit, const std::string& tz, const std::string& session);

// Whether a file of weeks or months stamps each bar where it ends, beside rows of the same length that stand at their
// openings. Then a bar closes with the row whose end its stamp is, and more than half of those that lie between two
// rows show it. In any other file it opens with the next row. `opened` gets all of them then, each that has a row with
// the opening of this row. Else it keeps what it has.
bool open_with_own_rows(const std::vector<Bar>& bars, std::vector<Bar>& opened, CalendarPeriod unit, const Bar* rows,
                        std::size_t count, const std::string& tz, const std::string& session);

// Whether one of the exchange's daily bars, `daily` where they open, opens behind `from` and up to `until`. Then
// the date that opens at `from`, such as a Saturday, has a bar of its own there, and the next one doesn't hold it.
bool opens_between(const std::vector<Bar>* daily, int64_t from, int64_t until);

// Whether the week or the month that the hours open at `usual` is the one whose first day on file opens
// at `filed`. That day can open later on its date, as with its first trade. No row lies in between then.
bool opens_late(int64_t usual, int64_t filed, const Bar* rows, int n, const std::string& tz,
                const std::string& session);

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
    // A window on a date that the exchange's daily bars don't leave out (TradingPeriod::left_out).
    Stretch filed;
    // The time behind the hours of a date in which its bars count, and one in which they don't
    // (TradingCalendarScope::holds_evening).
    Stretch evening, late;
    // The session days of the last instants.
    FeedCalendar clock;
    // What TradingCalendarScope::first_outside has found in the rows of the run, and in those of
    // the feeds beside them.
    struct Outside {
        const Bar* rows = nullptr;
        int64_t first = std::numeric_limits<int64_t>::max();
    };
    Outside outside[3];
};
// The session day of the bars at hand. In `time` every instant has the same
// openings and closes of its day, its week and its month: who finds one of them
// out leaves it here for the bars to come.
struct KeptDay {
    KeptAnswers::Stretch time;
    bool longer = false;               // its week and its month are known to stay, too
    std::optional<int64_t> opens[3];   // of the day, the week and the month
    std::optional<int64_t> closes[3];  // the same, as a chart of shorter bars reads them
    // The part of the day that trades in `parted`: where it opens, if another part lies before
    // it, and where it closes, if one lies behind it.
    KeptAnswers::Stretch parted;
    std::optional<int64_t> part[2];
    // The trading date has a time of its own: an average asks for nothing else.
    KeptAnswers::Stretch dated;
    int64_t date = 0;                 // in days since the epoch
    int64_t asked = 0;                // the instant whose date was asked for last
};
// What a run has found out about its hours once, for a question that nearly every bar asks: whether it is the
// print at the close of the day before it (TradingCalendarScope::instant_in_day).
struct DaysMeet {
    // Each day opens at the close of the one before, as in 1700-1700. On all other hours no bar is that print.
    bool meet = false;
    // The trading days that were asked for last: a request for several days or a week asks for the opening of its bar
    // and for the row at hand in turn. None of their bars is that print. Where the run lists dates such a day begins
    // with the bar that asked and ends where one of them can change the answer.
    static constexpr unsigned most = 8;
    KeptAnswers::Stretch days[most]{};
    unsigned next = 0;
    bool hold(int64_t ms) const {
        for (const auto& day : days)
            if (day.holds(ms)) return true;
        return false;
    }
    void keep(int64_t from, int64_t until) {
        if (from < until) days[next++ % most] = {from, until};
    }
};
struct DaysOnFile;  // src/bar_of_date.hpp
// What the bars tell about openings that the hours leave open. Each row is a
// trading date and the start of its first window with bars, in order of dates.
struct EarlyOpenings {
    // The trading days that began with trading on a listed holiday. Bars whose stamps carry only
    // a date can't show it, nor can a week or a month for a day inside it: there the usual hours
    // open the day.
    SessionDates holidays;
    // The unit of these bars, where they are a day or longer (trades_from).
    CalendarPeriod unit = CalendarPeriod::NONE;
    // How long each of them is, where that is shorter than a day. One that opens in a break of the hours and
    // reaches the window behind it trades there (holds_bar). Without it such a bar shows nothing.
    int64_t width_ms = 0;
    // Set for hours that open on both evenings beside a weekend, when the bars
    // are intraday: only those show which evening trades.
    bool evenings = false;
    // Which of the two evenings trades: a row for the first Monday they show and
    // one for each Monday after which it is the other evening. The last row up to
    // a date answers for it, so a market that keeps to one evening has one row.
    SessionDates weekends;
    // The last Monday whose evening the bars have shown.
    int64_t last_weekend = std::numeric_limits<int64_t>::min();
    // The dates that the hours leave out and that have a bar of their own on a chart of the
    // exchange's own days, such as a Saturday that trades in front of a Monday off: as yyyymmdd, with the
    // usual hours. Any other bars show one only where trading on a day off counts for it, where it goes ahead of a
    // listed day off with a night in front of its own day (name_shown_dates), or where a bar of days stands at the
    // close of a day off (name_dates_behind_days_off). Without hours it is one more day off (name_shown_date).
    std::vector<std::pair<std::int32_t, std::string>> bars_of;
    // The rows of a file of weeks or months that open another one than the hours say. Such a file has one row for
    // each of them. With a night in front of the day, the evening before a day off opens the day behind it, and so
    // the evening before a Friday off opens the next week. Where nobody told the run of that day off, the hours
    // give this row the week that the row in front of it has already. Each row with the opening by the hours of
    // the week or month that it counts for (note_own_period).
    std::vector<std::pair<int64_t, int64_t>> own_periods;
    int count = 1;  // of weeks or months in a row
    // The last row that was looked at, and the first date of what it counts for.
    std::optional<int64_t> last_row;
    int64_t last_period = 0;
    std::optional<int64_t> own_period(int64_t stamp) const {
        for (const auto& [row, opens] : own_periods)
            if (row == stamp) return opens;
        return std::nullopt;
    }
    // The symbol with these dates among its hours of single dates. A scope lends it in place of
    // the symbol: then each of them counts as if the run had listed it. Null without any.
    std::shared_ptr<const SymInfo> dated;
    // The symbol's hours. An owner that sets them keeps the answers for this
    // symbol from one bar to the next.
    const native_calendar::SessionCalendar* hours = nullptr;
    // The list of all trading days, where the run has one. It names the date for which
    // trading on a day off counts (corrected_day).
    const TradingSessions* days = nullptr;
    // The files with a bar for each day: the exchange's own beside these bars, and these themselves if each of them is
    // a day. In them a date finds its bar (bar_of_date), and the first one that knows it answers.
    std::vector<std::shared_ptr<const DaysOnFile>> days_on_file;
    mutable KeptAnswers answers;
};
// The rows of a run, for whoever asks what they show of its trading days (shown_by_rows).
struct RowsOfRun {
    const Bar* history = nullptr;  // in order of time. Whoever hands them in keeps them
    std::size_t count = 0;
    int64_t width_ms = 0;  // of each of them. 0 for those of a day or longer, which show nothing here
    bool prints = false;   // whether the run was told that a print comes at each last close (closing_prints)
    // The rows that came later. A live run doesn't keep them, so the first two and the last one stand for all of them
    // between two moments at which the hours open or close, or a midnight. The newest stretch ends at `until`.
    struct Stretch {
        int64_t first = 0, second = 0, last = 0;  // the same one again where there are fewer
    };
    std::vector<Stretch> live;
    int64_t until = 0;
    bool alone = false;  // whether it lies behind hours of its date in which nobody has traded
    // Another number as soon as a row has come that can change an answer. No two runs have the same one.
    std::uint64_t mark = 0;
    // For each date whose night can lie on two evenings, whether the history has it on the later one. Once asked.
    mutable std::optional<std::vector<std::pair<int64_t, bool>>> nights;
    // What the dates have beside their hours (shown_beside_hours): of each one together with all before it, so that
    // whoever asks for an earlier date has the answer.
    struct BesideHours {
        struct UpTo {
            int64_t date = 0;
            int64_t show = 0;    // so many of them have early or late trading
            int64_t pauses = 0;  // and so many a pause behind the close,
            int64_t alone = 0;   // where so many have a row by itself at the close
            // How far behind the close the last row opens: at most, on two of them, and on most of them, so many times.
            int64_t most = 0, twice = 0, often = 0, often_times = 0;
        };
        std::vector<UpTo> dates;
        std::size_t over = 0;                                // so many of them have a row of the history behind them
        std::map<int64_t, int64_t> times;                    // and that distance on how many of all
        int64_t from = std::numeric_limits<int64_t>::min();  // the rows from here on are of later dates
    };
    mutable BesideHours beside;
    mutable std::size_t looked_at = 0;  // the place in the history that somebody has asked for last

    void take_history(const Bar* rows, std::size_t n, int64_t width);
    // A row that came later, by its opening and for a symbol with these hours. The same one can come again.
    void note(int64_t ms, const std::string& tz, const std::string& session);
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
// When the night opened that holds `ms`, in hours with a night in front of the day part. These hours alone tell it,
// without the lists, and they do so on any date: named days put the night of a Monday on Friday's evening, and a
// market can trade it on Sunday's. None for a time in the day part or outside the hours.
std::optional<int64_t> night_opening(int64_t ms, const std::string& tz, const std::string& session);
class TradingCalendarScope {
public:
    // Asks `run` whether its bar that holds `ms` is the print at the close `close` of a day
    // (closing_print). A live run by trades asks with the time of a trade, not the bar's opening.
    using AskPrint = bool (*)(const void* run, int64_t close, int64_t ms);
    // Asks `run` for the instant that its bar stamped `ms` stands for (date_in_force). The stamp of
    // a bar of days can lie ahead of its session, as at midnight, in the day before.
    using AskInstant = int64_t (*)(const void* run, int64_t ms);
    // Asks `run` for a bar before `ms`: the last one, or in a live run another one of the same day. The least
    // number where there is none.
    using AskRow = int64_t (*)(const void* run, int64_t ms);
    // The answers are kept with the openings. A scope that must not read those
    // names them as `keeper` instead. Without `print_at` no bar is a print at the close, without
    // `stands_for` each one stands for its stamp, and without `row_before` none counts in the evening
    // alone (holds_evening). `of_days` is a chart whose bars take a day or longer (evening_until).
    // `weeks` are the days by which weeks and months go beside `daily`, if these are others
    // (NativeSecurityFeed::days_of_weeks). `rows` are those of the symbol. `days_meet` is what the run knows of the
    // symbol's hours; without it they are looked up for each question.
    TradingCalendarScope(const NativeDayPartition* daily, const TradingSessions* days,
                         const SymInfo* symbol, const EarlyOpenings* openings = nullptr,
                         const EarlyOpenings* keeper = nullptr, AskPrint print_at = nullptr,
                         const void* run = nullptr, AskInstant stands_for = nullptr,
                         AskRow row_before = nullptr, bool of_days = false,
                         const NativeDayPartition* weeks = nullptr, const RowsOfRun* rows = nullptr,
                         DaysMeet* days_meet = nullptr);
    ~TradingCalendarScope();
    TradingCalendarScope(const TradingCalendarScope&) = delete;
    TradingCalendarScope& operator=(const TradingCalendarScope&) = delete;
    const NativeDayPartition* daily_feed() const { return daily_; }
    // Those by which a request of this unit goes.
    const NativeDayPartition* days_for(CalendarPeriod unit) const {
        return unit < CalendarPeriod::WEEK ? daily_ : weeks_;
    }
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
    // That date, or the one of the session day, for the bar stamped `ms`.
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
    // The same without the dates that only the bars show (EarlyOpenings::bars_of). A list of the run
    // also says of every other day whether it trades. Such a date says nothing of the others.
    static bool run_lists_days(const std::string& tz, const std::string& session);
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
    // The trading date of a day on the list of all trading days, as the usual hours number it.
    static int64_t trading_date_of(const TradingSessions::value_type& listed, const std::string& tz,
                                   const std::string& session);
    // The close of its date for a bar that opens at or behind it, where the run names this close:
    // by hours of the date's own, which lead, or by the list of all trading days, if the usual
    // hours end the date at another time. Empty for every other bar. Hours that are open all day
    // don't tell to which date an evening behind the last listed one belongs, so there the list
    // alone gives no answer.
    static std::optional<int64_t> passed_close(int64_t ms, const std::string& tz,
                                               const std::string& session);
    // A date with hours of its own is a trading date with exactly these hours,
    // also when it is listed as off. Trading on any other date that is off
    // belongs to the next trading date: the next one on the list of all trading
    // days as far as that reaches, else the next one of the usual hours.
    // An instant that the recurring hours file under another date is `carried`
    // to this one, but not on the evening before it that its own hours open earlier.
    // `bounds` are the date's own hours; `hours` are those that hold the instant
    // itself, which keeps its own time.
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
    // A daily bar of the exchange, or else of the chart, can hold a listed day off together with a later date that the
    // hours leave out, such as a Saturday. corrected_day() names no date for this day off then. It trades for the date
    // of that bar, and several days count it with that one.
    static std::optional<CorrectedDay> day_off_by_bar(int64_t ms, const std::string& tz, const std::string& session);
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
    // When a bar within the day closes that came beside the hours of a single date, behind its
    // opening and while the usual hours trade. That opening goes on counting the bars, as it does
    // for the chart, and the usual hours end them. Behind an early close, that of a listed day
    // too, a bar has its whole length: one of an hour from 15:30 on ends at 16:30. Empty for
    // every other instant.
    static std::optional<int64_t> close_beside(int64_t ms, const std::string& timeframe,
                                               const std::string& tz, const std::string& session);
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
    // the date's own lead where they name an earlier opening. `width_ms` is the
    // length of a bar that opens at `ms`, or 0 (EarlyOpenings::width_ms).
    static std::optional<int64_t> early_open(int64_t ms, const std::string& tz,
                                             const std::string& session,
                                             const std::optional<CorrectedDay>& filed,
                                             int64_t width_ms = 0);
    // A day in minutes, "1440", is the part of a trading day that trades at `ms`. A comma in
    // the hours parts a day, and trading on a day off, which counts for a later date, is a part
    // of its own. Recorded on TradingView. `day` is the opening, or the close, of the whole
    // day. It stays the answer for the first part, or the last one, and where nothing trades.
    // Hours that go on for a moment behind the day's close, as in 0845-1345E0845-1346, end the
    // last part with that moment, at 13:46.
    static int64_t part_open(int64_t ms, int64_t day, const std::string& tz, const std::string& session);
    static int64_t part_close(int64_t ms, int64_t day, const std::string& tz, const std::string& session);
    // Whether `ms` lies on a day that the symbol lists as off, and no bar has
    // shown that it trades: then no bar opens there.
    static bool day_off(int64_t ms, const std::string& tz, const std::string& session);
    // The same for a time without bars, as behind the last one, on hours with a night apart from the
    // day. A bar in the night in front of days off shows that this opens the date behind them. It shows
    // nothing about their day parts, and none opens on the evening of the last one then. Where the bars
    // show that Monday's night trades on Sunday, each night lies on the evening before its date.
    static bool rests(int64_t ms, const std::string& tz, const std::string& session);
    // Whether `ms` lies in the night on the evening of a date that trades only by hours of its own, such as
    // a Saturday. The next date that trades opens there, while the usual hours have that night on an evening
    // before the Saturday. In front of a day off a bar has to show that this night trades (rests).
    static bool night_behind_own_date(int64_t ms, const std::string& tz, const std::string& session);
    // From `ms`, where session_trades_at, day_off or rests leave the market closed, in steps of `stride`
    // the next instant at which they can say something else. A window of the hours is open or closed
    // as a whole. Near hours of single dates and a list of all trading days it is the next step.
    static int64_t past_closed(int64_t ms, int64_t stride, const std::string& tz, const std::string& session);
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
    // The usual hours can open a day, a week or a month at `open`, with a night that
    // lies before a date with hours of its own, such as Friday's evening before a
    // Saturday that trades. Behind that date it opens on that date's evening, unless
    // `ms` lies before it. `date` is its first trading date, if it isn't the one that
    // the usual hours give the night.
    static int64_t behind_own_dates(int64_t ms, int64_t open, const std::string& tz,
                                    const std::string& session,
                                    std::optional<int64_t> date = std::nullopt);
    // From when on a date behind `date` trades by hours of its own that open on an earlier day: the first of them.
    // Such a Monday can open on a Wednesday's evening. The Thursday and the Friday in between are off then.
    static std::optional<int64_t> told_ahead(int64_t date, const std::string& tz, const std::string& session);
    // Hours that open on both evenings beside a weekend answer Friday's as the
    // `open` of a day, a week or a month. Sunday's instead, when the bars show
    // that this one trades and `ms` does not lie before it. Else it opens behind
    // a date with hours of its own that lies in between (behind_own_dates). The
    // same goes for a Saturday that nobody told: where the days that the bars or
    // the daily feed have dated end with it, the next date opens on the evening
    // right before that date.
    static int64_t evening_open(int64_t ms, int64_t open, const std::string& tz,
                                const std::string& session);
    // Whether `ms` lies in the one of those evenings that does not trade.
    static bool evening_shut(int64_t ms, const std::string& tz, const std::string& session);
    // Read the openings from the bars, one search for each holiday and for each
    // evening beside a weekend, and from a bar that has just come.
    static void find_early_openings(const SymInfo& symbol, const Bar* bars, std::size_t n,
                                    EarlyOpenings& openings);
    static void note_early_opening(int64_t ms, const SymInfo& symbol, EarlyOpenings& openings);
    // Notes the row of a week or a month at `ms`, the next one of its file, if it opens another one than the
    // hours say (EarlyOpenings::own_periods). The second function finds such a row in the scope in force: the
    // opening by the hours of what it counts for.
    static void note_own_period(int64_t ms, const SymInfo& symbol, EarlyOpenings& openings);
    static std::optional<int64_t> own_period(int64_t stamp, const std::string& tz, const std::string& session);
    // Trading on a day off counts for the next date that trades. That can be one which the hours
    // leave out and no list has, such as a Saturday: a bar in its day part shows it. Puts such dates
    // among the openings' own (EarlyOpenings::bars_of), so that a run goes by them as if it had
    // listed them. With a night in front of the day it does so with one in front of a listed day off. Only the bars
    // of a chart (`of_chart`) go without that name: they find the date in the rows (native_calendar::early_days), and
    // the calendar that cuts them doesn't know it.
    static void name_shown_dates(const SymInfo& symbol, const Bar* bars, std::size_t n,
                                 EarlyOpenings& openings, bool of_chart = false);
    // The same for a bar that has just come. True for the first one of such a date. A live chart of
    // weeks or months has opened its next bar with the day off by then and stays with it: there the
    // date counts `as_day_off` as well.
    static bool name_shown_date(int64_t ms, const SymInfo& symbol, EarlyOpenings& openings,
                                bool as_day_off);
    // For a file of days that stamps each of them where the one before it closes (stamped_at_the_close_before).
    // There a bar at the close of a day off is that of the date behind it, and this can be one which the hours leave
    // out and no list has, such as a Saturday. Puts such dates among the openings' own, too. True if there is one.
    static bool name_dates_behind_days_off(const SymInfo& symbol, const Bar* bars, std::size_t n,
                                           EarlyOpenings& openings);
    // When a bar stamped `ms` begins to trade, as far as its stamp tells. That of a bar of
    // `unit`, a day or longer, can carry only a date (TradingPeriod::labelled). Such a bar
    // trades in the session that it stands for, not at midnight.
    static int64_t trades_from(int64_t ms, CalendarPeriod unit, const SymInfo& symbol);
    // Whether a bar that opens at `ms` counts for a day: always under the word
    // "extended" and after count_every_bar, else when the hours hold it or when
    // it is the print at their close. For a requested bar that holds `every_date`
    // (TimeframeAggregator::holds_every_date) no list and no named day leaves a
    // date out that has no hours of its own. A date that the list of all trading
    // days leaves out between two of its days is no day where the hours name
    // theirs without it. For a week, a month and a chart of a day or longer
    // its bars count all the same (`off_list`).
    static bool holds_chart_open(int64_t ms, const std::string& tz, const std::string& session,
                                 bool every_date = false, bool off_list = false);
    // Where trading has ended for a bar that opens at `ms` outside the hours: at `close`, and the hours open again at
    // `until`. That is the close of a day (closing_day) or, `in_day`, the end of a part in front of a break. No part
    // ends where the hours go on behind it for a moment, as in 0930-1200E0920-1206: what trades there belongs to the
    // last bar before it. A day on the list of all trading days has the breaks of the hours. Where a day opens at the
    // close of the one before, as in 1700-1700, trading ends in front of a date without any, such as a Saturday.
    struct EndedTrading {
        int64_t close, until;
        bool in_day = false;
    };
    static std::optional<EndedTrading> ended_trading(int64_t ms, const std::string& tz, const std::string& session);
    // Up to where nothing from `ms` on opens behind the end of trading (ended_trading): to the end of that part of the
    // day. `ms` itself where it does, and in a run that is told of any date.
    static int64_t trades_on_until(int64_t ms, const std::string& tz, const std::string& session);
    // The same where the bar at `ms` opens at that close and is the print there. Such a bar belongs to the day whose
    // trading ended. The hours alone can't tell it from the first late bar, the rows of the run do (has_print).
    static std::optional<EndedTrading> ended_by_print(int64_t ms, const std::string& tz, const std::string& session);
    static bool closing_print(int64_t ms, const std::string& tz, const std::string& session);
    // Whether a bar that opens at `ms` trades behind the hours of a date that has nothing inside them, such as
    // an evening on a holiday (late_alone_until). Such a bar is that date's own trading: a requested day, week
    // or month takes it. It opens outside the hours all the same, so time("D") has no day there.
    static bool holds_evening(int64_t ms, const std::string& tz, const std::string& session) {
        return evening_until(ms, tz, session).has_value();
    }
    // The midnight that ends such an evening, or nothing for any other bar. With early and late trading a
    // chart within the day counts every bar as it is, so there only one `of_days` or longer has such an evening.
    // The run's own clock knows it of its chart.
    static std::optional<int64_t> evening_until(int64_t ms, const std::string& tz, const std::string& session,
                                                bool of_days = false);
    // Whether `request`, of a day or longer, takes it, by holds_bar, opens_inside and holds_evening. Several
    // days leave such an evening out, and so does a day of the exchange's that has none of that date.
    static bool takes_bar(const TimeframeAggregator& request, int64_t ms, int64_t seconds, const std::string& tz,
                          const std::string& session, bool every_date = false);
    // Where the list of all trading days opens a date inside the bar of `seconds` that opens at `ms`, ahead of
    // these hours. The chart counts its bars from the usual opening, so a date that the list opens at another
    // time, as late in the morning or in the evening, can have such a bar. All of it counts for that date.
    // Nothing where the count starts again in between, since the chart's bar ends there.
    static std::optional<int64_t> opens_inside(int64_t ms, int64_t seconds, const std::string& tz,
                                               const std::string& session);
    // The same for a bar of a day or longer. It holds the whole of its first date, also the part behind a comma:
    // where a night doesn't trade, the list opens its date with the day part, over a weekend three days later.
    static std::optional<int64_t> opens_in_day(int64_t ms, const std::string& tz, const std::string& session);
    // Whether a chart of days has a row of that length in its bar of this date, as one in the evening. The
    // usual hours count a row ahead of an early morning for the date before, and so does that chart.
    static bool opens_in_own_day(int64_t ms, int64_t seconds, const std::string& tz, const std::string& session);
    // The instant by which a bar within the day is counted: its own where the hours hold it, where it
    // is the print at their close or trades in such an evening, else the next opening
    // (session_covered_instant_ms). The print at a close where the next day opens counts by the instant before.
    static int64_t counted_at(int64_t ms, const std::string& tz, const std::string& session);
    // From when on the hours trade next: at `ms` itself also in a night that counts for a later day, as the
    // one before a weekend does, where session_covered_instant_ms gives the usual opening of that day.
    static int64_t trades_from(int64_t ms, const std::string& tz, const std::string& session);
    // The last instant of that day for the print at its close, by which the hours of a listed day
    // know it. Every other bar keeps its own, also the print in front of a break: it lies in its day.
    static int64_t instant_in_day(int64_t ms, const std::string& tz, const std::string& session);
    // The same only where a day opens at the close of the one before, as in 1700-1700. There that close itself lies
    // in the next day, such as a Saturday. On all other hours it lies in the day that ended, and every bar keeps
    // its own instant.
    static int64_t within_ended_day(int64_t ms, const std::string& tz, const std::string& session);
    // A session day of the usual hours, up to where the next one begins. Hours within one date
    // hold for every date, since a bar shows that its date trades. `trades`: they trade on this
    // one without such a bar.
    struct UsualDay {
        int64_t from, close, until;
        bool trades;
        // Whether it trades within a listed day of several dates: also when the list ends that one with a
        // date that the hours leave out, such as a Saturday.
        bool trades_in(const SessionDates::value_type& day) const {
            return trades || (from < day.second && day.second <= until);
        }
    };
    static std::optional<UsualDay> usual_day(int64_t ms, const std::string& tz, const std::string& session);
    // The same day with the close that the run gives it: that of the date's own hours or of the list
    // of all days, where they name one, else the usual one.
    static std::optional<UsualDay> closing_day(int64_t ms, const std::string& tz, const std::string& session);
    // The instant that dates an official bar which opens at `stamp`: that of the last of its rows
    // inside the usual hours, on an extended chart its regular ones, if the run knows them. If it
    // doesn't, only the rows of the date of `stamp` can be the last, but on hours that run over a
    // night. The day that holds `stamp` in `listed`, the list of all trading days, can join dates: then
    // its rows can, up to its close. `rows` are all before the next official bar, which opens at `next`.
    // One behind the close tells nothing, since it can be an early row of the next trading date, some days
    // later, or the late one of a date without a bar. Nor does one in the session that holds `next`: where
    // the hours leave no close between two days, as 1700-1700 does, a file can stamp its bars at 18:00, and
    // that row is of the next bar's date. Nor do the regular rows of a later weekday without a bar, such as a
    // day off that trades for a date with late trading alone, if the day of `stamp` has one itself. Without a
    // row inside the hours it is the last one within a day of `stamp`. Where the night in front of days off has
    // none, it is the evening before the date behind them. And a bar that holds only the first rows of the next
    // bar's session, within a day of `stamp`, counts with that one, as a Sunday's does (with_next_session).
    static int64_t dating_instant(int64_t stamp, int64_t next, const Bar* rows, std::size_t count,
                                  const std::string& tz, const std::string& session, const SessionDates& listed);
    // How many of these rows an official bar of one day can have by that list: those up to the close of its day.
    // The file can lack a date behind it, and the rows of that one come ahead of the next official bar, too.
    static std::size_t rows_up_to_listed_close(int64_t stamp, const Bar* rows, std::size_t count,
                                               const std::string& tz, const std::string& session,
                                               const SessionDates& listed);
    // Whether `rows`, each `width` milliseconds long, have the print at the close `ms`, where trading ends
    // (ended_trading). Where the market trades on there is no pause, so a next row within one width shows that the
    // row at the close is a late one. One that comes later stands apart and shows nothing, such as a trade at the
    // closing price an hour behind the auction. Nor does early trading of the next date. A file that has traded
    // outside its hours before has no prints (first_outside). The usual hours go on behind an early close, and the
    // file can, too. So there no row may follow before the hours open again, and the day before has to end with its
    // print as well. A feed that has `announced` its prints needs only the pause. On a date that the hours leave
    // out, such as a Saturday, the row at the close alone doesn't show that it traded.
    static bool has_print(int64_t ms, const Bar* rows, std::size_t count, int64_t width, const SymInfo& symbol,
                          bool announced);
    // The first of `rows` that shows trading outside the hours, far in the future without one. It is
    // looked for once in a run.
    static int64_t first_outside(const Bar* rows, std::size_t count, int64_t width, const SymInfo& symbol);
    // Whether a row shows it. Behind the usual close it takes two in a row: this one and the one `before` it, which
    // opens at the close or behind it and no more than one `width` ahead. From the midnight behind that close on
    // one is enough, ahead of the next opening. Not so one that stands alone behind the close, nor one at a close,
    // nor any in hours that its date has of its own.
    static bool trades_outside(int64_t before, int64_t row, int64_t width, const SymInfo& symbol);
    // Whether a row opens at the close of its day (closing_day).
    static bool opens_at_close(int64_t row, const SymInfo& symbol);
    // Whether a row lies in the early trading before the hours of its date.
    static bool traded_early(int64_t row, const SymInfo& symbol);
    // The same for a bar whose length is known. One that opens in a break of the hours and
    // trades behind it counts for the day in which it trades. So does one that opens in the usual
    // hours of a date that the list of all trading days opens later (opens_inside).
    static bool holds_bar(int64_t ms, int64_t seconds, const std::string& tz, const std::string& session,
                          bool every_date = false, bool off_list = false);
    // Whether the hours hold a bar that opens at `ms`, also on a date that they
    // don't trade by themselves: the bar shows that it does, whether or not they name
    // their days. Hours of several entries say themselves which dates trade. After
    // keep_to_named_days the days that hours name decide where these have a night apart
    // from the day, unless `every_date` is asked for.
    static bool holds_extra_date(int64_t ms, const std::string& tz, const std::string& session,
                                 bool every_date = false);
    // Until when, from `ms` on, holds_chart_open says yes as it has just done
    // for `ms`. `ms` itself where that is not known.
    static int64_t chart_open_until(int64_t ms, const std::string& tz, const std::string& session);
    // Up to when a row at `ms` and the later ones trade behind the hours of a date that has nothing inside
    // them, such as an evening on a holiday: up to midnight. `before` is the last row that the chart holds.
    // It lies ahead of that date's opening, or in the same evening. For hours within one date, and where the
    // run has not been told of the date. Else nothing.
    static std::optional<int64_t> late_alone_until(int64_t before, int64_t ms, const std::string& tz,
                                                   const std::string& session);
    // A listed day off can trade in such an evening alone, too. Then it is a trading day, as if nobody had
    // named it. With one row inside its hours, all that trades on it counts for the next trading date
    // (corrected_day). This takes these days out of the list of `symbol`, by rows shorter than a day.
    static void drop_traded_evenings(SymInfo& symbol, const Bar* rows, std::size_t count);
    // One that trades inside its hours is a trading day as well, if the exchange has a bar of its own for it among
    // `days`, its bars of days as they are on file. The bar in which it joins such a date with the next trading date
    // can be stamped on the day off, too, and then the next one is of a later date still. So the last bar on file
    // shows nothing. This takes these days out of the list, by the same rows. A ready chart of days shows with a bar
    // of its own that the date trades.
    static void drop_days_on_file(SymInfo& symbol, const std::vector<Bar>& days, const FinerBars& rows,
                                  const std::string& scratch_directory);
    // The same for one row at `ms` behind the row at `before`: whether it trades in such an evening.
    static bool in_traded_evening(int64_t before, int64_t ms, const SymInfo& symbol);
    void count_every_bar() { every_bar_ = true; }
    void keep_to_named_days() { named_days_ = true; }
    // Whether the scope in force on the calling thread was told to, or none is in force.
    static bool every_bar_counts();
    // Whether that scope is one of a chart whose bars take a day or longer (`of_days`).
    static bool on_chart_of_days();
    // Whether both bars belong to one session day of the usual hours, with no
    // day on file and nothing listed. False also where nothing is kept.
    bool within_one_day(int64_t a, int64_t b) const;
    // The symbol of the scope in force on the calling thread, when that scope
    // keys this clock (the same zone and session); null otherwise.
    static const SymInfo* symbol_in_force(const std::string& tz, const std::string& session);
    // The list of all trading days in that scope, null without one.
    static const TradingSessions* days_in_force();
    // What the bars have shown there about openings, null without anybody who has looked.
    static const EarlyOpenings* openings_in_force();
    // Whether there is any scope at all, also one without a symbol, which asks for the hours alone.
    static bool in_force();

    // The rows in that scope, null where nobody has lent them.
    static const RowsOfRun* rows_in_force();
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
    // Whether a bar that opens at `ms` comes behind the early close of a listed day,
    // while the usual hours still run. Such a bar has no day. The print at that close
    // has one, and so has every bar where `session_kind` is "extended". The latter are
    // such bars with `by_hours`, which goes by the hours, and the print is none there.
    static bool behind_early_close(int64_t ms, const std::string& tz, const std::string& session,
                                   bool by_hours = false);
    // Borrow the symbol's own lists, without a daily feed or its openings.
    static TradingCalendarScope scheduled(const std::string& tz, const std::string& session);
private:
    friend struct TradingPeriod;
    bool matches(const std::string& tz, const std::string& session) const;
    static bool holds_on_any_date(const native_calendar::SessionCalendar& hours);
    static std::optional<int64_t> opens_within(int64_t ms, int64_t length, const std::string& tz,
                                               const std::string& session);
    // What the owner of the openings keeps for this symbol, empty after a change
    // of anything it depends on. Null outside a run and without such an owner.
    KeptAnswers* kept_answers() const;
    const TradingCalendarScope* previous_;
    const NativeDayPartition* daily_;
    const NativeDayPartition* weeks_;  // `daily_` where these go by the same days
    const TradingSessions* days_;
    const SymInfo* symbol_;
    const EarlyOpenings* openings_;
    const EarlyOpenings* keeper_;
    AskPrint print_at_;
    const void* run_;
    AskInstant stands_for_;
    AskRow row_before_;
    const RowsOfRun* rows_;
    const bool of_days_;
    DaysMeet* days_meet_;
    std::optional<SessionPeriod> input_day_;
    bool every_bar_ = false, named_days_ = false;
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
    // A date that the hours leave out can trade, such as a Saturday that makes up for a day off. It stands
    // apart, as a trading day of its own, where the run lists hours for it, and on hours without a night
    // apart from the day that name no days. Behind such a night it goes on into the next date that the hours
    // name, whether or not they name their days, as recorded on TradingView: one trading day runs from the
    // night in front of it to the close of that date (goes_into). Where the run lists that next date as a day
    // off, there is no day for it to go on into, and it stands apart, too. So it does where the rows show no
    // trading by day on that next date. The hours leave it out already, so listing it as a day off itself
    // changes nothing.
    enum class ExtraDay { none, apart, goes_on };
    static ExtraDay extra_day(int64_t date, const std::string& tz, const std::string& session);
    static ExtraDay extra_day(const NativeDayPartition& days, std::size_t index);
    // The date into which such a date goes on behind a night, else nothing.
    static std::optional<int64_t> goes_into(int64_t date, const std::string& tz, const std::string& session);
    // Whether the hours leave out `date`, and nobody has told the run that it trades. The exchange's own daily
    // bar of a later date can hold it then, also of one behind days off. Hours that name no days leave that to
    // the bars, but not behind a night, unless a list says which dates trade or that the next one doesn't.
    static bool untold_date(int64_t date, const std::string& tz, const std::string& session);
    // The number by which a request of days counts the day at `index` (session_day_index), and the
    // first of the days with that number.
    static int64_t requested_day(const NativeDayPartition& days, std::size_t index);
    static std::size_t first_requested_day(const NativeDayPartition& days, std::size_t index);
    // Whether a bar at `ms` lies on a date that the exchange's daily bars leave out, and so in no
    // period of `count` days, or of weeks or months that end before its own date. Beside a chart with
    // early and late trading these bars have the regular hours alone: a date without a trade in them
    // has none. On hours that run over a night the run has to be told them, and so for several days,
    // which are made of its rows. Hours that it tells of a single date come first. Trading on a day off has
    // a bar or none with the later date for which it counts. A date that only its list of all trading days
    // names has no bar all the same. In a run without daily bars the exchange's own weeks or months tell it.
    // The last one of them by `ms` opens at `own`.
    static bool left_out(int64_t ms, const std::string& tz, const std::string& session, CalendarPeriod unit,
                         int count, WeekCount weeks, std::optional<int64_t> own);
    // Whether one of the exchange's daily bars opens with the date of `ms`, also with a date that the
    // hours leave out.
    static bool has_own_bar(int64_t ms, const std::string& tz, const std::string& session);
    // The opening on file of the date that the usual hours open at `open`, empty where that
    // date is not on file. A day of the feed that joins several dates counts for each of them.
    static std::optional<int64_t> on_file(int64_t open, const std::string& tz, const std::string& session);
    // An instant of the session that the label of a bar of `unit`, a day or longer, stands for.
    // The label can lie outside it: at its close, or before its opening. At a close of hours in
    // one stretch that open again on the same date it is the next session. At midnight, by the
    // exchange's clock or by UTC, it carries only a date and stands for the session of that
    // date, whatever trades at the label itself. A week or a month can be dated on a day without
    // trading: it stands for the next one with some. A label on a day on file stays as it is, and
    // so does a time of day inside the usual hours of a listed day off: it shows that this trades.
    // Where the file says how it stamps its bars (`stamps`), a label at a close stands for the bar that
    // ends there, and the instant is the one at which that bar has opened, or for the next one. In a file
    // of last closes (RowStamps::last_close) the next one is that of the next day which trades, also behind
    // a weekend, and the opening of such a bar stays as it is.
    static int64_t labelled(int64_t label, CalendarPeriod unit, const std::string& tz,
                            const std::string& session, RowStamps stamps = RowStamps::plain);
    // Where the day, the week or the month opened that ends at `stamp`, or the bar of `count` weeks or months: by the
    // list of all trading days (`listed`, or null), by the hours of that date alone or by the usual ones. A stamp
    // inside the hours ends its day, too, which has closed early then, and so does one behind the close of its date
    // (close_behind_which). None where no session has ended, and for a stamp that carries only a date. Whether a file
    // stamps its bars so tells row_stamps.
    static std::optional<int64_t> opening_of_ended(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                                   const std::string& session, const SessionDates* listed,
                                                   int count = 1);
    // Whether it carries only a date.
    static bool only_a_date(int64_t label, const std::string& tz);
    // The instant at which a row of `unit`, a day or longer, counts for a longer bar: inside the
    // session that its stamp stands for, which can open behind the stamp. A stamp at the close of
    // its own session stays: the next session can follow it, and a row's length counts from it. In a
    // file with all of its stamps there (RowStamps::own_close) it is the instant of labelled().
    static int64_t row_instant(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                               const std::string& session, RowStamps stamps = RowStamps::plain);
    // The same for a day in a week or a month of a file that cuts its days at a midnight, that of UTC, of the exchange
    // or of another place. The hours can leave out the date of its stamp, as a Sunday, and the next session can open
    // within a day of it, in the evening. Such a day has the first hours of that session and counts with it. So does
    // that of a date which the list of all trading days leaves out, as a day off, or opens only behind the stamp, if
    // the session goes on behind the day. The list is `listed`, or without it the one in force. A week or a month is
    // stamped as its first day. Any other stamp has `instant`, also that of a Saturday that trades and of a date that
    // the run lists by itself. A run that joins its chart from days with dates for stamps lays each on the opening of
    // its date (`laid`), and such a day lies a whole day ahead of that session then. With a night apart from the day it
    // lies on Friday's evening, where the hours open a Monday, and that session opens two or three days later.
    static int64_t with_next_session(int64_t stamp, int64_t instant, const std::string& tz,
                                     const std::string& session, const SessionDates* listed = nullptr,
                                     bool laid = false);
    // The trading date of a row of `unit`, a day or longer: the one that its stamp names, or that of the session for
    // which the stamp stands in its file, with a week or a month the first one. A day that the hours leave out, such as
    // a Saturday, has its own date.
    static int64_t row_date(int64_t stamp, CalendarPeriod unit, const std::string& tz, const std::string& session,
                            RowStamps stamps = RowStamps::plain);
    // The night in front of a day off opens the day behind it, and a file that stamps the last close before each day
    // does the same. By the hours such a stamp of a day's row counts for the day off, the row's `date`, if nobody has
    // told the run of it. The last date that the row can have then: the weekday ahead of `next`, the date of the row
    // behind it. `date` itself where the stamp or the days that the run lists leave no doubt. In hours that trade the
    // night through, such as 1700-1600, only an exchange has such a row that `joins` a holiday with the next trading
    // date.
    static int64_t last_date(int64_t stamp, int64_t date, int64_t next, const SymInfo& symbol, RowStamps stamps,
                             bool joins = false);
    // The instant by which days are counted for a day's row. One that is stamped at a close counts for the
    // session that opens next: the next day on the list of all trading days, or by the hours.
    static int64_t counting_instant(int64_t stamp, const std::string& tz, const std::string& session);
    // The same in a file whose days are stamped where they end (RowStamps::own_close). There a stamp inside the
    // hours ends its day, too: that day has closed early, and nobody has told the run.
    static int64_t behind_its_day(int64_t stamp, const std::string& tz, const std::string& session);
    // The same for a bar of an official file beside rows of a day or longer. As beside shorter rows
    // (opened_rows), a stamp from a close on stands for the session that opens next.
    static int64_t file_instant(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                const std::string& session) {
        return std::max(row_instant(stamp, unit, tz, session), session_covered_instant_ms(stamp, tz, session));
    }
    // The close of the next day that trades, for a stamp at the close of a day: the next one on the list of all
    // trading days (`listed`, or else the one in force), or the next one by the hours and the days off. Nothing for
    // any other stamp.
    static std::optional<int64_t> next_close(int64_t stamp, const std::string& tz, const std::string& session,
                                             const SessionDates* listed = nullptr);
    // The stamp that such a row has on a chart of the exchange: the opening of that session, also
    // where a stamp that carries only a date lies inside it. Any other stamp inside it stays.
    static int64_t row_opening(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                               const std::string& session, RowStamps stamps = RowStamps::plain);
    // Where the date closes for which the stamp of a day's row stands, as if every date traded: a Saturday's can be
    // Monday's by the hours. At midnight that is its own date, at a close the one that ends there, else the one that
    // holds the stamp or opens next. Hours with several entries say themselves which dates trade.
    static std::optional<int64_t> close_of_date(int64_t stamp, const std::string& tz, const std::string& session);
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
                                               CalendarPeriod unit, int count,
                                               WeekCount weeks = WeekCount::each_year);
    // Until when later bars surely lie in the same week or month, or the same `count` of them, as the bar at
    // `ms`, an instant inside its session: up to the end of the last day in it that trades, or of the time
    // around `ms` without a date that the run lists by itself. `ms` where that isn't known, as on a date
    // that the usual hours or the list of all trading days leave out.
    static int64_t shared_until(int64_t ms, const std::string& tz, const std::string& session,
                                CalendarPeriod unit, int count);
    // Whether a day on the list of all trading days holds `ms`. Without a list every instant counts.
    static bool on_list(int64_t ms, const std::string& tz, const std::string& session);
    // For a symbol that lists days: only when a list of days changes the last
    // traded endpoint, or the chart's own bars date the days (charted_days).
    static std::optional<int64_t> dated_close(int64_t ms, const std::string& tz,
                                               const std::string& session, CalendarPeriod unit,
                                               int count = 1, WeekCount weeks = WeekCount::each_year);
    // The same for any bar of days, weeks or months. The bar after it opens at `next_open`.
    static std::optional<int64_t> dated_close(int64_t ms, int64_t next_open, const std::string& tz,
                                               const std::string& session);
};

// The rows of a run that joins them, bars of `unit`, into longer ones: each with its opening
// (opening_to_join) as its stamp. Empty where every row has that stamp already.
std::vector<Bar> dated_rows(const Bar* rows, std::size_t count, CalendarPeriod unit, const std::string& tz,
                            const std::string& session, const SessionDates* listed, RowStamps stamps, bool counted);
// The stamp that one of them gets: its dated_opening. But a stamp that carries only a date doesn't show on which
// evening its day opens. The usual hours can put a Monday's on Friday where the list has Sunday's, and then the row
// would lie on none of the listed days. So a row lies inside the listed day of its date, or of the first date that
// the list names in its week or month: where the usual opening is outside of it, at the opening on the list.
int64_t joined_opening(int64_t stamp, CalendarPeriod unit, const std::string& tz, const std::string& session,
                       const SessionDates* listed, RowStamps stamps, bool counted);
// The same for a row that goes into a week or a month of the chart. Hours with a night apart from the day can put a
// Monday's on Friday's evening while the market trades it on Sunday's, and the row is stamped there. Without the list
// that stamp alone tells it, so it stays.
int64_t opening_to_join(int64_t stamp, CalendarPeriod unit, const std::string& tz, const std::string& session,
                        const SessionDates* listed, RowStamps stamps, bool counted);
// The opening of a row's day, week or month: that of the session that its own stamp stands for
// (TradingPeriod::row_opening). In a file whose bars end at their stamps (`stamps`, row_stamps) that is the opening
// of the bar which ends there, and in one of last closes that of the bar which ends with the next day, or begins with
// it. So the same dates stand together as if the file had stamped the openings.
// `listed` are all trading days where the run is told them, else null. A chart of several days counts its bars by
// them (`counted`), so there a day opens where the list says, also behind or ahead of the usual opening.
int64_t dated_opening(int64_t stamp, CalendarPeriod unit, const std::string& tz, const std::string& session,
                      const SessionDates* listed, RowStamps stamps, bool counted);
// So many rows of a file's days, its first month, tell how it stamps them: they have a Friday, also where one or two
// are off.
inline constexpr std::size_t month_of_days = 23;
// The rows of a run whose chart bars they are, as its requests read them. The script and the orders keep the stamps.
// But the trading of such a bar can have begun ahead of its stamp, where the file stamps it at its end or with a
// date alone, as at midnight in hours that open on the evening before. To a request it begins with that trading
// (opening_for_requests): what trades from there up to the bar's close is its own, and nothing behind that close.
// Empty where every row has that stamp already.
// `dates` is for rows that are stamped with their dates (stamps_are_dates), and for a file beside such rows. There each
// bar opens with the trading of its date, whichever midnight stands for it. Midnight in UTC lies on the evening before
// in America. On hours that put a Monday's night on Friday's evening that is the Sunday between the two, and in summer
// it can be the very time at which the market opens. So can the stamp of a file that has the openings.
std::vector<Bar> rows_for_requests(const Bar* rows, std::size_t count, CalendarPeriod unit, const std::string& tz,
                                   const std::string& session, const SessionDates* listed, RowStamps stamps,
                                   bool dates = false);
// Whether rows carry dates alone: each is stamped at midnight, of the exchange or in UTC, and one of these is no
// opening by the hours. Where midnight in UTC is the opening in summer, a file of one summer doesn't show it.
bool stamps_are_dates(const Bar* rows, std::size_t count, const std::string& tz, const std::string& session);
// The stamp that one of them gets: the opening of dated_opening, or that of the list for a date that stands on it.
// From a stamp in closed time up to that opening nothing trades, and such a stamp stays: as recorded on TradingView, a
// request with lookahead goes by the stamp of a day that is stamped at the close before. So does that of a day that
// counts with the next session (TradingPeriod::with_next_session), and of a week or a month that begins with such a
// day. And so does a stamp inside a session that is no date: there the file cuts its days itself. But where the hours
// leave no close between two days, the first one behind a weekend or a day off has all of its session. And midnight
// ahead of a listed opening doesn't stay where a night stands in front of the day: such hours can count that time for a
// day that has opened before. A file of last closes (RowStamps::last_close) has the stamp of the day before, which can
// trade up to there and begin again at once: its bars begin with their own trading, too.
int64_t opening_for_requests(int64_t stamp, CalendarPeriod unit, const std::string& tz, const std::string& session,
                             const SessionDates* listed, RowStamps stamps, bool dates = false);
// The weeks or months of a file of last closes (RowStamps::last_close) with their openings, for a run that joins them
// and for its requests. Each row is a bar of `several` of them. By the hours the day behind a stamp can still lie in
// the week of the day that closes there: it was off then, and nobody has told the run. That week has its own bar, and
// this one opens a later week. Empty where every row has its opening as its stamp already.
std::vector<Bar> opened_behind_last_closes(const Bar* rows, std::size_t count, CalendarPeriod unit, int several,
                                           const std::string& tz, const std::string& session,
                                           const SessionDates* listed);
// The same rows where each one ends at its stamp and is a bar of `several` days, weeks or months. Such a stamp tells
// only the last of these. So each bar opens with the first day behind the bar in front of it. The first one of the file
// opens where the calendar begins its weeks or months, and one of several days with its last day.
std::vector<Bar> several_for_requests(const Bar* rows, std::size_t count, CalendarPeriod unit, int several,
                                      const std::string& tz, const std::string& session, const SessionDates* listed);
// From when on finer rows belong to each of a run's own bars of a day or longer: `rows`, and `opened` with the openings
// that rows_for_requests has given them. Mostly from the opening on. But by the usual hours a night in front of the
// day lies on the evening before the date, and it trades right behind the bar before instead, on Friday's evening or
// in front of days off that the file leaves out. None of it is part of that bar. Gives the bars with these times for
// their openings, or none where each has its own already.
std::vector<Bar> bars_from_their_nights(const Bar* rows, const Bar* opened, std::size_t count, CalendarPeriod unit,
                                        const std::string& tz, const std::string& session, RowStamps stamps);
// Whether daily bars are stamped where the day before theirs closes, a Monday's on the Sunday. By the usual hours
// some of the first ones lie on a date on which no day has closed and one opens then. Such a file has a bar behind
// Friday's close, too, where the Saturday trades. One of days stamped at their own close has it in every week.
bool stamped_at_the_close_before(const Bar* rows, std::size_t count, const std::string& tz,
                                 const std::string& session);
// Whether daily bars are stamped on the date in front of their own, ahead of the close of that one, as by the midnight
// of a place in the east: that of London is 19:00 in New York. By itself such a stamp looks like one of the date on
// which it lies. But a Monday's lies on the Sunday then, on which nothing trades, and none on a Friday. A file that is
// cut at such a time has bars on both. The list of all trading days says which dates trade, as far as it goes, and else
// the hours. A stamp at midnight says nothing: the same time can be that of UTC in half of the year. Nor does one at
// another time of the day than those beside it, as of a day that closes early in a file of closes. Where a day opens
// on the evening before its date, a stamp in that evening is the day's own. Hours that never close tell nothing, and
// neither do those of several entries.
bool stamped_a_day_ahead(const Bar* rows, std::size_t count, const std::string& tz, const std::string& session);
// Whether daily bars are stamped behind the close of their own date and ahead of the next opening, as by the midnight
// of a place in the west: that of Los Angeles is 17:00 in Tokyo. By itself such a stamp looks like one of the day that
// opens next. But such a file has bars on Fridays and none on Sundays. What tells nothing in stamped_a_day_ahead tells
// nothing here. Nor does a file with stamps in the evening that opens the next day, be it in half of the year alone:
// they look like openings. Each day ends at its stamp in such a file (RowStamps::own_close). But with a night ahead of
// the day Monday's opens on the Friday, and a stamp ahead of it lies there as well: ask told_by_listed_days then.
bool stamped_behind_their_closes(const Bar* rows, std::size_t count, const std::string& tz,
                                 const std::string& session);
// What the list of all trading days says of a file with such stamps: that its days end there (RowStamps::own_close), or
// that each one opens behind its stamp (RowStamps::last_close). A bar stamped on a day off is the next day's, and so
// are all then. So is the first bar if it lies ahead of the first listed day. The last bar is the last listed day's own
// if it lies behind that one's opening. Plain where the list tells nothing, or where none is in force.
RowStamps told_by_listed_days(const Bar* rows, std::size_t count, const std::string& tz, const std::string& session);
// The close behind which such a stamp lies: that of the trading day with its date by the exchange's clock, whether or
// not the hours name this date. The stamp itself where it lies ahead of that close or where the next day has opened,
// where it carries a date alone, and beside hours that never close or have several entries.
int64_t close_behind_which(int64_t stamp, const std::string& tz, const std::string& session);
// These bars of one timeframe as the finer ones of a file. Bars longer than a day tell nothing there.
FinerBars finer_bars(const Bar* bars, std::size_t count, const std::string& timeframe, const std::string& tz,
                     const std::string& session);
// The days on which these bars trade inside the hours, each with its opening and its close. A day off that nobody has
// told the run isn't among them, also if the night in front of it trades for the day behind it. A bar of a day shows
// that one, wherever the file stamps it.
SessionDates days_with_bars(const FinerBars& finer, const std::string& tz, const std::string& session);
// Whether the bars of a file, each of `unit`, end at their stamps, by the prices of finer bars. Where a day closes the
// stamps alone can't tell it: a file that stamps each day at the close before it has the same ones as a file of own
// closes, and round the clock so has one that stamps the openings. A bar that ends at its stamp closes with the finer
// bar that ends there, any other one with the finer bar that ends a day, a week or a month later. Only a bar counts
// for which both of these are there and close at different prices. Beside days a week or a month can also open with the
// very day that has its stamp: then it doesn't end there. If it opens with another one and closes with that day, both
// end there (days_end_with). Nothing where the first twenty that count don't all say the
// same, where one has neither price, where there are fewer than `enough`, and where the stamps tell it themselves
// (stamped_at_the_close_before). The newest bar of the file can still be running and have the price of another finer
// bar: it doesn't count then. Nobody has to tell the run of a day off or of an early close: where no finer bar ends at
// the usual next close, or one with another price, the file's next stamp is asked. A bar that has neither price there,
// and none to compare at the usual close, doesn't count, because the file can leave out days, too. Where all that says
// nothing of weeks or months beside days, as in a file of one week or two, the days next to their stamps tell it: a bar
// that closes with the last day in front of its stamp ends there, and one that opens with the first day behind it and
// closes with the last one of that day's week or month doesn't. Where both fit, as with prices that are all alike,
// nothing is told.
std::optional<bool> prices_end_at_stamps(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                         const FinerBars& finer, const std::string& tz, const std::string& session,
                                         int enough = 5);
// The same for bars within the day, each `ms` long: any other bar closes with the finer one that ends `ms` later.
std::optional<bool> prices_end_at_stamps(const Bar* rows, std::size_t count, int64_t ms, const FinerBars& finer);
// Whether most of the `longer` bars that have the stamp of a day close with it. Then the days end at their stamps as
// they do, also where the stamps of these days say nothing: where the hours open the next day on the same evening, a
// few days without a Friday among them look like ones at their openings. A bar that opens at the price of the day with
// its stamp isn't asked.
bool days_end_with(const Bar* longer, std::size_t count, const Bar* days, std::size_t n_days);
// The same for the bars of a chart, whose closing prices can say nothing. They can close at prices of their own, as
// from an auction, and then no finer bar has them. In a file of a few days the last one can close early, or the finer
// bars begin with the only one. The opening prices tell it then: a bar that ends at its stamp opens with the first
// finer bar of its day, week or month, and any other one with the first behind the stamp. A week or a month that is
// stamped where its first day closes says nothing, nor does one at whose stamp no day on file ends. Days beside days
// aren't asked.
std::optional<bool> chart_ends_at_stamps(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                         const FinerBars& finer, const std::string& tz, const std::string& session,
                                         int enough);
// The kind of stamps that such an answer tells: own closes, last closes or nothing (RowStamps::plain). Where the hours
// leave no close between two days, a file of openings has the stamps of one of last closes, and it reads alike.
inline RowStamps told_by_prices(std::optional<bool> ends) {
    return !ends ? RowStamps::plain : *ends ? RowStamps::own_close : RowStamps::last_close;
}
// What the bars of a file, each of `unit`, say about their stamps as a whole. One bar of a day or a month can't tell
// where the hours open again on the same evening: the close of its own day is the one in front of the next, too. A
// file with Fridays and no Sundays has the closes of its own bars, or the last ones in front of them. The prices of
// `finer` bars tell these two apart: five bars that say the same, or a single one in a file of five or fewer, whose
// last has no finer bar behind it. Without such bars it is taken for one of own closes. Beside hours without a close
// between two days a Friday's stamp is also the opening of a Saturday that trades: ask with the run's lists in force.
RowStamps row_stamps(const Bar* rows, std::size_t count, CalendarPeriod unit, const std::string& tz,
                     const std::string& session, const FinerBars& finer = {});
// The same for a run that joins these bars. A file of a few days can have short ones alone, and they close inside the
// usual hours, which say nothing of it. There a stamp at an early close shows that the days end at their stamps: by
// the dates in force that have hours of their own, or by the list of all trading days (`listed`, else null). Every
// other stamp has to lie between two days.
RowStamps joined_row_stamps(const Bar* rows, std::size_t count, CalendarPeriod unit, const std::string& tz,
                            const std::string& session, const SessionDates* listed, const FinerBars& finer = {});
// Whether days that row_stamps finds plain can end at their stamps just as well as open behind them: in a file of a few
// days each can be stamped where the hours close and open again on the same evening, or where the run was told that a
// day ends early. Neither a Friday's stamp nor a Sunday's tells the two apart then. Ask with the run's lists in force.
bool closes_say_nothing(const Bar* rows, std::size_t count, const std::string& tz, const std::string& session,
                        const SessionDates* listed);
// A row that is stamped where it ends, and the opening of its day.
struct EndedRow {
    int64_t stamp = 0, opens = 0;
};
// Whether rows shorter than a day, each at most `length_ms` long, are stamped where they end: the first one of a day
// that shows it. Three signs have to come together. None of them stands at an opening of the hours. On nine of ten
// days one stands at the close. And on more than half of the days the first one stands at most one row behind the
// opening. Days without a close between them are one, as a week on 1700-1700. Nothing around the clock, where no
// stamp tells it. The lists of the run in force count, too.
std::optional<EndedRow> stamped_at_their_ends(const Bar* rows, std::size_t count, int64_t length_ms,
                                              const std::string& tz, const std::string& session);
// What the prices of rows shorter than a day tell of the stamps of a file beside them (told_by_prices). The exchange's
// closes can be its own, as from an auction, and then no row has them. The opening prices tell it then: the bar of the
// day, the week or the month that holds the day which closes at the stamp opens with the first row of its own, any
// other bar with the first row behind the stamp. So a week or a month that is stamped where its first day closes counts
// as one of own closes, whatever the closing prices say: it opens with that day.
RowStamps told_by_shorter_rows(const std::vector<Bar>& bars, CalendarPeriod unit, const FinerBars& finer,
                               const std::string& tz, const std::string& session);
// Bars of the same market that are longer than those of a file, each of `unit`, and how they are stamped.
struct LongerBars {
    const Bar* bars = nullptr;
    std::size_t count = 0;
    CalendarPeriod unit = CalendarPeriod::NONE;
    RowStamps stamps = RowStamps::plain;
    // Whether the closes of an exchange's weeks or months say nothing of the run's days round the clock, for most of
    // these bear other dates than the first one of each (bear_other_dates).
    bool other_dates = false;
};
// Whether most of these weeks or months bear a date and no time, and not the first date of the week or the month. One
// with its last date, such as a Sunday, closes with the day that has its stamp, also where this day only opens there.
bool bear_other_dates(const LongerBars& bars, const std::string& tz);
// What their opening prices tell of a file, each of its bars of `unit`, that has the stamps of own closes. A longer bar
// opens with its first shorter one. Read as own closes, that is the first one with the date of the longer bar or a
// later one. For a month it is the first one in it, also a Saturday's that nobody told. In a file of last closes it is
// the one in front of that. Nothing (RowStamps::plain) where as many say the one as the other. A longer bar for which
// one of the two isn't on file says nothing. Without a break between two days a week or a month can open at the very
// time at which the one before it ends. So a bar with such a stamp is asked in both ways. Read the wrong way it has the
// price of neither. Longer bars at the close of their first day are read as ones of own closes there, too, also where
// their stamps alone look like openings.
// Round the clock every opening is a close, too, and the file can be one of own closes or a plain one. It is one of own
// closes if most longer bars open with the day behind their stamp. If they end at their stamps as well, they close
// with the day that ends there.
RowStamps told_by_longer_bars(const Bar* rows, std::size_t count, CalendarPeriod unit, const LongerBars& longer,
                              const std::string& tz, const std::string& session);
// The same for a file of the exchange beside a run's own `rows` of any length, each where it opens or at a close in
// front of that: by the prices of shorter ones or of longer ones, as above. Of weeks and months beside rows of days
// or longer, also of another length than theirs, the highs and the lows tell it where the opening and the closing
// prices don't: what trades between two stamps of the file lies inside the one bar or the other. Nothing
// (RowStamps::plain) where both hold it. `surely` gets whether nothing speaks against this answer: a file without the
// dividends can have a high or a low in the wrong bar, but not the places of its openings and closes between them.
RowStamps told_by_rows(const std::vector<Bar>& file, CalendarPeriod unit, const LongerBars& rows,
                       const FinerBars& finer, const std::string& tz, const std::string& session,
                       bool* surely = nullptr);
// Round the clock: the exchange's days as the finer bars of a run's weeks or months. No stamp tells there where a day
// ends, so the first days of `rows` say how the file stamps them.
FinerBars days_beside_longer_rows(const std::vector<Bar>& days, const LongerBars& rows, const std::string& tz,
                                  const std::string& session);
// The days of a file of last closes, each with its opening and its close, as days_with_bars has them. The stamp behind
// a day is its own close, also over a day off that nobody has told the run. The first of them closes at the first stamp
// of the file. The last one has no stamp behind it and closes on the next date by the hours, or on that of the `longer`
// bar that begins with it: one that opens at its price, behind one that closes with the day before.
SessionDates days_behind_last_closes(const Bar* rows, std::size_t count, const std::string& tz,
                                     const std::string& session, const LongerBars& longer);
// The bars of an official file, each of `unit`, at the openings that they have among rows shorter
// than a day: each opens with the session that its stamp stands for. A stamp at midnight carries
// only a date. One behind the opening of its session, as that of the regular hours on a chart
// with early bars, counts from the opening, since the earlier rows belong to the same day; without
// such a row the day opened late, at its stamp, unless other bars of the file have that time of day
// behind the first rows of theirs, or the part behind a night opens there: the day begins with its
// night, also without a row. A stamp at a close or in a break counts from the opening behind it,
// since it covers the session that opens next, as recorded for bars stamped at 17:00 where trading
// begins at 18:00. So does one on the evening before inside that evening's own hours, if the file has
// more bars at that time of day on dates without trading ahead of one that trades, as Sundays, than on
// dates with trading ahead of one that the hours leave out, as Fridays.
// Where the hours leave no close between two days, as 1700-1700 does, a daily bar keeps a stamp inside its
// session and lasts from there to the same time on the next day at most. A session that opens behind that,
// such as a Sunday's of 17:00 behind a Friday's bar of 18:00, is the next bar's, and this one opens with it.
// Around the clock every stamp stays: nothing tells a date from an opening. The
// openings come from the list of all trading days, if there is one: a date that it leaves out stands
// for the next one on it. Without a list so does a date that the hours leave out, unless rows trade on
// it. A night before a weekend comes from the rows. Such a date can go on into the next one
// (TradingPeriod::ExtraDay): where a daily file has no bar for it, the next one's bar opens with it, and so
// does the week or the month that is stamped at midnight of that next one. `daily`: the
// exchange's daily bars beside a file of weeks or months, where they open. Empty where every bar keeps its stamp.
// Where the prices of the rows have told how the file stamps its bars (`how`, told_by_prices), each one of a file of
// own closes opens with the day, the week or the month that ends there, also round the clock. In a file of last closes
// the one stamped at a Friday's close opens with the next session, also where the hours of 1700-1700 let a Saturday
// begin there, unless rows trade in that one.
std::vector<Bar> opened_rows(const std::vector<Bar>& bars, CalendarPeriod unit, const std::string& tz,
                             const std::string& session, const SessionDates& days, const Bar* rows, int n,
                             const std::string& scratch_directory, RowStamps how = RowStamps::plain,
                             const std::vector<Bar>* daily = nullptr);
// Whether the stamp of a bar that opens at `opens` only tells its date: the close at which it has `ended`, a midnight,
// or a time inside a session that it doesn't open, as the midnight of another place. A stamp where a session opens, or
// between two of them, says where the bar opens, and nothing of the dates that it holds. Where the hours leave no close
// between two days, a file can end its bars at any time inside them.
bool stamp_names_date(int64_t stamp, int64_t opens, bool ended, const std::string& tz, const std::string& session);
// What rows shorter than a day trade between two of the exchange's daily bars, on dates for which it has none. Many
// exchanges join a holiday with the next trading date, for futures above all, and have one bar for both. On hours that
// open on the evening before a date the holiday's session lies ahead of the usual opening of that one.
struct SessionsWithoutBar {
    // A bar that holds such a session: its place in the file, the opening of the session, and when the hours open the
    // bar's own date.
    struct Joined {
        std::size_t bar;
        int64_t opens, date_opens;
    };
    std::vector<Joined> joined;
    // When the other such dates open. The file can lack them, or its prices come from another source.
    std::vector<int64_t> alone;
};
// A bar holds the session if it opens at its first price. `opened`: these bars where the hours open them (opened_rows).
// A bar whose stamp doesn't name its date (stamp_names_date) can last over a later one. So behind such a bar a date
// lies alone only if the prices and the volume of the bar are those of its first session. For the last bar its close
// tells whether it holds the next one. On hours with a night apart from the day only the joined dates are found. There
// the night with which the rows end is of the next bar on file, if there is none for the date that the hours give it.
// `whole_dates`: by hours of several entries only the sessions of dates whose entry lies within the date itself, as a
// Friday's 0800-2351 beside a Monday that opens on its Saturday.
SessionsWithoutBar sessions_without_bar(const std::vector<Bar>& bars, const std::vector<Bar>& opened, bool ended,
                                        const std::string& tz, const std::string& session, const Bar* rows, int n,
                                        bool whole_dates = false);
// The dates that the hours name, on which something trades, and for which the exchange's own `days` have no bar,
// between the first and the last one of these, where nobody has said which dates were off. All are written as 20300115.
struct DatesWithoutBar {
    // Nothing shows for certain what such a date was: a day off, whose trading counts for the next trading day, or a
    // trading day whose bar the file has lost. In order.
    std::vector<std::int32_t> untold;
    // By such a date the one in front of it, if the bar of that one can hold both. Then it was the day off itself.
    std::map<std::int32_t, std::int32_t> in_front;
};
// `rows` are shorter than a day. The exchange stamps the bar of a trading day behind a day off where this one opens,
// and so stands the bar in front of one that the file has lost. No price is asked which of the two it is. Nothing comes
// back for a file that a clock has cut (FileCut, priced_as_rows), nor for one at closes while no price tells that.
DatesWithoutBar dates_without_bar(const std::vector<Bar>& days, const FinerBars& rows, const std::string& tz,
                                  const std::string& session, const std::string& scratch_directory);
// What trades on a day off that the run was told of counts for the next date that trades, and this one opens with it.
// But a file can leave it out. Then the bar of that date opens at the first price of its own session, and not at that
// of the day off. Gives for each such bar where its date opens, with the day off, and where its own session does. It
// lies at one of the two among `opened`. None on hours with a night apart from the day.
std::vector<std::pair<int64_t, int64_t>> bars_behind_days_off(const std::vector<Bar>& bars,
                                                              const std::vector<Bar>& opened, const std::string& tz,
                                                              const std::string& session, const Bar* rows, int n);
// The bars that hold more than one session, each from its opening to the end of its last trading. A chart of days that
// is joined from `rows` has a bar for each session, and such a day on file is over with the last of these. A stamp that
// names a later date than that of the opening says so, and where a bar is stamped at its opening its prices do: a file
// can also lack the next date. Behind the last bar there is no other one, so the hours open its own date at `last_date`
// if that is known to be a later one. A Monday's night on Friday's evening is one session with its day part, and so is
// the night in front of a day off with the next one that the rows have. Null if there is no such bar.
std::shared_ptr<const SessionDates> ends_of_joined_days(const std::vector<Bar>& bars, const std::vector<Bar>& opened,
                                                        bool ended, const FinerBars& rows, const std::string& tz,
                                                        const std::string& session, std::optional<int64_t> last_date);
// Which rows the bars of an official file hold, if some of its stamps lie inside a date. Then a midnight of another
// place cuts its days, or only their dates are written by that place's clock.
enum class FileCut : unsigned char {
    none,       // no stamp lies inside a date, or the rows don't show that a bar holds other ones than its own date's
    at_stamps,  // each bar holds the rows from its stamp up to the next one
    at_ends,    // each holds the rows from the stamp before up to its own
    next_date,  // each holds the date, week or month behind the one on which its stamp lies
    left_out,   // beside rows of a day: each goes on into the next session (closes_behind_days), and the chart's own
                // bars of that length don't, so the run reads none of them
    untold,     // some of its stamps can stand for other rows than the run gives their bars, and no price and no volume
                // tells which rows these hold, as beside the prices of another source
    by_volumes, // the run reads each as a whole one. But the volumes, the highs and the lows are those of the rows from
                // a stamp up to the next one, beside openings of the exchange's own, as from its auctions
};
// A bar of such a file that opens with another trading day than the one with which the run counts it.
struct OtherOpening {
    std::size_t bar;
    int64_t opens;    // the opening of its own day by the hours
    int64_t counted;  // from when the run counts it
    int days;         // it opens with the next trading day (1), the one before (-1), or earlier on the same one (0)
    // Whether each bar that opens with the one before also has all prices of that day, or each that opens earlier on
    // the same one all of those from there up to its stamp.
    bool holds;
};
// By how many minutes of the exchange's clock a stamp lies behind the midnight of the trading date that opens at
// `opens`. Below 0 it lies ahead of that midnight.
int64_t minutes_behind_midnight(int64_t stamp, int64_t opens, const std::string& tz, const std::string& session);
// A file can stamp whole trading days, and the weeks and months of them, at the midnight of another place. Then a stamp
// only names a date. Gives the exchange's own midnight of each bar's date, if every stamp lies `apart` from it by these
// minutes, but for two hours at most: the two clocks can change on different days. Empty for any other file.
std::vector<int64_t> dates_of_stamps(const std::vector<Bar>& bars, int64_t apart, const std::string& tz);
// The first month of a file that bears a date and no time and that the run takes (`opened`) from the trading day of
// this date on, if that is the last one of a calendar month, and if there are two of them. No month of an exchange
// begins there. The file dates each by the evening on which it opens, or by its last day. It needs no prices to tell
// that. A night in front of a day off that nobody told can open a month, too. By the hours it is the night of that day,
// and not of the date.
std::optional<std::size_t> months_from_last_days(const std::vector<Bar>& bars, const std::vector<Bar>& opened,
                                                 const std::string& tz, const std::string& session);
// Whether the run takes two or more of these weeks or months, each a bar of the chart, for a later week or month than
// that of the date which they bear without a time. Such a date ends its month, and nobody trades on it, as on a Sunday.
// A week can bear the Sunday ahead of its first day. So it counts only if it closes with the exchange's day in front of
// that date (`days`), and most such weeks have to.
bool dated_ahead_of_their_period(const LongerBars& rows, const std::vector<Bar>& days, const std::string& tz,
                                 const std::string& session);
// The answer comes from the prices and the volumes, beside rows shorter than a day. A bar is made of some rows if it
// opens at the first one's price and has the volume of all of them. Their other three prices show it as well, but three
// bars have to agree then. Most of the bars beside such stamps decide. A stamp at the hours' own opening time is none
// of them, nor is one with which a list in force opens a date, nor in a file of days one at a time of the day that
// neither of its neighbours has. Only where no others tell anything, as in a short file, two of these count that have
// one time, and only for the rows in front of them. `days` is the list of all trading days, or empty. `inner_stamp`
// gets the first stamp inside a date.
FileCut file_cut(const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* rows, std::size_t count,
                 const std::string& tz, const std::string& session, const SessionDates& days, int64_t& inner_stamp);
inline void take_prices(Bar& bar, const Bar& of) {
    bar.open = of.open;
    bar.high = of.high;
    bar.low = of.low;
    bar.close = of.close;
}
// The bars of a file with the prices of the `rows`, to ask by equal prices what each of them holds. All prices of a
// file from another source can lie beside those of the rows, by some ticks or, if they are adjusted, by one distance.
// Such a bar takes the four prices of the rows that make the bar with the shape nearest to its own: those from its
// stamp up to the next one, or up to the end of the date, week or month that holds the stamp, all of this one, of the
// one behind it or before it, or those from the stamp before up to its own. It is clear if the next best are twice as
// far. Where the clear ones last from stamp to stamp, so do the others. In a file of whole dates the others keep their
// prices. A file of the same source can have closes of its own. It opens with these rows, so it needs this only where
// its bars last from stamp to stamp. An empty list says that the run reads the file right as it is. The shape has told
// that, as of one whose stamps name whole dates by themselves. Or one bar has the volume of its own date, or half of
// them have its four prices or those of some of its rows, as of the regular hours of a share. Nothing comes back where
// nothing tells it: beside rows of a day, where such a volume or such prices are those of other rows, where all stamps
// are ordinary ones, where too few bars are clear or these don't agree, and where the prices hardly move, so that the
// rows up to the next stamp have the same ones. Prices are equal if they are so in the decimals of the file.
// `cut`: what the days on file say for the weeks and months beside them. `at_stamps`: all last from stamp to stamp.
// `none`: the days are whole dates. `untold`: they are, and the rows up to the next stamp are the same ones, as where
// the stamps lie in a pause between two dates. Weeks and months can be cut there all the same. It is empty where the
// file has no days. Then all clear weeks or months have to agree.
std::optional<std::vector<Bar>> priced_as_rows(const std::vector<Bar>& bars, CalendarPeriod unit,
                                               const FinerBars& rows, const std::string& tz,
                                               const std::string& session, std::optional<FileCut>& cut);
// From when a bar of a file of weeks or months counts. Nearly always that is its stamp. But the midnight of a place
// ahead of the market can cut the file on the last date of the week or the month before, as at 16:00 UTC, and too few
// bars may lie beside the rows for their prices to show it (file_cut). Then the stamp would date the bar for that one:
// where the list of all trading days names the periods, and for the last bar of the file, which no next stamp ends.
// Three days behind its stamp such a bar is on a date of its own (joined_on_file). So is a week that has only its
// Friday, on the Monday behind it. The bar in front tells the two apart: if it is stamped on a last date as well, or in
// the same week or month, this one counts from the next opening of a week or a month on. The first bar has only the one
// behind it to ask, and of two in one week or month it is that one's own. Weeks and months count by the hours here,
// and a date without any for the week or month that it lies in.
// `file`: the same bars with their own stamps, unless these are their ends. A bar can open with the night in front of
// days off, and by the hours that night can lie in an earlier week, also where nobody has told the run that a whole
// one was off. A stamp inside the first day behind them says which week or month it is.
int64_t bar_counts_from(const std::vector<Bar>& bars, std::size_t at, CalendarPeriod unit, const std::string& tz,
                        const std::string& session, const std::vector<Bar>* file = nullptr);
// The last moment of trading in a bar on file that lasts so many `seconds`, less than a day. Such a file says where its
// bars open and not where they end. One is over with its full length, with the next one on file or with the last
// trading ahead of both, whichever comes first. The run's `rows` tell what the hours don't know: where the next of them
// lies in a later day, or several lie behind the close, the last row in the bar is its last trading. So it is on a
// short day, on a long one and on a Saturday that nobody told. Without hours and rows there it is the stamp, and so for
// a longer bar.
//
// A bar on file can go on behind the run's own bar in which it opens, as on a day that opens late without a word to the
// run, or beside a file that is cut at other times. Nobody knows its last price when that one ends. So whoever looks
// for the run's own bar of a bar on file asks for the one that holds this moment.
int64_t last_on_file(const std::vector<Bar>& bars, std::size_t at, int64_t seconds, const FinerBars& rows,
                     const std::string& tz, const std::string& session);
// Whether the bar on file with this stamp, one within the day, still goes on at `ms`.
bool goes_on_behind(const std::vector<Bar>& bars, int64_t stamp, int64_t seconds, int64_t ms, const FinerBars& rows,
                    const std::string& tz, const std::string& session);
// The bars of a file that is cut at its stamps as the periods of a request: each from its opening (opened_rows) to its
// last price, the end of the last of the `rows` ahead of the next bar. A bar opens sooner, with the session of its
// stamp, if the file has none for what trades there, such as a Sunday's evening. The list of all trading days, if the
// run has one (`listed`), and the entries for single dates tell where that opens. The file would cut the bar behind
// its last one a day, a week or a month later. While no row from behind the next cut is known, a bar ends with the last
// trading ahead of it by the hours, or with the session of its last row if that one comes later. A week or a month that
// is made of the rows up to the last one ends with its last session by the hours, also where that cut lies in the next
// one. `behind`: when by the hours and the rows a day, a week or a month opens behind the stamp of the last bar. Where
// rows go on there on the date that this bar has ended inside, up to the next one of these openings, they are a period
// of their own (open_behind_file). Null without rows shorter than a day.
std::shared_ptr<const SessionDates> periods_on_file(const std::vector<Bar>& bars, CalendarPeriod unit,
                                                    const FinerBars& rows, std::vector<int64_t>& behind,
                                                    const SessionDates& listed, const SymInfo& symbol);
// A day whose stamp lies inside the last session of a week or a month.
struct LateDay {
    int64_t opens, closes;  // the session around the stamp
    int64_t stamp;
};
// The exchange's own weeks and months beside `days` that are cut there: one can end inside such a day, and the next one
// has the stamp of this day, which holds its first trade. The run takes the first one as over with the day before, and
// that is ahead of its last price. The prices show it: it doesn't close with the day before, nor does the next one open
// with the day at its stamp, and the two lie nearer to each other than to these days. The first such day, if most of
// the bars with a stamp inside a last session are so, among a hundred with the stamp of a day. `by_stamps`: the run
// ends them by their stamps. Else one that carries only a date tells nothing.
std::optional<LateDay> bar_behind_next_stamp(const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* days,
                                             std::size_t count, bool by_stamps, const std::string& tz,
                                             const std::string& session);
// Among rows of a day no price lies inside a session. But a file can cut its weeks or months behind the opening of
// their first session, as at 0:00 UTC on 1700-1700. Then the last price of a bar and the first one of the next lie
// inside the day that this stamp cuts, one behind the other. Whether most of the bars do so that have `days`, the run's
// rows at their openings, on both sides of such a stamp. In any other file, as in one whose stamps only write a date,
// the next bar opens with one of the days around the stamp, or this one closes with it: also where the exchange has a
// close of its own, and where the rows are cut as the file is, with a short day on Sundays. In a file of another vendor
// the two prices lie nearer to those of the days than to each other. But a market can open at the very price of its
// last close. So it is enough, too, if they lie less than twice as far from those of the days as the highs and the lows
// of the file do on average. Beside such prices one bar or two can seem to go on into the next session by chance, and
// at least three have to. All this only beside whole days, or where the file counts a Sunday's short day with the one
// behind it: a week or a month can end with such a day, too, and beside the prices of another vendor its stamps alone
// tell it then. Between a night and its day the two prices can lie far from each other. There the highs and the lows
// have to show that a stamp divides a day. `own_prices` gets whether most of them are those of the days.
bool closes_behind_days(const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* days, std::size_t count,
                        const std::string& tz, const std::string& session, bool* own_prices = nullptr);
// A source in another place can count its weeks and months by its own dates, as from Tuesday's session to Monday's.
// They hold other days than those of the list then. Whether one of these bars, as they lie among the run's days, begins
// with a day that isn't the first one of its week or month on the list, and opens at the price of that day. The first
// one can begin so in any file. `ended` says whether the days are stamped where they end.
bool holds_other_days(const std::vector<Bar>& bars, CalendarPeriod unit, const SessionDates& listed, const Bar* days,
                      std::size_t count, bool ended, const std::string& tz, const std::string& session);
// The same question beside rows shorter than a day, for a file of a few weeks or months. Without the volumes file_cut
// wants three bars. Whether most of them close at the last price ahead of a stamp that cuts their first session, and
// the next ones open with the row there. A file whose stamps only write a date has the close of the last day and the
// opening of the first one instead. One that stamps its bars where they open has such a bar behind a Saturday that
// trades by itself, and all the others speak against a cut. Beside closes of the exchange's own two bars at midnight
// tell it by their opening prices. If they do meet, `inner_stamp` gets the first of these stamps, unless file_cut has
// given it one.
bool meet_at_stamps(const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* rows, std::size_t count,
                    const std::string& tz, const std::string& session, int64_t* inner_stamp = nullptr);
// The bars of such a file as the periods of a request, as periods_on_file gives them beside shorter rows. The day that
// a stamp cuts belongs to the bar in front of it, which is over with that day. Where the stamp cuts none, the bar is
// over with its last one. Behind the data the hours say it. What the run's rows still trade of the last week or month
// behind that one's bar is a period of their own. `ended` says whether the days are stamped where they end. Any other
// one with a stamp between two sessions, as at the midnight of another place, is the day that opens next. Beside days
// off that nobody told the hours can be wrong where a night comes ahead of its day. A day behind them can lack the
// night that the stamp seems to cut off, or have the one in front of them. The prices tell it, the second one if most
// highs and lows of the file are those of the days (`own_prices`, from closes_behind_days).
std::shared_ptr<const SessionDates> periods_beside_days(const std::vector<Bar>& bars, CalendarPeriod unit,
                                                        const Bar* days, std::size_t count, bool ended, bool own_prices,
                                                        const std::string& tz, const std::string& session);
// Takes the openings out that lie ahead of the end of the file's last bar, and puts the first row behind that end in
// front if it comes ahead of the next opening. Gives this row, or null.
const Bar* open_behind_file(std::vector<int64_t>& openings, int64_t ends, const Bar* rows, std::size_t count);
// From when on each of these days counts for a week or a month. A file can cut them behind the last row of a session
// that still trades, as at 13:00 beside rows of an hour from 8:45 on, up to 13:45. Such a day holds nothing of that
// session, and it counts from its first row on. Any other one counts from its opening. Empty if all of them do.
std::vector<int64_t> count_by_first_rows(const SessionDates& days, const FinerBars& rows, const std::string& tz,
                                         const std::string& session);
// The weeks or months, `count` of them together, that such days make. Each day counts for the date of the hours that
// hold its opening, or its first row where `first_rows` names a later one (count_by_first_rows). These are the hours
// that the run has for a day off or for a single date (`symbol`), or else the usual ones. So trading on a Friday off
// begins the next week. The last week or month goes on up to its last close by the hours. Where the run's rows go on in
// it `behind` the file it isn't among them: they make all of it then. Several weeks or months are made of single ones
// on file the same way, and each of these is the one in which its own days lie, another one than the next bar. Where
// the file has only a piece of the first of them, its stamp can lie long ahead of the data. Then the first period opens
// with the `first_day` on file, as one that is made of the days does. `of`: what the bars on file are, days or single
// ones of the `unit`. `late`: the single ones on file that close with trading on a day off (late_ends), null for none.
// Such a day counts for its own date, as it does there.
std::shared_ptr<const SessionDates> joined_on_file(const SessionDates& bars, CalendarPeriod of, CalendarPeriod unit,
                                                   int count, WeekCount weeks, std::optional<int64_t> behind,
                                                   std::optional<int64_t> first_day,
                                                   const std::vector<int64_t>& first_rows, const SymInfo& symbol,
                                                   const SessionDates* late);
// The weeks or months of a file (`bars`, and `opened` with the stamps of their rows) among rows of a day, if the file
// ends them with the days that count with the next session (TradingPeriod::with_next_session), as with a Sunday's short
// one. Then the next bar is stamped behind the opening of that session, within a day of it, as in a file that cuts its
// weeks and its days at the same midnight. So does one whose months begin with a row inside the last session of the
// month before. Or the file is cut where the `days` are, and `first_days` says where each bar begins
// (CutWithDays::begins, else empty). Each lasts from its first row to the end of its last one, and the last bar on
// file up to the session in which the file would cut the next one. By a list of all trading days none goes on behind
// its last trading. Null for any other file.
std::shared_ptr<const SessionDates> periods_among_days(const std::vector<Bar>& bars, const std::vector<Bar>& opened,
                                                       CalendarPeriod unit, const Bar* days, std::size_t count,
                                                       const std::string& tz, const std::string& session,
                                                       const std::vector<int64_t>& first_days = {});
// The weeks or months of a file that is cut where the run's `days` are, and not where the hours or the list of all
// trading days end one. The prices tell it: a bar closes with the day in front of the next stamp, and the next bar
// opens with the day at its own, although both days count for one week or one month. A file with the clock of a place
// that has a summer time can say so in winter alone, so more than every fourth of these stamps is enough. Or the days
// have their stamps ahead of them, as at 18:00 on the evening before beside 0400-2000: then none counts for the last
// day that the list has in a week, and most weeks close with the day before it all the same.
struct CutWithDays {
    std::vector<int64_t> begins;   // where the first day of each bar begins; empty for any other file
    bool in_last_session = false;  // one opens inside the last session of the bar before, as on a Friday at 13:00
                                   // beside 1500-0500,0845-1345
};
CutWithDays cut_with_days(const std::vector<Bar>& bars, const std::vector<Bar>& opened, CalendarPeriod unit,
                          const Bar* days, std::size_t count, const std::string& tz, const std::string& session);
// The weeks or months of a file that close with trading on a date which the lists in force have as off, each from its
// opening to the end of that trading. By the lists it counts for the next trading date, and the week before is over by
// then. But the exchange can have the date in that week. The prices of `rows` tell it, shorter than a day or of a day:
// such a week closes at the price of the last row on this date, or of the last one up to the `regular` close, and not
// at that of the day before. Where both closed at one price, a week without that date lacks the prices that only this
// one reaches, and where it reaches none, the week waits for it. Of two such dates in a row the later one with that
// price counts. Only rows ahead of the next bar are asked, or ahead of the bar's own stamp if the file stamps each bar
// where it `ended`. In such a file a week can end at its stamp with the night in front of days off, told or not. By the
// rows this night counts for the first date behind them, and by the stamp the week lasts up to there. Null without such
// a week. The last bar on file has no next one, so nothing tells it there.
std::shared_ptr<const SessionDates> late_ends(const std::vector<Bar>& bars, const std::vector<Bar>& opened,
                                              CalendarPeriod unit, bool ended, const FinerBars& rows,
                                              const std::string& tz, const std::string& session,
                                              const std::string& regular);
// The last month of a file that is cut at one time by UTC, from its opening to that cut. The stamps of a winter alone
// can all lie where the hours open, and nothing shows the cut then. But if the clocks change in the last month, it
// goes on for an hour behind the end that the hours give it. Its close tells it: that is the price of the last of the
// `rows` ahead of the cut, and not of the last one ahead of the next month's opening. A file can close its months
// beside their last rows, by a price `step` or, at settlement prices, by far more. The months ahead of this one show
// how far, and the two rows have to lie more than twice as far apart to tell it. Null in any other file.
std::shared_ptr<const SessionDates> last_month_by_utc(const std::vector<Bar>& bars, const std::vector<Bar>& opened,
                                                      const FinerBars& rows, double step, const std::string& tz,
                                                      const std::string& session);
// The bars of a file, each of one `tf`, that go on over the end of their day, week or month on the list into another
// one, as a single bar for an evening, which the list names as a day of its own, and for the day behind it: each from
// its opening to its last price. A day off that the list leaves out can trade all the same, and by the hours it is a
// day of its own. So a bar of a day that opens with it can be such a one, too. The `rows` tell it: such a bar opens
// with the row at its opening and has the volume, the high and the low of all rows up to one on the later day. It can
// close at a price of its own, and that can be the highest or the lowest one. In a file with other volumes only the
// rows of the later day have its high, its low or its close, and one that begins with an evening alone or with such a
// day off is taken for such a bar in doubt. An evening before that has a bar of its own on file leaves none. The rows
// can end ahead of such a bar. Then it lasts up to the end of the next day, week or month on the list, or of the one
// that holds the last row. So does the newest bar on file. With each goes the bar in front of one that opens inside a
// week or a month on the list. Null for none, and without rows shorter than a day.
std::shared_ptr<const SessionDates> periods_over_listed(const std::vector<Bar>& bars,
                                                        const native_calendar::Timeframe& tf, const FinerBars& rows,
                                                        const SessionDates& listed, const std::string& tz,
                                                        const std::string& session);
// The days of a file that share one day on the list, or by the entry for a date, with others: a day off that trades and
// the trading date behind it can be joined there, as in futures, while the file has a bar for each. Each such bar, from
// where the usual hours open its date up to its last row. The bars of such a day that open elsewhere say nothing. Null
// for none, and without `rows` shorter than a day.
std::shared_ptr<const SessionDates> periods_in_joined_days(const std::vector<Bar>& bars, const FinerBars& rows,
                                                           const SessionDates& listed, const SymInfo& symbol);
// The weeks or months on the list, each of a `tf`, that end inside such a bar of a day. They last up to its last price.
std::shared_ptr<const SessionDates> joined_over_listed(const SessionDates& days, const native_calendar::Timeframe& tf,
                                                       const SessionDates& listed, const std::string& tz,
                                                       const std::string& session);
// When the last price of one of the exchange's `days` comes, the one at the place `at`. It has the `stamp` in its file
// and `opens` for the run. The last of the run's `rows` in it tells it. The next day on file can end this one inside
// its session. And a day can go on behind its session, up to the next one, as one that the exchange has joined with a
// holiday. Where the rows go on there, it does so, unless it has the volume, or the high, the low and the close, of its
// own session: then the file lacks the date behind it. `ends`: its end by the stamps on file, if it lasts by them
// (periods_on_file). While no row from behind it is known, it goes on up to that end or to its close by the hours. But
// if it has the volume or these prices of the rows up to the last one, it is over with that row.
int64_t last_of_day(const std::vector<Bar>& days, std::size_t at, int64_t stamp, int64_t opens,
                    std::optional<int64_t> ends, const Bar* rows, std::size_t count, const std::string& tz,
                    const std::string& session);
// Whether the bars of such a file hold most of the date that has their stamps, as those of days that are cut an hour
// behind the opening. The stamp inside a session with the nearest row ahead of it is the cut. Any other one can be that
// of a later first row.
bool hold_dates_of_stamps(const std::vector<Bar>& bars, const FinerBars& rows, const std::string& tz,
                          const std::string& session);
// Whether the weeks or months of a run, `rows` of `unit`, end with days on file that the run counts for the next ones.
// A file that is cut at a midnight inside the hours, as that of UTC, gives one trading date two bars: a short one with
// the date of the Sunday, and Monday's own. The run counts both for Monday's week (TradingPeriod::with_next_session).
// In a file of weeks that is cut alike the week in front ends with the short one. The opening prices tell it: the next
// week opens at the price of Monday's bar then, and not at that of the short one.
bool rows_end_with_short_days(const Bar* rows, std::size_t count, CalendarPeriod unit, const std::vector<Bar>& days,
                              const std::string& tz, const std::string& session);
// The list of all trading days as the exchange's own file of days, weeks or months, `bars`, cuts them. Where the hours
// leave no close between two dates, as 1700-1700 do, the file can end the first one inside the next session, at 18:00
// for example. What trades until then, in `rows`, is of the earlier day. Without such rows and behind the file the list
// says it, but the last day on file still lasts a whole day. A stamp at midnight is only a date and cuts nothing, nor
// does one alone at another time of the day than the bars beside it. But a file can stamp each day with its first row.
// If no row lies between the time at which it has cut the days before and such a stamp, it cuts this day there as well.
// The midnight of another place can lie inside the session, too. If most bars have the first price of their whole day
// there, they cut nothing either. Null where no day is cut, and so on hours with a break.
std::shared_ptr<const SessionDates> days_cut_by_file(const SessionDates& listed, const std::vector<Bar>& bars,
                                                     CalendarPeriod unit, const FinerBars& rows, const std::string& tz,
                                                     const std::string& session);
// When the day is over that trades up to `close` by the list or by the hours: where the file cuts it, if `cut` has it.
int64_t end_on_file(const SessionDates* cut, int64_t close);
// dated_period for the bars of `request`. The exchange's own bars, where they are its periods
// (TimeframeAggregator::own_period), come before the list. Else the list alone says which days a week or a month has.
// If the exchange's file cuts these days (TimeframeAggregator::cut_days), only the two ends of the period move to its
// cuts.
std::optional<SessionPeriod> requested_period(const TimeframeAggregator& request, const SessionDates& listed,
                                              int64_t ms, const native_calendar::Timeframe& tf,
                                              const std::string& tz, const std::string& session,
                                              BarGrid* grid = nullptr);
// The same for a bar of the exchange's own file that counts from `from` (bar_counts_from). The exchange's days can have
// their stamps behind their openings, and what trades ahead of such a stamp lies in the day before. A week or a month
// that is stamped there would count for the one before, and its last price would show too early. So it counts with the
// day on the list that holds `from`, by the last moment of that day. If the daily bars lack that date, it counts with
// the next one on the list that they have in the same week or month. Between two days on the list, as at the last
// close in front of it or on a Monday off that the list leaves out, it counts with the later one, if the list begins a
// week or a month with that day and with the one from which the file's next bar counts. A file can count its weeks by
// the dates of another place, as from Tuesday's session to Monday's, and then each lasts from its stamp to the next
// one. `at` is the place of the bar in the file, `bars`.
std::optional<SessionPeriod> period_on_list(const TimeframeAggregator& request, const SessionDates& listed,
                                            int64_t from, const std::vector<Bar>& bars, std::size_t at,
                                            const native_calendar::Timeframe& tf, const std::string& tz,
                                            const std::string& session);
// The same beside rows of a day, whose stamps can lie beside their sessions as well: each bar has the
// stamp of the row of its own date, a week or a month that of its first date. A bar without such a row
// opens with its session. Empty where every bar keeps its stamp.
// The midnight of another place can date a week or a month, that of the date there on which its first session opens. If
// it lies inside the last session of the week or month before, the bar has the next row, unless a list tells it.
// `with_next_row` gets the openings of these rows, each with the bar's own stamp, which a request goes on to show.
// `rows_end`: the rows came in with the end of each for its stamp and are read at their openings now. A week or a
// month can have come with the stamp of its first day then. Where most stamps of the file show it, since the next day
// lies in the same week or month, each bar opens with the day that ends at its stamp, and not with the next one.
// One of the two files can stamp its days where they end and the other one where they open, without a stamp that tells
// it. Then most bars open at the price of the next row, or a day's of the one before, and not of the row of their date.
// Beside rows at their openings a week or a month at the close of its first day does the latter, too.
// They get the stamps of the rows whose prices they have, and `by_prices` says so: the stamps in the file don't date
// them then. A bar whose date finds no row gets the next one at its price, as beside a Saturday that trades or a day
// off, where nobody has told the run of it.
// `came`: the same rows with the stamps of their own file, also where some have moved to their openings since. Null for
// bars that go by their dates alone. A file in which most bars have the stamp of such a row is cut as the rows are, at
// midnight in UTC for example, or an hour ahead of a close. There each bar opens with the row of its stamp, whatever
// the hours or the lists say: they can count such a stamp for the next day, or open a week with trading on a day off
// that the file has in the week before. A bar without such a row, as that of a month which begins on a Saturday, opens
// with the next row at its price, but one whose stamp lies inside a row goes by its date. Not so where the rows end at
// their stamps, or where the prices show that a bar begins inside such a row, or with the short day in front of it.
std::vector<Bar> stamped_as_rows(const std::vector<Bar>& bars, CalendarPeriod unit, const std::string& tz,
                                 const std::string& session, const SessionDates& days, const Bar* rows, int n,
                                 const std::string& scratch_directory, bool rows_end, bool& by_prices,
                                 std::vector<std::pair<int64_t, int64_t>>& with_next_row, const Bar* came = nullptr);
// Some of the rows of a run: stretches of them, each from its first row up to the one behind its last,
// and how many rows these are.
struct RowStretches {
    std::vector<std::pair<std::size_t, std::size_t>> parts;
    std::size_t count = 0;
    void copy(const Bar* rows, Bar* to) const {
        for (const auto& [from, until] : parts) to = std::copy(rows + from, rows + until, to);
    }
};
// The rows of a run, each `seconds` long and in order, that the hours of its symbol hold, by the question
// that is asked for a requested day (TradingCalendarScope::holds_bar), or its usual hours by the clock on a
// date that has other ones or none. `hours` are the symbol's own, as they are written, and `closing_prints`
// says that the feed has announced its prints (has_print). Empty where these rows are all of them, and on
// hours with a night apart from the day, where every row stays.
std::optional<RowStretches> rows_in_hours(const Bar* rows, std::size_t count, int64_t seconds,
                                          const SymInfo& symbol, const SessionDates& trading_days,
                                          const native_calendar::SessionCalendar& hours, bool closing_prints);
} // namespace internal

} // namespace pineforge
