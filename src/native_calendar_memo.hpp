#pragma once

// Internal: a caller-owned memo of one SessionCalendar's resolved session
// days (the timezone lock profiling). Not a public native API: it lives in src/, and the
// public native_calendar.hpp is unchanged.
//
// Resolving the session day an instant falls in costs a civil conversion of
// the instant and, for up to three candidate open dates, a fresh session day:
// every declared window instance resolved through the zone (mktime under the
// process timezone lock), merged, and copied. A caller that asks about many
// instants of the same few days -- a run's bars, their intervals, their
// session-day facts -- pays that per question. The overloads below answer
// exactly what their memo-free namesakes in native_calendar.hpp answer,
// value for value, and resolve each session day once. Only a memo that was told
// of dates with hours of their own (own_hours) answers otherwise, on those
// dates and where the days beside them end:
//
//   * session_day_from_open is a pure function of the calendar VALUE
//     (parse_session is its only constructor) and the open date, so its
//     results are kept in a direct-mapped table keyed by the date's day
//     number and handed out by address, never copied;
//   * the containing-day lookup keeps the memo-free algorithm itself: the
//     instant's local civil date, then the open dates on it, the day before
//     and the day after, first holding day wins. The local date is integer
//     arithmetic for a UTC calendar and one localtime per new whole second
//     otherwise, kept for the last few seconds asked. It is NOT short-cut by
//     "the last day resolved holds this instant": where the cycles do not
//     tile (America/Sitka and America/Juneau in October 1867 under a
//     "2330-2300" session, measured on macOS) that shortcut answers another
//     session day than the memo-free lookup does. A zoned calendar's lookup
//     is short-cut in one case only, a cycle the zone CERTIFIES
//     (cycle_certificate below): there the algorithm finds that cycle's day
//     for every instant of it and no other, so once it has found it the memo
//     answers a later instant of the cycle with that day and reads no local
//     date for it;
//   * an interval is a pure function of the calendar value, the instant and
//     each timeframe's unit and count, so the last few answered are kept, each
//     with the bars of the same length that follow it without a break
//     (IntervalStretch below): theirs is the same answer moved on by whole
//     lengths. A stretch ends with the traded span, the session day, the
//     group of windows that counts the bars and the clock's offset, and an
//     instant whose cycle isn't certified has none;
//   * whether the calendar is valid, and whether its zone is UTC, is decided
//     once per memo.
//
// All of it rests on the resolution being a function of its inputs, which
// the memo-free calendar assumes too. It is, except where glibc's mktime
// resolves a civil time inside a fold that keeps tm_isdst: glibc starts from
// the previous call's offset, so there the memo-free answer itself depends on
// what was asked before (America/Sitka 1867-10-18, Pacific/Kwajalein
// 1969-09-30), and a memo keeps the first.
//
// A memo serves one calendar value. The caller invokes reset() whenever the
// calendar it passes is rebuilt or reassigned; a memo handed a calendar at
// another address forgets everything first (the address is identity only,
// never dereferenced). It holds a bounded number of days (kDayCapacity),
// intervals and civil dates, and is not thread-safe: one owner, one thread,
// like the calendar value it serves.
//
// What it owns does not depend on what it was asked. The
// day slots are direct-mapped by the open date's day number: a day asked after
// kDayCapacity others replaces the one in its slot and is resolved again if it
// is asked again. That moves no answer. A lookup reads a day by address and
// copies what it keeps before it reads another, so none waits on a day being
// held, and a resolution is a function of the calendar value and the open date
// (up to the glibc fold above, where the memo keeps the first answer and a day
// evicted takes the one it resolves again). Every slot's span buffer is
// reserved once, when the memo binds its calendar, to the most spans a session
// day of that calendar has (session_day_span_bound), and is only assigned into
// after: the heap is the same after the first lookup as after the millionth,
// whatever days they asked (retained_days, retained_span_capacity).

