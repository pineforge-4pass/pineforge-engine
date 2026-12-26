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
// The text of the hours that a run gives to `date` alone, as kept_calendar has to read it. Several
// windows without named days, as in 1500-0500,0845-1345, keep to Monday to Friday everywhere else.
// Here the date is named, a Saturday too, and one window trades on any date already.
const std::string& hours_of_date(const std::string& text, int64_t date);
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
    bool night_behind = false;  // the text has its day first, and the windows its night
};
// The windows in the order of the text, but a part over midnight in front of the day it ends on.
bool read_windows(std::string_view text, WindowText& result);
// The same hours with a U where a comma joins two windows on one grid.
std::string joined_windows(std::string hours);
// Whether an entry of these hours is written with its night behind its day.
bool night_written_last(std::string_view hours);
// What a run says once where dates are told beside such hours, of the chart's symbol or of a requested one, and the
// arguments of that warning. None without a date, or where the night is written first.
inline constexpr char kDatesByDaySession[] = "dates_named_by_day_session";
std::optional<std::string> dates_by_day_session(const std::string& hours, const SessionHolidays& off,
                                                const SessionCorrections& own);
// What a run says once where its hours are cut at midnight, as in 0000-0500,0845-1345,1500-0000 or, with the day first,
// 0845-1345,1500-0000,0000-0500, and the arguments of that warning. `other` is the requested symbol that has them, or
// empty for the run's own. None where the hours say themselves to which day an evening belongs, where the market never
// rests between two parts, and on a `kind` of symbol whose day can end at midnight.
inline constexpr char kCutAtMidnight[] = "session_cut_at_midnight";
std::optional<std::string> cut_at_midnight(const std::string& hours, std::string_view kind,
                                           const std::string& other = {});
// The first entry between the marks # and | that can't be read, as it is written, its date with it.
// parse_session closes the days of such an entry without a word, and a script's own text keeps that.
// A run refuses it in its hours.
std::optional<std::string_view> unreadable_entry(std::string_view hours);

// One trading date that a calendar with several entries lists. Its first open
// and last close are minutes since 1970 on the exchange clock. The next listed
// date's opening bounds the close.
struct ListedDay {
    const SessionCalendar* hours = nullptr;
    int64_t date = 0, opens = 0, closes = 0;
    // Two of its parts trade at one time of the clock, as those of a Monday that trades on Saturday, too. So
    // the time of the day alone doesn't say which of them it is: piece_at does.
    bool parts_meet = false;

    // The first window can open on an earlier date. A window that starts
    // before it on the clock opens on the trading date itself. Where parts
    // meet, each opens on the day that it names.
    int64_t open_of(const SessionWindow& window) const noexcept {
        const int start = window.start_minutes(), origin = hours->origin_minutes();
        if (parts_meet) return (date + window.start_day_offset()) * 1440 + start;
        return (start < origin ? date * 1440 : opens - origin) + start;
    }
};
// What trades between two commas on a day whose parts meet, as the list of trading days (trading_day.hpp)
// has it. Its bars are counted from `counted_from`, and `next` is where the piece behind it opens. In ms.
struct DayPiece {
    int64_t opens, counted_from, closes, late_until, next;
    bool first;  // the day opens with it
};
// The piece that has opened last by `ms`. None on any other day, and none where a U or an S joins it to another one.
std::optional<DayPiece> piece_at(const SessionCalendar& calendar, const ListedDay& day, int64_t ms);
// The same by all that the run in force knows of its dates, such as hours of a date's own.
std::optional<DayPiece> piece_in_force(int64_t ms, const std::string& tz, const std::string& hours);
// The first listed date from `date` on, and the last one before it.
std::optional<ListedDay> listed_from(const SessionCalendar& calendar, int64_t date);
std::optional<ListedDay> listed_before(const SessionCalendar& calendar, int64_t date);
// The same two dates by the entries alone, for the list of trading days, which can't ask for a day here.
std::optional<int64_t> named_date_from(const SessionCalendar& calendar, int64_t date);
std::optional<int64_t> named_date_before(const SessionCalendar& calendar, int64_t date);

// The listed date whose session opened last, for a calendar with several
// entries: the one place that says which entry gives an instant its hours.
// The answer holds from its opening up to the next one. Before the first
// opening the hours are closed and the date is the civil one. Inside a run
// an answer is kept, so each opening costs one search.
struct OpenedDay : ListedDay { int64_t from_ms = 0, until_ms = 0; };
OpenedDay opened_day(const SessionCalendar& calendar, int64_t ms);
// The same for a row on any date. One that the hours leave out, such as a
// Saturday, is a day by the clock there, and the first entry of its time has
// it, unless the hours name each date themselves (names_each_date).
OpenedDay opened_on_any_date(const SessionCalendar& calendar, int64_t ms);
std::optional<ListedDay> listed_on_any_date(const SessionCalendar& calendar, int64_t date);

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
// Whether the hours leave no close between two days, as 1700-1700 does: a day ends where the next one
// opens. Days that they leave out, such as a weekend, change nothing about it. Hours that name no
// window at all, such as 24x7, are not meant.
bool fills_the_day(const SessionCalendar& hours);
// Whether the market trades around the clock on every day, as 24x7 does. All other hours close at least once a week.
inline bool never_closes(const SessionCalendar& hours) {
    return !hours.dated() && hours.trading_days() == 0xFE && (hours.all_day() || fills_the_day(hours));
}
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