#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/native_rows.hpp>
#include <optional>
#include <utility>
#include <vector>

namespace pineforge::native_calendar {
inline namespace native_calendar_v2 {

// Borrow the parsed calendar for repeated reads on the calling thread.
const SessionCalendar* kept_calendar(std::string_view session, std::string_view timezone);
// Lend an owner's binding to the existing calendar helpers for this
// call. Only views of the owner's actual strings can use the binding.
class CalendarUse {
public:
    CalendarUse(internal::CalendarBinding&, const std::string& session,
                const std::string& zone) noexcept;
    ~CalendarUse();
    CalendarUse(const CalendarUse&) = delete;
    CalendarUse& operator=(const CalendarUse&) = delete;
    static internal::CalendarBinding* for_zone(std::string_view) noexcept;
private:
    friend const SessionCalendar* kept_calendar(std::string_view, std::string_view);
    CalendarUse* previous_;
    internal::CalendarBinding& binding_;
    std::string_view session_, zone_;
};
std::size_t interval_day_bytes(const SessionCalendar&);
std::size_t argument_window_bytes(const std::string&, const std::string&, std::int64_t);

// The same window tokens serve strict calendars and callers that also
// accept overflowing clocks or ignore an unreadable entry.
struct WindowText {
    struct Range {
        int open, close, anchor, extended_open, extended_close;
        char separator;
        int start_day_offset, end_day_offset;
    };
    detail::NativeRows<Range> windows{CacheDefaults::NativeWindows{}.calendar_window_bytes, {}, {}};
    std::uint8_t mask = 0;
    std::string invalid_entry;
};
bool read_windows(std::string_view text, WindowText& result);
// The same hours with a U where a comma joins two windows on one grid.
std::string joined_windows(std::string hours);

// One trading date that a calendar with several entries lists. Its first open
// and last close are minutes since 1970 on the exchange clock. The next listed
// date's opening bounds the close.
struct ListedDay {
    const SessionCalendar* hours = nullptr;
    int64_t date = 0, opens = 0, closes = 0;

    // The first window can open on an earlier date. A window that starts
    // before it on the clock opens on the trading date itself.
    int64_t open_of(const SessionWindow& window) const noexcept {
        const int start = window.start_minutes(), origin = hours->origin_minutes();
        return (start < origin ? date * 1440 : opens - origin) + start;
    }
};
// The first listed date from `date` on, and the last one before it.
std::optional<ListedDay> listed_from(const SessionCalendar& calendar, int64_t date);
std::optional<ListedDay> listed_before(const SessionCalendar& calendar, int64_t date);

// The listed date whose session opened last, for a calendar with several
// entries: the one place that says which entry gives an instant its hours.
// The answer holds from its opening up to the next one. Before the first
// opening the hours are closed and the date is the civil one. Inside a run
// an answer is kept, so each opening costs one search.
struct OpenedDay : ListedDay { int64_t from_ms = 0, until_ms = 0; };
OpenedDay opened_day(const SessionCalendar& calendar, int64_t ms);

// A window that names no days trades on any date. Its default week only
// leaves dates out of the list. The unlisted date whose window holds `ms`,
// when no listed session does. None for a calendar with one entry.
std::optional<ListedDay> day_at_hand(const SessionCalendar& calendar, int64_t ms);

// The hours in force, and up to when: the next opening ends them.
const SessionCalendar& schedule_at(const SessionCalendar& calendar, int64_t ms);
const SessionCalendar& schedule_at(const SessionCalendar& calendar, int64_t ms, int64_t& until);
// The first instant at which this offset may change. No proven
// interval means the caller must use the ordinary lookup again.
int64_t offset_until(const SessionCalendar&, int64_t ms) noexcept;

// Whether the weekday mask tests the opening date of each window. Hours with a
// break do, if they name days or a comma splits them.
bool masks_window_opens(const SessionCalendar& hours);
// Hours split by a comma that name no days and open on the evening before the
// trading date. The default week gives trading dates, not openings: Friday's
// and Sunday's evenings are both in the session, and both belong to Monday.
bool opens_both_evenings(const SessionCalendar& hours);
// Borrow the thread's cached calendar for multiple windows with a restricted weekday mask, else null.
const SessionCalendar* window_mask_calendar(std::string_view session, std::string_view timezone,
                                            int64_t ms);

// Civil days from the date a cycle opens on to the date that all its windows
// count from: one for "1830F-2130F", which is the evening before its trading date.
inline int named_date_ahead(const SessionCalendar& calendar) noexcept {
    if (calendar.windows().empty()) return 0;
    int days = std::numeric_limits<int>::max();
    for (const auto& w : calendar.windows())
        days = std::min(days, (w.start_minutes() < calendar.origin_minutes()) - w.start_day_offset());
    return days;
}

// Whether the trading date can follow the date a cycle opens on: a window
// extends onto the next civil date, or all of them count from a later one.
inline bool extends_past_midnight(const SessionCalendar& calendar) noexcept {
    for (const auto& w : calendar.windows())
        if (w.start_minutes() < calendar.origin_minutes() || (w.wraps() && w.end_minutes() != 0) ||
            (w.full_day() && w.start_minutes() != 0))
            return true;
    return named_date_ahead(calendar) > 0;
}

// Whether a night before a break opens on the listed trading date before its own.
inline bool splits_overnight(const SessionCalendar& hours) {
    return masks_window_opens(hours) && extends_past_midnight(hours);
}

// The window that opens the first day part: the earliest one that starts after
// midnight and behind a break. All that trades before it in the session day is
// the night, in one part or in several, over midnight or not. It belongs to the
// trading date of that day part, however many parts follow. Null without a night.
const SessionWindow* first_day_part(const SessionCalendar& hours);
// From this minute on a window of a symbol's hours is the night in front of the
// first day part. It opens ahead of its trading date, also where it ends before
// midnight. In an argument each window counts from its own date, in any order.
inline int night_from(const SessionCalendar& hours) {
    return first_day_part(hours) ? hours.origin_minutes() : 24 * 60;
}
// The day a window opens on, counted from its trading date.
inline int opening_day(int day_offset, int start, int night) noexcept {
    return start < night ? day_offset : std::min(day_offset, -1);
}

// The interval `by` ms further on, for a bar with the same shape.
inline NativeInterval interval_moved(const NativeInterval& bar, std::int64_t by) noexcept {
    return {bar.open_ms + by, bar.eligible_open_ms + by, bar.last_traded_close_ms + by,
            bar.next_period_open_ms + by, bar.next_input_open_ms + by};
}

// Bars that follow each other without a break, each one traded from its open to
// the next one's, answered at once: the next one opens `length_ms` later.
// Without a length it is one bar that stands alone, of any shape. It holds the
// instants from `from_ms` through `through_ms`; an empty one holds none.
struct IntervalStretch {
    NativeInterval interval{};  // one of the bars
    std::int64_t from_ms = 0, through_ms = -1;
    std::int64_t length_ms = 0;
    std::int64_t ahead_ms = 0;  // from its open to that of the bar asked for last

    bool holds(std::int64_t ms) const noexcept { return from_ms <= ms && ms <= through_ms; }
    // The bar of an instant it holds, mostly the one asked for last or the one
    // behind it. Its times are worked out from the open alone: five times moved
    // on in memory and copied at once would hold the copy up.
    [[gnu::always_inline]] NativeInterval at(std::int64_t ms) noexcept {
        if (length_ms <= 0) return interval;
        std::int64_t open = interval.open_ms + ahead_ms;
        const std::int64_t behind = ms - open;
        if (behind < 0 || behind >= length_ms) {
            const std::int64_t by = behind == length_ms ? behind : bars_to(behind);
            ahead_ms += by;
            open += by;
        }
        const std::int64_t end = open + length_ms;
        return {open, open, end, end, end};
    }

private:
    // From one bar's open to that of the bar `behind` ms further on, before it or
    // behind it: whole bars.
    [[gnu::noinline]] std::int64_t bars_to(std::int64_t behind) const noexcept {
        const std::int64_t by = behind / length_ms * length_ms;
        return by > behind ? by - length_ms : by;
    }
};

class SessionDayMemo {
public:
    // Defined in native_calendar.cpp, the only translation unit that reads it.
    struct State;

    // The session days the memo keeps at once.
    static constexpr std::size_t kDayCapacity = 64;

    SessionDayMemo() noexcept;
    ~SessionDayMemo();
    SessionDayMemo(SessionDayMemo&&) noexcept;
    SessionDayMemo& operator=(SessionDayMemo&&) noexcept;
    SessionDayMemo(const SessionDayMemo&) = delete;
    SessionDayMemo& operator=(const SessionDayMemo&) = delete;

    // Forget every resolved day. Call it whenever the calendar this memo
    // serves is rebuilt.
    void reset() noexcept;

    // Dates with hours of their own, up to the next reset(). Such a date opens,
    // trades and closes by its row, and counts its bars from its own opening,
    // as if the calendar's text listed it; the day before it lasts until then.
    // A text that lists dates itself takes none. With `beside` these days also
    // trade by the usual hours, for the bars that came beside their own: such a
    // bar belongs to a cell of the same grid, and the last cell before the close
    // still ends there.
    void own_hours(const SessionCalendar& calendar, const SessionCorrections& dates, bool beside = false);
    bool has_own_hours() const noexcept;

    // The memo's state for `calendar`, created on first use; a calendar at
    // another address than the last one's resets it first.
    State& state(const SessionCalendar& calendar) {
        if (state_ && calendar_ == &calendar) return *state_;
        return bind(calendar);
    }

    // How many intervals the memo has resolved since it last bound a calendar
    // or was reset, as opposed to answered from the last few it holds: a cost
    // reading, derived like everything else here and folded nowhere. A stretch
    // counts once, together with the look at its last bar.
    std::uint64_t interval_resolutions() const noexcept;
    // How many times, since then, it read libc's local time for its calendar's
    // zone. The same kind of cost reading.
    std::uint64_t libc_local_reads() const noexcept;
    // How many session days it has resolved since then, as opposed to answered
    // from the days it keeps: a day asked again after kDayCapacity others is
    // resolved again. The same kind of cost reading.
    std::uint64_t day_resolutions() const noexcept;
    // Its footprint, for the tests that pin it: how many of its day slots hold
    // an answer now (a day, or that the calendar has none), and the capacity,
    // in spans, of their buffers together. The first never passes
    // kDayCapacity; the second is reserved when the calendar is bound and does
    // not move after it. Both are 0 for a memo that has bound no calendar.
    std::size_t retained_days() const noexcept;
    std::size_t retained_span_capacity() const noexcept;

private:
    State& bind(const SessionCalendar& calendar);

    // Identity only, never dereferenced: the calendar the state belongs to.
    const SessionCalendar* calendar_ = nullptr;
    std::unique_ptr<State> state_;
};

// The memo owned by the matching window_mask_calendar cache entry.
SessionDayMemo& window_calendar_memo(const SessionCalendar& calendar);

// An upper bound on the spans of one session day of `calendar`, a function of
// the calendar value alone: a day merges at most one span per declared window
// for each of the three civil dates its cycle reads (the date before the open
// date, the open date and the date after), or is the one span of an all-day
// calendar, and merging and resolving never add one. 0 for a calendar that is
// not valid, which resolves no day. The memo reserves it in every day slot, and
// the consumer in every certified cycle it keeps.
std::size_t session_day_span_bound(const SessionCalendar& calendar) noexcept;

// interval_containing(calendar, script_tf, input_tf, ms) with the caller's count
// of weeks. The public function counts them from 1969-12-29.
std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms,
                                                  internal::WeekCount weeks);

// Value for value what interval_containing(calendar, script_tf, input_tf, ms)
// answers.
std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms,
                                                  SessionDayMemo& memo);