// Whether each window lies on the civil date for which it trades. Hours of several
// entries have no one answer.
inline bool within_one_date(const SessionCalendar& hours) noexcept {
    return !hours.dated() && !extends_past_midnight(hours);
}
// Whether it is so by one entry or by each of several, such as 0900-1500:3456|0900-1300:2.
inline bool each_within_one_date(const SessionCalendar& hours) {
    return hours.every_schedule([](const SessionCalendar& entry) { return !extends_past_midnight(entry); });
}
// Whether they say themselves which dates trade: several entries of which one opens ahead of its date. By any other
// ones a row shows it, too, as on a Saturday that they leave out.
inline bool names_each_date(const SessionCalendar& hours) { return hours.dated() && !each_within_one_date(hours); }

// Whether a night before a break opens on the listed trading date before its own.
inline bool splits_overnight(const SessionCalendar& hours) {
    return masks_window_opens(hours) && extends_past_midnight(hours);
}
// Whether one entry of these hours has such a night. There a row outside the hours can tell for which
// trading date a night counts (two_leg_trading_day_stamps).
inline bool has_split_night(const SessionCalendar& hours) {
    return !hours.every_schedule([](const SessionCalendar& entry) { return !splits_overnight(entry); });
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
    // With `beside` these days also trade by the usual hours, for the bars that
    // came beside their own: such a bar belongs to a cell of the same grid, and
    // the last cell before the close still ends there. Hours of several entries
    // take `trading_days` as well, the list of all trading days, which lives as
    // long as the memo: a date that it has is a day, and one that it leaves out
    // is none.
    void own_hours(const SessionCalendar& calendar, const SessionCorrections& dates, bool beside = false,
                   const SessionDates* trading_days = nullptr);
    bool has_own_hours() const noexcept;

    // The memo's state for `calendar`, created on first use; a calendar at
    // another address than the last one's resets it first. Only a copy of the
    // calendar that lives beside the memo has its state.
    State& state(const SessionCalendar& calendar) {
        if (state_ && calendar_ == &calendar) return *state_;
        return state_elsewhere(calendar);
    }
    // For an owner that keeps `own` as long as the memo.
    void live_beside(const SessionCalendar& own);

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
    State& state_elsewhere(const SessionCalendar& calendar);

    // The calendar the state belongs to. It can be gone by now, so its address
    // alone counts, unless it lives beside the memo.
    const SessionCalendar* calendar_ = nullptr;
    std::unique_ptr<State> state_;
};

// The memo owned by the matching window_mask_calendar cache entry. It answers
// for every copy of that entry's calendar, `calendar` among them.
SessionDayMemo& window_calendar_memo(const SessionCalendar& calendar);

// What the hours alone say of the stamp of a daily bar: where the usual day opens that holds it, an instant of the
// day for which the bar stands, where that day and its week open and close on a chart, and the session with which the
// bar of a date without trading goes on. It follows from the weekdays and the wall clock, so what keep_day_edge was
// told for the same time of another week holds, moved by the weeks between, as long as no clock change lies near.
// Nothing without such an answer.
enum class DayEdge { UsualOpening, Instant, Opening, Close, WeekOpening, WeekClose, Named, Counted, NextSession };
std::optional<std::int64_t> day_edge_of_another_week(const SessionCalendar& calendar, DayEdge edge,
                                                     std::int64_t stamp, SessionDayMemo& memo);
void keep_day_edge(const SessionCalendar& calendar, DayEdge edge, std::int64_t stamp, std::int64_t at,
                   SessionDayMemo& memo);

// If hours traded on every day, an instant would have a date that they can leave out, such as the Saturday behind
// Friday's evening. Whether they name that date, and whether they count the instant for it, too. The hours alone
// tell it, so the answer of another week is taken here as well. Asked without the lists of a run in force. No for
// hours of several entries.
bool names_its_date(const SessionCalendar& calendar, std::int64_t ms, SessionDayMemo& memo);
bool counts_for_its_date(const SessionCalendar& calendar, std::int64_t ms, SessionDayMemo& memo);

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

// Where trading ends on the date that holds `ms` if the hours leave this date out, such as a Saturday that
// trades: at the close that they have on any other date. A bar from `open` to `next_open` can end before
// that. None on a date that they name or that has hours of its own, and where the bar lies outside them.
std::optional<int64_t> close_on_any_day(const SessionCalendar& calendar, int64_t ms, int64_t open,
                                        int64_t next_open, SessionDayMemo& memo);
// The same for a bar that opens in a Monday's night on Sunday's evening, which the hours put on Friday's. Such a bar
// can go on in the day behind it. None for any other bar.
std::optional<int64_t> close_in_night(const SessionCalendar& calendar, int64_t open, int64_t next_open,
                                      SessionDayMemo& memo);