// The same with the bar's own timeframe as the input.
std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& tf,
                                                  int64_t ms,
                                                  SessionDayMemo& memo);

// The stretch that the question above is answered from, with the bar of `ms`
// as its `interval`: for every instant it holds, at() gives what
// interval_containing(calendar, script_tf, input_tf, instant) answers. None
// where the calendar has no interval.
std::optional<IntervalStretch> interval_stretch(const SessionCalendar& calendar,
                                                const Timeframe& script_tf,
                                                const Timeframe& input_tf,
                                                int64_t ms,
                                                SessionDayMemo& memo);

// interval_containing between the bounds that a host supplies.
std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms,
                                                  const PeriodBounds& partition,
                                                  SessionDayMemo& memo);

// The week or month of `count` in which the day with this trading date counts:
// the period interval_containing tells for that day.
std::optional<internal::TradingPeriod> period_of_day(const SessionCalendar& calendar,
                                                     TimeframeUnit unit, int count,
                                                     int64_t trading_date,
                                                     internal::WeekCount weeks,
                                                     SessionDayMemo& memo);

// A smaller bar belongs to the interval holding its last traded instant.
inline auto lower_owner(const SessionCalendar& calendar, const Timeframe& parent,
                        const NativeInterval& slot, SessionDayMemo& memo) {
    return interval_containing(calendar, parent, slot.last_traded_close_ms - 1, memo);
}

inline bool can_straddle(const Timeframe& input, const Timeframe& chart) {
    return input.is_fixed() && chart.is_fixed()
        && compatibility(input, chart).pairing == TimeframePairing::IndivisibleFixed;
}

// Aligned input opens already identify their chart interval. When the
// clocks do not divide, use the same owner as the smaller bar's walk.
inline auto chart_for_input(const SessionCalendar& calendar, const Timeframe& chart,
                            const Timeframe& input, int64_t stamp, SessionDayMemo& memo) {
    if (can_straddle(input, chart)) {
        const auto cell = interval_containing(calendar, input, stamp, memo);
        if (cell && cell->last_traded_close_ms > cell->eligible_open_ms)
            return lower_owner(calendar, chart, *cell, memo);
    }
    return interval_containing(calendar, chart, stamp, memo);
}

// A crossing bar starts before the boundary but trades into its new owner.
inline int64_t lower_cut(const SessionCalendar& calendar, const Timeframe& parent,
                         const Timeframe& input, int64_t boundary, SessionDayMemo& memo) {
    if (!can_straddle(input, parent)) return boundary;
    const auto cell = interval_containing(calendar, input, boundary, memo);
    if (!cell || cell->eligible_open_ms >= boundary || cell->last_traded_close_ms <= boundary)
        return boundary;
    const auto owner = lower_owner(calendar, parent, *cell, memo);
    return owner && owner->open_ms >= boundary ? cell->eligible_open_ms : boundary;
}