// Whether a day closes at `ms`, and one that the hours leave out opens there, as a Saturday does with 1700-1700.
bool closes_into_left_out(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo);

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

    // Behind Friday's close round the clock the closing print can be all that a bar gets.
    if (print == script.open_ms && closes_into_left_out(calendar, script.open_ms, memo)) return true;

    // On a date that the hours leave out they give no input a close. It ends with its own slot there.
    if (const auto close = close_on_any_day(calendar, input.open_ms, script.open_ms, script.next_period_open_ms, memo))
        return std::max(input.last_traded_close_ms, input.next_period_open_ms) >= *close;

    // A closing print can open a bucket with no traded time. Only the
    // print at the final span end qualifies, not a break or a later label.
    if (script.last_traded_close_ms != script.eligible_open_ms || print != script.open_ms) return false;
    const auto day = session_day_at(calendar, script.open_ms, memo);
    return day && day->holds(script.open_ms) && !day->spans.empty()
        && day->spans.back().second == script.open_ms;
}

// An exchange can have one daily bar for a day off and the next date that trades, as many do for futures
// (docs/pages/timeframes.md, "Holidays and dates with hours of their own"). The cell of that date, for a
// row of a day that opens at `ms` with such a day off: by the list of all trading days, or null, else by
// the days off that `symbol` lists, or null. Nothing for any other row.
std::optional<NativeInterval> last_date_held(const SessionCalendar& calendar, const SymInfo* symbol,
                                             const Timeframe& input, const SessionDates* trading_days,
                                             int64_t ms, SessionDayMemo& memo);