// Value for value what session_day_at(calendar, ms) answers.
std::optional<NativeSessionDay> session_day_at(const SessionCalendar& calendar,
                                               int64_t ms,
                                               SessionDayMemo& memo);

// Whether trading in a chart bar ends with `input`, the last one it gets.
// `print` is the time of an input that is the bar's only one.
inline bool trading_ends_with(const SessionCalendar& calendar, const NativeInterval& script,
                              const NativeInterval& input, std::optional<int64_t> print,
                              SessionDayMemo& memo) {
    // A nominally unfinished bucket can be complete at the calendar's final
    // traded input. Its last contributor reaches the script interval's
    // last-traded close; a feed that merely stops mid-interval does not.
    if (script.last_traded_close_ms > script.eligible_open_ms)
        return input.last_traded_close_ms >= script.last_traded_close_ms;

    // A closing print can open a bucket with no traded time. Only the
    // print at the final span end qualifies, not a break or a later label.
    if (script.last_traded_close_ms != script.eligible_open_ms || print != script.open_ms) return false;
    const auto day = session_day_at(calendar, script.open_ms, memo);
    return day && day->holds(script.open_ms) && !day->spans.empty()
        && day->spans.back().second == script.open_ms;
}

// Whether the market's own days leave no trading in a chart bar behind `input`,
// the last one it gets. Asked while a TradingCalendarScope of those days is in
// force; `dates` is its list of all trading days.
inline bool ends_by_listed_days(const SessionDates& dates, const std::string& tz,
                                const std::string& session, const std::string& chart_tf,
                                const NativeInterval& bar, const NativeInterval& input) {
    const auto traded_until = input.last_traded_close_ms;
    // The list must extend past the input: running out of dates does not
    // show that the rest of the bar was closed.
    const auto next = std::upper_bound(dates.begin(), dates.end(), traded_until,
        [](std::int64_t at, const auto& day) { return at < day.second; });
    if (next != dates.end() && next->first >= bar.next_period_open_ms) return true;
    auto close = internal::TradingPeriod::dated_close(
        input.open_ms, bar.next_period_open_ms, tz, session);
    if (!close)
        close = internal::TradingCalendarScope::listed_close(input.open_ms, chart_tf, tz, session);
    return close && traded_until >= *close;
}

// Value for value what session_day_ordinal(calendar, ms) answers.
std::optional<int64_t> session_day_ordinal(const SessionCalendar& calendar, int64_t ms,
                                           SessionDayMemo& memo);

// Value for value what in_session(calendar, ms) answers. When the answer is yes
// for every instant from one to another around `ms`, *window gets the two.
bool in_session(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo,
                std::pair<int64_t, int64_t>* window = nullptr);

// Whether the usual hours trade at `ms` in a run that gives some dates hours of
// their own (own_hours). Beside a date's own hours no bar is due by the usual
// ones, but one that comes is taken.
bool trades_beside_own_hours(const SessionCalendar& calendar, int64_t ms, const SessionDayMemo& memo);

// A night beside a weekend, in hours that leave open which of the two trades
// (opens_both_evenings). Both belong to the trading date `date`: `sunday` is the
// one on the evening before it, the other opens on Friday.
struct WeekendNight {
    int64_t open_ms, close_ms;
    int64_t date;
    bool sunday;
};
// The one that holds `ms`. None on any other day or in other hours.
std::optional<WeekendNight> weekend_night(const SessionCalendar& calendar,
                                          int64_t ms, SessionDayMemo& memo);
// Which of the two opens `bar`, a day, a week or a month of the calendar, its first
// input says: Friday's only with an input before Sunday's begins, else Sunday's.
// `first` is the time of that input. A bar that has `begun` keeps the opening it has.
// True where `first` moved it.
bool open_with_input(const SessionCalendar& calendar, const NativeInterval* begun, int64_t first,
                     NativeInterval& bar, SessionDayMemo& memo);
// The caller of a live run has said nothing about the time without a bar.
inline constexpr int64_t kNothingSaid = std::numeric_limits<int64_t>::min();
// `expected` is the slot after the bar at `previous`, `at` the bar that came: the
// first slot from `expected` on that is due, or that lacks its bar (closed_until).
// Here and below nothing traded before `quiet`: no slot that opened earlier lacks a bar.
int64_t next_open_with_bars(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input_tf,
                            int64_t expected, int64_t previous, int64_t at, SessionDayMemo& memo,
                            int64_t quiet = kNothingSaid);
// The same as trading_ends_with above, by the hours and by the days that `symbol`
// lists: a day off, or a date with hours of its own.
bool trading_ends_with(const SessionCalendar& calendar, const SymInfo& symbol, const NativeInterval& script,
                       const NativeInterval& input, std::optional<int64_t> print, SessionDayMemo& memo);