// The slot of a run's last row, ended where that row ends (internal::row_end), for the questions
// above and below. A row that doesn't open with its slot reaches behind it, and the trading of a
// longer bar can be over with it. One that holds two dates ends with the second one: no row comes
// behind it that could be this date's own.
inline NativeInterval ended_with_row(NativeInterval slot, int64_t stamp, const Timeframe& tf,
                                     const SessionCalendar& calendar, const SymInfo* symbol,
                                     const SessionDates* trading_days, SessionDayMemo& memo) {
    if (auto date = last_date_held(calendar, symbol, tf, trading_days, stamp, memo)) {
        date->open_ms = slot.open_ms;
        return *date;
    }
    // The slot can open before it trades. A row has either time.
    const SessionPeriod cell{stamp == slot.eligible_open_ms ? stamp : slot.open_ms, slot.last_traded_close_ms};
    const internal::TradingCalendarScope dates(nullptr, nullptr, symbol);
    slot.last_traded_close_ms = internal::row_end(stamp, cell, tf, calendar.timezone(), calendar.literal());
    slot.next_period_open_ms = std::max(slot.next_period_open_ms, slot.last_traded_close_ms);
    return slot;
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
// The first instant from `ms` on for which it answers yes. None when that is not known.
std::optional<int64_t> next_traded(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo);

// Whether the usual hours trade at `ms` in a run that gives some dates hours of
// their own (own_hours). Beside a date's own hours no bar is due by the usual
// ones, but one that comes is taken.
bool trades_beside_own_hours(const SessionCalendar& calendar, int64_t ms, const SessionDayMemo& memo);
// The same where the list of all trading days says it: behind an early close on that list, or on a date that it leaves
// out.
bool beside_listed_days(const SessionCalendar& calendar, const SessionDates& trading_days, int64_t ms,
                        SessionDayMemo& memo);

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
// `bar` of a chart that counts its days (counts_days), without an evening behind it on which
// nobody trades. Where the next bar opens with Sunday's, the rows have shown that Friday's is
// shut. By the hours it is open, too, and `bar` would last until it is over.
NativeInterval without_shut_evening(const SessionCalendar& calendar, const Timeframe& chart, const Timeframe& input,
                                    const NativeInterval& bar, SessionDayMemo& memo);
// The caller of a live run has said nothing about the time without a bar.
inline constexpr int64_t kNothingSaid = std::numeric_limits<int64_t>::min();
// `expected` is the slot after the bar at `previous`, `at` the bar that came: the
// first slot from `expected` on that is due, or that lacks its bar (closed_until).
// Here and below nothing traded before `quiet`: no slot that opened earlier lacks a bar.
// Nor does one that the list of all `trading_days` leaves out (left_out_until), or a week or
// a month whose only trading counts there for the next one.
// Behind the bar of a day, a week or a month that opened with trading on a listed day off
// the next date's own can be missing: that one bar can hold both (early_chart_bar, by either
// list). The bar of a week or a month that opens so comes before the calendar's own opening.
int64_t next_open_with_bars(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input_tf,
                            int64_t expected, int64_t previous, int64_t at, SessionDayMemo& memo,
                            int64_t quiet = kNothingSaid, const SessionDates* trading_days = nullptr);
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
// hours, by the days that `symbol` lists, or null, and by a list of all trading days, or
// null. `first` is the time of its first input. Where that one comes before such a day,
// the calendar's opening stays.
int64_t first_day_open(const SessionCalendar& calendar, const SymInfo* symbol,
                       const NativeInterval& bar, int64_t first, const SessionDates* trading_days = nullptr);

inline bool single_days(const Timeframe& chart) {
    return chart.is_calendar() && chart.unit() == TimeframeUnit::Day && chart.count() == 1;
}
inline bool weeks_or_months(const Timeframe& chart) {
    return chart.is_calendar() && chart.unit() != TimeframeUnit::Day;
}
// Whether each of its bars holds several days, which are counted.
inline bool counts_days(const Timeframe& chart) {
    return chart.is_calendar() && chart.unit() == TimeframeUnit::Day && chart.count() > 1;
}
// Whether a bar of such a chart can open inside one of these inputs. In front of a day off that trades, a week or a
// month can open on another evening than the usual hours open the day of its first row.
inline bool opens_inside_inputs(const Timeframe& input, const Timeframe& chart) {
    return input.is_fixed() || (single_days(input) && weeks_or_months(chart));
}
// Whether smaller bars make chart bars of single days.
inline bool joins_one_day(const Timeframe& input, const Timeframe& chart) {
    return input.valid() && input.is_fixed() && single_days(chart);
}
// Whether smaller bars make chart bars of whole days, one or more. Trading on a listed day
// off can open these.
inline bool joins_dates(const Timeframe& input, const Timeframe& chart) {
    return joins_one_day(input, chart) || joins_days(input, chart);
}
// On hours with a night ahead of the day the first row of such a bar shows on which evening its
// first day began. Named days put the night of a Monday on Friday's evening, and a market can
// trade it on Sunday's. Beside rows of a day or longer the list of all trading days says it, where there is one.
inline bool shows_evening(const SessionCalendar& calendar, const Timeframe& input, const Timeframe& chart,
                          const SessionDates* trading_days = nullptr) {
    return joins_dates(input, chart) && splits_overnight(calendar)
        && (input.is_fixed() || !trading_days || trading_days->empty());
}
// Where the first day of that bar opens then, for which the hours or the lists say `open`: with the
// night right in front of its date, if `first`, the time of the first row, lies in it, and a date with
// hours of its own with these. Where the hours leave both evenings of a weekend open, a day without a
// night goes by the other weekends (TradingCalendarScope::evening_open). Else `open` stays. An `input` of
// a day or longer shows that night only where it is stamped at its opening. Any other stamp, as midnight,
// can be a date alone.
int64_t evening_by_row(const SessionCalendar& calendar, const Timeframe& input, int64_t open, int64_t first,
                       SessionDayMemo& memo);
// The same for a date without a row, such as a Monday off that nobody told, beside rows of a day or longer: another
// Monday shows on which evening the market opens them. `shown` is the stamp of that one (shown_evening). It counts
// if it doesn't lie behind `first`: a live run knows no later one, and a run over history says the same.
int64_t evening_by_other_rows(const SessionCalendar& calendar, int64_t open, int64_t first,
                              const std::optional<int64_t>& shown, SessionDayMemo& memo);
// The first of these rows that opens a Monday on Friday's evening, as the hours do, or on another one. None beside
// shorter rows, which show the evening of each weekend themselves, nor in a file of dates.
std::optional<int64_t> shown_evening(const SessionCalendar& calendar, const Timeframe& input, const Bar* rows,
                                     std::size_t count, SessionDayMemo& memo);
// Trading on a day off that `symbol` lists belongs to the next date that trades. The
// period of `tf` with that date, when trading at `ms` opens it early. None for any
// other instant. `width_ms` is the length of a row that opens at `ms`, or 0: only with it a
// row that opens in a break of the hours can trade (TradingCalendarScope::early_open).
std::optional<PeriodBounds> early_period(const SessionCalendar& calendar, const SymInfo& symbol,
                                         const Timeframe& tf, int64_t ms, SessionDayMemo& memo,
                                         int64_t width_ms = 0);
// The same for a bar of the chart. One of several dates whose last ones are off ends as the
// first of them opens. A list of all trading days, where there is one, says both, too: there a
// day can begin in the bar before its own.
std::optional<PeriodBounds> early_chart_bar(const SessionCalendar& calendar, const SymInfo& symbol,
                                            const Timeframe& chart, int64_t ms, SessionDayMemo& memo,
                                            const SessionDates* trading_days = nullptr, int64_t width_ms = 0);
// The bars of a chart that these inputs open so: when each one opens and when the next one
// does, in order of time. Of several dates also those that end so, by the lists alone. With
// `nights` also the held_nights, unless a list of all trading days names the day of each night.
// Then they are also the bars around a date that hours with a night ahead of the day leave out, such
// as a Saturday, where the list, hours of its own or its rows say that it trades. With the night in
// front of it that is a day of its own, and its week and its month hold it. Hours that name their
// days let it go on into the next one, but not where a held night opens a later day right behind it.
// On hours within one date it is a day of its own by the hours alone, and the list has it only where
// trading on a day off, which counts for it, has opened that day.
// The usual hours don't know when such a bar is over: `close` says so.
struct EarlyDay {
    int64_t first = 0, second = 0;
    int64_t close = std::numeric_limits<int64_t>::min();
    EarlyDay() = default;
    EarlyDay(int64_t open, int64_t next) : first(open), second(next) {}
    bool operator==(const EarlyDay& other) const {
        return first == other.first && second == other.second && close == other.close;
    }
    template <class Storage> void observe_owned_storage(Storage&) const noexcept {}  // it owns nothing
};
using EarlyDays = std::vector<EarlyDay>;
EarlyDays early_days(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input,
                     const Timeframe& chart, const Bar* bars, std::size_t count, SessionDayMemo& memo,
                     const SessionDates* trading_days = nullptr, bool nights = false);
// A night apart from its day, as in 1500-0500,0845-1345, counts for the next day part that has rows
// (two_leg_trading_day_stamps). Where nobody lists the day off behind it, the rows alone tell. The
// bars of a chart that such a night opens ahead of the hours: each one's opening and the next one's.
EarlyDays held_nights(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input,
                      const Timeframe& chart, const Bar* bars, std::size_t count, SessionDayMemo& memo);
// Adds the bar that trading at `ms` opens so. True where that changes the list. In a run whose list
// has the dates that the hours leave out, a live row tells of them, too: `row_before` is the time of
// the row before it. On a chart of days the first one behind the night, or on hours within one date the
// first one behind trading on a day off, ends the day with that date. A week has been given out on Friday
// by then and stays as it is.
bool note_early_day(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input,
                    const Timeframe& chart, int64_t ms, EarlyDays& days, SessionDayMemo& memo,
                    const SessionDates* trading_days = nullptr, std::optional<int64_t> row_before = std::nullopt);
// Ends bars among `days` with the dates on a list of all trading days that the hours leave out, those
// that close behind `from`, as early_days does with `nights`.
void end_with_left_out_days(const SessionCalendar& calendar, const Timeframe& input, const Timeframe& chart,
                            const SessionDates& trading_days, EarlyDays& days, SessionDayMemo& memo,
                            int64_t from = std::numeric_limits<int64_t>::min());
// The hours file such a date and the next one as one day, so a row of either has the interval of both. The
// interval that a row of a day at `ms` has alone, where it is one of the two: by the list of all trading
// days, or null, else by a bar of weeks or months among `days` that ends between them. Nothing for every
// other row.
std::optional<NativeInterval> row_beside_left_out(const SessionCalendar& calendar, const Timeframe& input,
                                                  const EarlyDays& days, const SessionDates* trading_days,
                                                  int64_t ms, SessionDayMemo& memo);
// A bar between these bounds can end with such a date on the list of all trading days: when the trading
// of that date is over then.
std::optional<int64_t> left_out_close(const SessionCalendar& calendar, const PeriodBounds& bounds,
                                      const SessionDates* trading_days);
// A chart's bar with the end for which a live run waits. On hours within one date the last day that the list
// has in it can go on behind the end by the hours, on a date that they leave out. Any other bar as it is.
NativeInterval ended_by_list(const SessionCalendar& calendar, NativeInterval bar, const SessionDates* trading_days);
// The cell of an input within the day, on a chart whose bars the trading dates count. By the list of all trading
// days such a bar can open inside a cell of the usual hours, as an evening that trades alone does. The cell
// began in the bar before. So the input opens with its own bar, at `bar_open`.
inline NativeInterval opened_with_bar(NativeInterval cell, int64_t bar_open) {
    if (cell.open_ms >= bar_open) return cell;
    cell.open_ms = bar_open;
    cell.eligible_open_ms = std::max(cell.eligible_open_ms, bar_open);
    cell.last_traded_close_ms = std::max(cell.last_traded_close_ms, bar_open);
    return cell;
}
// The cell of a row of a day on such a chart. The run reads it at the opening of its date (internal::dated_rows), and
// that can lie behind the usual one, as where a Monday opens on Sunday's evening. The time before it is the bar's
// before. So the cell opens with the row. The list can open the next date ahead of its usual opening as well, as
// behind a Saturday that trades: there the cell ends. In the pause between two days the cell of that time is the one
// of the day before, and a row that the list opens there has the next one. A file that cuts its days at another place's
// midnight can have a row on a date that the hours leave out, as on a Sunday, and that row opens its cell, too.
NativeInterval opened_with_row(const SessionCalendar& calendar, const Timeframe& input, NativeInterval cell,
                               int64_t row, const SessionDates* trading_days, SessionDayMemo& memo);
// The one of them that holds `ms`, if one does. The days off behind the last trading of a
// bar of several dates still count for it.
std::optional<NativeInterval> early_day(const SessionCalendar& calendar, const Timeframe& chart,
                                        const Timeframe& input, const EarlyDays& days, int64_t ms,
                                        SessionDayMemo& memo);
// Whether trading ends at `ms` itself, by the hours and by the dates that the run lists. A
// feed's closing print lies there. With `trading_days`, the list of them all, it is so at each close there, too.
bool trading_ends_at(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms, SessionDayMemo& memo,
                     const SessionDates* trading_days = nullptr);
// Whether a day on the list still trades at `ms`, behind the last of its hours. Hours of the date's own lead.
bool trades_on_by_list(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms, SessionDayMemo& memo,
                       const SessionDates* trading_days);
// Whether the usual last close of a trading day lies at `ms`: where the last part of its hours ends, by the clock as
// on any date. So not in front of a break, not behind a night that opens the day, also over a weekend, and not at an
// early close. What trades on a day off counts for the next date, so no day ends there. The run lists the days off,
// or all of its `trading_days`.
bool closes_usual_day(const SymInfo& symbol, const SessionDates* trading_days, int64_t ms);
// Whether the last close of a day that has rows lies at `ms`: the usual one, or the one that the run was told for this
// date, by hours of its own or by the list of all `trading_days`. A day with rows has one, also on a date that the run
// was told to be off, unless the hours of a later date have a part there: that one goes on. A feed that has announced
// closing prints sends one there.
bool closes_trading_day(const SymInfo& symbol, const SessionDates& trading_days, int64_t ms);
// Whether a named day off would open at `ms`, the very close of the trading day in front of it, as round the clock. A
// closing print there has the time of both. The list of all `trading_days` says itself when the next one opens.
bool closes_into_day_off(const SessionCalendar& calendar, const SymInfo& symbol, const SessionDates& trading_days,
                         int64_t ms, SessionDayMemo& memo);
// The first closing print of a history at such a close: a row there, and no other one while the day off would trade.
std::optional<int64_t> print_before_day_off(const SessionCalendar& calendar, const SymInfo& symbol,
                                            const SessionDates& trading_days, const Bar* rows, std::size_t count,
                                            SessionDayMemo& memo);
// What a run says once of the first of these prints, in its history or live. The next trading day opens with it so far.
// When that day opens with its own first row, these two questions and the words go.
inline constexpr char kPrintBeforeDayOff[] = "closing_print_before_day_off";
inline constexpr char kPrintBeforeDayOffHint[] =
    "This closing print lies in front of a day off that would open at the same moment. So the run takes it for the"
    " opening of the next trading day, of its week and its month, and shows its time there. On a chart that is made of"
    " shorter bars a requested week or longer can come one bar late then, and on one of weeks a live run can trade"
    " otherwise than its backtest. Leave all closing prints out, of the feed and of the history file, and don't set"
    " closing_prints.";
// The close at which a feed that has announced closing prints owes the next one behind its newest input: the last one
// of that trading day, or with `at_breaks` the end of the part of the hours that holds the input. `last` is the time of
// this trade or the opening of this bar, which lasts `until` then. None where the feed owes none, such as behind the
// print itself or a night that goes on into Monday, and none where a longer bar can hold the print.
std::optional<int64_t> print_owed(const SessionCalendar& calendar, const SymInfo& symbol,
                                  const SessionDates& trading_days, int64_t last, int64_t until, bool at_breaks,
                                  SessionDayMemo& memo);
// What a run says once of the first one that didn't come.
inline constexpr char kMissingPrint[] = "closing_print_missing";
inline constexpr char kMissingPrintHint[] =
    "closing_prints is set, but no print came at this close. What ends there comes one bar late, and the strategy can"
    " make other trades than its backtest. If the feed sends none there, say so with closing_prints: 0 if it sends no"
    " prints, 1 (in pineforge-live the word last) if it sends one at the last close of each trading day alone. If one"
    " is missing, hand it in: one more bar, stamped at the close, with the last price and volume 0, in the feed and in"
    " the history file.";
// What a live run says of the first bar of a weekend that comes when the week or the month of the chart is over.
inline constexpr char kWeekendInNoBarHint[] =
    "the hours name no days, so its chart bar was over with Friday's close, and it is in none; a run over history has"
    " it in that bar; name such a date with its hours in session_corrections before its week or month is over, for this"
    " one it is too late";
// And of the first row behind a close where the hours go on, if nothing had shown that one would come.
inline constexpr char kLateRowInNoBarHint[] =
    "it came behind a close where the hours go on for a while, and the chart bar that it belongs to had been calculated"
    " at that close, so it is in none; a run over history has it in that bar; from the next such close on the run waits"
    " for it";
// Whether `ms` lies behind a close that the hours extend, as in 0845-1345E0845-1346. The last minute
// trades on there.
bool in_extension(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo);
// The rows of a run that open there, by their places, each with the opening of its bar. What trades behind
// such a close belongs to the last bar before it on every timeframe. On hours joined by U a longer bar of
// its own can open there, in the break, and its row isn't among them. `count` is how many rows are left
// when each of these has joined the row of its bar. One whose bar has no other row stays, with the time of
// that bar.
struct RowsBehindClose {
    std::vector<std::pair<std::size_t, int64_t>> places;
    std::size_t count = 0;
    // Writes the `given` rows as they are then.
    void copy(const Bar* rows, std::size_t given, Bar* to) const;
    // Adds the prices and the volume of such a row to the row of its bar.
    static void join(Bar& to, const Bar& row) noexcept;
};
// The rows are bars of `timeframe`, in order. Empty where none opens there.
std::optional<RowsBehindClose> rows_behind_close(const Bar* rows, std::size_t count, const Timeframe& timeframe,
                                                 const SymInfo& symbol);
// The last bar in front of such a close, for a live run, which gets its rows one by one.
struct BarBeforeClose {
    int64_t open_ms = 0;   // when that bar opens
    int64_t close_ms = 0;  // the close
    int64_t until_ms = 0;  // when the hours behind it are over
};
// That bar of `timeframe` for a row at `ms`: the row is its own, or opens behind the close. Empty for every other row.
std::optional<BarBeforeClose> bar_before_close(const SessionCalendar& calendar, const SymInfo& symbol,
                                               const Timeframe& timeframe, int64_t ms, SessionDayMemo& memo);
// Whether by the same word the trading of `bar`, that of a `chart` of this length, is over at `told`, the time that a
// live run has been told. trading_ends_with knows the last input of the bar; here more can still come, such as an
// evening beside a day off. What lies behind the end until the next bar opens is closed time. Trading on a listed day
// off ends by the hours alone. The list of all `trading_days` can end it earlier than the hours do. It keeps a bar of
// several days, a week or a month open for each of its days in there, also for one outside the hours. What trades on a
// day off or in the evening beside it doesn't keep the bar open if it counts for a later one. `last` is the opening of
// the bar's last row.
bool trading_over(const SessionCalendar& calendar, const SymInfo& symbol, const NativeInterval& bar,
                  const Timeframe& chart, int64_t last, int64_t told, SessionDayMemo& memo,
                  const SessionDates* trading_days);
// Whether a closing print at the opening of `bar`, a chart's, is all that this bar gets: trading ends there and
// doesn't begin again inside the bar, as it can behind a break, or behind a day off where the hours go round the clock.
bool print_fills_bar(const SessionCalendar& calendar, const SymInfo& symbol, const NativeInterval& bar,
                     SessionDayMemo& memo, const SessionDates* trading_days = nullptr);
// `bar`, a chart's that is joined from bars of `input`, as the usual hours have it. It is another one only where a
// date in it has hours of its own.
NativeInterval by_usual_hours(const SessionCalendar& calendar, const Timeframe& chart, const Timeframe& input,
                              const NativeInterval& bar, SessionDayMemo& memo);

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
// Whether the hours hold `ms` by the clock: on a date that they name, and on any other one as if
// they named it. Of several entries the first one has such a date.
bool in_session_by_clock(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo);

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
// day, and opens with one of its days. Behind a week or a month whose label opens
// no day the next one can have any label. Days with such labels have a grid of
// fixed steps: the answer is no. With the list of all `trading_days` none is due
// where it has no day, and a bar on one of its days is taken as it comes, also
// ahead of the usual hours, if none is missing before it. A listed day that holds
// the trading of a day off has one bar for both dates. Hours that put Monday's night
// on Friday's evening take it on Sunday's as well, if the first bar opens with it.
bool follows_without_gap(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                         int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet = kNothingSaid,
                         const SessionDates* trading_days = nullptr);
// The same for a row of a day that is or follows a date which the hours leave out (row_beside_left_out),
// behind the row with the interval `last`. The row right behind such a date can open with any part of its
// day or carry midnight, and no hours name either as the opening of a day.
bool follows_beside_left_out(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input,
                             const EarlyDays& days, const SessionDates* trading_days, const NativeInterval& last,
                             int64_t next, SessionDayMemo& memo, int64_t quiet = kNothingSaid);
// And of a feed that sends closing prints: is `next` the close itself, with no bar missing before it?
bool closing_print_follows(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                           int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet = kNothingSaid,
                           const SessionDates* trading_days = nullptr);

// The instant that a feed's bar labelled `ms` is read at. A bar of days, weeks or
// months can have the usual opening of a date with hours of its own (own_hours): it
// means that date, which begins with its own opening. Any other label is itself.
int64_t named_opening(const SessionCalendar& calendar, const Timeframe& tf, int64_t ms, SessionDayMemo& memo);

// Whether a trading day opens at `ms`, by the usual hours, by those of its date or
// as the run lists it. A feed labels the bar of that day so, and the bar of a longer
// period whose days before it had no trading. On a listed day off every part of the
// hours can open it: the earlier ones can be closed.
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
// Where the list of all `trading_days` has no day within the slot that opens at `ms`, between two of its days: the
// opening of the slot in which the next one begins. Behind an early close of the last one it is where the hours of
// that date end. Null for no list.
std::optional<int64_t> left_out_until(const SessionCalendar& calendar, const Timeframe& tf,
                                      const SessionDates* trading_days, int64_t ms, SessionDayMemo& memo);
// Whether two rows of a day, with any stamps, stand for days that follow each other on that list: none is due between
// them. One of its days can hold the trading of a day off. It has a single row then, in the slot of either date.
bool follow_on_list(const SessionCalendar& calendar, const Timeframe& tf, const SessionDates* trading_days,
                    int64_t previous, int64_t next, SessionDayMemo& memo);

// The first bar that is missing between those at `previous` and `next`, if one is.
std::optional<int64_t> missing_bar(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                                   int64_t previous, int64_t next, SessionDayMemo& memo,
                                   int64_t quiet = kNothingSaid, const SessionDates* trading_days = nullptr);
// The hours can put a Monday's night on Friday's evening, and the market has it on Sunday's, where they are closed.
// Whether `ms` lies in such a night.
bool in_moved_night(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo);
// next_open_with_bars for a fixed width, as the bar at `next` shows it: one in such a night, or of a date whose own
// hours open there, shows that none was due on Friday's evening.
int64_t due_as_shown(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf, int64_t expected,
                     int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet,
                     const SessionDates* trading_days);
// When the next bar is due behind the one at `previous`, if that lies in such a night, in it or behind it. None on a
// listed day off, or beside the hours that the date has of its own: there bars are taken as they come.
std::optional<int64_t> due_in_night(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                                    int64_t previous, SessionDayMemo& memo, int64_t quiet = kNothingSaid);
// The first bar that is missing in such a night between those at `previous`, which lies in it, and `next`.
std::optional<int64_t> missing_in_night(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                                        int64_t previous, int64_t next, SessionDayMemo& memo,
                                        int64_t quiet = kNothingSaid, const SessionDates* trading_days = nullptr);

// The refusal of a live bar at `ms`, behind a close that the hours extend (in_extension).
std::string behind_close_text(const char* words, const SessionCalendar& calendar, int64_t ms);
// The refusal of a gap: its `words`, then when the first `missing` bar opens by the
// clock of the exchange, and the fields of a run that list a day off or a short day.
// Where the hours end within that bar, it also says how to write them if trading ends
// with the bar before. Only a `live` run can be told that the market was closed.
std::string gap_text(const char* words, const SessionCalendar& calendar, const Timeframe& tf,
                     std::optional<int64_t> missing, SessionDayMemo& memo, bool live = true);
// The same for the refused bar at `came`. With no bar missing before it, one that opens outside
// the hours is refused for itself: the text begins with `outside` then, names the time of the
// bar and says how a run can hold it.
std::string gap_text(const char* words, const char* outside, const SessionCalendar& calendar, const Timeframe& tf,
                     std::optional<int64_t> missing, int64_t came, SessionDayMemo& memo, bool live = true);
// The refusal of a second bar with the time `ms`. At a close a feed's own print can meet one that was handed in.
std::string second_bar_text(const char* words, const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms,
                            SessionDayMemo& memo);
// What to do first about a refused bar at `ms`, if it lies at the last close of a day or behind that on the same date and
// nobody has told the run when this day ends: its trading can go on longer. `setting` writes the day's own hours as a
// user gives them, out of the date, 20350214, and the hours that the run knows, 0930-<close>. Empty for any other bar,
// and on a day with hours of its own, one off or one that the list of all trading days knows.
using DayHoursSetting = std::string (*)(const std::string& date, const std::string& hours);
std::string longer_day_text(const SessionCalendar& calendar, const SymInfo& symbol, const SessionDates& trading_days,
                            int64_t ms, DayHoursSetting setting);
// What to do with a closing print, a bar of its own, that opens beside the openings of the feed's bars: the close cuts
// the last of these short. With `prints` the run was told that its feed sends such prints.
std::string unfit_print_text(bool prints);
// What a refusal says of a bar at `ms` that opens beside the openings of the bars of `timeframe`: its time and theirs,
// and for a closing print what to do with it. Empty for a bar that opens with one of them.
std::string beside_bars_text(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& timeframe,
                             int64_t ms, bool prints, SessionDayMemo& memo);
// The same hours with their bars counted from the full hour ahead of the opening, as some feeds count them:
// 0930-1200A0900U1300-1600 for 0930-1200,1300-1600. Empty for hours that open at a full hour or say otherwise from when
// they count, and for those with a night, with days ahead of their date or with several entries.
std::string hours_from_full_hour(const SessionCalendar& calendar);
// The refusal of a live bar at `ms` that opens ahead of the newest one, at `previous`, or of the time that the run was
// told last, or beside the openings of the feed's bars.
std::string misplaced_bar_text(const char* words, const SessionCalendar& calendar, const SymInfo& symbol,
                               const Timeframe& timeframe, int64_t previous, int64_t ms, bool prints,
                               SessionDayMemo& memo, int64_t told = kNothingSaid);

}  // inline namespace native_calendar_v2
}  // namespace pineforge::native_calendar