// Whether smaller bars make chart bars of several days. The first days of such a
// bar can be without trading.
inline bool joins_days(const Timeframe& input, const Timeframe& chart) {
    return chart.is_calendar() && (chart.unit() != TimeframeUnit::Day || chart.count() > 1)
        && compatibility(input, chart).pairing != TimeframePairing::Passthrough;
}
// The time that such a bar shows: the opening of its first day that trades, by the
// hours and by the days that `symbol` lists, or null. `first` is the time of its
// first input. Where that one comes before such a day, the calendar's opening stays.
int64_t first_day_open(const SessionCalendar& calendar, const SymInfo* symbol,
                       const NativeInterval& bar, int64_t first);
// Whether trading ends at `ms` itself, by the hours and by the dates that the run lists. A
// feed's closing print lies there.
bool trading_ends_at(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms, SessionDayMemo& memo);
// Whether by the same word the trading of `bar`, a chart's, is over at `told`, the time that a live
// run has been told. trading_ends_with knows the last input of the bar; here more can still come,
// such as an evening beside a day off. What lies behind the end until the next bar opens is closed
// time. Trading on a listed day off ends by the hours alone.
bool trading_over(const SessionCalendar& calendar, const SymInfo& symbol, const NativeInterval& bar,
                  int64_t told, SessionDayMemo& memo);

// Whether `calendar`'s zone is UTC, as the memo decided once for it and the
// memo-free calendar decides at every resolution. A UTC calendar is integer
// arithmetic throughout (no libc zone, no mktime): its session days are the
// fixed daily cycles [date + origin, next date + origin), which tile time, so
// every instant it can represent has one session day, and every lookup finds it.
bool utc_calendar(const SessionCalendar& calendar, SessionDayMemo& memo);

// The session day holding `ms` as this memo's lookups resolve it -- its cycle
// [origin_ms, next_origin_ms), the ordinal its instants key to and its
// in-session spans -- when that cycle is CERTIFIED: every lookup of every
// instant of the trading cycle (session_day_at, in_session) is this day, no
// other trading day holds any instant, and the calendar resolves every civil
// time within 22 days of it the same way whatever it was asked before. A UTC
// or fixed-offset zone certifies every cycle; a TZif zone under glibc or macOS, every cycle whose
// reach its table covers with transitions that are small, far apart and never
// a backward move that keeps the daylight-saving flag, each read back from
// libc (native_calendar.cpp, "Certified session-day cycles"). nullopt
// otherwise -- the zone alone decided that, and nothing was resolved -- and
// when no session day holds `ms`. A grid lead relative to the stamp still
// uses exact lookup.
struct CycleCertificate {
    int64_t origin_ms = 0;
    int64_t next_origin_ms = 0;
    int64_t ordinal = 0;
    bool moved = false;  // a date with hours of its own (own_hours) sets it, or an edge of it
    std::vector<std::pair<int64_t, int64_t>> spans;
};
std::optional<CycleCertificate> cycle_certificate(const SessionCalendar& calendar,
                                                  int64_t ms,
                                                  SessionDayMemo& memo);

// The bucket interval_containing divides a session day into for the fixed
// timeframe `tf`, in ms; 0 for a timeframe that is not valid or not fixed.
int64_t fixed_bucket_ms(const Timeframe& tf);

// Extra day edges where clipping the first fixed cell at the stamp leaves
// adjacent chart opens less than one chart width apart.
struct ClippedDayEdges { bool opens = false, closes = false; };
ClippedDayEdges clipped_day_edges(const SessionCalendar& calendar, const Timeframe& tf,
                                  int64_t chart_open, SessionDayMemo& memo);

// The same hours open on every day: where their parts and breaks lie on a date
// that their days leave out. The memo keeps them, with a memo of their own,
// from the first question on.
struct AnyDayHours {
    const SessionCalendar& calendar;
    SessionDayMemo& memo;
};
AnyDayHours hours_on_any_day(const SessionCalendar& calendar, SessionDayMemo& memo);

// Whether a bar labelled `next` is due after the slot opening at `previous`
// when the hours name no days. They mean Monday to Friday, but a feed can hold
// weekend bars, and a stream takes them: the next slot of the same hours open
// on every day, or the first slot of a later day while no slot of Monday to
// Friday was left out before it. False between two bars the calendar itself
// trades, and always for hours that name their days. The memo keeps the opened
// calendar, with a memo of its own, from the first bar that needs it: no later
// bar copies one, and nothing else adds to its heap after the first lookup.
bool follows_on_any_day(const SessionCalendar& calendar, const Timeframe& tf,
                        int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet = kNothingSaid);

// The whole question a stream asks its calendar, in its warmup, for each live
// bar and for a runner alike: is `next` the calendar's own next open after the
// slot at `previous`, or due on any day? A slot that opens before it trades has
// two labels, and `next` can be either. A bar within the day can also lie beside
// a date's own hours (trades_beside_own_hours), if none is missing before it. The
// next bar of days, weeks or months lies in the next period that has a trading
// day, and opens with one of its days. Behind a month whose label opens no day
// the next one can have any label. Days and weeks with such labels have a grid
// of fixed steps: the answer is no.
bool follows_without_gap(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                         int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet = kNothingSaid);
// And of a feed that sends closing prints: is `next` the close itself, with no bar missing before it?
bool closing_print_follows(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                           int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet = kNothingSaid);

// The instant that a feed's bar labelled `ms` is read at. A bar of days, weeks or
// months can have the usual opening of a date with hours of its own (own_hours): it
// means that date, which begins with its own opening. Any other label is itself.
int64_t named_opening(const SessionCalendar& calendar, const Timeframe& tf, int64_t ms, SessionDayMemo& memo);

// Whether a trading day opens at `ms`, by the usual hours, by those of its date or
// as the run lists it. A feed labels the bar of that day so, and the bar of a longer
// period whose days before it had no trading.
bool opens_a_day(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms, SessionDayMemo& memo);

// The slot of a feed's bar labelled `ms`. For days, weeks and months a label that
// opens no day belongs to the first trading after it.
std::optional<NativeInterval> labelled_period(const SessionCalendar& calendar, const Timeframe& tf, int64_t ms,
                                              SessionDayMemo& memo);

// No bar came at `ms`, between those at `previous` and `at`. Up to when none is
// due, or nothing when one is missing. The calendar has the hours of `symbol`,
// which can list dates besides: no bar is due on a day off, or outside the hours
// that a date has of its own. Beside a day off, listed or of the weekend, an
// evening without a single bar was closed.
std::optional<int64_t> closed_until(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms,
                                    int64_t previous, int64_t at, SessionDayMemo& memo);

// The first bar that is missing between those at `previous` and `next`, if one is.
std::optional<int64_t> missing_bar(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                                   int64_t previous, int64_t next, SessionDayMemo& memo,
                                   int64_t quiet = kNothingSaid);

// The refusal of a gap: its `words`, then when the first `missing` bar opens by the
// clock of the exchange, and the fields of a run that list a day off or a short day.
// Where the hours end within that bar, it also says how to write them if trading ends
// with the bar before. Only a `live` run can be told that the market was closed.
std::string gap_text(const char* words, const SessionCalendar& calendar, const Timeframe& tf,
                     std::optional<int64_t> missing, SessionDayMemo& memo, bool live = true);

}  // inline namespace native_calendar_v2
}  // namespace pineforge::native_calendar

namespace pineforge {
inline namespace native_run_spec_v4 { struct NativeRunSpec; }
inline namespace native_driver_v5 {

// The text of a gap in the warmup of a run, between its bars at `previous` and `next`.
std::string warmup_gap_text(const char* words, const NativeRunSpec& spec, int64_t previous, int64_t next);

}  // inline namespace native_driver_v5
}  // namespace pineforge