namespace pineforge {
// The opening that time() shows for one or several weeks or months. By the hours, or by the
// days on file, their first date opens at `scheduled`. The hours can leave that date out, and
// the run's lists can move the opening. A bar at `bar_ms` can show that an earlier date trades.
int64_t first_session_open_ms(int64_t scheduled, CalendarPeriod unit, const std::string& tz,
                              const std::string& session,
                              int64_t bar_ms = std::numeric_limits<int64_t>::max());

// What time_close() shows for a bar within the day that opens at `ms` and ends at `close`. The list
// of all trading days can join a day off that trades with the next date, as one long day. Its bars
// go on behind the usual hours of the day off, but the last one that opens in them shows their end.
int64_t shown_close(int64_t ms, int64_t close, const std::string& tz, const std::string& session);

// The part of such a long day that the date of `ms` has. Within the day each of its dates keeps its
// usual hours: the first one opens and the last one closes as the list says. Nothing in the pause
// between two dates, as beside any other listed day. A day of one date comes back whole.
std::optional<SessionDates::value_type> date_in_long_day(
    const SessionDates::value_type& day, int64_t ms, const std::string& tz,
    const std::string& session);

// Up to when the day trades whose hours close at `close`: those of the date itself where the run
// lists some, else those of `session`. They can go on for a moment behind that close, as in
// 0845-1345E0845-1346, and the moment belongs to the day.
int64_t last_moment(int64_t close, const std::string& tz, const std::string& session);

inline namespace native_run_spec_v4 { struct NativeRunSpec; }
inline namespace native_driver_v5 {

// The text of a gap in the warmup of a run, between its bars at `previous` and `next`. With
// `outside` it begins where none is missing and `next` lies outside the hours, as gap_text says.
std::string warmup_gap_text(const char* words, const char* outside, const NativeRunSpec& spec, int64_t previous,
                            int64_t next);

}  // inline namespace native_driver_v5
}  // namespace pineforge
