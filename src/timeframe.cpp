#include <pineforge/timeframe.hpp>
#include <pineforge/detail/native_rows.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/detail/scratch_array.hpp>
#include <pineforge/run_failure.hpp>
#include "bar_of_date.hpp"
#include "engine_internal.hpp"
#include "native_calendar_memo.hpp"
#include "session_grid_policy.hpp"
#include "runtime_ambient.hpp"
#include "trading_day.hpp"
#include <cctype>
#include <ctime>
#include <algorithm>
#include <array>
#include <iterator>
#include <vector>
#include <string>
#include <string_view>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <limits>
#include "timezone.hpp"
namespace pineforge {
// ─── Auto-detect timeframe from bar timestamps ────────────────────────────────

std::string detect_timeframe(const Bar* bars, int n, int max_samples) {
    if (n < 2) return {};

    int count = std::min(n - 1, max_samples);
    std::vector<uint64_t> deltas;
    deltas.reserve(count);

    for (int i = 0; i < count; ++i) {
        const int64_t earlier = bars[i].timestamp;
        const int64_t later = bars[i + 1].timestamp;
        if (later <= earlier) continue;
        // Unsigned subtraction gives the exact positive gap even across zero.
        deltas.push_back(static_cast<uint64_t>(later) - static_cast<uint64_t>(earlier));
    }

    if (deltas.empty()) return {};

    // A night, a weekend or a missing bar lengthens some distances. The most frequent
    // one is the bars' own, the shorter one where two are equally frequent.
    std::sort(deltas.begin(), deltas.end());
    uint64_t usual = 0;
    std::ptrdiff_t most = 0;
    for (auto it = deltas.begin(); it != deltas.end();) {
        const auto next = std::upper_bound(it, deltas.end(), *it);
        if (next - it > most) {
            most = next - it;
            usual = *it;
        }
        it = next;
    }

    constexpr uint64_t kMinuteMs = 60000, kDayMs = kMsPerDay;
    if (usual < kMinuteMs) return usual % 1000 == 0 ? std::to_string(usual / 1000) + "S" : std::string{};
    if (usual <= kDayMs / 2) {
        // Two bars a day leave two distances that take turns. Nothing tells the one
        // between these bars from the one to the next day.
        const auto rest = std::count(deltas.begin(), deltas.end(), kDayMs - usual);
        if (usual < kDayMs / 2 && rest > 0 && rest + 1 >= most) return {};
        return usual % kMinuteMs == 0 ? std::to_string(usual / kMinuteMs) : std::string{};
    }
    const uint64_t days = usual / kDayMs;
    if (usual % kDayMs != 0) return {};
    if (days == 1) return "D";
    // Days off change at least one distance in six, unless a bar holds whole weeks.
    // Where nine of ten are equal, they are a count of days.
    const bool steady = most >= 6 && most * 10 >= 9 * static_cast<std::ptrdiff_t>(deltas.size());
    if (days % 7 == 0 && (days < 28 || steady)) return days == 7 ? "W" : std::to_string(days / 7) + "W";
    if (steady) return std::to_string(days) + "D";
    return days > 28 && days <= 31 ? "M" : std::string{};
}

// ─── TF string parsing ────────────────────────────────────────────────────────

namespace {

// std::stoi of the count before a timeframe's letter. A letter without a count means
// one of its unit. A timeframe the script builds at run time can fail it: the same
// exception type and text as ever, coded pine_invalid_argument.
int timeframe_count(const std::string& text) {
    if (text.empty()) return 1;
    try {
        return std::stoi(text);
    } catch (const std::invalid_argument& error) {
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_invalid_argument,
            {{"argument", "timeframe"}, {"rule", "unparseable"}}, error.what());
    } catch (const std::out_of_range& error) {
        throw coded<std::out_of_range>(
            RunFailureCode::pine_invalid_argument,
            {{"argument", "timeframe"}, {"rule", "unparseable"}}, error.what());
    }
}

// `count` units of `unit_seconds` each, multiplied in 64 bits. Seconds that
// do not fit this legacy int API get the refusal of a count that does not.
int timeframe_seconds(int count, int unit_seconds, const std::string& tf) {
    const int64_t seconds = static_cast<int64_t>(count) * unit_seconds;
    if (seconds < std::numeric_limits<int>::min()
        || seconds > std::numeric_limits<int>::max()) {
        throw coded<std::out_of_range>(
            RunFailureCode::pine_invalid_argument,
            {{"argument", "timeframe"}, {"rule", "unparseable"}},
            "timeframe '" + tf + "': seconds out of int range");
    }
    return static_cast<int>(seconds);
}

}  // namespace

bool internal::names_timeframe(const std::string& tf) {
    if (tf.empty()) return true;
    std::string_view count = tf;
    switch (detail::input_code(tf.back())) {
    case DiagnosticCode::seconds:
    case DiagnosticCode::daily:
    case DiagnosticCode::weekly:
    case DiagnosticCode::monthly:
        count.remove_suffix(1);
        if (count.empty()) return true;
        break;
    default:
        break;
    }
    return count.find_first_not_of("0123456789") == std::string_view::npos
        && count.find_first_not_of('0') != std::string_view::npos;
}

void internal::require_timeframe(const std::string& tf) {
    if (names_timeframe(tf)) return;
    throw coded<std::invalid_argument>(
        RunFailureCode::pine_invalid_argument,
        {{"argument", "timeframe"}, {"rule", "unparseable"}},
        "Cannot parse resolution '" + tf + "'. - Invalid format");
}

int internal::tf_to_clock_seconds(const std::string& tf) {  // Months use the calendar marker.
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::timeframes_read_for_test;
#endif
    if (tf.empty()) return 0;
    require_timeframe(tf);

    // Check for trailing letter
    const auto last = detail::input_code(tf.back());

    if (last == DiagnosticCode::monthly) {
        return -1;  // calendar-based (monthly)
    }

    if (last == DiagnosticCode::daily) {
        // "D" or "1D" or "2D" etc.
        int n = timeframe_count(tf.substr(0, tf.size() - 1));
        // A duration that cannot fit this legacy int API is calendar-only,
        // like M. Its parsed day count still drives the generated partition;
        // this is not a limit on the number of dates a bucket can hold.
        if (n > std::numeric_limits<int>::max() / 86400) return -1;
        return timeframe_seconds(n, 86400, tf);
    }

    if (last == DiagnosticCode::weekly) {
        // "W" or "1W" etc.
        int n = timeframe_count(tf.substr(0, tf.size() - 1));
        // Calendar-only past the int too, as a day count is above.
        if (n > std::numeric_limits<int>::max() / 604800) return -1;
        return timeframe_seconds(n, 604800, tf);
    }

    if (last == DiagnosticCode::seconds) {
        // "S" or "1S" or "15S" etc.
        return timeframe_count(tf.substr(0, tf.size() - 1));
    }

    // All-numeric: minutes. They have no calendar meaning to fall back on.
    int minutes = timeframe_count(tf);
    return timeframe_seconds(minutes, 60, tf);
}

int tf_ratio(const std::string& input_tf, const std::string& target_tf) {
    int input_s = internal::tf_to_clock_seconds(input_tf);
    int target_s = internal::tf_to_clock_seconds(target_tf);

    // Calendar-only durations include a day or week count too large for the
    // legacy seconds API (-1). Equal day literals, and equal calendar-only
    // week literals, still pass their input bars through.
    if (target_s < 0) {
        const CalendarPeriod period = calendar_period_for(target_tf);
        if (input_tf == target_tf && (period == CalendarPeriod::DAY
                || (period == CalendarPeriod::WEEK && target_s == -1))) return 1;
        return -1;
    }

    // If input is calendar-based, that's unusual but treat as error
    if (input_s <= 0) return -2;

    if (target_s < input_s) return -2;  // target < input: error
    if (target_s == input_s) return 1;

    return target_s / input_s;
}

// ─── Calendar boundary detection ───────────────────────────────────────────────

CalendarPeriod calendar_period_for(const std::string& tf) {
    if (tf.empty()) return CalendarPeriod::NONE;
    const auto last = detail::input_code(tf.back());
    if (last == DiagnosticCode::monthly) return CalendarPeriod::MONTH;
    if (last == DiagnosticCode::weekly) return CalendarPeriod::WEEK;
    if (last == DiagnosticCode::daily) return CalendarPeriod::DAY;
    // Numeric (minutes): not calendar-based in the sense of boundary detection,
    // but for aggregation purposes we don't use CALENDAR mode for minute TFs.
    return CalendarPeriod::NONE;
}

static void decompose_utc(int64_t ms, struct tm& out) {
    const time_t secs = static_cast<time_t>(ms / 1000 - (ms % 1000 < 0));
    gmtime_r(&secs, &out);
}

// ─── Symbol-clock anchoring ────────────────────────────────────────────────────
//
// HTF bucket keys for session symbols run on the exchange clock, not the raw
// epoch grid: TradingView anchors daily boundaries at symbol-local midnight
// and intraday buckets offset by the session open (09:30 on equities), which
// is why a 4h request.security on a stock does not group at 12:00/16:00 UTC.
// With tz=UTC and no session the origin is each UTC midnight; widths
// dividing 24h also reproduce the continuous epoch grid.

static bool is_utc_tz(const std::string& tz) {
    return tz.empty() || tz == "UTC" || tz == "Etc/UTC";
}

// Session stamps, closes and breaks are specified in whole civil minutes.
// Cache their resolved instants, rather than an offset for the UTC date:
// two boundaries on the same date can be on different sides of a switch.
namespace {
struct MinuteSlot { int64_t minute = 0, ms = 0; std::string tz; };
constexpr std::size_t minute_slots = 8;
thread_local MinuteSlot minute_cache[minute_slots];
// Allow for string growth and the terminator in each minute slot.
constexpr auto minute_key_limit = CacheDefaults::calendar_text_bytes / minute_slots / 2 - 1;
}
static int64_t session_wall_minute_ms(int64_t minute, const std::string& tz) {
    if (is_utc_tz(tz) && minute >= std::numeric_limits<int64_t>::min() / 60000
        && minute <= std::numeric_limits<int64_t>::max() / 60000) return minute * 60000;
    const auto key = static_cast<uint64_t>(minute);
    if (auto* owner = native_calendar::CalendarUse::for_zone(tz)) {
        auto& slot = owner->minutes[(key ^ (key / 1440)) % std::size(owner->minutes)];
        if (slot.number != minute || minute == std::numeric_limits<int64_t>::min())
            slot = {minute, wall_minute_ms(minute, tz)};
        return slot.ms;
    }
    if (tz.size() > minute_key_limit) return wall_minute_ms(minute, tz);
    auto& slot = minute_cache[(key ^ (key / 1440)) % minute_slots];  // Separate neighbouring midnights.
    if (slot.minute == minute && slot.tz == tz) return slot.ms;
    const int64_t ms = wall_minute_ms(minute, tz);
    slot.tz = tz;
    slot.minute = minute;
    slot.ms = ms;
    return ms;
}

// Empty hours and the continuous schedule have no exchange windows.
static bool has_trading_session(const native_calendar::SessionCalendar& calendar) {
    return calendar.dated() || !calendar.all_day() || calendar.declared_days();
}

static bool has_trading_session(const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, {});
    return calendar && has_trading_session(*calendar);
}

// A session day by its number: the civil date it opens on. Several entries
// number their days by trading date, since two can open on one civil date. An
// unlisted number reads the next listed day, or its own date before the first.
// But where no day opens ahead of its date it is a day by the clock, as by one
// entry: a row can lie on such a date.
// The text of the hours alone says which these are, whatever the run lists.
struct NumberedDay {
    const native_calendar::SessionCalendar* hours = nullptr;
    int64_t opens = 0;  // minutes since 1970 on the exchange clock
    std::optional<int64_t> closes = std::nullopt;  // known with several entries
    bool left_out = false;  // the entries have no such date, and another one answers for it
};
static NumberedDay numbered_day(const std::string& session, const std::string& tz, int64_t day) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar || !calendar->dated()) return {calendar, day * 1440 + (calendar ? calendar->origin_minutes() : 0)};
    const auto listed = native_calendar::listed_from(*calendar, day);
    const bool left_out = listed && listed->date > day;
    if (!listed || (left_out && !native_calendar::named_date_before(*calendar, day)))
        return {nullptr, day * 1440, day * 1440};
    const auto own = left_out ? native_calendar::listed_on_any_date(*calendar, day) : std::nullopt;
    const auto& its = own ? *own : *listed;
    return {its.hours, its.opens, its.closes, left_out};
}
static int64_t floor_div_day(int64_t ms);
static int trading_date_shift(const std::string& session);
static int64_t calendar_sum(int64_t a, int64_t b);  // a + b, or the coded EOVERFLOW past int64

/// Return `ts` plus the session zone's UTC offset. `intraday_clock_ms` uses false (noon on the UTC date);
/// `intraday_bucket` and close checks use true (the offset at `ts`).
static int64_t calendar_clock_ms(int64_t ts, const std::string& tz, bool at_instant = false) {
    if (is_utc_tz(tz)) return ts;
    const int64_t date = ts / kMsPerDay - (ts % kMsPerDay < 0);  // the UTC date, floored
    constexpr int64_t kLast = std::numeric_limits<int64_t>::max() / kMsPerDay;  // the last UTC date
    if (!at_instant && (date < -kLast || date >= kLast)) return calendar_sum(kLast * kMsPerDay, kMsPerDay);
    std::tm local{};
    decompose_ms_local(at_instant ? ts : date * kMsPerDay + kMsPerDay / 2, tz, local);
    return calendar_sum(ts, static_cast<int64_t>(local.tm_gmtoff) * 1000);
}

/// Shift the supplied local clock so its day rolls at the opening of the hours in force.
static int64_t session_relative_ms(int64_t local, const native_calendar::SessionCalendar* active) {
    return calendar_sum(local, -int64_t{60000} * (active ? active->origin_minutes() : 0));
}

/// The date of the day that opened last by hours of several entries. Before the first one it is the date of `ms`
/// itself. The next opening ends `until`.
static int64_t opened_date(int64_t ms, const std::string& tz, const std::string& session, int64_t* until = nullptr) {
    const auto day = native_calendar::opened_on_any_date(*native_calendar::kept_calendar(session, tz), ms);
    if (until) *until = std::min(*until, day.until_ms);
    return day.date;
}

/// Read the UTC date's noon offset for the session-day ordinal and D/W/M keys.
/// Several entries list their days: the clock then reads midnight of the listed date.
static int64_t intraday_clock_ms(int64_t ts, const std::string& tz, const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (calendar && calendar->dated()) return session_wall_minute_ms(opened_date(ts, tz, session) * 1440, {});
    return session_relative_ms(calendar_clock_ms(ts, tz), calendar);
}

namespace {

/// The chart symbol's late day opens (NativeDayPartition::late_opens) when
/// the calling thread's partition keys this clock; nullptr otherwise.
const internal::PeriodStamps* chart_late_day_opens(const std::string& tz, const std::string& session);
int64_t last_slot_close_ms(int64_t, int64_t, const std::string&, const std::string&);  // defined last
struct IntradayBucketKey {
    int64_t session_day;
    int64_t ordinal;

    bool operator!=(const IntradayBucketKey& other) const {
        return session_day != other.session_day || ordinal != other.ordinal;
    }
};

struct IntradayBucket {
    const IntradayBucketKey key;
    const int64_t open_ms, end_ms, completion_end_ms;  // a joined final cell completes before its end
    const int64_t grid_end_ms;  // window or session close, independent of a late open
    const bool late_open = false;

    // Clock queries measure the intersection with the session, which can be empty.
    int64_t session_end_ms() const {
        return std::max(open_ms, std::min(end_ms, grid_end_ms));
    }
};

// Only a close inside the remaining interval can shorten a populated bucket.
int64_t clip_intraday_end(int64_t input_ms, int64_t end_ms, int64_t close_ms) {
    return input_ms < close_ms && close_ms < end_ms ? close_ms : end_ms;
}

// Borrow a successful parse for the related points of one feed only.
// The active schedule can still change between those points.
struct IntradayClock {
    const std::string& zone;
    const std::string& session;
    const native_calendar::SessionCalendar* schedule = nullptr;
    bool hours_end_bars = false;  // TimeframeAggregator::set_hours_end_bars
    std::optional<native_calendar::DayPiece> piece = {};  // of a date with these hours of its own

    const native_calendar::SessionCalendar* calendar() {
        if (!schedule) schedule = native_calendar::kept_calendar(session, zone);
        return schedule;
    }

    // A failed calendar parse must be retried even at the same instant.
    bool can_reuse_key(int64_t first, int64_t next) const {
        return first == next && schedule;
    }

    bool trading_session() const {
        // The text-only query uses the empty (UTC) zone.
        if (schedule && (zone.empty() || zone == "UTC")) return has_trading_session(*schedule);
        return has_trading_session(session);
    }
};

// Where a grid by windows can change after `ms`, which lies `into` its session
// day: at the first edge of a window before `until`, else there.
int64_t next_window_edge(const native_calendar::SessionCalendar& cal, int64_t ms, int64_t into,
                         int64_t until) {
    const auto edge = [&](int minute) {
        const auto delta = minute * int64_t{60000} - into;
        if (delta > 0 && delta < until - ms) until = ms + delta;
    };
    for (const auto& window : cal.windows()) {
        const auto start = session_grid_policy::offset(cal, window.start_minutes());
        edge(start);
        edge(start + session_grid_policy::grid_minutes(window));
        edge(start + session_grid_policy::grid_minutes(window, window.extended_end_minutes()));
    }
    return until;
}

/// One pure boundary writer. The key floors the WITHIN-session-day clock, never a continuous multi-day
/// clock; consumers count encountered key changes globally, without counting empty overnight buckets.
///
/// Every reader resolves the day stamp and the boundaries at their own local times and counts widths as
/// elapsed time, as the native calendar does for the chart's bars.
///
/// A declared late open owns bucket zero, including earlier inputs in the same grid.
/// A window or session close clips a cell only when it lies between the input and the next key.
/// The exceptions to origin-anchored opens: under an earlier anchor the day's
/// first bucket opens at the day stamp, after its grid cell; and that late-open bucket's observed
/// prefix, whose first actual input stamp is supplied by the aggregator, never recovered from a
/// relabeled bar or inferred here. Stamp-only readers supply their query as point context for the
/// prefix open; that query may be a grid label and is NOT claimed to be a raw first input.
///
/// EXPECTATION: engine behaviour, not a TradingView measurement. Previously
/// a 13:30 prefix under a 13:45 late open had bounds 13:15/14:15, versus
/// 13:45/14:45 after the open, under the same key. With the supplied 13:30
/// observation, the prefix through 14:44 shares 13:30/14:45 and completes
/// once. Strict origin anchoring without prefix folding would split it.
///
/// `own_day` numbers a session day whose hours stand for this date alone. Its cells go by their
/// openings, so none of them is one of the usual cells of the same day.
IntradayBucket bucket_by_hours(int64_t ms, int64_t bucket_sec, IntradayClock& anchor,
                               const internal::PeriodStamps* late_opens, int64_t prefix_open_ms,
                               const SessionDates::value_type* listed,
                               internal::FeedCell* cell, internal::BarGrid* grid,
                               const int64_t* own_day = nullptr) {
    // A width beyond the clock still covers the whole session. Keep the
    // ordinary positive widths on the same single range check.
    constexpr int64_t max_seconds = std::numeric_limits<int64_t>::max() / 1000;
    if (static_cast<uint64_t>(bucket_sec) - 1 >= static_cast<uint64_t>(max_seconds)) {
        if (bucket_sec <= 0) return {{0, 0}, ms, ms, ms, ms};
        bucket_sec = max_seconds;
    }
    const int64_t bucket_ms = bucket_sec * 1000;
    const auto& tz = anchor.zone;
    const auto* schedule = anchor.calendar();
    if (cell) cell->until = cell->from = ms;
    // A continuous UTC day has a midnight origin, one grid and no
    // offset changes. Restart at midnight even for non-dividing widths.
    // Leave the extreme dates to the checked civil conversions below.
    if (schedule && schedule->all_day() && !schedule->dated() && is_utc_tz(tz)
        && !listed && (!late_opens || late_opens->empty()) && bucket_sec <= kSecPerDay
        && ms >= std::numeric_limits<int64_t>::min() + kMsPerDay
        && ms <= std::numeric_limits<int64_t>::max() - kMsPerDay) {
        const int64_t day = floor_div_day(ms);
        const int64_t midnight = day * kMsPerDay;
        const int64_t ordinal = (ms - midnight) / bucket_ms;
        const int64_t open = midnight + ordinal * bucket_ms;
        const int64_t close = std::min(open + bucket_ms, midnight + kMsPerDay);
        if (cell) {
            cell->offset.reset();
            cell->active = nullptr;
            cell->until = close;
        }
        if (grid) {
            const int64_t next = midnight + kMsPerDay;
            *grid = {ms, next, midnight, bucket_ms, midnight, next, next};
        }
        return {{day, ordinal}, open, close, close, midnight + kMsPerDay};
    }
    std::optional<native_calendar::OpenedDay> entry;  // one of several
    if (schedule && schedule->dated()) entry = native_calendar::opened_on_any_date(*schedule, ms);
    const auto* cal = entry ? entry->hours : schedule;
    const int stamp_minutes = cal ? cal->origin_minutes() : 0;
    const bool window_grid = cal && bucket_sec <= kSecPerDay && cal->has_grid_marks();
    // The grid measures elapsed time from the session-day open, also where the
    // zone changes its offset inside that session day.
    const auto local = calendar_clock_ms(ms, tz, true);
    const int64_t clock = calendar_sum(local, -int64_t{60000} * stamp_minutes);
    int64_t day = floor_div_day(clock);
    int64_t into = (clock % kMsPerDay + kMsPerDay) % kMsPerDay;
    if (anchor.hours_end_bars && !is_utc_tz(tz)) {
        // The day is the one that opened last. In the hour that a clock shows
        // twice, an input behind the opening can read as one before it.
        const auto opening = [&](int64_t d) { return session_wall_minute_ms(d * 1440 + stamp_minutes, tz); };
        if (ms - opening(day) != into) {
            if (ms < opening(day)) --day;
            else if (ms >= opening(day + 1)) ++day;
            into = clock - day * kMsPerDay;
        }
    }
    // An early listed open precedes this day's usual stamp, after yesterday's close.
    const bool early = listed && window_grid && into >= session_grid_policy::regular_end(*cal) * int64_t{60000}
        && listed->second > session_wall_minute_ms((day + 1) * 1440 + stamp_minutes, tz);
    if (early) {
        ++day;
        into = 0;
    }
    const int64_t stamp = day * 1440 + stamp_minutes;
    const auto since_stamp = [&](int64_t at) { return calendar_clock_ms(at, tz, true) - stamp * int64_t{60000}; };
    // The hours of a listed date can open on several days. Count them from its opening.
    const auto days_open = listed && !entry && window_grid ? floor_div_day(-since_stamp(listed->first)) : int64_t{-1};
    // Where the clock can't tell the parts of a day apart, each counts its bars from its own opening.
    const auto piece = !window_grid ? std::nullopt : own_day ? anchor.piece
        : entry ? native_calendar::piece_at(*schedule, *entry, ms) : std::nullopt;
    auto group = window_grid && !piece ? session_grid_policy::grid_at(*cal, static_cast<int>(into / 60000), bucket_ms,
                                                                      static_cast<int>(days_open))
                                       : session_grid_policy::Grid{};
    if (piece) {
        const auto minute = [&](int64_t at) { return static_cast<int>(since_stamp(at) / 60000); };
        group.open = minute(piece->opens);
        group.anchor = minute(piece->counted_from);
        group.close = minute(piece->closes);
        group.extended = minute(piece->late_until);
        group.later_day = !piece->first;
    }
    int close_minute = window_grid ? group.close
        : cal ? session_grid_policy::regular_end(*cal) : 1440;
    int extended_minute = window_grid ? group.extended : close_minute;
    // The grid starts again after 24 hours, and a longer day closes on its last one.
    if (const auto left = entry ? entry->closes - stamp : 0; left > 0 && left < close_minute)
        close_minute = extended_minute = static_cast<int>(left);
    const int64_t day_start = session_wall_minute_ms(stamp, tz);
    const auto at_minute = [&](int minute) { return session_wall_minute_ms(stamp + minute, tz); };
    int64_t grid_start = group.open != 0 ? at_minute(group.open) : day_start;
    auto regular_end = at_minute(close_minute);
    int64_t grid_end = extended_minute != close_minute ? at_minute(extended_minute) : regular_end;
    if (listed) {
        grid_start = group.open == 0 && !group.later_day ? listed->first : std::max(grid_start, listed->first);
        // The listed close ends the day's last group. A group in front of a break ends
        // with its own trading, also where no comma marks the break.
        const bool breaks = window_grid && ms < grid_end
            && group.close < session_grid_policy::regular_end(*cal);
        if (group.next == 1440 && listed->second < at_minute(1440) && !breaks) {
            // A close inside the hours' extension lengthens the last bar, as the hours do. The
            // close of these hours themselves keeps their extension.
            if (listed->second != regular_end) {
                if (listed->second < regular_end || listed->second > grid_end) regular_end = listed->second;
                grid_end = listed->second;
            }
        } else if (window_grid && !breaks && group.extended == group.close
                   && session_grid_policy::joined_over_night(*cal)) {
            // The day goes on behind these 24 hours, so the pause before that cuts no bar.
            regular_end = grid_end = listed->second;
        } else {
            const auto close = window_grid || (cal && cal->windows().size() > 1)
                ? std::min(grid_end, listed->second) : listed->second;
            grid_end = std::max(grid_start, close);
        }
    }
    int64_t origin = group.anchor == group.open ? grid_start : at_minute(group.anchor);
    if (late_opens != nullptr) {
        // An earlier query includes the declared open: prefix and post-open members share key/end.
        const auto it = std::lower_bound(late_opens->begin(), late_opens->end(), grid_start);
        if (it != late_opens->end() && *it < grid_end) origin = *it;
    }
    // The hours' cell, by the rule that the native calendar takes too: a time in their
    // extension counts in front of their close, and no cell opens before the group.
    const auto hours = session_grid_policy::hours_cell(window_grid && !piece ? cal : nullptr, group, origin, grid_start,
        regular_end, group.extended > group.close ? grid_end : regular_end, ms, bucket_ms, at_minute).value();
    const int64_t ordinal = hours.ordinal, grid_open = hours.open, cell_end = hours.end;
    // Validate the caller's prefix-open context; do not infer a first input. A query outside the
    // retained observation's day/bucket has only its own point context, like a stamp-only caller.
    const bool observed_prefix = ordinal == 0 && origin > grid_start
        && prefix_open_ms >= grid_start && prefix_open_ms < origin && prefix_open_ms <= ms;
    // Where trading stops inside this cell, for the day or for a break that
    // outlasts the cell. With hours that end their bars the cell is cut there,
    // and what is left of it is a bar of its own.
    std::optional<int64_t> stop;
    if (anchor.hours_end_bars && window_grid && !piece) {
        const auto trades = [&](int64_t at) {
            return native_calendar::in_session(*schedule, at, native_calendar::window_calendar_memo(*schedule));
        };
        int64_t opened = 0;
        for (const auto& window : cal->windows()) {
            const int start = session_grid_policy::offset(*cal, window.start_minutes());
            if (start < group.open || start >= group.close) continue;
            const auto opens = at_minute(start);
            if (opens >= cell_end) break;
            // The days can leave out what follows, as the day part behind a
            // Friday's night. Trading then ends for the day at this break.
            if (stop && trades(opened) && !trades(opens)) {
                grid_end = regular_end = *stop;
                break;
            }
            stop = at_minute(start + session_grid_policy::grid_minutes(window, window.extended_end_minutes()));
            if (*stop <= grid_open || *stop >= cell_end) stop.reset();
            opened = opens;
        }
    }
    if (anchor.hours_end_bars && cal && grid_open < grid_end && grid_end < cell_end) stop = grid_end;
    const bool behind = stop && ms >= *stop;
    const int64_t actual_open = behind ? *stop : observed_prefix ? prefix_open_ms : std::min(ms, grid_open);
    // A cell inside the session ends by its close. Only a later input needs
    // the next restart, which can be beyond the timestamp range.
    const auto next_open = [&] {
        const auto next = piece && entry ? entry->until_ms : at_minute(group.next);
        return piece ? std::min(piece->next, next) : next;
    };
    const int64_t limit = ms < grid_end ? grid_end : std::max(grid_end, next_open());
    const int64_t end = window_grid && hours.closes(regular_end)
        ? grid_end : std::min(stop && !behind ? *stop : cell_end, limit);
    const int64_t completion_end = clip_intraday_end(ms, end, regular_end);
    if (cell && cal && origin <= grid_start && grid_open <= ms &&
        ms <= std::numeric_limits<int64_t>::max() - kMsPerDay) {
        // The shifted day and the grid must both still hold. A fold or gap of the zone's clock
        // ends them, or the offset is compared where that is not known.
        cell->offset.reset();
        auto until = std::min({completion_end, grid_end, ms + (kMsPerDay - into)});
        if (const auto same = local_offset_until(ms, tz); same > ms) until = std::min(until, same);
        else cell->offset = local - ms;
        cell->active = entry ? cal : nullptr;
        if (entry) until = std::min(until, entry->until_ms);
        if (window_grid) until = next_window_edge(*cal, ms, into, until);
        cell->until = until;
    }
    // A cell that is cut has not the width of the others: it is no cell of a grid.
    if (grid && (listed || cal) && !early && !stop && !observed_prefix
        && ms >= std::max(origin, grid_start) && ms < grid_end
        && grid_end <= std::numeric_limits<int64_t>::max() - std::max(bucket_ms, kMsPerDay)) {
        auto until = entry ? std::min(grid_end, entry->until_ms) : grid_end;
        // Hours of one window take all their cells from the listed day. Others,
        // and days that no list names, read the minute of the day, which moves
        // with the clock only while the zone keeps its offset.
        if (!listed || window_grid || (cal && cal->windows().size() > 1)) {
            until = std::min(until, ms + (kMsPerDay - into));
            if (window_grid) until = next_window_edge(*cal, ms, into, until);
            if (!is_utc_tz(tz)) until = std::min(until, std::max(
                local_offset_until(ms, tz), native_calendar::offset_until(*schedule, ms)));
        }
        // A count that stops for a pause is known for this cell only.
        const bool pauses = window_grid && !piece && cal->windows().size() > 1
            && cal->literal().find('S') != std::string::npos;
        const int64_t close = std::max(actual_open, std::min(end, grid_end));
        if (pauses) *grid = {ms, std::min(until, close), 0, 0, actual_open, 0, close};
        else *grid = {ms, until, origin, bucket_ms, grid_start,
                      window_grid ? std::min(regular_end, grid_end) : grid_end, grid_end};
    }
    const int64_t place = window_grid || entry || own_day ? grid_open : ordinal;
    return {{own_day ? *own_day : entry ? entry->date : day, behind ? ~place : place}, actual_open,
            end, completion_end, grid_end, origin > grid_start};
}

/// The cell of the hours in force at `ms`. A date with hours of its own (TradingCalendarScope::
/// corrected_day) counts its cells by these and from their opening on, as it does when the symbol's
/// text names the date. They lead over a `listed` day. The usual hours count every other date, and
/// what trades on such a date before its own opening.
IntradayBucket intraday_bucket(int64_t ms, int64_t bucket_sec, IntradayClock& anchor,
                               const internal::PeriodStamps* late_opens, int64_t prefix_open_ms,
                               const SessionDates::value_type* listed = nullptr,
                               internal::FeedCell* cell = nullptr, internal::BarGrid* grid = nullptr) {
    using Days = internal::TradingCalendarScope;
    const auto &tz = anchor.zone, &session = anchor.session;
    if (!Days::lists_days(tz, session))
        return bucket_by_hours(ms, bucket_sec, anchor, late_opens, prefix_open_ms, listed, cell, grid);
    // Where the lists can give another answer, a kept cell or grid ends.
    auto until = std::numeric_limits<int64_t>::max();
    const auto end_kept = [&] {
        if (!cell && !grid) return;
        until = std::min(until, Days::unchanged_until(ms, tz, session));
        if (cell) cell->until = std::min(cell->until, until);
        if (grid) grid->until = std::min(grid->until, until);
    };
    if (const auto day = Days::corrected_day(ms, tz, session)) {
        const SessionDates::value_type bounds{day->bounds.open, day->bounds.close};
        if (ms >= bounds.first) {
            const int64_t number = day->date - trading_date_shift(session);
            IntradayClock own{tz, day->hours, nullptr, anchor.hours_end_bars};
            if (!day->carried || day->held.value_or(false))
                own.piece = native_calendar::piece_in_force(ms, tz, session);
            const auto bucket = bucket_by_hours(ms, bucket_sec, own, late_opens, prefix_open_ms,
                                                &bounds, cell, grid, &number);
            end_kept();
            return bucket;
        }
        until = bounds.first;
    }
    const auto bucket = bucket_by_hours(ms, bucket_sec, anchor, late_opens, prefix_open_ms, listed, cell, grid);
    end_kept();
    return bucket;
}

IntradayBucket intraday_bucket(int64_t ms, int64_t bucket_sec, const std::string& tz,
                               const std::string& session, const internal::PeriodStamps* late_opens,
                               int64_t prefix_open_ms, const SessionDates::value_type* listed = nullptr,
                               internal::BarGrid* grid = nullptr) {
    IntradayClock anchor{tz, session};
    return intraday_bucket(ms, bucket_sec, anchor, late_opens, prefix_open_ms, listed, nullptr, grid);
}

// Keep both checked conversions in their original expression for distinct
// timestamps. Even equal timestamps need the first checked conversion.
bool different_buckets(int64_t a, int64_t b, int64_t seconds, const std::string& tz,
                       const std::string& session, const internal::PeriodStamps* late_opens) {
    if (seconds <= 0) return false;
    IntradayClock anchor{tz, session};
    const auto key = [&](int64_t ms) {
        return intraday_bucket(ms, seconds, anchor, late_opens, ms).key;
    };
    if (a != b) return key(a) != key(b);
    const auto first = key(a);
    return !anchor.schedule && first != key(b);
}

// Up to where the instants from `ms` on surely have its key; `ms` where each has to be compared.
int64_t same_bucket_until(int64_t ms, int64_t seconds, const std::string& tz, const std::string& session,
                          const internal::PeriodStamps* late_opens) {
    IntradayClock anchor{tz, session};
    internal::FeedCell cell;
    cell.until = ms;
    intraday_bucket(ms, seconds, anchor, late_opens, ms, nullptr, &cell);
    // The zone's offset or the hours in force can change before the cell ends.
    return cell.offset || cell.active ? ms : cell.until;
}

}  // namespace

static IntradayBucket chart_intraday_bucket(int64_t ms, int64_t bucket_sec,
                                            const std::string& tz, const std::string& session) {
    return intraday_bucket(ms, bucket_sec, tz, session, chart_late_day_opens(tz, session), ms);
}

int64_t session_intraday_bucket_open_ms(int64_t ms, int64_t bucket_sec,
                                        const std::string& tz,
                                        const std::string& session) {
    return chart_intraday_bucket(ms, bucket_sec, tz, session).open_ms;
}

int64_t session_intraday_bucket_end_ms(int64_t ms, int64_t bucket_sec,
                                       const std::string& tz,
                                       const std::string& session) {
    return chart_intraday_bucket(ms, bucket_sec, tz, session).session_end_ms();
}

int64_t session_intraday_bucket_end_ms(int64_t ms, int64_t bucket_sec, const std::string& tz,
                                       const std::string& session, internal::BarGrid& grid) {
    grid = {};
    return intraday_bucket(ms, bucket_sec, tz, session, chart_late_day_opens(tz, session), ms,
                           nullptr, &grid).session_end_ms();
}

namespace {

/// Session-day trading windows, as minute offsets over [0, 1440) from the
/// first declared open. session_grid_policy::offset measures each window
/// from the active schedule's origin, independently of its grid anchor.
/// "0900-1130,1230-1500" -> [0, 150), [210, 360). End <= start wraps a
/// window into the next civil day; equal ends mean a whole day. Opens
/// before the origin fall on the next civil day, and pieces beyond the
/// cycle end continue at its start. Overlapping or touching windows merge.
/// Each positive run consumes at least a minute and, except for the
/// last one, a minute of gap. The grid therefore admits at most 720.
struct SessionDaySchedule {
    int count = 0;
    int open[CacheDefaults::calendar_span_limit];
    int close[CacheDefaults::calendar_span_limit];
    const int* opens() const { return open; }
    const int* closes() const { return close; }
};

bool parse_session_breaks(const native_calendar::SessionCalendar* calendar, SessionDaySchedule& out) {
    out.count = 0;
    if (!calendar || calendar->windows().size() < 2) return false;
    // For equal starts only the furthest end affects the union. Visiting
    // the minute grid in order also handles unsorted and wrapping pieces.
    int end[1440]{};
    for (const auto& window : calendar->windows()) {
        const int open = session_grid_policy::offset(*calendar, window.start_minutes());
        const int close = open + session_grid_policy::grid_minutes(window);
        end[open] = std::max(end[open], std::min(close, 1440));
        if (close > 1440) end[0] = std::max(end[0], close - 1440);
    }
    for (int minute = 0; minute < 1440; ++minute) {
        if (!end[minute]) continue;
        if (!out.count || minute > out.close[out.count - 1]) {
            out.open[out.count] = minute;
            out.close[out.count++] = end[minute];
        } else {
            auto& close = out.close[out.count - 1];
            close = std::max(close, end[minute]);
        }
    }
    return out.count != 0;
}

}  // namespace

static const std::string& anchor_utc() {
    static const std::string s = "UTC";
    return s;
}
static const std::string& empty_session() {
    static const std::string s;
    return s;
}

// ─── Session-day anchors (shared by security keys, VWAP, tf_change, time()) ──

static int64_t floor_div_day(int64_t ms) {
    int64_t d = ms / kMsPerDay;
    if (ms < 0 && ms % kMsPerDay != 0) --d;
    return d;
}

/// Days from the date a session opens on to the one it closes on.
static int closing_date_shift(const native_calendar::SessionCalendar& calendar) {
    return (calendar.origin_minutes() + session_grid_policy::regular_end(calendar) - 1) / 1440;
}

/// Length of the first session window in minutes: 0930-1600 -> 390,
/// 1700-1700 -> 1440 (wraps midnight), 24x7/empty -> 1440.
/// Length of the session DAY in minutes, from its open to its close: the
/// single window's length (0930-1600 -> 390, 1700-1700 -> 1440, 24x7/empty
/// -> 1440), and from the first window's open to the last window's close for a
/// session with breaks (0900-1130,1230-1500 -> 360, not the first window's
/// 150). Extensions never move the daily close.
static int trading_date_shift(const native_calendar::SessionCalendar* calendar) {
    if (!calendar || calendar->dated()) return 0;
    return std::max(closing_date_shift(*calendar), native_calendar::named_date_ahead(*calendar));
}
static int trading_date_shift(const std::string& session) {
    return trading_date_shift(native_calendar::kept_calendar(session, {}));
}

/// Days from a session-day's nominal OPEN date to its TradingView trading
/// date: the local date the session closes on (last instant before the
/// close), or a later one that its windows name. 1700-1700 -> +1 (the
/// Sunday-17:00 open is Monday's bar), 1830F-2130F -> +1; 0930-1600,
/// 0000-0000 and 24x7 -> 0. So do several entries, whose days are numbered
/// by trading date.
int internal::session_trading_date_shift_days(const std::string& session) {
    return trading_date_shift(session);
}

/// Wall-clock instant (UTC-encoded local time) at which session-day `d`
/// opens: d * day + session open. Pure integer math on the exchange clock.
static int64_t session_day_open_nominal_ms(int64_t d, const std::string& session) {
    return numbered_day(session, {}, d).opens * 60000;
}

/// Real epoch of a session boundary (UTC-encoded local time, minute-aligned).
static int64_t nominal_to_real_ms(int64_t nominal, const std::string& tz) {
    return session_wall_minute_ms(nominal / 60000, tz);
}

/// Real epoch of session-day `d`'s OPEN: the first traded instant.
static int64_t session_day_open_real_ms(int64_t d, const std::string& tz,
                                        const std::string& session) {
    return session_wall_minute_ms(numbered_day(session, tz, d).opens, tz);
}

/// The daily bar is stamped where the hours of its day open, also when trading starts later.
static int64_t session_day_stamp_real_ms(int64_t d, const std::string& tz,
                                         const std::string& session) {
    return session_day_open_real_ms(d, tz, session);
}

/// Where a week or a month opens whose first session-day is `d`: with its first date that trades. By one entry a date
/// that the hours leave out opens as well. By several it does if rows or a file show that it trades (trading_day.hpp).
/// Else the next date that they name opens the period, also if this Monday holds the trading of the Sunday `d`.
static int64_t period_stamp_real_ms(int64_t d, const std::string& tz, const std::string& session) {
    const auto day = numbered_day(session, tz, d);
    const auto own = day.left_out ? internal::trading_day_behind(d - 1, tz, session) : std::nullopt;
    const auto named = day.left_out
        ? native_calendar::listed_from(*native_calendar::kept_calendar(session, tz), d) : std::nullopt;
    if (named && own && (own->date + 1) * 1440 <= named->opens) return own->opens;
    return session_wall_minute_ms(named ? named->opens : day.opens, tz);
}

using DaySpan = internal::DaySpan;
static int64_t civil_session_day(int64_t ms, int64_t d, const std::string& tz,
                                 const std::string& session, DaySpan* span);

// ─── Native daily partition (chart-level; see timeframe.hpp) ──────────────────

static void date_lone_day(NativeDayPartition& day);

namespace {

/// The active partition for whoever reads it. A lone day (internal::set_lone_day)
/// gets its date, its week and its month here, once.
const NativeDayPartition* dated(const NativeDayPartition* p) {
    if (p && p->stamps.size() == 1 && p->trade_day.empty()) date_lone_day(const_cast<NativeDayPartition&>(*p));
    return p;
}

/// The active partition when it keys the very clock a caller asks about:
/// tz and session equal to the partition's (the chart symbol's), so another
/// symbol's request.security clock, and every run without an installed
/// partition, read the nominal rules. The active partition is the calling
/// thread's (internal::runtime_ambient).
const NativeDayPartition* matching_clock(const std::string& tz, const std::string& session) {
    const NativeDayPartition* p = internal::runtime_ambient().day_partition;
    return p && p->tz == tz && p->session == session ? dated(p) : nullptr;
}

const NativeDayPartition* matching_day_partition(const std::string& tz,
                                                 const std::string& session) {
    const auto* p = matching_clock(tz, session);
    return p && !p->stamps.empty() ? p : nullptr;
}

/// The day of the usual hours that opened last. The noon offset alone can name its neighbour.
int64_t session_day_index_nominal(int64_t ms, const std::string& tz,
                                  const std::string& session) {
    return civil_session_day(ms, floor_div_day(intraday_clock_ms(ms, tz, session)), tz, session, nullptr);
}

const internal::PeriodStamps* chart_late_day_opens(const std::string& tz,
                                                 const std::string& session) {
    const auto* p = matching_clock(tz, session);
    return p && !p->late_opens.empty() ? &p->late_opens : nullptr;
}

}  // namespace

static int64_t session_day_close_real_ms(int64_t d, const std::string& tz, const std::string& session);
static int64_t calendar_session_day(int64_t ms, const std::string& tz, const std::string& session);

template<class Stamps>
static Stamps collect_late_opens(const std::string& tz, const std::string& session,
        const Stamps& stamps, detail::FeedTimes input, int n_input, const std::string& directory) {
    Stamps late;
    // Both sequences are sorted, and a stamp's session-day stamp never
    // decreases along the stamps, so one pass over the input bars serves
    // every stamp.
    int j = 0;
    int64_t prev = 0;
    // Beside a chart with early and late trading the daily bars have its regular hours
    // alone. A day that opens with these is not late, also where it had no early trade.
    const auto* const symbol = internal::TradingCalendarScope::symbol_in_force(tz, session);
    const auto* const regular = symbol && symbol->session_kind == "extended" && !symbol->regular_hours.empty()
        ? &symbol->regular_hours : nullptr;
    // A file can stamp all its days at a time behind the opening, as at 18:00 beside 1700-1700. Where most of
    // them have a bar before such a stamp, one without it has not opened late. It is the same time of day by the
    // exchange's clock or by UTC. A day of which the input has no bar at all tells nothing.
    std::optional<std::array<std::array<int, 1440>, 2>> traded_before;  // days with such a bar less those without
    const auto times = [&](int64_t stamp) {
        const auto minute = [](int64_t clock) {
            return static_cast<std::size_t>((clock % kMsPerDay + kMsPerDay) % kMsPerDay / 60'000);
        };
        return std::array<std::size_t, 2>{minute(calendar_clock_ms(stamp, tz, true)), minute(stamp)};
    };
    const auto keep = [&](Stamps& list, int64_t stamp) {
        if constexpr (std::is_same_v<Stamps, internal::PeriodStamps>) {
            if (list.empty() && detail::StoreMemory::current() && detail::StoreMemory::current()->limited())
                list.reserve(stamps.size(), directory);
        }
        list.push_back(stamp);
    };
    for (std::size_t k = 0; k < stamps.size(); ++k) {
        const int64_t stamp = stamps[k];
        if (k > 0 && stamp <= prev) return {};
        prev = stamp;
        const int64_t day = session_day_index_nominal(stamp, tz, session);
        const int64_t day_stamp = session_day_stamp_real_ms(day, tz, session);
        // Inside the session-day's scheduled hours only: a stamp at or after
        // its close dates no late open the template could hold (a venue that
        // dates its daily bars at midnight or at the close).
        if (stamp <= day_stamp) continue;
        const int64_t day_close = session_day_close_real_ms(day, tz, session);
        if (stamp >= day_close) continue;
        // Midnight, by the exchange's clock or by UTC, lies inside hours that run over it. Such a
        // stamp carries only a date there, too.
        if (stamp % kMsPerDay == 0 || calendar_clock_ms(stamp, tz) % kMsPerDay == 0) continue;
        if (regular && stamp == session_day_stamp_real_ms(
                session_day_index_nominal(stamp, tz, *regular), tz, *regular)) continue;
        while (j < n_input && input[j] < day_stamp) ++j;
        // An input bar between the day stamp and the native stamp traded
        // before the stamp: the day did not open there.
        const bool traded = j < n_input && input[j] < stamp;
        if (j < n_input && input[j] < day_close) {
            if (!traded_before) traded_before.emplace();
            const auto at = times(stamp);
            for (std::size_t clock = 0; clock < at.size(); ++clock)
                (*traded_before)[clock][at[clock]] += traded ? 1 : -1;
        }
        if (!traded) keep(late, stamp);
    }
    const auto by_habit = [&](int64_t stamp) {
        const auto at = times(stamp);
        return (*traded_before)[0][at[0]] > 0 || (*traded_before)[1][at[1]] > 0;
    };
    if (!traded_before || std::none_of(late.begin(), late.end(), by_habit)) return late;
    Stamps others;
    for (const int64_t stamp : late)
        if (!by_habit(stamp)) keep(others, stamp);
    return others;
}

std::vector<int64_t> native_late_day_opens(const std::string& tz, const std::string& session,
        const std::vector<int64_t>& stamps, const Bar* input_bars, int n_input) {
    return collect_late_opens(tz, session, stamps, input_bars, input_bars ? n_input : 0, {});
}

internal::PeriodStamps internal::late_day_opens(const std::string& tz, const std::string& session,
        const PeriodStamps& stamps, detail::FeedTimes input, int n_input, const std::string& directory) {
    return collect_late_opens(tz, session, stamps, input, n_input, directory);
}

static int stamp_index(const internal::PeriodStamps& stamps, int64_t last_bound, int64_t ms) {
    const auto it = std::upper_bound(stamps.begin(), stamps.end(), ms);
    if (it == stamps.begin() || (it == stamps.end() && ms >= last_bound)) return -1;
    return static_cast<int>(it - stamps.begin()) - 1;
}

static int64_t stamp_index_until(const internal::PeriodStamps& stamps, int64_t last_bound, int64_t ms) {
    const int k = stamp_index(stamps, last_bound, ms);
    if (k < 0) return ms;
    const auto next = static_cast<std::size_t>(k) + 1;
    return next < stamps.size() ? stamps[next] : last_bound;
}

int native_day_partition_index(const NativeDayPartition& p, int64_t ms) {
    return stamp_index(p.stamps, p.last_bound, ms);
}

int64_t native_day_partition_until(const NativeDayPartition& p, int64_t ms) {
    return stamp_index_until(p.stamps, p.last_bound, ms);
}

static std::optional<int64_t> day_by_hours(int64_t ms, const std::string& tz, const std::string& session);
static std::optional<int64_t> partition_trade_day(int64_t ms, const std::string& tz, const std::string& session) {
    const auto* p = matching_day_partition(tz, session);
    const int k = p ? native_day_partition_index(*p, ms) : -1;
    if (k >= 0) return p->trade_day[static_cast<std::size_t>(k)];
    // Behind the last of these days the hours say for which date a night counts, whether the exchange's
    // daily bars, a list or the chart's own bars have given the days.
    return p && ms >= p->last_bound ? day_by_hours(ms, tz, session) : std::nullopt;
}

const NativeDayPartition* set_active_native_day_partition(const NativeDayPartition* p) {
    internal::RuntimeAmbient& ambient = internal::runtime_ambient();
    const NativeDayPartition* prev = ambient.day_partition;
    ambient.day_partition = internal::active_day_partition_value(p);
    return prev;
}

const NativeDayPartition* active_native_day_partition() {
    return dated(internal::runtime_ambient().day_partition);
}

namespace internal {
int64_t session_trading_day_index(int64_t ms, const std::string& tz,
                                  const std::string& session) {
    return session_day_index_nominal(ms, tz, session);
}
int64_t session_trading_day_index(int64_t ms, const std::string& tz,
                                  const std::string& session, int64_t& until) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    const bool several = calendar && calendar->dated();
    const auto local = calendar_clock_ms(ms, tz);
    const auto shifted = several ? local : session_relative_ms(local, calendar);
    // The noon offset, active date and session ordinal must all hold.
    const auto left = [](int64_t stamp) {
        return kMsPerDay - (stamp % kMsPerDay + kMsPerDay) % kMsPerDay;
    };
    const auto duration = std::min({left(ms), left(local), left(shifted)});
    until = ms <= std::numeric_limits<int64_t>::max() - duration ? ms + duration : ms;
    if (several) return opened_date(ms, tz, session, &until);
    DaySpan span{ms, until};
    const auto opened = civil_session_day(ms, floor_div_day(shifted), tz, session, &span);
    until = span.end;
    return opened;
}
} // namespace internal

// An overnight day can start several civil dates before its final window.
// Use its interval open for both grouping and labelling the unstamped series.
// Several entries number that day by its trading date and need no interval.
static std::optional<int64_t> masked_overnight_day_open(int64_t ms, const std::string& tz,
                                                        const std::string& session) {
    const auto* calendar = native_calendar::window_mask_calendar(session, tz, ms);
    if (!calendar || calendar->dated() || !native_calendar::extends_past_midnight(*calendar))
        return std::nullopt;
    // A regular UTC cycle with both dates enabled has no earlier closed
    // dates to fold into its trading day. The ordinary stamp is its open.
    if (is_utc_tz(tz)) {
        const auto day = session_day_index_nominal(ms, tz, session);
        const auto weekday = static_cast<unsigned>(((day + 4) % 7 + 7) % 7);
        const auto days = (1u << (weekday + 1)) | (1u << ((weekday + 1) % 7 + 1));
        if ((calendar->day_mask() & days) == days) return session_day_stamp_real_ms(day, tz, session);
    }
    static const auto daily = *native_calendar::parse_timeframe("D");
    auto& memo = native_calendar::window_calendar_memo(*calendar);
    if (const auto interval = native_calendar::interval_containing(*calendar, daily, ms, memo))
        return interval->open_ms;
    return std::nullopt;
}

int64_t session_day_index(int64_t ms, const std::string& tz,
                          const std::string& session) {
    // A day that began on a listed holiday has the number of its trading date on
    // every bar. Its own hours can count from the evening before a weekend.
    if (const auto date = internal::TradingCalendarScope::filed_date(ms, tz, session))
        return *date - trading_date_shift(session);
    // Under the chart's native daily partition the ordinal is the period's
    // TRADE day -- the session-day of its last chart bar -- so the merged
    // Memorial-Day bar (Sun 17:00 CT through Tue 16:00) is one day for
    // ta.vwap's anchor and the D/W/M keys, and a period's ordinal equals the
    // nominal one wherever the two calendars agree.
    if (const auto day = partition_trade_day(ms, tz, session)) return *day;
    // A date with hours of its own can have taken the night of this day, and has its number then.
    if (const auto open = masked_overnight_day_open(ms, tz, session))
        return session_day_index_nominal(
            internal::TradingCalendarScope::behind_own_dates(ms, *open, tz, session), tz, session);
    return session_day_index_nominal(ms, tz, session);
}

/// Epoch day (days since 1970-01-01) of the first session-day of the
/// D/W/M period containing session-day `d`.
static int64_t session_period_first_day(int64_t d, int shift, CalendarPeriod period) {
    if (period == CalendarPeriod::DAY || period == CalendarPeriod::NONE) return d;
    const int64_t td = d + shift;                       // trading date (epoch day)
    if (period == CalendarPeriod::WEEK) {
        // 1970-01-01 (day 0) was a Thursday: tm_wday 4. Monday-start weeks
        // over trading dates: forex Sun-17:00 opens are Monday's trading
        // date and start the week; equities / 24x7 start Monday 09:30 / 00:00.
        const int wday = static_cast<int>(((td + 4) % 7 + 7) % 7);   // 0=Sun
        const int days_from_mon = (wday + 6) % 7;
        return td - days_from_mon - shift;
    }
    // MONTH: first-of-month of the trading date.
    time_t secs = static_cast<time_t>(td * kSecPerDay);
    struct tm g {};
    gmtime_r(&secs, &g);
    return td - (g.tm_mday - 1) - shift;
}

static int64_t session_period_first_day(int64_t d, const std::string& session,
                                        CalendarPeriod period) {
    if (period == CalendarPeriod::DAY || period == CalendarPeriod::NONE) return d;
    return session_period_first_day(d, trading_date_shift(session), period);
}

int64_t session_period_open_ms(int64_t ms, const std::string& tz,
                               const std::string& session,
                               CalendarPeriod period) {
    if (period == CalendarPeriod::NONE) return ms;
    if (const auto group = internal::TradingPeriod::at(ms, tz, session, period)) return group->open;
    if (period == CalendarPeriod::DAY) {
        const auto day = internal::TradingCalendarScope::corrected_day(ms, tz, session);
        if (const auto early = internal::TradingCalendarScope::early_open(ms, tz, session, day)) return *early;
        if (day) return day->bounds.open;
        if (const NativeDayPartition* p = matching_day_partition(tz, session)) {
            const int k = native_day_partition_index(*p, ms);
            if (k >= 0) return p->stamps[static_cast<std::size_t>(k)];
        }
        if (const auto open = masked_overnight_day_open(ms, tz, session))
            return internal::TradingCalendarScope::evening_open(ms, *open, tz, session);
    }
    // The period's bar opens where its first session-day's D bar does: the
    // day stamp (the first window's open).
    const int64_t own_day = calendar_session_day(ms, tz, session);
    const int64_t d = session_period_first_day(own_day, session, period);
    // One look at the hours gives the opening and the trading date. Several entries number their days by that date.
    const auto numbered = numbered_day(session, tz, d);
    const auto open = numbered.left_out && d != own_day ? period_stamp_real_ms(d, tz, session)
                                                        : session_wall_minute_ms(numbered.opens, tz);
    const auto first = d + (numbered.closes ? 0 : trading_date_shift(numbered.hours));
    // A date with hours of its own in front of this day can have taken its first window.
    return period == CalendarPeriod::DAY
        ? internal::TradingCalendarScope::behind_own_dates(ms, open, tz, session, first)
        : internal::TradingCalendarScope::early_period_open(ms, first, open, tz, session);
}

/// Epoch day of the first session-day of the W/M period FOLLOWING the one
/// that contains session-day `d`. The period can be of several weeks or
/// months, counted as TradingPeriod::at counts them.
static int64_t session_period_next_first_day(int64_t d, const std::string& session,
                                             CalendarPeriod period, int count = 1,
                                             internal::WeekCount weeks = internal::WeekCount::each_year) {
    const int shift = trading_date_shift(session);
    const int64_t first = session_period_first_day(d, session, period) + shift;
    return internal::joined_period(first, period, count, weeks).last + 1 - shift;
}

/// Exclusive close (real epoch ms) of session-day `d`: its open plus the
/// session length (16:00 ET on equities, the next 17:00 ET on forex).
/// A date that several entries leave out, such as a Saturday, can trade all the same, as with a bar of its own on file.
/// The list of trading days (trading_day.hpp) knows it. It is over with its own close, and not with that of the next.
static int64_t session_day_close_real_ms(int64_t d, const std::string& tz,
                                         const std::string& session) {
    const auto day = numbered_day(session, tz, d);
    if (const auto own = day.left_out ? internal::trading_day_of(d, tz, session) : std::nullopt) return own->closes;
    if (day.closes) return session_wall_minute_ms(*day.closes, tz);
    const int length = day.hours ? session_grid_policy::regular_end(*day.hours) : 1440;
    return session_wall_minute_ms(day.opens + length, tz);
}

/// The day that holds `ms`, if it is such a date with a bar of its own on file. By the text the night of the next
/// date, a Monday, can have begun before it.
static std::optional<internal::TradingDay> left_out_day_at(int64_t ms, const std::string& tz,
                                                           const std::string& session) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || !hours->dated()) return std::nullopt;
    // Each row asks, and nearly every run has no such day. Whoever lends the days can still know one.
    if (!internal::can_hold_left_out_date(tz, session) && !internal::TradingDayScope::in_force(tz, session))
        return std::nullopt;
    auto day = internal::trading_day_at(ms, tz, session);
    if (day && (day->by != internal::TradingDay::By::file || internal::named_by_hours(day->date, tz, session)))
        day.reset();
    return day;
}

/// Where the usual hours open the week or month of session-day `d`, whose first day is `first`.
/// A night can count for the next day that trades: then that opening lies before a weekend.
static int64_t usual_period_open_ms(int64_t d, int64_t first, const std::string& tz,
                                    const std::string& session, CalendarPeriod period) {
    if (d == first) return period_stamp_real_ms(first, tz, session);
    const NativeDayPartitionScope nominal(nullptr);
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    return session_period_open_ms(session_day_close_real_ms(d, tz, session) - 1, tz, session, period);
}

template <typename TradeDayAt>
static void project_day_partition(NativeDayPartition& p, TradeDayAt trade_day_at,
                                  std::size_t projection_cache_bytes,
                                  const std::string& scratch_directory) {
    detail::FeedProjectionBuilder<int64_t> trade_days(scratch_directory, true);
    detail::FeedProjectionBuilder<int64_t> week_opens(scratch_directory, true);
    detail::FeedProjectionBuilder<int64_t> month_opens(scratch_directory, true);
    int64_t prev_week = 0, prev_month = 0;
    int64_t week_open = 0, month_open = 0;
    for (std::size_t k = 0; k < p.stamps.size(); ++k) {
        const int64_t stamp = p.stamps[k];
        const int64_t td = trade_day_at(k);
        trade_days.append(td);
        // Consecutive days in the same week or month share its first stamp.
        // The first day may start mid-period, so it keeps the earlier of its
        // own stamp and the nominal start.
        const int64_t week = session_period_first_day(td, p.session, CalendarPeriod::WEEK);
        const int64_t month = session_period_first_day(td, p.session, CalendarPeriod::MONTH);
        if (k == 0) {
            week_open = std::min(stamp, usual_period_open_ms(td, week, p.tz, p.session, CalendarPeriod::WEEK));
            month_open = std::min(stamp, usual_period_open_ms(td, month, p.tz, p.session, CalendarPeriod::MONTH));
        } else {
            if (week != prev_week) week_open = stamp;
            if (month != prev_month) month_open = stamp;
        }
        week_opens.append(week_open);
        month_opens.append(month_open);
        prev_week = week;
        prev_month = month;
    }
    p.trade_day = trade_days.finish(projection_cache_bytes);
    p.week_open = week_opens.finish(projection_cache_bytes);
    p.month_open = month_opens.finish(projection_cache_bytes);
}

bool build_native_day_partition(NativeDayPartition& out,
                                const std::string& tz,
                                const std::string& session,
                                const internal::PeriodStamps& stamps,
                                const Bar* input_bars, int n_input, const std::string& scratch_directory) {
    return build_native_day_partition(out, tz, session, stamps, input_bars,
                                      n_input, detail::kFeedProjectionCacheBytes, scratch_directory);
}

struct SessionDates::Extent {
    // std::pair's default constructor need not be declared noexcept in
    // C++17. Start its lifetime in the aligned scratch extent explicitly.
    static_assert(std::is_trivially_destructible_v<value_type>);
    detail::ScratchArray<std::byte> storage;
    value_type* days;
    Extent(std::size_t n, std::size_t bytes, const std::string& directory, ScratchIoPolicy io)
        : storage(n * sizeof(value_type), bytes, directory, io, detail::Store::days),
          days(::new (storage.data()) value_type[n]) {}
};

const SessionDates::value_type* SessionDates::begin() const noexcept {
    static constexpr value_type empty_range{};
    return extent_ ? extent_->days : plain_.empty() ? &empty_range : plain_.data();
}

void SessionDates::prepare(std::size_t n, const std::string& directory, ScratchIoPolicy io) {
    const auto& memory = detail::StoreMemory::current();
    if (!n || !memory || !memory->limited()) return;
    if (n > plain_.max_size())
        throw coded<std::bad_array_new_length>(
            RunFailureCode::out_of_memory, {}, std::bad_array_new_length{});
    extent_ = std::make_shared<Extent>(n, memory->limit(detail::Store::days), directory, io);
}

void SessionDates::emplace_back(int64_t open, int64_t close) {
    if (!extent_) {
        plain_.emplace_back(open, close);
        return;
    }
    if (!extent_.unique() || used_ >= extent_->storage.size() / sizeof(value_type))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "invalid session date append");
    extent_->days[used_++] = {open, close};
}

void SessionDates::admit(const std::string& directory, ScratchIoPolicy io) {
    if (empty()) return;
    SessionDates next;
    next.prepare(size(), directory, io);
    if (!next.extent_ && !extent_) return;
    for (const auto& day : *this) next.emplace_back(day.first, day.second);
    next.rows_ahead_ = rows_ahead_;
    *this = std::move(next);
}

void SessionDates::discard_pages() const noexcept {
    if (extent_) extent_->storage.discard_pages();
}

int64_t calendar_trade_instant(const SessionDates& days,
                               int64_t stamp, int64_t fallback) {
    const auto day = std::upper_bound(days.begin(), days.end(), stamp,
        [](int64_t t, const auto& row) { return t < row.second; });
    return day == days.end() ? fallback : day->second - 1;
}

int64_t session_close_date(int64_t close, const std::string& tz) {
    return floor_div_day(calendar_clock_ms(close - 1, tz, true));
}

int64_t internal::session_trading_date(int64_t close, const std::string& tz, const std::string& session) {
    const auto date = session_close_date(close, tz);
    // Only windows with F can all close before the date they count from.
    const auto* calendar = session.find('F') == session.npos ? nullptr : native_calendar::kept_calendar(session, {});
    if (!calendar || calendar->dated()) return date;
    return date + std::max(0, native_calendar::named_date_ahead(*calendar) - closing_date_shift(*calendar));
}

const SessionDates::value_type* dated_session(const SessionDates& dates, int64_t ms) {
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::days_searched_for_test;
#endif
    const auto day = std::upper_bound(dates.begin(), dates.end(), ms,
        [](int64_t t, const auto& row) { return t < row.second; });
    return day != dates.end() && day->first <= ms ? &*day : nullptr;
}

std::optional<SessionPeriod> dated_period(const SessionDates& dates, int64_t ms,
        const native_calendar::Timeframe& tf, const std::string& tz, const std::string& session) {
    const auto* day = dated_session(dates, ms);
    return day ? dated_period(dates, *day, ms, tf, tz, session) : std::nullopt;
}

std::optional<SessionPeriod> internal::requested_period(
        const TimeframeAggregator& request, const SessionDates& listed, int64_t ms,
        const native_calendar::Timeframe& tf, const std::string& tz, const std::string& session, BarGrid* grid) {
    if (grid) *grid = {};
    if (const auto* const own = tf.is_fixed() ? nullptr : request.own_period(ms)) {
        if (grid) *grid = {ms, own->second, 0, 0, own->first, 0, own->second};
        return SessionPeriod{own->first, own->second};
    }
    const auto* const cut = listed.empty() || tf.is_fixed() ? nullptr : request.cut_days();
    const auto& days = cut ? request.days_on(listed) : listed;
    const auto* const day = dated_session(days, ms);
    if (!day) return std::nullopt;
    if (!cut) {
        auto period = dated_period(listed, *day, ms, tf, tz, session, grid);
        // The last bar on file can end inside the listed day. What trades behind it doesn't open with that bar.
        if (const auto* const own = period && !tf.is_fixed() ? request.own_period(period->open) : nullptr) {
            period->open = own->second;
            if (grid) grid->first = own->second;
        }
        return period;
    }
    // What trades behind a day's close and ahead of its cut has the day's last moment on the list.
    const auto& own = listed[static_cast<std::size_t>(day - days.begin())];
    auto period = dated_period(listed, own, std::min(ms, own.second - 1), tf, tz, session, grid);
    if (!period) return period;
    const auto closes = [&](const SessionDates::value_type& on_file) {
        return listed[static_cast<std::size_t>(&on_file - cut->begin())].second;
    };
    if (const auto* const before = dated_session(*cut, period->open); before && closes(*before) <= period->open)
        period->open = before->second;
    if (const auto* const last = dated_session(*cut, period->close - 1); last && closes(*last) < last->second)
        period->close = last->second;
    if (grid && grid->from < grid->until) {
        grid->from = ms;
        if (grid->until == own.second) grid->until = day->second;
        grid->first = period->open;
        grid->end = period->close;
    }
    return period;
}

// Whether the list begins a week or a month with the day that holds `ms`, or else with the next one. Ahead of its first
// day and behind its last one nothing tells it.
static bool begins_on_list(const SessionDates& listed, int64_t ms, CalendarPeriod unit, const std::string& tz,
                           const std::string& session) {
    const auto* const day = std::upper_bound(listed.begin(), listed.end(), ms,
        [](int64_t time, const auto& one) { return time < one.second; });
    if (day == listed.begin() || day == listed.end()) return true;
    const internal::TradingCalendarScope list_alone(nullptr, nullptr, nullptr);
    const auto period = internal::TradingPeriod::at(day->first, tz, session, unit, 1, &listed);
    return !period || period->open >= day[-1].second;
}

bool internal::holds_other_days(const std::vector<Bar>& bars, CalendarPeriod unit, const SessionDates& listed,
                                const Bar* days, std::size_t count, bool ended, const std::string& tz,
                                const std::string& session) {
    if (unit < CalendarPeriod::WEEK || listed.empty() || bars.empty()) return false;
    const auto* const end = days + count;
    return std::any_of(bars.begin() + 1, bars.end(), [&](const Bar& bar) {
        const auto* const day = std::lower_bound(days, end, bar.timestamp,
            [](const Bar& one, int64_t ms) { return one.timestamp < ms; });
        // A price that the day before has as well tells nothing.
        return day != days && day != end && day->open == bar.open && day[-1].open != bar.open
            && !begins_on_list(listed, day->timestamp - (ended ? 1 : 0), unit, tz, session);
    });
}

std::optional<SessionPeriod> internal::period_on_list(
        const TimeframeAggregator& request, const SessionDates& listed, int64_t from, const std::vector<Bar>& bars,
        std::size_t at, const native_calendar::Timeframe& tf, const std::string& tz, const std::string& session) {
    const auto unit = tf.unit() == native_calendar::TimeframeUnit::Week ? CalendarPeriod::WEEK
        : tf.unit() == native_calendar::TimeframeUnit::Month ? CalendarPeriod::MONTH : CalendarPeriod::NONE;
    const auto& days = request.days_on(listed);
    const bool longer = unit != CalendarPeriod::NONE && !request.own_period(from);
    const auto* day = longer ? dated_session(days, from) : nullptr;
    // Between two days the stamp of a week or a month stands for the later one: the last close in front of it does, and
    // so does the opening of a Monday that the list leaves out. So it is for a file that has the weeks and months of
    // the list, which shows at both ends of this bar. No bar is in front of the first one, and none behind the last.
    const auto begins = [&](std::size_t place, int64_t stamp) {
        return place == 0 || place == bars.size() || begins_on_list(listed, stamp, unit, tz, session);
    };
    if (longer && !day && !days.empty() && days.front().first < from && from < days.back().first && begins(at, from)
        && begins(at + 1, at + 1 < bars.size() ? bar_counts_from(bars, at + 1, unit, tz, session) : from)) {
        day = std::upper_bound(days.begin(), days.end(), from,
                               [](int64_t ms, const auto& one) { return ms < one.first; });
        from = day->first;
    }
    if (!day) return requested_period(request, listed, from, tf, tz, session);
    const auto last_of_day = [&] { return listed[static_cast<std::size_t>(day - days.begin())].second - 1; };
    const auto by_hours = [&] {
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const NativeDayPartitionScope no_file(nullptr);
        return session_period_key(session_covered_instant_ms(last_of_day(), tz, session), tz, session, unit);
    };
    const auto own = by_hours();
    for (; day != days.end() && by_hours() == own; ++day) {
        // The daily bars can lack this date. It lies in the day before then, up to its last moment.
        if (session_period_key(last_of_day(), tz, session, unit) != own) continue;
        from = std::max(from, last_of_day());
        break;
    }
    return requested_period(request, listed, from, tf, tz, session);
}

// The width of a parsed time frame in minutes or seconds, without its text. The
// text's own reader still refuses one that is too long for it.
static int64_t fixed_seconds(const native_calendar::Timeframe& tf) {
    const auto seconds = native_calendar::fixed_bucket_ms(tf) / 1000;
    return seconds <= std::numeric_limits<int>::max() ? seconds : internal::tf_to_clock_seconds(tf.literal());
}

// The session-day whose week or month holds `ms`. A day on file can open before the usual
// hours of its date, or on the date before a day without a session.
static int64_t filed_session_day(int64_t ms, const std::string& tz, const std::string& session) {
    const auto date = internal::TradingPeriod::has_dates(tz, session)
        ? internal::TradingCalendarScope::held_in_force(ms, tz, session) : std::nullopt;
    return date ? *date - trading_date_shift(session) : calendar_session_day(ms, tz, session);
}

// The session-day that a period begins with, from its opening. No bar need have traded on it: the
// run's daily bars would then answer with the day before it, while the hours name it.
static int64_t opening_session_day(int64_t open, const std::string& tz, const std::string& session) {
    return std::max(filed_session_day(open, tz, session), session_day_index_nominal(open, tz, session));
}

std::optional<SessionPeriod> dated_period(const SessionDates& dates, const SessionDates::value_type& listed,
        int64_t ms, const native_calendar::Timeframe& tf, const std::string& tz, const std::string& session,
        internal::BarGrid* grid) {
    const auto* day = &listed;
    if (grid) *grid = {};
    if (tf.is_fixed()) {
        // A long day has several dates, and a bar within the day lies in one of them.
        const auto date = date_in_long_day(listed, ms, tz, session);
        if (!date) return std::nullopt;
        const auto cell = intraday_bucket(ms, fixed_seconds(tf), tz, session, chart_late_day_opens(tz, session),
                                          ms, &*date, grid);
        return SessionPeriod{cell.open_ms, cell.session_end_ms()};
    }
    // The same period answers for every listed instant before `until`.
    const auto keep = [&](const SessionPeriod& period, int64_t until) {
        if (grid) *grid = {ms, until, 0, 0, period.open, 0, period.close};
        return period;
    };
    // Counted days start with the year's first scheduled date. Count roster
    // rows, including dates with no price. A roster beginning midyear has
    // no count phase for that year; keep the run's supplied partition there.
    if (tf.unit() == native_calendar::TimeframeUnit::Day) {
        if (tf.count() == 1) {
            const auto corrected = internal::TradingCalendarScope::corrected_day(ms, tz, session);
            auto bounds = corrected ? corrected->bounds : SessionPeriod{day->first, day->second};
            bounds.open = internal::TradingCalendarScope::early_open(ms, tz, session, corrected).value_or(bounds.open);
            // On a day off these are the usual hours of the date behind it, and the list can open that one earlier.
            if (corrected && corrected->carried) bounds.open = std::min(bounds.open, day->first);
            if (!grid) return bounds;
            return keep(bounds, std::min(day->second,
                                         internal::TradingCalendarScope::unchanged_until(ms, tz, session)));
        }
        const auto ordinal = session_close_date(day->second, tz);
        const auto year = native_calendar::native_civil_date(ordinal).year;
        const auto start = native_calendar::native_civil_days(year, 1, 1);
        if (session_close_date(dates.front().second, tz) > start)
            return std::nullopt;
        // The first row from `row` on whose day has this date or a later one. No zone is a whole day off UTC, so
        // the zone's clock is asked only for the closes around the midnight with which that date begins.
        const auto from_date = [&](const SessionDates::value_type* row, int64_t date) {
            row = std::lower_bound(row, dates.end(), (date - 1) * kMsPerDay,
                [](const auto& one, int64_t ms) { return one.second < ms; });
            while (row != dates.end() && session_close_date(row->second, tz) < date) ++row;
            return row;
        };
        const auto* const in_year = from_date(dates.begin(), start);
        const auto offset = day - in_year;
        const auto* const first = in_year + offset - offset % tf.count();
        const auto* const after_year = from_date(first, native_calendar::native_civil_days(year + 1, 1, 1));
        const auto remaining = after_year - first;
        if (remaining < tf.count() && after_year == dates.end()) return std::nullopt;
        const auto last = first + std::min<std::ptrdiff_t>(remaining, tf.count()) - 1;
        return keep({first->first, last->second}, last->second);
    }
    // Use the same trading dates as the chart and time_tradingday. A served
    // daily feed owns the dates it covers; the roster supplies the rest.
    const auto unit = tf.unit() == native_calendar::TimeframeUnit::Week ? CalendarPeriod::WEEK
                                                                        : CalendarPeriod::MONTH;
    const auto group = internal::TradingPeriod::at(ms, tz, session, unit, tf.count(), &dates);
    if (!group || !group->last_close) return std::nullopt;
    // A daily feed has the usual close of its dates. The list can give the last one another.
    const SessionPeriod period{group->open, internal::TradingPeriod::dated_close(
        ms, tz, session, unit, tf.count()).value_or(*group->last_close)};
    if (!grid || !internal::TradingCalendarScope::counts_by(dates, tz, session)) return period;
    return keep(period, std::min({*group->last_close, group->next_open.value_or(*group->last_close),
                                  internal::TradingCalendarScope::unchanged_until(ms, tz, session)}));
}

// The date of `ms` where the run's list names it, with hours of that date's own. Trading on a day
// off counts for a later date, which its bars show. Ahead of those hours the list of all trading days,
// `listed`, can have a day before that date, such as a Saturday.
static std::optional<int64_t> date_by_list(int64_t ms, const std::string& tz, const std::string& session,
                                           const SessionDates* listed = nullptr) {
    const auto day = internal::TradingCalendarScope::corrected_day(ms, tz, session);
    if (!day || (day->carried && !day->held.value_or(false))) return std::nullopt;
    const auto* const ahead = listed && ms < day->bounds.open ? dated_session(*listed, ms) : nullptr;
    return ahead ? std::min(day->date, internal::session_trading_date(ahead->second, tz, session)) : day->date;
}

// Whether `ms` lies in the night that opens its session-day, ahead of the first day part.
static bool in_opening_night(int64_t ms, const std::string& tz, const std::string& session) {
    if (!session_grid_policy::night_leg_first(session, tz, ms)) return false;
    const int64_t day = session_day_index_nominal(ms, tz, session);
    const auto* hours = numbered_day(session, tz, day).hours;
    const auto* first = hours ? native_calendar::first_day_part(*hours) : nullptr;
    return first && calendar_clock_ms(ms, tz) - session_day_open_nominal_ms(day, session)
        < session_grid_policy::offset(*hours, first->start_minutes()) * int64_t{60000};
}

static int64_t day_of_bar(int64_t day, const std::string& tz, const std::string& session);

// Whether the hours leave out the date of session-day `day`, such as a Saturday, and a bar in its day
// part shows that it is a trading day of its own.
static bool shows_extra_day(int64_t day, const Bar* bars, int n, const std::string& tz,
                            const std::string& session) {
    using Period = internal::TradingPeriod;
    if (Period::extra_day(day + trading_date_shift(session), tz, session) == Period::ExtraDay::none
        || day_of_bar(day, tz, session) != day) return false;
    const Bar* const behind = std::lower_bound(bars, bars + n, session_day_close_real_ms(day, tz, session),
        [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
    return behind != bars && session_day_index_nominal(behind[-1].timestamp, tz, session) == day
        && !in_opening_night(behind[-1].timestamp, tz, session);
}

// The session-day of the last day on file, which no next stamp ends. What trades on a day off, with
// the night in front of it, counts for the next date that trades: the run's list of single dates
// names it, unless the bars show a Saturday ahead of that. A night counts for the day part behind it,
// on whatever date that trades: a Friday's evening for Monday, or for a Saturday. The list of all
// trading days, `listed`, names it, else the bars show it. Where the chart stops in the night, the
// run's list of single dates does, or the hours.
static int64_t last_day_on_file(int64_t stamp, const std::string& tz, const std::string& session,
                                const Bar* bars, int n, const std::string& scratch_directory,
                                const SessionDates& listed) {
    const int64_t day = session_day_index_nominal(stamp, tz, session);
    const auto filed = internal::TradingCalendarScope::corrected_day(stamp, tz, session);
    const int64_t by_hours = [&] {
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        return day_by_hours(stamp, tz, session).value_or(day);
    }();
    if (filed && by_hours == day) {
        const int64_t named = filed->date - trading_date_shift(session);
        for (int64_t extra = day + 1; extra < named; ++extra)
            if (shows_extra_day(extra, bars, n, tz, session)) return extra;
        return named;
    }
    if (!session_grid_policy::night_leg_first(session, tz, stamp)) return day;
    if (const int64_t inside = calendar_trade_instant(listed, stamp, stamp); inside != stamp)
        return session_day_index_nominal(inside, tz, session);
    const auto opens_before = [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; };
    const Bar* const end = bars + n;
    const Bar* const first = std::lower_bound(bars, end, stamp, opens_before);
    const Bar* const behind = std::lower_bound(first, end, session_day_close_real_ms(day, tz, session), opens_before);
    if (behind == end) {
        // A bar in the day part is there already, as on a Saturday that trades.
        if (first != end && !in_opening_night((end - 1)->timestamp, tz, session)) return day;
        return filed ? filed->date - trading_date_shift(session) : by_hours;
    }
    const auto days = internal::two_leg_trading_day_stamps(tz, session, first, static_cast<int>(behind - first) + 1,
                                                           scratch_directory, true);
    const bool held = days.size() > 1 && days.front() <= stamp && behind->timestamp < days[1];
    return held ? session_day_index_nominal(behind->timestamp, tz, session) : day;
}

// The session-day of a daily bar whose stamp in the file carries only a date: at midnight, by the
// exchange's clock or by UTC. Empty for any other stamp.
static std::optional<int64_t> stamped_day(std::optional<int64_t> stamp, const std::string& tz,
                                          const std::string& session) {
    if (!stamp) return std::nullopt;
    const int64_t clock = calendar_clock_ms(*stamp, tz, true);
    if (clock % kMsPerDay != 0 && *stamp % kMsPerDay != 0) return std::nullopt;
    return floor_div_day(clock % kMsPerDay == 0 ? clock : *stamp) - trading_date_shift(session);
}

// The session-day of the daily bar that opens on `day`: on hours of a night and a day the next bar on file can
// hold a date that they leave out (TradingPeriod::untold_date).
static int64_t day_of_bar(int64_t day, const std::string& tz, const std::string& session) {
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (!hours || !native_calendar::has_split_night(*hours)) return day;
    for (int64_t next = day; next < day + 7; ++next)
        if (!internal::TradingPeriod::untold_date(next + trading_date_shift(session), tz, session)) return next;
    return day;
}

bool internal::opens_late(int64_t usual, int64_t filed, const Bar* rows, int n, const std::string& tz,
                          const std::string& session) {
    if (usual >= filed) return false;
    const Bar* const end = rows + std::max(n, 0);
    const Bar* const row = std::lower_bound(rows, end, usual,
        [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
    const auto date_of = [&](int64_t ms) { return session_period_key(ms, tz, session, CalendarPeriod::DAY); };
    return (row == end || row->timestamp >= filed) && date_of(usual) == date_of(filed);
}

bool internal::opens_between(const std::vector<Bar>* daily, int64_t from, int64_t until) {
    if (!daily) return false;
    const auto behind = std::upper_bound(daily->begin(), daily->end(), from,
        [](int64_t ms, const Bar& bar) { return ms < bar.timestamp; });
    return behind != daily->end() && behind->timestamp <= until;
}

std::vector<int64_t> internal::openings_behind(
        std::optional<int64_t> filed, CalendarPeriod unit, const std::string& tz, const std::string& session,
        const SessionDates& listed, const Bar* rows, int n, CalendarPeriod row_unit,
        const std::string& scratch_directory, std::optional<int64_t> file_stamp, const std::vector<Bar>* daily) {
    constexpr auto none = std::numeric_limits<int64_t>::min();
    std::vector<int64_t> openings;
    if (rows == nullptr || n <= 0) return openings;
    const auto opens_before = [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; };
    const Bar* const end = rows + n;
    const NativeDayPartitionScope by_rows(nullptr);
    if (row_unit != CalendarPeriod::NONE) {
        // The stamp of such a row doesn't tell for which date a night apart from the day counts.
        if (row_unit != CalendarPeriod::DAY || unit != CalendarPeriod::DAY
            || session_grid_policy::night_leg_first(session, tz, filed.value_or(rows->timestamp))) return openings;
        const auto date_of = [&](int64_t instant) { return session_period_key(instant, tz, session, unit); };
        const auto on_file = filed ? date_of(TradingPeriod::file_instant(*filed, unit, tz, session)) : none;
        const auto stamps = row_stamps(rows, static_cast<std::size_t>(n), unit, tz, session);
        for (const auto* row = std::lower_bound(rows, end, filed.value_or(none), opens_before); row != end; ++row)
            if (date_of(TradingPeriod::row_instant(row->timestamp, unit, tz, session, stamps)) > on_file)
                openings.push_back(row->timestamp);
        return openings;
    }

    // A stamp in a break, such as one of the evening before, covers the session that opens next. So does that of a week
    // or a month that begins with a Sunday's short day.
    const int64_t covered = filed ? std::max(*filed, session_covered_instant_ms(*filed, tz, session)) : none;
    const int64_t last = !filed || unit < CalendarPeriod::WEEK ? covered
        : TradingPeriod::with_next_session(*filed, covered, tz, session);
    const auto day_of = [&](int64_t open, std::optional<int64_t> stamp = std::nullopt) {
        const int64_t shift = trading_date_shift(session);
        const auto filed = TradingCalendarScope::corrected_day(open, tz, session);
        if (filed && (!filed->carried || open == last)) return filed->date - shift;
        const int64_t day = last_day_on_file(open, tz, session, rows, n, scratch_directory, listed);
        // Trading on a listed day off counts for a later date. The rows can show one ahead of that which the hours
        // leave out, such as a Saturday.
        if (filed && TradingPeriod::extra_day(day + shift, tz, session) == TradingPeriod::ExtraDay::none)
            return filed->date - shift;
        if (!listed.empty()) return day;
        const int64_t named = day_of_bar(day, tz, session);
        // A week and a month count it as the exchange's daily bars do.
        if (named == day || opens_between(daily, open, session_day_close_real_ms(named, tz, session) - 1)) return day;
        return stamped_day(stamp, tz, session).value_or(named);
    };
    const int64_t on_file = filed ? day_of(last, file_stamp) : none;
    const auto* row = !filed ? rows
        : std::lower_bound(rows, end, session_day_close_real_ms(on_file, tz, session), opens_before);
    if (row == end) return openings;
    // Only the rows tell for which date a night apart from the day counts, if no list does.
    const auto shown = listed.empty() && session_grid_policy::night_leg_first(session, tz, row->timestamp)
        ? two_leg_trading_day_stamps(tz, session, rows, n, scratch_directory, true) : PeriodStamps{};
    int64_t before_it = on_file;
    for (const int64_t open : shown) {
        if (open <= last || open > (end - 1)->timestamp) continue;
        // The date before can have opened the bar already.
        const int64_t day = day_of(open);
        if (unit != CalendarPeriod::DAY || day != before_it) openings.push_back(open);
        before_it = day;
    }
    const auto* const symbol = TradingCalendarScope::symbol_in_force(tz, session);
    const auto& hours = symbol && symbol->session_kind == "extended" && !symbol->regular_hours.empty()
        ? symbol->regular_hours : session;
    // A date can trade behind its hours alone, as in the evening of a holiday. That is a day of its own, but
    // beside early and late trading the exchange has none for it.
    const auto evening = [&](int64_t at) {
        return !(symbol && symbol->session_kind == "extended")
            && !TradingCalendarScope::corrected_day(at, tz, session)
            && TradingCalendarScope::late_alone_until(row == rows ? none : row[-1].timestamp, at, tz, session);
    };
    for (auto before = last; row != end && shown.empty();) {
        const int64_t at = row->timestamp;
        const auto day = TradingCalendarScope::usual_day(at, tz, hours);
        if (!day || at < day->close || TradingCalendarScope::holds_extra_date(at, tz, hours) || evening(at)) {
            int64_t open = session_period_open_ms(at, tz, session, CalendarPeriod::DAY);
            // The list of all trading days can open this one later.
            if (const auto* const own = dated_session(listed, at)) open = std::max(open, own->first);
            if (open > before && open <= at) openings.push_back(before = open);
        }
        const int64_t until = day ? day->until : session_period_close_ms(at, tz, session, CalendarPeriod::DAY);
        row = std::max(row + 1, std::lower_bound(row, end, until, opens_before));
    }
    if (unit == CalendarPeriod::DAY) return openings;

    // A week or a month opens with the first of its days.
    std::vector<int64_t> periods;
    auto period = filed ? session_period_first_day(on_file, session, unit) : none;
    for (const int64_t open : openings) {
        const auto its_first = session_period_first_day(day_of(open), session, unit);
        if (its_first != period) periods.push_back(open);
        period = its_first;
    }
    return periods;
}

// Whether the night of a Monday trades on Friday's evening, by two daily stamps in a row. On Sunday's it lies right in
// front of its date. Nothing where the first of the two is no Monday's.
static std::optional<bool> monday_on_friday(int64_t stamp, int64_t next, const std::string& tz) {
    const auto weekday = ((floor_div_day(calendar_clock_ms(stamp, tz)) + 4) % 7 + 7) % 7;  // Sunday is 0
    if (weekday == 0) return false;
    return weekday == 5 && next - stamp > 2 * kMsPerDay ? std::optional(true) : std::nullopt;
}

bool internal::nights_follow_last_days(const Bar* rows, std::size_t count, const std::string& tz) {
    for (std::size_t i = 1; i < count; ++i)
        if (const auto on_friday = monday_on_friday(rows[i - 1].timestamp, rows[i].timestamp, tz)) return *on_friday;
    return false;
}

// The session-day of the daily bar on file that opens at `stamps[at]`, in a night apart from its day, if it is a later
// one than `shown`, the day that the hours or the rows of the run show. A night opens on the trading date before its
// own, so the next bar that opens with one shows that the date of its evening trades. It is this bar's, also behind
// days off that nobody told. Nothing where the bars before have the night of a Monday on Sunday's evening: in such a
// market each lies right in front of its date.
template <class Stamps>
static std::optional<int64_t> day_by_next_bar(const Stamps& stamps, std::size_t at, int64_t shown,
                                              const std::string& tz, const std::string& session) {
    const int64_t stamp = stamps[at], next = stamps[at + 1];
    if (!in_opening_night(stamp, tz, session) || !in_opening_night(next, tz, session)) return std::nullopt;
    const auto usual = internal::TradingCalendarScope::usual_day(next - 1, tz, session);
    if (!usual || usual->close > next) return std::nullopt;
    const int64_t day = session_day_index_nominal(usual->close - 1, tz, session);
    if (day <= shown) return std::nullopt;
    for (std::size_t i = at + 1; i-- > 0;)
        if (const auto on_friday = monday_on_friday(stamps[i], stamps[i + 1], tz))
            return *on_friday ? std::optional(day) : std::nullopt;
    return std::nullopt;
}

std::vector<std::pair<int64_t, int64_t>> internal::open_with_next_row(
        const std::vector<Bar>& bars, std::vector<Bar>& opened, CalendarPeriod unit, int several, const Bar* rows,
        std::size_t count, CalendarPeriod row_unit, const std::string& tz, const std::string& session) {
    std::vector<std::pair<int64_t, int64_t>> laid;
    // The evening behind a bar of several days tells only the last of them.
    if (!rows || !count || (unit == CalendarPeriod::DAY && several > 1)) return laid;
    const bool nights = session_grid_policy::night_leg_first(session, tz, rows->timestamp);
    struct Stamps {
        const std::vector<Bar>& bars;
        int64_t operator[](std::size_t at) const { return bars[at].timestamp; }
    };
    const auto row_of = [&](int64_t ms) { return session_period_key(ms, tz, session, row_unit); };
    const auto bar_of = [&](int64_t ms) {
        return joined_period(session_period_key(ms, tz, session, unit), unit, several).first;
    };
    // The place behind the last bar with a stamp between the row before and this one, or 0.
    const auto ahead_of = [&](const std::vector<Bar>& file, std::size_t row) -> std::size_t {
        const auto next = std::lower_bound(file.begin(), file.end(), rows[row].timestamp,
            [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
        const bool between = next != file.begin() && next[-1].timestamp > rows[row - 1].timestamp;
        return between ? static_cast<std::size_t>(next - file.begin()) : 0;
    };
    const auto closes_day = [&](int64_t ms) {
        return session_covered_instant_ms(ms - 1, tz, session) == ms - 1
            && session_period_close_ms(ms - 1, tz, session, CalendarPeriod::DAY) == ms;
    };
    // The file can stamp each bar at the last close in front of it, and such a bar ends where the next one is stamped.
    // By the hours the day behind its stamp can still be of the row before, or that row has a bar with its own stamp.
    const auto place_of = [&](int64_t ms) { return unit == CalendarPeriod::DAY ? row_of(ms) : bar_of(ms); };
    const auto stamps_allow = [&](const std::vector<Bar>& file, std::size_t next, std::size_t row) {
        const auto stamp = file[next - 1].timestamp, its = place_of(rows[row].timestamp);
        const bool second = unit == row_unit && next > 1 && file[next - 2].timestamp == rows[row - 1].timestamp;
        return closes_day(stamp) && (second || place_of(session_covered_instant_ms(stamp, tz, session)) != its)
            && (next == file.size()
                || (closes_day(file[next].timestamp) && place_of(file[next].timestamp - 1) == its));
    };
    // In a file of own closes the stamps are the same, but there the row before closes with this bar, and here the
    // next one opens with it. No stamp follows the newest bar, so that one has to open at the very same price.
    const auto prices_tell = [&](const std::vector<Bar>& file, std::size_t next, std::size_t row) {
        const Bar& bar = file[next - 1];
        return std::abs(bar.open - rows[row].open) < std::abs(bar.close - rows[row - 1].close)
            && (next < file.size() || bar.open == rows[row].open);
    };
    // It is such a file if more than half of the bars that can tell it do. The prices of a single one can look so by
    // chance. Bars as long as the rows all open with their rows then.
    std::ptrdiff_t votes = 0;
    for (std::size_t row = 1; row < count; ++row)
        if (const auto next = ahead_of(bars, row); next && stamps_allow(bars, next, row))
            votes += prices_tell(bars, next, row) ? 1 : -1;
    for (std::size_t row = 1; row < count; ++row) {
        const auto& file = opened.empty() ? bars : opened;
        const auto opens = rows[row].timestamp;
        const auto next = ahead_of(file, row);
        if (!next) continue;
        // The last bar ahead of the row, where the hours count its night for the row before.
        const Bar& bar = file[next - 1];
        const auto stamp = bar.timestamp;
        // A row that has a bar with its own stamp takes no second one.
        const bool has_own = next < file.size() && file[next].timestamp == opens;
        const bool with_row = votes > 0 && !has_own && (unit == row_unit
            ? closes_day(stamp) : prices_tell(file, next, row) && stamps_allow(file, next, row));
        if (!with_row && (!nights || !in_opening_night(stamp, tz, session) || row_of(stamp) == row_of(opens)))
            continue;
        if (!with_row && unit == CalendarPeriod::DAY) {
            const auto day = next == file.size() ? std::nullopt : day_by_next_bar(
                Stamps{file}, next - 1, session_day_index_nominal(stamp, tz, session), tz, session);
            if (!day || row_of(session_day_close_real_ms(*day, tz, session) - 1) != row_of(opens)) continue;
            // Behind a day that stayed shut without notice the stamps are the same. Then the row before closes with it.
            if (bar.close == rows[row - 1].close && bar.open != rows[row].open) continue;
        } else if (!with_row) {
            const auto its = bar_of(stamp), of_row = bar_of(opens);
            if (its == of_row || next < 2 || bar_of(file[next - 2].timestamp) != its
                || (next < file.size() && bar_of(file[next].timestamp) == of_row)) continue;
        }
        if (opened.empty()) opened = bars;
        opened[next - 1].timestamp = opens;
        laid.emplace_back(opens, stamp);
    }
    return laid;
}

bool internal::open_with_own_rows(const std::vector<Bar>& bars, std::vector<Bar>& opened, CalendarPeriod unit,
                                  const Bar* rows, std::size_t count, const std::string& tz,
                                  const std::string& session) {
    const auto closes_day = [&](int64_t ms) {
        return session_covered_instant_ms(ms - 1, tz, session) == ms - 1
            && session_period_close_ms(ms - 1, tz, session, CalendarPeriod::DAY) == ms;
    };
    std::vector<std::pair<std::size_t, int64_t>> own;  // the bar of each row that has one, with the row's opening
    std::ptrdiff_t votes = 0;
    std::size_t bar = 0;
    for (std::size_t row = 0; rows && row < count; ++row) {
        const auto opens = rows[row].timestamp;
        while (bar < bars.size() && bars[bar].timestamp <= opens) ++bar;
        if (bar == bars.size()) break;
        const Bar& its = bars[bar];
        const bool newest = row + 1 == count;
        if (!newest && its.timestamp > rows[row + 1].timestamp) continue;  // the file has none for this row
        own.emplace_back(bar, opens);
        if (newest) break;
        // Such a bar closes with this row. Any other one that is stamped there opens with the next row.
        if (!(std::abs(its.close - rows[row].close) < std::abs(its.open - rows[row + 1].open))) --votes;
        else if (closes_day(its.timestamp)) ++votes;
    }
    if (votes <= 0) return false;
    opened = bars;
    for (const auto& [place, opens] : own) opened[place].timestamp = opens;
    // One without a row can end where the next one opens. The hours open it, and that can be the end of the one before.
    for (std::size_t i = opened.size() - 1; i > 0; --i)
        if (const auto next = opened[i].timestamp; opened[i - 1].timestamp >= next)
            opened[i - 1].timestamp = session_period_open_ms(next - 1, tz, session, unit);
    return true;
}

bool build_native_day_partition(NativeDayPartition& out,
                                const std::string& tz,
                                const std::string& session,
                                const internal::PeriodStamps& stamps,
                                const Bar* input_bars, int n_input,
                                std::size_t projection_cache_bytes,
                                const std::string& scratch_directory,
                                const SessionDates& days, const std::vector<Bar>* file, bool whole_days,
                                std::optional<int64_t> last_date) {
    out = NativeDayPartition{};
    if (stamps.empty() || !stamps.ordered()) return false;
    if (input_bars == nullptr || n_input < 0) n_input = 0;
    NativeDayPartition p;
    p.tz = tz;
    p.session = session;
    p.stamps = stamps;
    const std::size_t n = stamps.size(), on_file = file ? std::min(file->size(), n) : 0;
    // The stamp that a bar has in the file, where it has been laid on another opening.
    const auto stamp_on_file = [&](std::size_t k) {
        return k < on_file && (*file)[k].timestamp != stamps[k] ? std::optional<int64_t>((*file)[k].timestamp)
                                                                : std::nullopt;
    };
    bool at_openings = on_file > 0;
    for (std::size_t k = 0; at_openings && k < on_file; ++k) at_openings = !stamp_on_file(k);
    // The last native bar reaches at least the end of its own day; a
    // later input bar has no stamp to prove more and keeps the nominal
    // calendar (TimeframeAggregator::set_native_periods' last bound).
    int64_t last_day = last_day_on_file(last_date.value_or(stamps.back()), tz, session, input_bars, n_input,
                                        scratch_directory, days);
    // It can open with a date that goes on into the next one. Then the file's own stamp can say for which of
    // them it is, or an input behind the first one does. A chart bar of days or longer holds both. A file that ends
    // before this day says nothing of it.
    if (const int64_t named = days.empty() ? day_of_bar(last_day, tz, session) : last_day; named != last_day) {
        using Days = internal::TradingPeriod;
        const auto stamped = stamped_day(stamp_on_file(n - 1), tz, session);
        const bool unsaid = whole_days || (file && on_file < n);
        const bool goes_on = (unsaid && Days::extra_day(last_day + trading_date_shift(session), tz, session)
                              == Days::ExtraDay::goes_on)
            || (n_input > 0
                && input_bars[n_input - 1].timestamp >= session_day_close_real_ms(last_day, tz, session));
        last_day = stamped.value_or(goes_on ? named : last_day);
    }
    p.last_bound = session_day_close_real_ms(last_day, tz, session);
    // Trade instants in one merge pass: the last input bar inside the hours
    // before the next stamp (before the last bound for the last stamp), the
    // stamp itself when no such bar lies in the period.
    const auto* const text = native_calendar::kept_calendar(session, tz);
    const bool several = text && text->dated();
    int j = 0;
    project_day_partition(p, [&](std::size_t k) {
        const int64_t stamp = stamps[k];
        const int64_t next = (k + 1 < n) ? stamps[k + 1] : p.last_bound;
        while (j < n_input && input_bars[j].timestamp < next) ++j;
        int64_t last_in_period = internal::TradingCalendarScope::dating_instant(
            stamp, next, input_bars, internal::TradingCalendarScope::rows_up_to_listed_close(
                stamp, input_bars, static_cast<std::size_t>(j), tz, session, days), tz, session, days);
        // The last stamp has no next stamp to end its day: a given calendar
        // dates it by the listed day holding it, so a night window before a
        // non-trading day is the next trading day's. So it does for the day in
        // which the input ends, and behind that: no bar shows their dates.
        if (!days.empty() && (k + 1 == n || (j == n_input && dated_session(days, stamp))))
            last_in_period = calendar_trade_instant(days, stamp, last_in_period);
        // A Friday evening can be all that trades for a Monday, or all that has come of it yet. Not so
        // the first rows of a date whose own hours begin earlier than usual: they come before the next
        // stamp, and the day has its date.
        const auto date = date_by_list(last_in_period, tz, session, &days);
        // Without a bar behind that night the hours name the day for which it counts. One in the day
        // part dates its own day, also on a Saturday, where it lies outside the hours.
        const int64_t last_bar = j > 0 ? std::max(stamp, input_bars[j - 1].timestamp) : stamp;
        const bool by_night = in_opening_night(last_bar, tz, session);
        const auto named = by_night ? day_by_hours(last_in_period, tz, session) : std::nullopt;
        // By the text of several entries a night counts for the date that it names, and the list of all trading days
        // can have it for an earlier one. So can the file, for a date that they leave out: a Saturday with a bar of
        // its own there has taken the night of the Monday behind it.
        const auto* const listed = several ? dated_session(days, last_in_period) : nullptr;
        const auto left_out = several && !listed ? left_out_day_at(last_in_period, tz, session) : std::nullopt;
        int64_t shown = listed ? internal::session_trading_date(listed->second, tz, session)
            : left_out ? left_out->date : named.value_or(session_day_index_nominal(last_in_period, tz, session));
        // Where the file goes on, it can tell the day that no input shows: of a bar without any, and of the one in
        // which they end with a night or with a date that the hours leave out, such as a Saturday. A stamp at
        // midnight carries the date, and from the openings the next bar tells it.
        if (days.empty() && k + 1 < n) {
            const bool alone = j == 0 || input_bars[j - 1].timestamp < stamp;
            const bool ended = j == n_input && (by_night || day_of_bar(shown, tz, session) != shown);
            if (alone || ended)
                shown = (at_openings ? day_by_next_bar(stamps, k, shown, tz, session)
                                     : stamped_day(stamp_on_file(k), tz, session)).value_or(shown);
            // They can also end on a day off that the run is told. What trades on it counts for a later date, and this
            // is the bar of that one if it goes on up to its close. A day off with a bar of its own has the next one
            // ahead of that.
            const auto later = j == n_input
                ? internal::TradingCalendarScope::corrected_day(last_in_period, tz, session) : std::nullopt;
            const int64_t counted = later && later->carried ? later->date - trading_date_shift(session) : shown;
            if (counted > shown && session_day_close_real_ms(counted, tz, session) <= next) shown = counted;
        }
        const int64_t day = date && date == date_by_list(stamp, tz, session, &days)
            ? *date - trading_date_shift(session) : shown;
        return k + 1 == n ? std::max(day, last_day) : day;
    }, projection_cache_bytes, scratch_directory);
    p.late_opens = internal::late_day_opens(tz, session, p.stamps, input_bars, n_input, scratch_directory);
    p.stamps.discard_pages();
    p.late_opens.discard_pages();
    out = std::move(p);
    return true;
}

void internal::build_calendar_day_partition(
    NativeDayPartition& out, const std::string& tz, const std::string& session,
    const SessionDates& days,
    std::size_t projection_cache_bytes, const std::string& scratch_directory) {
    out = NativeDayPartition{};
    NativeDayPartition p;
    p.tz = tz;
    p.session = session;
    p.stamps.reserve(days.size(), scratch_directory);
    for (const auto& day : days) p.stamps.push_back(day.first);
    p.last_bound = days.back().second;
    project_day_partition(p, [&](std::size_t k) {
        // The partition stores session ordinals, so undo the shift of the
        // day's trading date.
        return session_trading_date(days[k].second, tz, session) - trading_date_shift(session);
    }, projection_cache_bytes, scratch_directory);
    out = std::move(p);
}

void internal::set_lone_day(NativeDayPartition& out, const std::string& tz, const std::string& session,
                            const SessionPeriod& day) {
    out = NativeDayPartition{};
    out.tz = tz;
    out.session = session;
    out.stamps.push_back(day.open);
    out.last_bound = day.close;
}

// The date, the week and the month of the day, as build_calendar_day_partition gives them. They
// follow from the hours alone: nothing here reads a day in force.
static void date_lone_day(NativeDayPartition& day) {
    const NativeDayPartitionScope none(nullptr);
    project_day_partition(day, [&](std::size_t) {
        return internal::session_trading_date(day.last_bound, day.tz, day.session) - trading_date_shift(day.session);
    }, 0, {});
}

int64_t session_covered_instant_ms(int64_t ms, const std::string& tz,
                                   const std::string& session) {
    const auto day = internal::TradingCalendarScope::corrected_day(ms, tz, session);
    // A corrected day can even finish before the recurring open. Advance
    // from its own date, not from the preceding nominal session.
    const int64_t d = day ? day->date - trading_date_shift(session)
                          : calendar_session_day(ms, tz, session);
    // A supplied label before the open covers the session about to open.
    const int64_t open = day ? day->bounds.open : session_day_open_real_ms(d, tz, session);
    if (ms < open) return open;
    // Inside the session-day (before its exclusive close): covered as-is.
    // ""/24x7 sessions close exactly at the next open, so the gap is empty
    // and every timestamp takes this branch.
    if (ms < (day ? day->bounds.close : session_day_close_real_ms(d, tz, session))) return ms;
    // In the gap after the close: the stamp covers the next session.
    auto next = session_day_open_real_ms(d + 1, tz, session);
    if (next < ms) {
        // A day on file lasts until the next one, also over days that have opened since.
        const int64_t opened = session_day_index_nominal(ms, tz, session);
        next = session_day_open_real_ms(opened, tz, session);
        if (next < ms) next = session_day_open_real_ms(opened + 1, tz, session);
    }
    if (const auto following = internal::TradingCalendarScope::corrected_day(next, tz, session))
        return following->bounds.open;
    return next;
}

int64_t session_period_close_ms(int64_t ms, const std::string& tz,
                                const std::string& session,
                                CalendarPeriod period) {
    if (period == CalendarPeriod::NONE) return ms;
    if (period == CalendarPeriod::DAY) {
        if (const auto day = internal::TradingCalendarScope::corrected_day(ms, tz, session))
            return day->bounds.close;
    }
    const auto group = internal::TradingPeriod::at(ms, tz, session, period);
    if (group && group->next_open) return *group->next_open;
    const int64_t d = calendar_session_day(ms, tz, session);
    if (period == CalendarPeriod::DAY) {
        const int64_t close = session_day_close_real_ms(d, tz, session);
        const auto* const days = close <= ms ? matching_day_partition(tz, session) : nullptr;
        if (!days) return close;
        // A day on file can last until 18:00 where the hours are 1700-1700. Behind their close a bar
        // of it closes with the session that holds it, which is that of the next day on file.
        const int64_t own = session_day_index_nominal(ms, tz, session);
        const int64_t next = session_day_index_nominal(native_day_partition_until(*days, ms), tz, session);
        return own == next ? session_day_close_real_ms(own, tz, session) : close;
    }
    // W/M close on the next period's first D bar open -- its day stamp. The list of all trading days can end inside
    // the period, and it still says which one this is: a Monday's night can lie on the Friday, in the week before.
    const int64_t in_period = group ? std::max(d, group->first_date - trading_date_shift(session)) : d;
    return period_stamp_real_ms(session_period_next_first_day(in_period, session, period), tz, session);
}

// Does session-day `day` trade? A dated session's closed span puts a
// schedule with no trading weekday in force (day_mask 0), so none of its
// days trade. A schedule without declared days trades Monday to Friday by
// its trading date.
static bool traded_session_day(int64_t day, const std::string& tz, const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    const auto* schedule = calendar ? &calendar->on_day(day) : nullptr;
    const int64_t td = day + trading_date_shift(session);
    const int wday = static_cast<int>(((td + 4) % 7 + 7) % 7);   // 0=Sun..6=Sat
    return schedule && (schedule->trading_days() & (1u << (wday + 1))) != 0;
}

// Close of the last traded session-day in [first_day, next_day), or nullopt
// when no day of that span trades. The walk is bounded by the span, not by
// a count of days: a dated closure can last a week or more, and a day the
// walk has not tested is never returned.
static std::optional<int64_t> last_traded_close_before(int64_t next_day, int64_t first_day,
                                                       const std::string& tz,
                                                       const std::string& session) {
    for (int64_t last = next_day - 1; last >= first_day; --last)
        if (traded_session_day(last, tz, session)) return session_day_close_real_ms(last, tz, session);
    return std::nullopt;
}

// Close of the last session-day in [first, next) that trades, only where a list of days
// changes it. `ms` lies in one of these days. What follows them opens at `next_open`, if that is known.
static std::optional<int64_t> listed_close(int64_t ms, int64_t first, int64_t next,
                                           const std::string& tz, const std::string& session,
                                           int64_t next_open = std::numeric_limits<int64_t>::max()) {
    const bool continuous = !has_trading_session(session);
    // Start at the civil end, before applying the recurring mask: a
    // newly opened date can be later than the usual final traded day.
    auto limit = next;
    for (auto d = next - 1; d >= first; --d) {
        const auto filed = internal::TradingCalendarScope::filed_day(
            ms, d + trading_date_shift(session), tz, session);
        const bool trades = continuous || traded_session_day(d, tz, session);
        if (filed && !filed->trades) {
            // A holiday's prints have moved forward, not its period end.
            if (trades) limit = d;
            continue;
        }
        if (filed) {
            if (limit == next && trades && filed->close == session_day_close_real_ms(d, tz, session))
                return std::nullopt;
            return filed->close;
        }
        // A later date with hours of its own can open before this one does by the usual hours. It has no time then.
        if (trades && d > first && session_day_stamp_real_ms(d, tz, session) >= next_open) {
            limit = d;
            continue;
        }
        if (trades) {
            if (limit == next) return std::nullopt;
            return session_day_close_real_ms(d, tz, session);
        }
    }
    if (limit == next) return std::nullopt;
    return period_stamp_real_ms(next, tz, session);
}

std::optional<int64_t> internal::TradingPeriod::dated_close(
        int64_t ms, const std::string& tz, const std::string& session, CalendarPeriod unit,
        int count, WeekCount weeks) {
    if (unit != CalendarPeriod::WEEK && unit != CalendarPeriod::MONTH) return std::nullopt;
    if (!TradingCalendarScope::lists_days(tz, session)) return std::nullopt;
    // Friday's evening can belong to Monday, and with it to the next week or month:
    // ask for the period of the bar, not for the one of its evening.
    const auto dates = joined_period(session_period_key(ms, tz, session, unit), unit, count, weeks);
    const auto first = dates.first - trading_date_shift(session);
    const auto next = dates.last + 1 - trading_date_shift(session);
    // A date behind it can say by hours of its own that the last days here are off.
    const auto close = listed_close(ms, first, next, tz, session,
                                    TradingCalendarScope::told_ahead(dates.last, tz, session)
                                        .value_or(std::numeric_limits<int64_t>::max()));
    // Where the chart's own bars date the days, a last day without a bar is missing among them.
    // The usual hours give its close.
    if (close || !charted_days(tz, session)) return close;
    return last_traded_close_before(next, first, tz, session);
}

std::optional<int64_t> internal::TradingPeriod::dated_close(
        int64_t ms, int64_t next_open, const std::string& tz, const std::string& session) {
    if (!TradingCalendarScope::lists_days(tz, session)) return std::nullopt;
    return listed_close(ms, filed_session_day(ms, tz, session),
                        opening_session_day(next_open, tz, session), tz, session, next_open);
}

/// Exclusive close (real epoch ms) of the LAST TRADED session-day of the
/// D/W/M period containing `ms`. TradingView finalizes a D/W/M bar on the
/// last chart bar that belongs to it, and on exchange-calendar symbols the
/// period's last calendar day is frequently not a trading day: an equity
/// week ends Friday 16:00 (Saturday holds no session), a month closing on a
/// weekend ends on its last Friday, and the forex week's Friday-17:00-ET
/// open (Saturday trading date) never trades, so the week ends Friday
/// 17:00 ET. Weekend TRADING dates (Sat/Sun) are skipped, and so are the
/// days of a closed span declared in a dated session, however long. A
/// supplied trading calendar can replace that final session. The period can
/// be of several weeks or months.
static int64_t period_last_traded_close_ms(int64_t ms, const std::string& tz, const std::string& session,
                                           CalendarPeriod period, int count, internal::WeekCount weeks) {
    if (period == CalendarPeriod::NONE) return ms;
    if (period == CalendarPeriod::DAY) return session_period_close_ms(ms, tz, session, period);
    if (const auto close = internal::TradingPeriod::dated_close(ms, tz, session, period, count, weeks))
        return *close;
    const auto group = internal::TradingPeriod::at(ms, tz, session, period, count, nullptr, weeks);
    if (group && group->last_close) return *group->last_close;
    int64_t d = calendar_session_day(ms, tz, session);
    // A list can stop inside the period that a Friday's evening opens. It names no end of it then,
    // but still the day that the evening trades for. The usual hours go on from that one.
    if (group) d = std::max(d, filed_session_day(ms, tz, session));
    const int64_t next = session_period_next_first_day(d, session, period, count, weeks);
    // ""/"24x7" markets trade every calendar day: nothing to skip.
    if (!has_trading_session(session))
        return group && group->next_open ? *group->next_open : period_stamp_real_ms(next, tz, session);
    if (const auto close = last_traded_close_before(next, session_period_first_day(d, session, period),
                                                    tz, session))
        return *close;
    // No day of the period trades: it completes on the next period's first day.
    return period_stamp_real_ms(next, tz, session);
}

int64_t session_period_last_traded_close_ms(int64_t ms, const std::string& tz,
                                            const std::string& session,
                                            CalendarPeriod period) {
    return period_last_traded_close_ms(ms, tz, session, period, 1, internal::WeekCount::each_year);
}

/// Exclusive close (real epoch ms) of the session WINDOW that holds `ms`, where an intraday bucket
/// that ends at `bucket_end_ms` is clipped. A break can end trading without ending the grid. A date
/// with hours of its own has the windows of these. What trades behind their close ends by the usual
/// ones.
static int64_t session_window_close_ms(int64_t ms, const std::string& tz, const std::string& session,
        int64_t bucket_ms, int64_t bucket_end_ms, std::optional<int64_t> next_input_ms) {
    const auto listed = internal::TradingCalendarScope::corrected_day(ms, tz, session);
    if (listed && !listed->carried && ms >= listed->bounds.close) {
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        return session_window_close_ms(ms, tz, session, bucket_ms, bucket_end_ms, next_input_ms);
    }
    // They can hold trading on a day off in front of the date, as intraday_bucket says.
    const bool own = listed && (!listed->carried || listed->held.value_or(false)) && ms >= listed->bounds.open;
    const auto& hours = own ? listed->hours : session;
    const auto local = calendar_clock_ms(ms, tz, true);
    const auto* calendar = native_calendar::kept_calendar(hours, tz);
    const auto* cal = calendar ? &native_calendar::schedule_at(*calendar, ms) : nullptr;
    // The run's list can stop trading inside this bucket. A date's own hours with breaks or marks
    // tell it by their grid, below.
    if (listed && !(own && !listed->carried && cal && cal->has_grid_marks()))
        if (const auto stop = listed->stops_before(bucket_end_ms, ms, tz)) return *stop;
    const auto day = floor_div_day(session_relative_ms(local, cal));
    if (cal && cal->has_grid_marks()) {
        const auto stamp = day * 1440 + cal->origin_minutes();
        const auto minute = static_cast<int>((local - stamp * 60000) / 60000);
        const auto days_open = own ? floor_div_day(stamp * int64_t{60000}
            - calendar_clock_ms(listed->bounds.open, tz, true)) : int64_t{-1};
        const auto group = session_grid_policy::grid_at(*cal, minute, bucket_ms, static_cast<int>(days_open));
        // A longer day goes on behind this pause, so no bar of it ends here.
        if (listed && ms >= listed->bounds.open && group.extended == group.close
            && session_grid_policy::joined_over_night(*cal)
            && listed->bounds.close > session_wall_minute_ms(stamp + 1440, tz)) return bucket_end_ms;
        const auto piece = own ? native_calendar::piece_in_force(ms, tz, session) : calendar->dated()
            ? native_calendar::piece_at(*calendar, native_calendar::opened_day(*calendar, ms), ms) : std::nullopt;
        const auto plain = piece ? piece->closes : session_wall_minute_ms(stamp + group.close, tz);
        if ((piece ? piece->late_until != plain : group.extended != group.close) && bucket_end_ms >= plain) {
            const auto end = piece ? piece->late_until : session_wall_minute_ms(stamp + group.extended, tz);
            return next_input_ms && *next_input_ms >= plain && *next_input_ms < end ? plain : end;
        }
        return plain;
    }
    return session_period_last_traded_close_ms(ms, tz, session, CalendarPeriod::DAY);
}

std::optional<int64_t> internal::TradingCalendarScope::close_beside(
        int64_t ms, const std::string& timeframe, const std::string& tz, const std::string& session) {
    // Behind an early close nothing cuts a bar short, the usual close neither. That goes for the
    // bar of the print at such a close, too.
    const bool late = passed_close(ms, tz, session)
        && (behind_early_close(ms, tz, session)
            || (closing_print(ms, tz, session) && ms < usual_day(ms, tz, session)->close));
    const auto day = corrected_day(ms, tz, session);
    if (!late && (!day || ms < day->bounds.open || day->trades_at(ms, tz))) return std::nullopt;
    const int64_t seconds = tf_to_clock_seconds(timeframe);
    if (late && calendar_period_for(timeframe) == CalendarPeriod::NONE && seconds > 0 && seconds < kSecPerDay)
        return chart_intraday_bucket(ms, seconds, tz, session).open_ms + seconds * 1000;
    if (!day) return std::nullopt;
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (calendar_period_for(timeframe) != CalendarPeriod::NONE || seconds <= 0 || seconds > kSecPerDay || !hours
        || !native_calendar::in_session(*hours, ms, native_calendar::window_calendar_memo(*hours)))
        return std::nullopt;
    const auto end = chart_intraday_bucket(ms, seconds, tz, session).completion_end_ms;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const auto close = [&](int64_t until) {
        return session_window_close_ms(ms, tz, session, seconds * 1000, until, std::nullopt);
    };
    // The last bar can trade for a moment behind the usual close, as on any other day.
    return end < close(ms) ? end : close(end);
}

/// Where trading stops for the next break of the day, or stopped for the one that holds `ms`.
/// None behind the day's last reopening and on hours without a break. A date with hours of its own
/// has the breaks of these.
static std::optional<int64_t> break_start_ms(int64_t ms, const std::string& tz, const std::string& session) {
    const auto listed = internal::TradingCalendarScope::corrected_day(ms, tz, session);
    const bool own = listed && !listed->carried && ms >= listed->bounds.open;
    const auto* calendar = native_calendar::kept_calendar(own ? listed->hours : session, tz);
    const auto* cal = calendar ? &native_calendar::schedule_at(*calendar, ms) : nullptr;
    SessionDaySchedule hours;
    if (!parse_session_breaks(cal, hours)) return std::nullopt;
    const auto local = calendar_clock_ms(ms, tz, true);
    const auto opening = floor_div_day(session_relative_ms(local, cal)) * 1440 + cal->origin_minutes();
    for (int i = 0; i + 1 < hours.count; ++i)
        if (local < (opening + hours.open[i + 1]) * 60000)
            return session_wall_minute_ms(opening + hours.close[i], tz);
    return std::nullopt;
}

/// Period key for D/W/M attribution by SESSION-DAY: every bar belongs to the session that contains
/// it, and that session belongs to the calendar period of its TRADING date (see
/// session_trading_date_shift_days). Forex weeks therefore start at the weekend-open session (TV's
/// Sun-17:00-ET week) and forex months at the session closing on the 1st, while equity/24x7 sessions
/// open and close on one local date (weeks stay Monday-partitioned over traded days).
int64_t internal::session_period_key(int64_t ms, const std::string& tz, const std::string& session,
                                     CalendarPeriod period) {
    if (const auto group = internal::TradingPeriod::at(ms, tz, session, period)) return group->first_date;
    const auto listed = opened_on_list(ms, tz, session);
    const auto day = listed ? *listed : calendar_session_day(ms, tz, session);
    return session_period_first_day(day, session, period) + trading_date_shift(session);
}
static int64_t calendar_key_clock_ms(int64_t ms, const std::string& tz, const std::string& session);

// The PF_SEC_TRACE diagnostic switch (stderr traces of the calendar aggregator's boundary and
// completion decisions), read from the environment once per process, on first use. Both readers run
// on the per-bar path of every calendar bucket, and the switch is a process-start setting, so no
// call re-reads the environment.
static bool security_trace_enabled() {
    static const bool enabled = tz_util::environment_value("PF_SEC_TRACE") != nullptr;
    return enabled;
}

bool crosses_boundary(int64_t prev_ms, int64_t curr_ms, CalendarPeriod period) {
    return crosses_boundary(prev_ms, curr_ms, period, "UTC", "");
}

bool crosses_boundary(int64_t prev_ms, int64_t curr_ms, CalendarPeriod period,
                      const std::string& tz, const std::string& session) {
    // Calendar periods follow the session day. As recorded on TradingView,
    // a forex daily bar runs from 17:00 ET to 17:00 ET. Its day key changes
    // at the session open. For equities that trade only during the day,
    // splitting at local midnight would group the same bars together.
    struct tm prev_tm, curr_tm;
    const int64_t pf_prev_clock = calendar_key_clock_ms(prev_ms, tz, session);
    const int64_t pf_curr_clock = calendar_key_clock_ms(curr_ms, tz, session);
    if (security_trace_enabled() && curr_ms != prev_ms
        && (curr_ms < prev_ms || static_cast<uint64_t>(curr_ms) - static_cast<uint64_t>(prev_ms) <= 3600000)) {
        std::fprintf(stderr,
            "[xsb] prev=%lld clock=%lld | curr=%lld clock=%lld\n",
            (long long)prev_ms, (long long)pf_prev_clock,
            (long long)curr_ms, (long long)pf_curr_clock);
    }
    decompose_utc(pf_prev_clock, prev_tm);
    decompose_utc(pf_curr_clock, curr_tm);

    switch (period) {
        case CalendarPeriod::DAY:
            if (internal::TradingCalendarScope::corrected_day(prev_ms, tz, session)
                || internal::TradingCalendarScope::corrected_day(curr_ms, tz, session))
                return session_day_index(prev_ms, tz, session) != session_day_index(curr_ms, tz, session);
            // Under the chart's native daily partition two instants share a
            // D period exactly when their partitioned ordinals agree (the
            // Mon 05-26 17:00 CT reopen stays in Sunday's stamp). A night after
            // the last of its days agrees with the day part it counts for in
            // the same way. Any other instant the partition does not hold
            // keeps its nominal ordinal, which a held period's trade day never
            // repeats.
            if (partition_trade_day(prev_ms, tz, session)
                || partition_trade_day(curr_ms, tz, session)) {
                return session_day_index(prev_ms, tz, session)
                       != session_day_index(curr_ms, tz, session);
            }
            return prev_tm.tm_yday != curr_tm.tm_yday ||
                   prev_tm.tm_year != curr_tm.tm_year;
        case CalendarPeriod::WEEK:
        case CalendarPeriod::MONTH:
            return internal::session_period_key(prev_ms, tz, session, period)
                   != internal::session_period_key(curr_ms, tz, session, period);
        case CalendarPeriod::NONE:
            return false;
    }
    return false;
}

// ─── tf_change ────────────────────────────────────────────────────────────────

bool tf_change(int64_t prev_ms, int64_t curr_ms, const std::string& tf) {
    return tf_change(prev_ms, curr_ms, tf, "UTC", "");
}

bool tf_change(int64_t prev_ms, int64_t curr_ms, const std::string& tf,
               const std::string& tz, const std::string& session) {
    if (prev_ms && curr_ms) return internal::timeframe_changes(prev_ms, curr_ms, tf, tz, session);
    // Zero is a time that is not known. The text has to name a timeframe there, too.
    internal::require_timeframe(tf);
    return false;
}

bool internal::timeframe_changes(int64_t prev_ms, int64_t curr_ms, const std::string& tf,
                                 const std::string& tz, const std::string& session) {
    internal::require_timeframe(tf);
    CalendarPeriod period = calendar_period_for(tf);
    if (period != CalendarPeriod::NONE) {
        return crosses_boundary(prev_ms, curr_ms, period, tz, session);
    }
    int secs = internal::tf_to_clock_seconds(tf);
    if (secs <= 0) return false;
    return internal::intraday_bucket_changes(prev_ms, curr_ms, secs, tz, session);
}

bool internal::intraday_bucket_changes(int64_t prev_ms, int64_t curr_ms, int secs,
                                      const std::string& tz, const std::string& session) {
    const internal::PeriodStamps* late_opens = chart_late_day_opens(tz, session);
    return different_buckets(prev_ms, curr_ms, secs, tz, session, late_opens);
}

int64_t internal::intraday_bucket_until(int64_t ms, int secs, const std::string& tz, const std::string& session) {
    return same_bucket_until(ms, secs, tz, session, chart_late_day_opens(tz, session));
}

// ─── TimeframeAggregator ───────────────────────────────────────────────────────

TimeframeAggregator::TimeframeAggregator()
    : mode_(Mode::PASSTHROUGH), ratio_(1) {}

TimeframeAggregator::TimeframeAggregator(int ratio)
    : mode_(Mode::RATIO), ratio_(ratio) {}

TimeframeAggregator::TimeframeAggregator(const std::string& target_tf,
                                         const std::string& input_tf) {
    CalendarPeriod target_period = calendar_period_for(target_tf);

    periods_.emplace();
    if (target_period != CalendarPeriod::NONE) {
        // Calendar-based aggregation (D, W, M targets, or ratio targets
        // that also have calendar semantics like daily from intraday).
        mode_ = Mode::CALENDAR;
        cal_period_ = target_period;
        if (cal_period_ == CalendarPeriod::WEEK && target_tf.size() > 1)
            ratio_ = std::max(1, timeframe_count(target_tf));
        periods_->target = native_calendar::parse_timeframe(target_tf);
        periods_->input = native_calendar::parse_timeframe(input_tf);
        if (cal_period_ == CalendarPeriod::MONTH && periods_->target) ratio_ = periods_->target->count();
    } else {
        // Both are ratio-based TFs. Compute ratio.
        int r = tf_ratio(input_tf, target_tf);
        if (r > 0) {
            mode_ = Mode::RATIO;
            ratio_ = r;
            target_seconds_ = internal::tf_to_clock_seconds(target_tf);
        } else {
            // Fallback to passthrough on error
            mode_ = Mode::PASSTHROUGH;
            ratio_ = 1;
        }
    }
    int in_s = internal::tf_to_clock_seconds(input_tf);
    if (in_s > 0) input_seconds_ = in_s;
}

TimeframeAggregator::TimeframeAggregator(const std::string& target_tf,
                                         const std::string& input_tf,
                                         const std::string& tz,
                                         const std::string& session)
    : TimeframeAggregator(target_tf, input_tf, tz, native_calendar::joined_windows(session),
                          native_calendar::as_written) {
    hours_end_bars_ = session.find_first_of(native_calendar::window_separators) != std::string::npos;
}

TimeframeAggregator::TimeframeAggregator(const std::string& target_tf,
                                         const std::string& input_tf,
                                         const std::string& tz,
                                         const std::string& session, native_calendar::AsWritten)
    : TimeframeAggregator(target_tf, input_tf) {
    anchor_tz_ = tz.empty() ? "UTC" : tz;
    anchor_session_ = session;
    // Bind the shared window definitions at setup. Per-bar work only
    // needs the active day's normalized spans.
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    if (session.find_first_of(native_calendar::window_separators) != std::string::npos)
        native_calendar::kept_calendar(anchor_session_, anchor_tz_);
}

bool TimeframeAggregator::hours_meet() const {
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    const auto* const hours = native_calendar::kept_calendar(anchor_session_, anchor_tz_);
    days_meet_ = hours && native_calendar::fills_the_day(*hours);
    return *days_meet_;
}

void TimeframeAggregator::reset_current(const Bar& bar, int64_t label) {
    current_bar_ = bar;
    current_bar_.timestamp = label;
    observed_first_ms_ = bar.timestamp;
    sub_bar_count_ = 1;
    current_emitted_complete_ = false;
}

namespace {
// The first observation owns the open and timestamp. Only the caller counts inputs.
void merge_bar_values(Bar& current, const Bar& bar) noexcept {
    if (bar.high > current.high) current.high = bar.high;
    if (bar.low < current.low) current.low = bar.low;
    current.close = bar.close;
    current.volume += bar.volume;
}
} // namespace

Bar TimeframeAggregator::revise_current(const Bar& print) noexcept {
    merge_bar_values(current_bar_, print);
    return current_bar_;
}

void TimeframeAggregator::merge_into_current(const Bar& bar) {
    merge_bar_values(current_bar_, bar);
    ++sub_bar_count_;
}

const Bar& TimeframeAggregator::merge(const Bar* bars, std::size_t count) {
    Bar merged = current_bar_;
    for (std::size_t i = 0; i < count; ++i) merge_bar_values(merged, bars[i]);
    current_bar_ = merged;
    sub_bar_count_ += static_cast<int>(count);
    return current_bar_;
}

bool TimeframeAggregator::supports_fixed_completion() const {
    return mode_ == Mode::RATIO && input_seconds_ > 0
        && target_seconds_ > input_seconds_;
}

void TimeframeAggregator::observe_fixed(
        FixedPeriodClock& clock, const Bar& bar) const {
    if (!supports_fixed_completion() || !clock.cursor_ms) return;
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    const auto prefix = clock.observed_count > 0
        ? clock.observed.timestamp : bar.timestamp;
    IntradayClock anchor{anchor_tz_, anchor_session_, nullptr, hours_end_bars_};
    const auto pending = intraday_bucket(*clock.cursor_ms, target_seconds_,
        anchor, &native_late_opens_, prefix);
    if (!anchor.can_reuse_key(*clock.cursor_ms, bar.timestamp)) {
        const auto incoming = intraday_bucket(bar.timestamp, target_seconds_,
            anchor, &native_late_opens_, prefix);
        if (incoming.key != pending.key) return;
    }
    if (clock.observed_count == 0) {
        clock.observed = bar;
    } else {
        clock.observed.high = std::max(clock.observed.high, bar.high);
        clock.observed.low = std::min(clock.observed.low, bar.low);
        clock.observed.close = bar.close;
        clock.observed.volume += bar.volume;
    }
    ++clock.observed_count;
}

std::optional<AggregatedBar> TimeframeAggregator::next_fixed_completion(
        FixedPeriodClock& clock, int64_t horizon_ms,
        int64_t input_ms, std::optional<int64_t> next_input) const {
    return next_fixed_completion(clock, horizon_ms, input_ms, next_input, nullptr);
}

std::optional<AggregatedBar> TimeframeAggregator::next_fixed_completion(
        FixedPeriodClock& clock, int64_t horizon_ms,
        int64_t input_ms, std::optional<int64_t> next_input_ms, const SessionDates* dates) const {
    if (!supports_fixed_completion() || !clock.cursor_ms) return std::nullopt;
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    while (*clock.cursor_ms < horizon_ms) {
        const auto cursor = *clock.cursor_ms;
        if (clock.observed_count == 0 && has_trading_session(anchor_session_)) {
            auto next_open = internal::TradingCalendarScope::trades_from(cursor, anchor_tz_, anchor_session_);
            SessionDaySchedule windows;
            const auto local = calendar_clock_ms(cursor, anchor_tz_, true);
            const auto own = internal::TradingCalendarScope::corrected_day(cursor, anchor_tz_, anchor_session_);
            const auto* active = native_calendar::kept_calendar(
                own && !own->carried ? own->hours : anchor_session_, anchor_tz_);
            // Between two pieces of one day the hours of no date hold the instant.
            const auto piece = internal::TradingCalendarScope::corrects_days(anchor_tz_, anchor_session_)
                ? native_calendar::piece_in_force(cursor, anchor_tz_, anchor_session_) : std::nullopt;
            if (piece && cursor >= piece->late_until && piece->next != std::numeric_limits<int64_t>::max()) {
                next_open = std::max(next_open, piece->next);
            } else if (active && active->dated()) {
                // A listed day knows its breaks, also over dates without hours.
                if (const auto day = native_calendar::session_day_at(*active, next_open,
                        native_calendar::window_calendar_memo(*active))) {
                    const auto span = std::find_if(day->spans.begin(), day->spans.end(),
                        [&](const auto& s) { return next_open < s.second; });
                    if (span != day->spans.end()) next_open = std::max(next_open, span->first);
                }
            } else if (next_open == cursor && parse_session_breaks(active, windows)) {
                const auto ordinal = floor_div_day(session_relative_ms(local, active));
                const auto origin = (ordinal * 1440 + active->origin_minutes()) * 60000;
                const auto at = local - origin;
                for (int i = 0; i + 1 < windows.count; ++i) {
                    if (at >= static_cast<int64_t>(windows.closes()[i]) * 60000
                        && at < static_cast<int64_t>(windows.opens()[i + 1]) * 60000) {
                        next_open = nominal_to_real_ms(
                            origin + static_cast<int64_t>(windows.opens()[i + 1]) * 60000,
                            anchor_tz_);
                        break;
                    }
                }
            }
            if (next_open > cursor) {
                clock.cursor_ms = next_open;
                continue;
            }
        }
        const auto prefix = clock.observed_count > 0 ? clock.observed.timestamp : cursor;
        const auto* day = dates ? dated_session(*dates, cursor) : nullptr;
        IntradayClock anchor{anchor_tz_, anchor_session_, nullptr, hours_end_bars_};
        const auto bucket = intraday_bucket(cursor, target_seconds_,
            anchor, &native_late_opens_, prefix, day);
        const auto session_end = bucket.session_end_ms();
        auto close = session_end;
        const auto* schedule = anchor.calendar();
        const bool check_session = target_seconds_ < kSecPerDay && anchor.trading_session();
        if (check_session
            && (!day || (schedule && schedule->on_day(bucket.key.session_day).has_grid_marks())))
            close = std::min(close, session_window_close_ms(cursor, anchor_tz_, anchor_session_,
                                                           target_seconds_ * 1000, close, next_input_ms));
        if (day) close = std::min(close, day->second);
        // A break inside the bucket ends it when the next input is known to lie behind the bucket.
        if (check_session && hours_end_bars_ && next_input_ms && *next_input_ms >= close) {
            const auto stop = break_start_ms(cursor, anchor_tz_, anchor_session_);
            if (stop && *stop > cursor) close = std::min(close, *stop);
        }
        if (close <= cursor) return std::nullopt;
        if (close > horizon_ms) {
            // Exchange early close: feed_ratio_mode's rule for a merged bucket
            // and for a singleton, on this clock. The accepted input the
            // horizon closes was observed into this bucket, and its accepted
            // successor opens a later session-day: that input was the
            // session-day's last, so the bucket ends with it, at the horizon,
            // not at a nominal close the session never reached. Everything
            // else keeps waiting: a caller that wants it so
            // (set_early_close_completes(false)), an unknown successor, a
            // successor of the same session-day (a hole is not a close), and a
            // bucket that input was not observed into.
            const bool session_final = !day && clock.observed_count > 0
                && early_close_completes_ && check_session
                && input_ms < horizon_ms && next_input_ms && *next_input_ms > input_ms
                && (anchor.can_reuse_key(cursor, input_ms)
                    || !(intraday_bucket(input_ms, target_seconds_, anchor,
                                         &native_late_opens_, prefix).key != bucket.key))
                && crosses_boundary(input_ms, *next_input_ms, CalendarPeriod::DAY,
                                    anchor_tz_, anchor_session_);
            if (!session_final) return std::nullopt;
        }
        AggregatedBar completed{clock.observed, true, clock.observed_count};
        completed.bar.timestamp = bucket.open_ms;
        // A listed close can cut a cell short. Resuming there on the
        // regular grid would deliver that cell twice. Resume at the next
        // listed open, or past this day's regular hours at the roster end.
        clock.cursor_ms = session_end;
        if (day && session_end == day->second) {
            clock.cursor_ms = day != &dates->back() ? (day + 1)->first
                : std::max(day->second, session_day_close_real_ms(
                      bucket.key.session_day, anchor_tz_, anchor_session_));
        }
        clock.observed = Bar{};
        clock.observed_count = 0;
        return completed;
    }
    return std::nullopt;
}

// ─── feed() per-mode helpers (file-local) ─────────────────────────────────────
//
// Three mode branches (PASSTHROUGH / RATIO / CALENDAR) are independent state
// machines big enough to deserve their own functions. They cannot be private
// members on TimeframeAggregator without modifying timeframe.hpp, so they
// live as free helpers and receive a ``FeedState`` reference-pack that
// ``feed()`` populates from its own (private) members.

namespace {

// Session-day bounds of a bar of several weeks or months. They are counted by
// trading date, including for sessions that open the prior day.
struct PeriodGroup {
    int64_t first_day;
    int64_t next_day;
    // Set where the run has a list of all trading days, and where parts before and behind a break
    // make one day over a night: the calendar's answer, the one a single week or month gets.
    std::optional<internal::TradingPeriod> named;

    int64_t open_ms(const std::string& tz, const std::string& session) const {
        return named ? named->open : period_stamp_real_ms(first_day, tz, session);
    }
    int64_t next_open_ms(const std::string& tz, const std::string& session) const {
        return named && named->next_open ? *named->next_open : period_stamp_real_ms(next_day, tz, session);
    }
};

PeriodGroup period_group(int64_t ms, const std::string& tz, const std::string& session,
                         CalendarPeriod unit, int joined, internal::WeekCount count) {
    const int64_t shift = trading_date_shift(session);
    std::optional<internal::TradingPeriod> named;
    const auto* const listed = internal::TradingCalendarScope::symbol_in_force(tz, session)
        ? internal::TradingCalendarScope::days_in_force() : nullptr;
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if ((listed && !listed->empty())
        || (calendar && native_calendar::splits_overnight(native_calendar::schedule_at(*calendar, ms))))
        named = internal::TradingPeriod::at(ms, tz, session, unit, joined, nullptr, count);
    const auto dates = internal::joined_period(named ? named->first_date
        : calendar_session_day(ms, tz, session) + shift, unit, joined, count);
    return {dates.first - shift, dates.last + 1 - shift, named};
}

struct FeedState {
    Bar& current_bar;
    int64_t& observed_first_ms;
    int& sub_bar_count;
    bool& current_emitted_complete;
    Bar& last_completed_bar;
    const std::string* anchor_tz = nullptr;
    const std::string* anchor_session = nullptr;
    // Owner, for bar_label_ms(): the bucket a sub-bar opens is stamped with
    // its grid / session-day open, never with the sub-bar's own timestamp.
    const TimeframeAggregator* agg = nullptr;
    // RATIO: the late day opens the intraday grid starts from
    // (TimeframeAggregator::set_native_day_opens); null: none.
    const internal::PeriodStamps* late_opens = nullptr;
    NativeCloseConfirmation confirmation{};
    std::optional<int64_t> period_open = std::nullopt;
};

void feed_reset_current(FeedState s, const Bar& bar) {
    s.current_bar = bar;
    s.observed_first_ms = bar.timestamp;
    s.sub_bar_count = 1;
    // Bucket label (finding 473): TradingView dates an aggregated bar by the
    // bucket it occupies on the symbol-clock grid, not by the first sub-bar
    // that happened to trade in it. A 1m tape whose forex session opens at
    // 17:04 ET (OANDA prints nothing for the first minutes) still yields a
    // 17:00 chart bar on TV; keeping 17:04 here moved every entry / exit
    // booked on that bar four minutes late and broke trade identity.
    // Gap-free feeds are untouched: their first sub-bar IS the bucket open.
    if (s.period_open) s.current_bar.timestamp = *s.period_open;
    else if (s.agg) s.current_bar.timestamp = s.agg->bar_label_ms(bar.timestamp);
    if (s.agg) s.current_bar.timestamp = s.agg->opens_behind_own(s.current_bar.timestamp, bar.timestamp);
    s.current_emitted_complete = false;
}

void feed_merge_into_current(FeedState s, const Bar& bar) {
    merge_bar_values(s.current_bar, bar);
    ++s.sub_bar_count;
}

AggregatedBar feed_passthrough_mode(const Bar& input_bar, FeedState s) {
    AggregatedBar result;
    result.bar = input_bar;
    result.is_complete = true;
    result.sub_bar_count = 1;
    s.last_completed_bar = input_bar;
    s.current_bar = input_bar;
    s.observed_first_ms = input_bar.timestamp;
    s.sub_bar_count = 1;
    return result;
}

// Compare a nonnegative duration with the gap, even across the epoch.
// The nominal end need not fit when only its order matters.
bool reaches_close(int64_t start, int64_t duration_ms, int64_t end) {
    return start >= end || static_cast<uint64_t>(end) - static_cast<uint64_t>(start)
        <= static_cast<uint64_t>(duration_ms);
}

// Whether no further input of this width fits behind the one at `ms` before the close of its day. One of a day or
// longer is all of its day, also where days off lie between the night that opens it and its day part.
bool fills_day(int64_t ms, int64_t input_seconds, int64_t close) {
    return input_seconds >= kSecPerDay || reaches_close(ms, 2 * input_seconds * 1000 - 1, close);
}

// The inputs from `ms` on that only merge, where every question about the end
// of their bucket has one answer until `settled`.
MergeRange merge_range(int64_t ms, int64_t input_seconds, int64_t settled,
                       int below = std::numeric_limits<int>::max()) {
    const auto width = input_seconds * 1000;
    if (width <= 0 || settled <= ms || settled - ms <= width) return {};
    return {settled - width + 1, below};
}

// Whether the input at `ms` is one of them itself.
bool only_merges(const MergeRange& range, int64_t ms, std::optional<int64_t> next_input_ms, int held) {
    return (next_input_ms && *next_input_ms > ms ? *next_input_ms : ms) < range.until && held < range.below;
}

int64_t cell_settled_until(int64_t ms, const std::string& tz, const std::string& session, int64_t bucket_ms,
                           const internal::FeedCell& cell, internal::FeedCalendar& kept);  // defined last

// Until when the instants from `ms` on surely lie in its trading day, and in the week and the month
// of that day: within one window of the hours, and within one day of a chart whose bars date its days.
// `ms` where that is not known. A listed date in the way can end the time for `period` earlier.
int64_t trading_day_until(int64_t ms, const std::string& tz, const std::string& session, CalendarPeriod period);

AggregatedBar feed_ratio_mode(const Bar& input_bar, FeedState s,
                               int ratio, int64_t target_seconds,
                               int64_t input_seconds,
                               std::optional<int64_t> next_input_ms,
                               std::optional<int64_t> calling_close_ms,
                               internal::FeedCell& cell, const internal::CalendarBinding& binding,
                               internal::FeedCalendar* kept) {
    AggregatedBar result{};
    const std::string& atz = s.anchor_tz ? *s.anchor_tz : anchor_utc();
    const std::string& asess = s.anchor_session ? *s.anchor_session : empty_session();
    const auto generation = binding.generation;
    IntradayClock anchor{atz, asess, binding.zoned, s.agg && s.agg->hours_end_bars()};
    const bool has_later_input = next_input_ms && *next_input_ms > input_bar.timestamp;
    const bool has_close_hint = input_seconds > 0 && calling_close_ms && has_later_input && s.agg;
    const auto leaves_bucket = [&](const IntradayBucket& bucket, int64_t ms) {
        return intraday_bucket(ms, target_seconds, anchor, s.late_opens, ms).key != bucket.key;
    };
    const auto closed_by_caller = [&](const IntradayBucket& bucket) {
        return has_close_hint && *calling_close_ms >= bucket.end_ms
            && leaves_bucket(bucket, *next_input_ms);
    };
    if (target_seconds > 0 && (s.sub_bar_count > 0 || s.confirmation.confirm)) {
        // A confirmed input completes its cell when it reaches the end,
        // even if it is the only child. Use the same bounds for the label.
        const auto ms = input_bar.timestamp;
        const bool known = generation && cell.generation == generation
            && s.sub_bar_count && cell.first == s.observed_first_ms;
        const IntradayBucketKey current{cell.day, cell.ordinal};
        const bool held = known && ms >= cell.from && ms < cell.until
            && (!cell.offset || calendar_clock_ms(ms, atz, true) - ms == *cell.offset)
            && (!cell.active || &native_calendar::schedule_at(*anchor.calendar(), ms) == cell.active);
        const IntradayBucket input_bucket = held
            ? IntradayBucket{{cell.day, cell.ordinal}, cell.open, cell.end, cell.completion, cell.grid_end}
            : intraday_bucket(ms, target_seconds, anchor, s.late_opens,
                s.sub_bar_count ? s.observed_first_ms : ms, nullptr, generation ? &cell : nullptr);
        const bool boundary = !held && (!s.sub_bar_count
            || (!anchor.can_reuse_key(ms, s.observed_first_ms)
                && input_bucket.key != (known ? current : intraday_bucket(s.observed_first_ms, target_seconds,
                    anchor, s.late_opens, s.observed_first_ms).key)));
        if (!held && generation) {
            cell.first = boundary ? ms : s.observed_first_ms;
            cell.day = input_bucket.key.session_day;
            cell.ordinal = input_bucket.key.ordinal;
            cell.open = input_bucket.open_ms;
            cell.end = input_bucket.end_ms;
            cell.completion = input_bucket.completion_end_ms;
            cell.grid_end = input_bucket.grid_end_ms;
            cell.generation = generation;
        }

        if (boundary) {
            s.period_open = input_bucket.open_ms;
            if (s.sub_bar_count && !s.current_emitted_complete) {
                // Return the older cell first. A caller accepting both
                // completions can take the new cell on this same input.
                s.last_completed_bar = s.current_bar;
                result = {s.last_completed_bar, true, s.sub_bar_count};
            }
            feed_reset_current(s, input_bar);
        } else {
            feed_merge_into_current(s, input_bar);
        }

        const auto cell_complete = [&] {
            if (s.current_emitted_complete) return false;
            // A clipped end can be inside the grid cell. The caller can wait for a known successor
            // with the same key, even at the close. There the nominal end can lie beyond the session.
            if (input_seconds > 0 && input_bucket.open_ms < input_bucket.grid_end_ms
                && reaches_close(ms, input_seconds * 1000, input_bucket.grid_end_ms)) {
                if (s.confirmation.waits_behind_the_close && has_later_input
                    && *next_input_ms != std::numeric_limits<int64_t>::max()
                    && !leaves_bucket(input_bucket, *next_input_ms)) return false;
                if (!boundary && ms >= input_bucket.grid_end_ms) return true;
            }
            // Count proves completion only for an exact ratio and a bucket
            // no wider than usual (a folded prefix can extend bucket zero).
            if (!boundary && s.sub_bar_count == ratio && ratio * input_seconds == target_seconds
                && reaches_close(input_bucket.open_ms, target_seconds * 1000,
                                 input_bucket.completion_end_ms))
                return true;
            if (input_seconds <= 0 || (boundary && target_seconds <= input_seconds)) return false;
            if (reaches_close(input_bar.timestamp, input_seconds * 1000, input_bucket.end_ms))
                return true;
            // A confirmed input can span a pause. Its trading minutes then
            // reach farther than its width on the wall clock. Use the same
            // session close as the chart, without passing a later input.
            if (s.confirmation.confirm && (!has_later_input || *next_input_ms >= input_bucket.end_ms)
                && session_intraday_bucket_end_ms(ms, input_seconds, atz, asess) >= input_bucket.end_ms)
                return true;
            // A pending predecessor changes delivery order, not when this cell ends.
            if (closed_by_caller(input_bucket)) return true;
            if (!anchor.trading_session()) return false;
            // The last regular input completes the bar even when it is
            // the only input. The reported end still includes the extension.
            const auto end = input_bucket.completion_end_ms;
            const bool hours_end_bars = s.agg && s.agg->hours_end_bars();
            // So does the last one before a break inside the bar, when the next
            // input is known to lie behind the bar.
            if (hours_end_bars && target_seconds < kSecPerDay && has_later_input && *next_input_ms >= end) {
                const auto stop = break_start_ms(ms, atz, asess);
                if (stop && *stop > input_bucket.open_ms && reaches_close(ms, input_seconds * 1000, *stop))
                    return true;
            }
            const auto close = session_window_close_ms(
                input_bar.timestamp, atz, asess, target_seconds * 1000, end, next_input_ms);
            // No early end cuts short what lies behind the close. A run on live
            // bars, too, knows it complete with the next input only.
            const bool behind = hours_end_bars && ms >= input_bucket.grid_end_ms;
            return reaches_close(input_bar.timestamp, input_seconds * 1000,
                                 behind ? end : clip_intraday_end(input_bar.timestamp, end, close))
                || (has_later_input && !behind && (!s.agg || s.agg->early_close_completes())
                    && crosses_boundary(input_bar.timestamp, *next_input_ms,
                                        CalendarPeriod::DAY, atz, asess));
        };
        if (kept) {
            const bool exact = ratio * input_seconds == target_seconds
                && reaches_close(input_bucket.open_ms, target_seconds * 1000, input_bucket.completion_end_ms);
            result.merges = merge_range(ms, input_seconds,
                cell_settled_until(ms, atz, asess, target_seconds * 1000, cell, *kept),
                exact ? ratio : std::numeric_limits<int>::max());
        }
        const bool complete = !only_merges(result.merges, ms, next_input_ms, s.sub_bar_count) && cell_complete();
        if (result.is_complete) {
            result.current_reached_end = complete;
            return result;
        }
        if (complete) {
            s.last_completed_bar = s.current_bar;
            s.current_emitted_complete = true;
        }
        result.bar = s.current_bar;
        result.is_complete = complete;
        result.sub_bar_count = s.sub_bar_count;
        return result;
    }
    // Fallback: original count-based logic.
    if (s.sub_bar_count == 0) {
        // First bar ever
        feed_reset_current(s, input_bar);
    } else if (s.sub_bar_count >= ratio) {
        // Previous cycle completed; start new one
        feed_reset_current(s, input_bar);
    } else {
        feed_merge_into_current(s, input_bar);
    }

    bool complete = s.sub_bar_count >= ratio
        && (target_seconds <= 0 || ratio * input_seconds == target_seconds);
    if (!complete && has_close_hint && target_seconds > 0) {
        // The first observed bucket can also start and finish on one input.
        complete = closed_by_caller(intraday_bucket(input_bar.timestamp, target_seconds,
            anchor, s.late_opens, input_bar.timestamp));
    }
    if (complete) {
        s.last_completed_bar = s.current_bar;
        s.current_emitted_complete = true;
    }

    result.bar = s.current_bar;
    result.is_complete = complete;
    result.sub_bar_count = s.sub_bar_count;
    return result;
}

// The label, current input, successor and projected close can ask about
// different dates. Keep their clock spans, and one close per period kind.
// Only the nominal clock is reusable; served dates are read at each query.
struct FeedPeriod {
    internal::FeedCalendar* clock = nullptr;
    bool grouped = false;
    const std::string* zone_text = nullptr;
    const std::string* session_text = nullptr;
    // No instant of this time has a listed date.
    internal::KeptAnswers::Stretch quiet{};
    // Until when the inputs have the same explicit interval and cannot end it.
    int64_t shared_until = std::numeric_limits<int64_t>::min();

    // Boundary and close queries on the same civil span share the
    // nominal first day. A supplied trading date still takes precedence.
    DaySpan* day_span(int64_t ms) const {
        for (auto& span : clock->spans)
            if (span.begin <= ms && ms < span.end) return &span;

        // The noon offset is constant only within a UTC date. Intersect
        // that date with the shifted day, then with each civil boundary
        // used to correct it. At the timestamp limits retain checked math.
        if (ms < std::numeric_limits<int64_t>::min() + 3 * kMsPerDay
            || ms > std::numeric_limits<int64_t>::max() - 3 * kMsPerDay) return nullptr;
        const auto local = intraday_clock_ms(ms, *zone_text, *session_text);
        const auto d = floor_div_day(local);
        const auto utc = floor_div_day(ms) * kMsPerDay;
        const auto start = ms - (local - d * kMsPerDay);
        DaySpan span{std::max(utc, start), std::min(utc, start) + kMsPerDay, d};
        span.day = civil_session_day(ms, d, *zone_text, *session_text, &span);
        auto& slot = clock->spans[clock->next++ % std::size(clock->spans)];
        slot = span;
        return &slot;
    }

    int64_t first_day(int64_t ms, CalendarPeriod period) const {
        // A date with hours of its own can begin before the usual hours do.
        if (!quiet.holds(ms)) {
            if (const auto day = internal::TradingCalendarScope::corrected_day(ms, *zone_text, *session_text);
                day && !day->carried)
                return session_period_first_day(day->date - clock->shift, clock->shift, period);
        }
        auto* span = day_span(ms);
        if (!span)
            return session_period_first_day(floor_div_day(calendar_key_clock_ms(ms, *zone_text, *session_text)),
                                            clock->shift, period);
        if (period < CalendarPeriod::WEEK) return span->day;
        auto& cached = period == CalendarPeriod::WEEK ? span->week : span->month;
        if (!cached) cached = session_period_first_day(span->day, clock->shift, period);
        return *cached;
    }

    int64_t nominal_end(int64_t ms, CalendarPeriod period) const {
        auto& cached = clock->closes[static_cast<unsigned>(period)];
        const auto first = first_day(ms, period);
        if (!cached || cached->first != first)
            cached = internal::FeedCalendar::Close{first,
                session_period_last_traded_close_ms(ms, *zone_text, *session_text, period)};
        return cached->ms;
    }

    int64_t key(int64_t ms, CalendarPeriod period) const {
        // Trading on a listed holiday belongs to the period of its trading date.
        if (!quiet.holds(ms)) {
            if (const auto day = internal::TradingCalendarScope::corrected_day(ms, *zone_text, *session_text);
                day && day->carried) ms = day->filed_at;
        }
        const auto first = first_day(ms, period);
        if (period == CalendarPeriod::DAY) return first;
        if (grouped) {
            if (const auto group = internal::TradingPeriod::at(ms, *zone_text, *session_text, period))
                return group->first_date;
        }
        return first + clock->shift;
    }

    int64_t last_close(int64_t ms, CalendarPeriod period) const {
        if (grouped) {
            if (const auto close = internal::TradingPeriod::dated_close(ms, *zone_text, *session_text, period))
                return *close;
            if (const auto group = internal::TradingPeriod::at(ms, *zone_text, *session_text, period);
                group && group->last_close) return *group->last_close;
        }
        return nominal_end(ms, period);
    }

    // Until when an input of this width with a successor inside this time
    // cannot end the period that `ms` shares with the bucket's `label`. `ms`
    // where a listed date or a standalone feed is asked for each input.
    int64_t settled_until(int64_t ms, int64_t label, CalendarPeriod period, int64_t width) const {
        const bool day = period == CalendarPeriod::DAY;
        if (!clock) return quiet.holds(ms) ? std::min(shared_until, quiet.until) : ms;
        if (!clock->generation || !quiet.holds(ms) || (day && clock->masked)) return ms;
        if (grouped) {
            // One window of the hours lies in one trading day, and so in one group of them.
            const auto until = std::min(quiet.until, trading_day_until(ms, *zone_text, *session_text, period));
            if (until - ms <= width || key(label, period) != key(ms, period)) return ms;
            return std::min(until, last_close(ms, period));
        }
        const auto* span = day_span(ms);
        if (!span) return ms;
        const auto end = std::min(span->end, quiet.until);
        if (key(label, period) != key(ms, period)) return ms;
        if (!clock->trading) return end;
        // A day that begins at night ends with its last whole slot.
        return std::min(end, nominal_end(ms, period) - (day && clock->night_first ? width : 0));
    }
};

internal::FeedCalendar* feed_calendar(int64_t ms, const std::string& zone,
                                      const std::string& session, internal::FeedCalendar& clock) {
    if (matching_day_partition(zone, session)) return nullptr;
    const auto generation = tz_util::ZoneRestoreScope::calendar_generation();
    // A standalone feed must still read the current root on every
    // call. Keep the resolved period while that spelling agrees.
    std::string_view root;
    if (!generation) {
        root = tz_util::ZoneRestoreScope::database_root();
        if (root.size() > CacheDefaults::calendar_text_bytes) return nullptr;
    }
    if (clock.generation == generation
        && (generation || (clock.standalone_root && *clock.standalone_root == root))) return &clock;
    internal::FeedCalendar fresh;
    if (!generation) fresh.standalone_root.emplace(root);
    const auto* cal = native_calendar::kept_calendar(session, zone);
    if (!cal || cal->dated()) return nullptr;
    fresh.generation = generation;
    fresh.trading = has_trading_session(*cal);
    fresh.shift = trading_date_shift(session);
    fresh.night_first = session_grid_policy::night_leg_first(session, zone, ms);
    fresh.window_mask = native_calendar::window_mask_calendar(session, zone, ms) != nullptr;
    fresh.masked = fresh.window_mask && native_calendar::extends_past_midnight(*cal);
    // Weeks and months of these hours are dated by TradingPeriod: parts that make
    // one day over a night, also an evening that closes before midnight, or a list.
    fresh.split = fresh.masked || (cal->windows().size() > 1 && internal::TradingPeriod::has_dates(zone, session));
    clock = std::move(fresh);
    return &clock;
}

FeedPeriod feed_period(int64_t ms, const FeedState& s, CalendarPeriod unit,
                       int64_t input_seconds, int joined, internal::FeedCalendar& held) {
    if (joined != 1 || input_seconds <= 0 || s.agg->has_native_periods() || security_trace_enabled())
        return FeedPeriod{};
    auto* clock = feed_calendar(ms, *s.anchor_tz, *s.anchor_session, held);
    return {clock, clock && unit >= CalendarPeriod::WEEK
                   && (clock->split || internal::TradingPeriod::has_dates(*s.anchor_tz, *s.anchor_session)),
            s.anchor_tz, s.anchor_session};
}

// An explicit feed may change the supplied spelling, even in place.
const auto& feed_timeframe(const std::string& text, std::optional<native_calendar::Timeframe>& parsed) {
    if (!parsed || parsed->literal() != text) parsed = native_calendar::parse_timeframe(text);
    return parsed;
}

// Where the day of an input ends. That can be more than 24 hours behind its opening: with a night apart from
// the day, Monday's bar opens on Friday's evening, and the day on which the clocks go back has 25.
int64_t end_of_day_at(int64_t ms, const std::string& tz, const std::string& session) {
    static const std::string single = "1D";
    using Days = internal::TradingCalendarScope;
    // Trading on a listed day off ends with the date that it counts for.
    if (const auto listed = Days::corrected_day(ms, tz, session)) return listed->bounds.close;
    if (const auto listed = Days::listed_close(ms, single, tz, session)) return *listed;
    const auto day = day_by_hours(ms, tz, session);
    return session_day_close_real_ms(day ? *day : session_day_index_nominal(ms, tz, session), tz, session);
}

// Where the newest input ends, a bar of days that no known one follows. One of several days holds so many that trade,
// also over a weekend or a day off, but none of the next year, in which they are counted anew.
std::optional<int64_t> newest_day_end(int64_t ms, const std::string& input_tf, std::optional<int64_t> next_input_ms,
                                      const std::string& tz, const std::string& session) {
    if ((next_input_ms && *next_input_ms > ms) || calendar_period_for(input_tf) != CalendarPeriod::DAY)
        return std::nullopt;
    const auto year_of = [&](int64_t close) {
        return native_calendar::native_civil_date(internal::session_trading_date(close, tz, session)).year;
    };
    int64_t end = end_of_day_at(ms, tz, session);
    for (int days = tf_multiplier(input_tf); days > 1; --days) {
        const auto next = internal::TradingPeriod::next_close(end, tz, session);
        if (!next) break;
        // Where a night lies apart from the day, the hours alone end a Friday's evening with the Saturday. It is the
        // Monday's, and ends with that one. A Saturday that trades is on the list.
        const auto* const listed = internal::TradingCalendarScope::days_in_force();
        const bool on_list = listed && dated_session(*listed, *next - 1);
        const auto close = on_list ? *next : end_of_day_at(*next - 1, tz, session);
        if (year_of(close) != year_of(end)) break;
        end = close;
    }
    return end;
}

// How the newest input ends, a bar of months that no known one follows, and how the period of `count` months does
// that holds it. A month has no width in seconds: it ends with the last of its days that trades by the hours and the
// lists. The night in front of a day off that nobody told can open a month on file, while the hours still count it
// for the month before. If it opens the period as well, their next opening lies inside that one, and tells which it is.
struct MonthEnds {
    int64_t input, period;
};
std::optional<MonthEnds> newest_month_ends(const TimeframeAggregator& request, int64_t ms, const std::string& input_tf,
                                           std::optional<int64_t> next_input_ms, CalendarPeriod period, int count,
                                           const std::string& tz, const std::string& session) {
    if ((next_input_ms && *next_input_ms > ms) || calendar_period_for(input_tf) != CalendarPeriod::MONTH)
        return std::nullopt;
    const auto weeks = request.week_count();
    const auto by_the_hours = [&](const auto& ask) {
        const NativeDayPartitionScope no_days(nullptr);
        const auto lists = internal::TradingCalendarScope::scheduled(tz, session);
        return ask();
    };
    const int64_t next = by_the_hours([&] {
        return period_group(ms, tz, session, period, count, weeks).next_open_ms(tz, session);
    });
    if (next > ms && !request.period_changes(ms, next)) ms = next;
    return by_the_hours([&] {
        return MonthEnds{period_last_traded_close_ms(ms, tz, session, CalendarPeriod::MONTH, tf_multiplier(input_tf),
                                                     weeks),
                         period_last_traded_close_ms(ms, tz, session, period, count, weeks)};
    });
}

// Whether a listed day goes by hours of its own. Trading on a day off goes by those of the date that it
// counts for, such as a Saturday that trades. The usual hours hold that Saturday in the day behind it.
bool has_hours_of_its_own(const internal::TradingCalendarScope::CorrectedDay& day, const std::string& tz,
                          const std::string& session) {
    if (!day.carried) return true;
    const auto own = internal::TradingCalendarScope::corrected_day(day.filed_at, tz, session, day.date);
    return own && !own->carried;
}

// Where the usual hours open a date, also one that they leave out. At this instant they count it for itself:
// hours of its own can begin where the usual ones still have the date before.
int64_t usual_opening_ms(int64_t date, const std::string& tz, const std::string& session) {
    return session_day_stamp_real_ms(date - trading_date_shift(session), tz, session);
}

AggregatedBar feed_calendar_mode(const Bar& input_bar, FeedState s,
                                  CalendarPeriod cal_period,
                                  int64_t input_seconds,
                                  std::optional<int64_t> next_input_ms,
                                  std::optional<int64_t> calling_close_ms,
                                  FeedPeriod period,
                                  const native_calendar::NativeInterval* interval = nullptr,
                                  std::optional<int64_t> input_close_ms = std::nullopt, int joined = 1,
                                  std::optional<int64_t> counted_close = std::nullopt) {
    AggregatedBar result;
    const bool pf_tr = security_trace_enabled();
    if (pf_tr) { // PF_SEC_TRACE: show the bucket before consuming this input.
        std::fprintf(stderr,
            "[calmode] ts=%lld first=%lld subs=%d emitted=%d tz='%s' sess='%s'\n",
            (long long)input_bar.timestamp, (long long)s.current_bar.timestamp,
            s.sub_bar_count, s.current_emitted_complete ? 1 : 0,
            s.anchor_tz ? s.anchor_tz->c_str() : "<null>",
            s.anchor_session ? s.anchor_session->c_str() : "<null>");
    }
    const std::string& atz = s.anchor_tz ? *s.anchor_tz : anchor_utc();
    const std::string& asess = s.anchor_session ? *s.anchor_session : empty_session();
    const bool native_periods = s.agg && s.agg->has_native_periods();
    const bool has_later_input = next_input_ms && *next_input_ms > input_bar.timestamp;
    auto* calendar = period.clock;
    // The bar and its neighbours mostly lie in one time without a listed date.
    period.quiet = internal::TradingCalendarScope::quiet_around(input_bar.timestamp, atz, asess);
    const auto listed = [&](int64_t at) {
        return period.quiet.holds(at) ? std::nullopt
            : internal::TradingCalendarScope::corrected_day(at, atz, asess);
    };
    const auto trading_session = [&] {
        return calendar ? calendar->trading : has_trading_session(asess);
    };
    const auto crosses = [&](int64_t a, int64_t b) {
        return calendar ? period.key(a, cal_period) != period.key(b, cal_period)
                        : crosses_boundary(a, b, cal_period, atz, asess);
    };
    const auto changes = [&](int64_t a, int64_t b) {
        return calendar && !(cal_period == CalendarPeriod::DAY && calendar->masked)
            ? crosses(a, b) : s.agg->period_changes(a, b);
    };
    // The last whole slot ends a day whose close cuts the slot behind it.
    const auto last_slot = [&]() -> int64_t {
        // While the next input is unknown, one can still come in the short rest of the day.
        if (!has_later_input) return -1;
        if (s.confirmation.slot_close) return *s.confirmation.slot_close;
        if (!calendar) return last_slot_close_ms(input_bar.timestamp, input_seconds, atz, asess);
        if (!calendar->night_first) return -1;
        const auto close = period.nominal_end(input_bar.timestamp, CalendarPeriod::DAY);
        return fills_day(input_bar.timestamp, input_seconds, close) ? close : 0;
    };
    // An explicit interval retains the target's unit AND count. Compare the
    // actual first input, rather than a compatibility bar label in a session
    // gap, with these bounds.
    const auto in_interval = [&](int64_t stamp) {
        const auto counted = [&](int64_t at) {
            return internal::TradingCalendarScope::counted_at(at, atz, asess);
        };
        // Several days, weeks or months count the bar of a day that is stamped at a close for the session behind it.
        const bool counts = !s.period_open, of_days = input_seconds >= kSecPerDay;
        if (counts && of_days) stamp = counted(stamp);
        if (const auto day = listed(stamp)) {
            // A date with hours of its own lies in no day of the usual hours.
            if (s.period_open && cal_period == CalendarPeriod::DAY && has_hours_of_its_own(*day, atz, asess))
                return false;
            // Without that opening the usual hours bound several days, weeks or months. A listed date counts in
            // them by itself.
            if (counts && cal_period >= CalendarPeriod::WEEK)
                return !s.agg->period_changes(of_days ? counted(input_bar.timestamp) : input_bar.timestamp, stamp);
            if (counts) {
                const int64_t opens = usual_opening_ms(day->date, atz, asess);
                return interval->open_ms <= opens && opens < interval->next_period_open_ms;
            }
            // Holiday trading is part of its trading date's period. The exchange's own weeks and
            // months can tell that it lies in this one.
            const bool served = native_periods && cal_period >= CalendarPeriod::WEEK
                && !s.agg->period_changes(input_bar.timestamp, stamp);
            if (day->carried && !served) stamp = day->filed_at;
        }
        const int64_t instant = counts && !of_days ? counted(stamp) : stamp;
        return interval->open_ms <= instant && instant < interval->next_period_open_ms;
    };
    // A finer input belongs to its calling chart bar. A separate chart
    // bar outside every piece cannot keep a daily request open. The day can
    // end a chart bar early, so the next day can open inside its width.
    const auto leaves_period = [&](int64_t successor) {
        if (cal_period == CalendarPeriod::DAY && s.confirmation.confirm
            && input_seconds > 0 && input_seconds < kSecPerDay) {
            // The next day's opening can cut the chart bar short: from there on an input
            // is the next day's, also within the usual length of that bar.
            const bool same_bar = calling_close_ms && successor < *calling_close_ms;
            if (!same_bar && !internal::TradingCalendarScope::takes_bar(*s.agg, successor, input_seconds, atz, asess))
                return true;
        }
        return interval ? !in_interval(successor) : changes(input_bar.timestamp, successor);
    };
    // Prefer an explicit target interval. Otherwise compare the installed stamp groups
    // or the nominal periods of two inputs, the bar's first one and this one.
    const bool boundary = s.sub_bar_count > 0 && (interval
        ? !in_interval(s.observed_first_ms)
        : changes(s.observed_first_ms, input_bar.timestamp));
    const auto pending_result = [&]() -> AggregatedBar {
        const auto merges = merge_range(input_bar.timestamp, input_seconds, period.settled_until(
            input_bar.timestamp, s.current_bar.timestamp, cal_period, input_seconds * 1000));
        if (result.earlier_completion)
            return {s.last_completed_bar, true, result.earlier_completion->sub_bar_count, false, std::nullopt, merges};
        return {s.current_bar, false, s.sub_bar_count, false, std::nullopt, merges};
    };
    // A served feed says itself which week or month holds the trading of a holiday.
    const auto dated = cal_period == CalendarPeriod::DAY || !native_periods
        ? listed(input_bar.timestamp) : std::nullopt;
    if (s.sub_bar_count == 0 || boundary) {
        // On a continuous calendar the first trade sets the prices, not the period's open.
        if (!boundary && !interval && !native_periods && !s.confirmation.dated_by_first_bar
            && !trading_session())
            s.period_open = s.agg->bucket_open_ms(input_bar.timestamp);
        // A week or a month dated by its first day with a bar takes the day of this one,
        // also where the run lists days off or a date's own hours.
        if (!interval && !native_periods && cal_period >= CalendarPeriod::WEEK
            && s.confirmation.dated_by_first_bar && !internal::TradingPeriod::has_dates(atz, asess))
            s.period_open = session_period_open_ms(input_bar.timestamp, atz, asess, CalendarPeriod::DAY);
        // On the grid of a chart a week or a month opens with the first of its days that trades. Days on
        // file say that themselves. The chart's own bars, the hours and the days off do, as for time().
        // Where no bars date the days, its first input names the day, as with lookahead, unless the data
        // begin in the period.
        if (interval && s.period_open && cal_period >= CalendarPeriod::WEEK
            && !s.confirmation.dated_by_first_bar && !internal::TradingPeriod::has_dates(atz, asess)) {
            const bool names_day = boundary && !native_periods
                && !internal::TradingPeriod::charted_days(atz, asess);
            s.period_open = names_day ? s.agg->bar_label_ms(input_bar.timestamp)
                : first_session_open_ms(*s.period_open, cal_period, atz, asess, input_bar.timestamp);
        }
        // Finish the old period first, then check the new input against its own end.
        if (boundary && !s.current_emitted_complete) {
            result.earlier_completion = AggregatedBar::Completion{s.current_bar, s.sub_bar_count};
            s.last_completed_bar = s.current_bar;
            if (pf_tr) { // PF_SEC_TRACE: the next bucket triggered completion.
                std::fprintf(stderr,
                    "[calmode] BOUNDARY-COMPLETE trigger_ts=%lld bucket_first=%lld close=%.6f subs=%d\n",
                    (long long)input_bar.timestamp,
                    (long long)s.last_completed_bar.timestamp,
                    s.last_completed_bar.close, s.sub_bar_count);
            }
        }
        if (cal_period == CalendarPeriod::DAY && dated && dated->carried)
            s.period_open = s.agg->bucket_open_ms(input_bar.timestamp);
        feed_reset_current(s, input_bar);
    } else {
        feed_merge_into_current(s, input_bar);
        // A week or a month is given out once. In a live run trading on a day off opens the next one, until
        // a row shows that a date behind it trades, such as a Saturday. The one that both belong to is out
        // by then. It goes on with them and isn't given out again.
        if (cal_period >= CalendarPeriod::WEEK && !s.current_emitted_complete
            && !period.quiet.holds(input_bar.timestamp)
            && s.last_completed_bar.timestamp < s.current_bar.timestamp
            && !changes(s.last_completed_bar.timestamp, input_bar.timestamp)) {
            Bar whole = s.last_completed_bar;
            merge_bar_values(whole, s.current_bar);
            s.current_bar = whole;
            s.current_emitted_complete = true;
        }
    }

    // These prices belong to the following day. That day, its week and its month cannot
    // finish on a holiday print even if that print is the last available input. A bar of
    // whole days holds the following day as well, and a daily one ends with it: there several
    // days, a week or a month can finish. So can they with a bar of months, which has no width in seconds.
    const bool carried = dated && dated->carried;
    const bool whole_days = (cal_period != CalendarPeriod::DAY || s.agg->several_days())
        && (s.confirmation.daily_input || input_seconds > kSecPerDay
            || (input_seconds == 0 && s.agg->takes_whole_days()));
    if (carried && !whole_days) return pending_result();
    const int64_t counted_at = carried ? dated->filed_at : input_bar.timestamp;
    // Nor can a period end where every question below still has its answer.
    if (auto open = pending_result();
        only_merges(open.merges, input_bar.timestamp, next_input_ms, s.sub_bar_count)) return open;

    // After a reset or same-period merge, the aggregated period is
    // complete once we have processed a bar such that the *next* bar of input_tf
    // duration would cross the calendar boundary (e.g. last 1m of the session
    // completes the daily bar). This matches request.security HTF behavior used
    // in validation; "complete only on the next period's first bar" shifts all HTF
    // series and breaks TV parity. The bar that opens the period is asked like
    // every later one.
    //
    // Session symbols never reach that crossing inside the session (an RTH day
    // ends at 16:00 local, far from midnight), so on such feeds the rule above
    // always defers completion to the NEXT session's first bar — exposing the
    // finished daily bucket a full session after TV does. When the run declares
    // a same-day session window, complete eagerly on the bar whose close
    // reaches the session end: that is TV's own bucket-final bar.
    // A bucket closes once. The rules below ask whether the period is over at
    // this bar, and a period one of them has already closed stays closed: a
    // later bar of the same period merges into it without completing it
    // again, and the next period's first bar starts the next bucket without
    // re-emitting this one (the boundary branch above) -- the guard the
    // intraday path keeps (feed_ratio_mode). Without it every bar of a
    // weekend session that followed the week's nominal close (NSE's Sunday
    // 2026-02-01, 25 bars on a 15m chart) completed the week once more, and
    // the series fed from the bucket advanced once per bar.
    if (s.current_emitted_complete) return pending_result();
    const auto nominal_close = [&] {
        if (calendar) return period.last_close(counted_at, cal_period);
        return period_last_traded_close_ms(counted_at, atz, asess, cal_period, joined, s.agg->week_count());
    };
    // Where a day begins with a night apart, the bar that fills its last whole
    // slot ends a confirmed day, week or month, as without a native feed
    // (#1285): one whose last day has no bar in that slot completes on the next
    // day's first input, not on its own last bar (#1421). Where finer inputs
    // make up the chart's bars, the slot is the chart's (slot_close). On other
    // sessions (last_slot_close_ms -1) the native stamps decide.
    const auto fills_last_slot = [&] {
        if (!s.confirmation.confirm || s.confirmation.slot_close) return true;
        NativeDayPartitionScope scheduled(nullptr);
        return last_slot_close_ms(input_bar.timestamp, input_seconds, atz, asess) != 0;
    };
    bool complete = false;
    if (interval) {
        // A calendar-only input supplies its own natural close, including
        // on a bucket's first input. A served interval can also run out of
        // inputs before that close: the next input opens a later period.
        // Both identify the last served bar. Neither says whether the
        // schedule permits confirmation there; the same rule below applies
        // to explicit intervals and to groups of native stamps.
        complete = (input_close_ms && *input_close_ms >= interval->last_traded_close_ms)
            || (native_periods && has_later_input && !in_interval(*next_input_ms) && fills_last_slot());
        // A final whole slot can leave a short remainder. Its session
        // close must be the end of this interval, even across closed days.
        if (!complete && cal_period == CalendarPeriod::DAY && interval->last_traded_close_ms > 0)
            complete = last_slot() == interval->last_traded_close_ms;
    } else if (native_periods && has_later_input) {
        // TradingView's own period partition is installed and the next input
        // bar is known: the bucket completes on the last input bar before
        // the next native stamp -- and only there. The nominal rules below
        // would split a holiday session at its 12:00 CT pause or its
        // 17:00 reopen. As recorded on TradingView, both parts of that
        // session belong to one daily bar.
        complete = leaves_period(*next_input_ms) && fills_last_slot();
    } else if (counted_close || joined > 1) {
        // Without a known successor, only the group's last trading date can close it.
        const auto reached = [&](int64_t close) {
            return reaches_close(counted_at, input_seconds * 1000, close)
                || (input_close_ms && *input_close_ms >= close);
        };
        complete = (input_seconds > 0 || input_close_ms) && reached(counted_close ? *counted_close : nominal_close());
    } else if (input_seconds > 0) {
        int64_t next_ms = calendar_sum(
            s.confirmation.daily_input ? counted_at : input_bar.timestamp, input_seconds * 1000);
        if (input_close_ms) next_ms = std::max(next_ms, *input_close_ms);
        complete = crosses(input_bar.timestamp, next_ms)
            || (cal_period == CalendarPeriod::DAY && last_slot() > 0);
        // The last traded close can precede the next period's open.
        // A day can close before its overnight roll. Even on a continuous
        // clock, native stamps can hold the same day key past midnight.
        // Native periods with a known successor took the stamp path above.
        if (!complete && (trading_session() || (native_periods && cal_period == CalendarPeriod::DAY))) {
            // For a same-day session, check that tomorrow's timestamp fits
            // before consulting the last traded close.
            if (const auto* schedule = native_calendar::kept_calendar(asess, atz)) {
                const auto& active = native_calendar::schedule_at(*schedule, input_bar.timestamp);
                const int end_min = active.origin_minutes() + session_grid_policy::regular_end(active);
                if (!active.all_day() && end_min > 0 && end_min <= 1440)
                    calendar_sum(input_bar.timestamp, kMsPerDay);
            }
            // Wrapped sessions (forex 1700-1700) need the same rule: the
            // next-bar crossing above sees Friday 17:00 ET as the
            // Friday-open session-day (Saturday's trading date, same
            // week/month), so W/M completed on Sunday 17:00 and a
            // crossover filled 17:15 where TradingView signals on Friday
            // 16:45 and fills Sunday 17:00. The last traded session-day of
            // the forex week is the Thursday-open one, closing Friday
            // 17:00 ET.
            const auto close = nominal_close();
            complete = next_ms >= close;
            // Where every bar counts, one behind its day's close ends the day on
            // the date of that close. From the next date on it is a bar ahead of
            // the next opening, and the day ends with the last one of those.
            if (complete && cal_period == CalendarPeriod::DAY && input_bar.timestamp >= close
                && internal::TradingCalendarScope::every_bar_counts())
                complete = floor_div_day(calendar_clock_ms(input_bar.timestamp, atz, true))
                    == floor_div_day(calendar_clock_ms(close - 1, atz, true));
        }
    }
    // A short day ends on its last bar. Where the caller has it wait
    // (set_early_close_completes(false)), an intraday chart waits for the
    // next open, but a daily one reaches the scheduled close even when
    // prints stop early. In either case the next input must leave this period.
    // The hours are asked for last, only where their answer counts: the
    // thread keeps the calendar of every text that it is asked for.
    const bool last_print_closes = !native_periods && has_later_input
        && s.agg->early_close_completes() && trading_session();
    const bool caller_can_close = has_later_input && calling_close_ms;
    if (!complete && !native_periods && (last_print_closes || caller_can_close)) {
        // Use the same period boundary as the merge above. Native stamps
        // already established the last input in the partition path.
        const bool last = interval ? !in_interval(*next_input_ms)
            : changes(input_bar.timestamp, *next_input_ms);
        if (last) {
            // An earlier leg cannot fill a missing final slot. The caller
            // can reach the interval's last traded close, or the nominal
            // close when the calendar supplies no interval.
            complete = (last_print_closes && last_slot() != 0)
                || (caller_can_close && *calling_close_ms >=
                    (interval ? interval->last_traded_close_ms : nominal_close()));
        }
    }

    // Nor is a period over while the next known input bar still belongs to
    // it. The nominal rules end a period at its session template's last
    // traded close, and a template knows no trading day it does not declare:
    // an exchange that trades on a weekend date has more of its week after
    // Friday's close. As recorded on TradingView, the special session on
    // Sun 2026-02-01 belongs to the week Tue 01-27 .. Sun 02-01. The weekly
    // bar completes on that Sunday's last bar. A historical run
    // holds the next input bar, and when it lies in this period this bar is
    // not the period's last; its own period key decides, the same key the
    // boundary branch above splits on.
    if (complete && has_later_input) {
        if (native_periods && s.agg->requires_native_period_close(s.confirmation)
            && !(s.agg->early_close_completes()
                 && (!s.confirmation.waits_round_the_clock || trading_session()))) {
            // The stamps establish membership. Where a short day waits they
            // do not shorten the scheduled session.
            // Drop served stamps, but keep the symbol's dated schedule.
            NativeDayPartitionScope scheduled(nullptr);
            const auto scheduled_dates = internal::TradingCalendarScope::scheduled(atz, asess);
            // The bar of a day can be stamped in the pause ahead of its session, and Monday's on Friday's evening.
            const auto close = calling_close_ms ? *calling_close_ms : s.confirmation.daily_input
                ? end_of_day_at(session_covered_instant_ms(input_bar.timestamp, atz, asess), atz, asess)
                : calendar_sum(input_bar.timestamp, input_seconds * 1000);
            // The hours can count this input for a later week or month than the exchange's own bars
            // do. Then their close says nothing of this one, which is over where the next one opens.
            const auto last_close = nominal_close();
            complete = close >= last_close || (interval && *next_input_ms >= interval->next_period_open_ms
                                               && *next_input_ms < last_close);
        }
        // Use the same membership test as the merge above. The last
        // traded close can precede the next period's open.
        const bool next_in_later_period = leaves_period(*next_input_ms);
        if (!next_in_later_period) complete = false;
    }
    if (complete) {
        s.last_completed_bar = s.current_bar;
        s.current_emitted_complete = true;
        result.bar = s.last_completed_bar;
        result.is_complete = true;
        result.sub_bar_count = s.sub_bar_count;
        if (pf_tr) { // PF_SEC_TRACE: this input completed its own bucket.
            std::fprintf(stderr,
                "[calmode] PROJECTION/EAGER-COMPLETE trigger_ts=%lld bucket_first=%lld close=%.6f subs=%d\n",
                (long long)input_bar.timestamp,
                (long long)s.last_completed_bar.timestamp,
                s.last_completed_bar.close, s.sub_bar_count);
        }
        return result;
    }
    return pending_result();
}

}  // namespace

// The days crosses_boundary compares, read from the kept clock.
bool internal::shares_session_day(int64_t a, int64_t b, const std::string& tz, const std::string& session,
                                  FeedCalendar& clock) {
    if (security_trace_enabled() || !feed_calendar(b, tz, session, clock)) return false;
    const FeedPeriod period{&clock, false, &tz, &session};
    return period.first_day(a, CalendarPeriod::DAY) == period.first_day(b, CalendarPeriod::DAY);
}

std::size_t internal::calendar_key_bytes() noexcept {
    std::size_t bytes = 0;
    for (const auto& slot : minute_cache) bytes += slot.tz.capacity() + 1;
    return bytes;
}

const internal::FeedPeriods& TimeframeAggregator::request_frames(const std::string& target,
                                                                 const std::string& input) {
    if (!periods_) periods_.emplace();
    feed_timeframe(target, periods_->target);
    feed_timeframe(input, periods_->input);
    return *periods_;
}

bool TimeframeAggregator::reaches(int64_t ms, int64_t next_ms, const std::string& input) const {
    return periods_ && periods_->input && periods_->input->literal() == input
        && next_ms - ms <= native_calendar::fixed_bucket_ms(*periods_->input);
}

AggregatedBar TimeframeAggregator::feed(const Bar& input_bar) {
    return feed(input_bar, std::nullopt, std::nullopt);
}

AggregatedBar TimeframeAggregator::feed(const Bar& bar, const SessionPeriod& period, int64_t horizon) {
    AggregatedBar result{};
    // Several weeks or months count a day's input that is stamped at a close for the session behind it.
    // A bar that began with one has the date of the day before, and lies in `period` all the same.
    const auto in_progress = [&] {
        if (current_bar_.timestamp == period.open) return true;
        if (cal_period_ < CalendarPeriod::WEEK || ratio_ == 1 || input_seconds_ < kSecPerDay) return false;
        const auto first = internal::TradingCalendarScope::counted_at(observed_first_ms_, anchor_tz_, anchor_session_);
        return first != observed_first_ms_ && period.open <= first && first < period.close;
    };
    const bool goes_on = sub_bar_count_ > 0 && in_progress();
    // The list of all trading days can begin inside a month, behind a row that the hours alone have dated. Beside bars
    // on file the month in progress has the stamp of that row, not the opening by the hours. It keeps it.
    const bool began_ahead = !goes_on && sub_bar_count_ > 0 && !current_emitted_complete_
        && cal_period_ >= CalendarPeriod::WEEK && period.open <= observed_first_ms_
        && observed_first_ms_ < period.close;
    if (!goes_on && !began_ahead) {
        if (sub_bar_count_ && !current_emitted_complete_) {
            result.earlier_completion = AggregatedBar::Completion{current_bar_, sub_bar_count_};
            last_completed_bar_ = current_bar_;
        }
        reset_current(bar, period.open);
    } else {
        if (goes_on) current_bar_.timestamp = period.open;  // not that of the period in which the day before lies
        merge_into_current(bar);
    }
    if (!current_emitted_complete_ && horizon >= period.close) {
        last_completed_bar_ = current_bar_;
        current_emitted_complete_ = true;
        result.is_complete = true;
    } else if (result.earlier_completion) {
        return {last_completed_bar_, true, result.earlier_completion->sub_bar_count};
    }
    result.bar = current_bar_;
    result.sub_bar_count = sub_bar_count_;
    return result;
}

AggregatedBar TimeframeAggregator::feed(const Bar& input_bar,
                                        std::optional<int64_t> next_input_ms) {
    return feed(input_bar, next_input_ms, std::nullopt);
}

int64_t TimeframeAggregator::input_instant_ms(int64_t ms) const {
    if (!periods_ || !periods_->input || !(periods_->input->is_fixed() ? days_meet() : dates_inputs())) return ms;
    return input_instant_ms(ms, periods_->input->literal());
}

int64_t TimeframeAggregator::input_instant_ms(int64_t ms, const std::string& input_tf) const {
    if (!dates_inputs() && !days_meet()) return ms;
    const auto input = calendar_period_for(input_tf);
    // A bar on file that lasts up to the next stamp has its inputs as they are stamped.
    if (input == CalendarPeriod::NONE)
        return days_meet() && !own_period(ms)
            ? internal::TradingCalendarScope::instant_in_day(ms, anchor_tz_, anchor_session_) : ms;
    if (!dates_inputs() || own_period(ms)) return ms;
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    const bool longer = cal_period_ >= CalendarPeriod::WEEK;
    const auto instant = internal::TradingPeriod::row_instant(ms, input, anchor_tz_, anchor_session_,
                                                              longer ? row_stamps_ : internal::RowStamps::plain);
    // A row that ends at its stamp lies in its own week and month there, too. Any other one has the stamp of its first
    // day, and a short day counts with the next session.
    if (longer)
        return std::max(ms, row_stamps_ != internal::RowStamps::plain ? instant : with_next_session(ms, instant));
    if (days_by_own_date_ && input == CalendarPeriod::DAY) {
        // The last instant of its day tells it. The close itself is the stamp of the next day's opening here.
        const auto last = ms - 1;
        return session_covered_instant_ms(last, anchor_tz_, anchor_session_) == last ? last : ms;
    }
    const auto* days = internal::TradingCalendarScope::days_in_force();
    const bool by_list = days && !days->empty();
    const auto between = [&] { return session_covered_instant_ms(ms, anchor_tz_, anchor_session_) != ms; };
    // A list of all trading days has none for a stamp at a close. Several days count such an input for the
    // next one there, and without a list for the next date that trades: behind a Friday that is Monday. By the hours a
    // Monday's night can open on the Friday, and the list opens it on the Sunday. A stamp in between counts for the
    // Monday, too, as it does for the time of several days.
    if (input == CalendarPeriod::DAY && by_list && instant == ms) {
        const auto counted = internal::TradingPeriod::counting_instant(ms, anchor_tz_, anchor_session_);
        return internal::TradingCalendarScope::opens_in_day(counted, anchor_tz_, anchor_session_).value_or(counted);
    }
    if (input == CalendarPeriod::DAY && !by_list && native_source_)
        if (const auto traded = native_source_->traded_behind(ms)) return *traded;
    if (instant == ms) return ms;
    // Several days count an input whose stamp still trades with the day that trades there. A list of
    // all trading days leads: it holds the day of the input's own date.
    const bool listed = days && dated_session(*days, instant);
    return listed || between() ? instant : ms;
}

int64_t TimeframeAggregator::with_next_session(int64_t stamp, int64_t instant) const {
    return internal::TradingPeriod::with_next_session(stamp, instant, anchor_tz_, anchor_session_, nullptr, days_laid_);
}

std::optional<int64_t> TimeframeAggregator::behind_short_day(int64_t ms, std::optional<int64_t> next,
                                                             const std::string& input_tf) const {
    if (mode_ != Mode::CALENDAR || cal_period_ < CalendarPeriod::WEEK
        || row_stamps_ != internal::RowStamps::plain || calendar_period_for(input_tf) != CalendarPeriod::DAY)
        return next;
    // Only a market that opens on the evening before its date has such a day. Elsewhere a stamp at midnight is that of
    // the day itself.
    if (!internal::session_trading_date_shift_days(anchor_session_)) return next;
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    const auto opens = with_next_session(ms, ms);
    if (opens == ms) return next;
    return std::max(next.value_or(opens), opens + 1);
}

std::optional<int64_t> TimeframeAggregator::next_due(int64_t stamp, const std::string& input_tf) const {
    if (row_stamps_ != internal::RowStamps::own_close || mode_ != Mode::CALENDAR || cal_period_ < CalendarPeriod::WEEK
        || calendar_period_for(input_tf) != CalendarPeriod::DAY || tf_multiplier(input_tf) != 1) return std::nullopt;
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    return internal::TradingPeriod::next_close(stamp, anchor_tz_, anchor_session_);
}

// `bar` at the instant `at`. Only a bar with another stamp is copied.
static const Bar& bar_at(const Bar& bar, int64_t at, Bar& copy) {
    if (bar.timestamp == at) return bar;
    copy = bar;
    copy.timestamp = at;
    return copy;
}

// An input of a period that the exchange's file gives (TimeframeAggregator::own_period). The last one ahead of its end
// ends it: the next input shows which one that is, or else its own width.
static AggregatedBar feed_period_on_file(TimeframeAggregator& request, const Bar& bar,
                                         const SessionDates::value_type& own, std::optional<int64_t> next_input_ms) {
    auto horizon = bar.timestamp + request.input_seconds() * int64_t{1000};
    if (next_input_ms && *next_input_ms > bar.timestamp)
        horizon = *next_input_ms < own.second ? std::min(horizon, *next_input_ms) : own.second;
    return request.feed(bar, SessionPeriod{own.first, own.second}, horizon);
}

AggregatedBar TimeframeAggregator::feed(const Bar& input_bar,
                                        std::optional<int64_t> next_input_ms,
                                        std::optional<int64_t> calling_close_ms,
                                        const NativeCloseConfirmation& confirmation) {
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::full_steps_for_test;
#endif
    if (const auto* const own = own_period(input_bar.timestamp))
        return feed_period_on_file(*this, input_bar, *own, next_input_ms);
    if (several_days() && !has_native_periods() && periods_->input)
        return feed(input_bar, next_input_ms, calling_close_ms, periods_->input->literal(),
                    periods_->target->literal(), confirmation);
    if (!calendar_.generation) cell_ = internal::FeedCell{};
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    FeedState s{current_bar_, observed_first_ms_, sub_bar_count_, current_emitted_complete_,
                last_completed_bar_,
                &anchor_tz_, &anchor_session_, this, &native_late_opens_, confirmation};
    switch (mode_) {
        case Mode::PASSTHROUGH:
            return feed_passthrough_mode(input_bar, s);
        case Mode::RATIO: {
            s.confirmation.confirm = confirmation.confirm && supports_fixed_completion();
            auto result = feed_ratio_mode(input_bar, s, ratio_, target_seconds_,
                                          input_seconds_, next_input_ms, calling_close_ms, cell_, calendar_,
                                          periods_ && !security_trace_enabled() ? &periods_->clock : nullptr);
            if (result.current_reached_end && s.confirmation.confirm)
                return complete_boundary_input(result);
            return result;
        }
        case Mode::CALENDAR: {
            Bar dated;
            const Bar& bar = bar_at(input_bar, input_instant_ms(input_bar.timestamp), dated);
            if (next_input_ms) next_input_ms = input_instant_ms(*next_input_ms);
            if (periods_->input)
                next_input_ms = behind_short_day(input_bar.timestamp, next_input_ms, periods_->input->literal());
            const auto period = feed_period(bar.timestamp, s, cal_period_, input_seconds_, ratio_, periods_->clock);
            const auto day_end = periods_->input ? newest_day_end(bar.timestamp, periods_->input->literal(),
                next_input_ms, anchor_tz_, anchor_session_) : std::nullopt;
            const auto months = periods_->input ? newest_month_ends(*this, bar.timestamp, periods_->input->literal(),
                next_input_ms, cal_period_, ratio_, anchor_tz_, anchor_session_) : std::nullopt;
            return feed_calendar_mode(bar, s, cal_period_, input_seconds_, next_input_ms, calling_close_ms, period,
                                      nullptr, months ? std::optional(months->input) : day_end, ratio_,
                                      months ? std::optional(months->period)
                                             : counted_day_close(bar.timestamp, next_input_ms));
        }
    }

    // Unreachable
    AggregatedBar result;
    result.bar = input_bar;
    result.is_complete = true;
    result.sub_bar_count = 1;
    return result;
}
AggregatedBar TimeframeAggregator::feed(const Bar& fed_bar, std::optional<int64_t> next_input_ms,
                                        std::optional<int64_t> calling_close_ms, const std::string& input_tf,
                                        const std::string& target_tf,
                                        const NativeCloseConfirmation& confirmation) {
    if (mode_ != Mode::CALENDAR || own_period(fed_bar.timestamp))
        return feed(fed_bar, next_input_ms, calling_close_ms, confirmation);
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    Bar dated;
    const Bar& input_bar = bar_at(fed_bar, input_instant_ms(fed_bar.timestamp, input_tf), dated);
    if (next_input_ms) next_input_ms = input_instant_ms(*next_input_ms, input_tf);
    next_input_ms = behind_short_day(fed_bar.timestamp, next_input_ms, input_tf);
    // Validate the count even when the nominal clock needs no date lookup.
    const bool same_target = periods_->target && periods_->target->literal() == target_tf;
    const int count = cal_period_ < CalendarPeriod::WEEK ? 1
        : same_target ? periods_->target->count() : tf_multiplier(target_tf);
    FeedState s{current_bar_, observed_first_ms_, sub_bar_count_, current_emitted_complete_,
                last_completed_bar_,
                &anchor_tz_, &anchor_session_, this, &native_late_opens_, confirmation};
    auto period = feed_period(input_bar.timestamp, s, cal_period_, input_seconds_, ratio_, periods_->clock);
    // Where the bars of a feed tell the periods apart, as those of a daily chart do its weeks
    // and months, the inputs that lie in one of them have the same period, and so have those
    // of several counted days. So have those of one trading day where the chart's own daily
    // bars date it. None of these inputs ends the period while the next one lies there, too,
    // and for days in the chart's hours, which a daily chart hasn't asked for yet.
    const bool charted = !period.clock && !has_native_periods()
        && matching_day_partition(anchor_tz_, anchor_session_);
    if (next_input_ms && calendar_.generation && (charted || has_native_periods()) && !security_trace_enabled()) {
        using Hours = internal::TradingCalendarScope;
        const auto at = input_bar.timestamp;
        period.shared_until = charted ? trading_day_until(at, anchor_tz_, anchor_session_, cal_period_)
            : native_index_until(at);
        if (cal_period_ == CalendarPeriod::DAY)
            period.shared_until = Hours::holds_chart_open(at, anchor_tz_, anchor_session_)
                ? std::min(period.shared_until, Hours::chart_open_until(at, anchor_tz_, anchor_session_)) : at;
    }
    const auto day_end = newest_day_end(input_bar.timestamp, input_tf, next_input_ms, anchor_tz_, anchor_session_);
    const auto months = newest_month_ends(*this, input_bar.timestamp, input_tf, next_input_ms, cal_period_, ratio_,
                                          anchor_tz_, anchor_session_);
    const auto nominal = [&] {
        return feed_calendar_mode(input_bar, s, cal_period_, input_seconds_, next_input_ms,
                                  calling_close_ms, period, nullptr,
                                  months ? std::optional(months->input) : day_end, ratio_,
                                  months ? std::optional(months->period)
                                         : counted_day_close(input_bar.timestamp, next_input_ms));
    };
    std::optional<internal::TradingPeriod> group;
    if (cal_period_ >= CalendarPeriod::WEEK && (!period.clock || period.grouped))
        group = internal::TradingPeriod::at(input_bar.timestamp, anchor_tz_, anchor_session_,
                                           cal_period_, count, nullptr, week_count_);
    // An input can trade between two days on the list of all trading days, as in a holiday's short session that the
    // list leaves out. It ends no week and no month then, but is of the one that the list has around it. Ahead of the
    // first listed day this one begins with such inputs. But the exchange's own week or month there can hold other days
    // than the one of the list (period_on_list). It goes by its stamps.
    auto begins = group ? group->open : input_bar.timestamp;
    const auto* const dates = group || cal_period_ < CalendarPeriod::WEEK
        ? nullptr : internal::TradingCalendarScope::days_in_force();
    const auto on_list = [&] {
        const int own = native_index(begins);
        if (own < 0) return true;
        const auto *const first = native_group_open_.begin(), *const end = native_group_open_.end();
        const auto opens = first[own];
        const auto* const next = std::upper_bound(first, end, opens);
        const auto begins_there = [&](int64_t stamp) {
            return begins_on_list(*dates, stamp, cal_period_, anchor_tz_, anchor_session_);
        };
        return (opens == *first || begins_there(opens)) && (next == end || begins_there(*next));
    };
    if (dates && !dates->empty() && dates->front().first <= begins && begins < dates->back().second
        && !dated_session(*dates, begins) && on_list()) {
        group = internal::TradingPeriod::around(begins, anchor_tz_, anchor_session_, cal_period_, count, week_count_);
        if (group && sub_bar_count_ > 0 && current_bar_.timestamp == group->open)
            begins = std::min(begins, observed_first_ms_);
        if (group) begins = std::min(begins, group->open);
    }
    // The days on file don't know an evening that they lack. Where one opens this period or the next one,
    // only the stamps tell them apart. The hours alone don't know a day off that nobody told, either: they
    // count the night in front of it for that day, and the next period can begin on file with this night.
    if (group && (evening_begins_period(input_bar.timestamp)
                  || night_begins_period(input_bar.timestamp, group->open, group->next_open))) group.reset();
    if (input_seconds_ > 0 && group && group->last_close && group->next_open) {
        if (const auto close = internal::TradingPeriod::dated_close(
                input_bar.timestamp, anchor_tz_, anchor_session_, cal_period_, count, week_count_))
            group->last_close = close;
        int64_t horizon = calling_close_ms ? *calling_close_ms
            : calendar_sum(input_bar.timestamp, input_seconds_ * int64_t{1000});
        if (day_end) horizon = std::max(horizon, *day_end);
        const int64_t end = next_input_ms && *next_input_ms > input_bar.timestamp
            ? std::min(horizon, *next_input_ms) : horizon;
        const native_calendar::NativeInterval interval{
            begins, group->open, *group->last_close, *group->next_open, 0};
        // A list of dates names the period's first day. Without one, a series
        // dated by its first bar goes by the first day that has one: by the bars
        // of its own feed, if that day lies in this period, or by the hours.
        const auto own_open = [&](std::size_t k) {
            return native_group_open_[k] < group->open ? native_stamps_[k] : native_group_open_[k];
        };
        const int own = native_index(input_bar.timestamp);
        s.period_open = !confirmation.dated_by_first_bar
                || internal::TradingPeriod::has_dates(anchor_tz_, anchor_session_) ? group->open
            : own >= 0 ? own_open(static_cast<std::size_t>(own))
            : session_period_open_ms(input_bar.timestamp, anchor_tz_, anchor_session_, CalendarPeriod::DAY);
        // A chart of days or longer shows no trading inside them. There the exchange's own bars say
        // that the first days were off: such a period opens with its own bar, and has its prices.
        if (own >= 0 && calendar_period_for(input_tf) != CalendarPeriod::NONE)
            s.period_open = std::max(*s.period_open, own_open(static_cast<std::size_t>(own)));
        // On any chart the hours can open the period ahead of its bar on file: with a Sunday's short day, stamped ahead
        // of the session with which it counts, with a day off, or with a weekend on which nobody trades. The prices of
        // that bar are found where it opens, for ahead of it lies the bar in front. None lies in front of the first
        // one, so that one goes on to open with the hours, unless such a Sunday begins it. A file can date each month
        // by the day ahead of its first one, too. There a month's last inputs lie in the next one's bar. It opens with
        // this month's last day, as the bar in front, which is this month's own, did with the last day ahead of it.
        if (own >= 0)
            if (const auto on_file = native_group_open_[static_cast<std::size_t>(own)]; *s.period_open < on_file) {
                const auto* const first = native_group_open_.begin();
                const auto* const at = std::lower_bound(first, native_group_open_.end(), on_file);
                const auto last_day = [&](int64_t ms) {  // ahead of `ms`
                    return session_period_open_ms(ms - 1, anchor_tz_, anchor_session_, CalendarPeriod::DAY);
                };
                const bool next_one = at != first && at[-1] >= last_day(*s.period_open)
                    && on_file >= last_day(*group->next_open);
                if ((at != first && !next_one) || with_next_session(*s.period_open, *s.period_open) >= on_file)
                    s.period_open = on_file;
            }
        // The inputs of one trading day are in the same group, and only its last ones can end it.
        // Without a next input the chart bar above can reach the close from any of them.
        FeedPeriod bounds;
        if (calendar_.generation && end < *group->last_close && !security_trace_enabled())
            bounds.shared_until = std::min(*group->last_close, trading_day_until(
                input_bar.timestamp, anchor_tz_, anchor_session_, cal_period_));
        return feed_calendar_mode(input_bar, s, cal_period_, input_seconds_, next_input_ms,
                                  calling_close_ms, bounds, &interval, end);
    }
    if (has_native_periods()) return nominal();
    const auto& target = same_target ? periods_->target : feed_timeframe(target_tf, periods_->target);
    // One period from fixed-duration bars keeps the existing path and its last-traded-bar close.
    // A daily period with a multi-window mask takes its bounds from the calendar instead.
    if (!target || !target->is_calendar()) return nominal();
    const bool single_period = input_seconds_ > 0 && target->count() == 1;
    if (single_period && (target->unit() != native_calendar::TimeframeUnit::Day
                          || (period.clock && !period.clock->window_mask))) return nominal();
    const auto& input = feed_timeframe(input_tf, periods_->input);
    if (!input) return nominal();
    // Holiday trading is part of its trading date's period.
    int64_t filed_at = input_bar.timestamp;
    const auto listed = internal::TradingCalendarScope::corrected_day(filed_at, anchor_tz_, anchor_session_);
    // The usual hours have no bounds for a date with hours of its own.
    if (single_period && listed && has_hours_of_its_own(*listed, anchor_tz_, anchor_session_)) return nominal();
    if (listed && listed->carried) filed_at = listed->filed_at;
    // Several days, weeks or months count a listed date by itself. The bar of a day that is stamped at a close, also
    // at that of a listed date, counts for the session behind it.
    const int64_t counted = single_period ? filed_at
        : internal::TradingCalendarScope::counted_at(filed_at, anchor_tz_, anchor_session_);
    const auto own = counted == filed_at || input->is_fixed() ? listed
        : internal::TradingCalendarScope::corrected_day(counted, anchor_tz_, anchor_session_);
    const bool by_date = !single_period && own;
    const int64_t instant = by_date ? usual_opening_ms(own->date, anchor_tz_, anchor_session_) : counted;
    const native_calendar::SessionCalendar* calendar;
    if (single_period) {
        if (!input->is_fixed()) return nominal();
        calendar = native_calendar::window_mask_calendar(anchor_session_, anchor_tz_, input_bar.timestamp);
    } else {
        calendar = native_calendar::kept_calendar(anchor_session_, anchor_tz_);
    }
    if (!calendar) return nominal();
    auto* memo = single_period ? &native_calendar::window_calendar_memo(*calendar) : nullptr;
    const auto input_interval = memo ? native_calendar::interval_containing(*calendar, *input, instant, *memo)
                                     : native_calendar::interval_containing(*calendar, *input, instant);
    auto target_interval = memo ? native_calendar::interval_containing(*calendar, *target, *input, instant, *memo)
        : native_calendar::interval_containing(*calendar, *target, *input, instant, week_count_);
    // A month can begin with a date that the usual hours leave out, such as a Saturday that trades. By their
    // clock it still lies in the month before.
    if (by_date && target_interval && cal_period_ >= CalendarPeriod::WEEK) {
        auto& kept = native_calendar::window_calendar_memo(*calendar);
        const auto period = native_calendar::period_of_day(*calendar, target->unit(), target->count(), own->date,
                                                           week_count_, kept);
        if (period && period->last_close && period->next_open)
            *target_interval = {period->open, period->open, *period->last_close, *period->next_open, 0};
    }
    // A date that the hours leave out has no bounds by them, although a bar trades on it.
    const bool left_out = single_period && target_interval
        && target_interval->last_traded_close_ms <= target_interval->open_ms;
    if (!input_interval || !target_interval || left_out) {
        // The next input can have its intervals again, and they decide then.
        auto result = nominal();
        result.merges = {};
        return result;
    }
    std::pair<int64_t, int64_t> window{input_bar.timestamp, input_bar.timestamp};
    const bool one_window = calendar_.generation && !security_trace_enabled() && input->is_fixed()
        && native_calendar::fixed_bucket_ms(*input) == input_seconds_ * int64_t{1000}
        && native_calendar::in_session(*calendar, input_bar.timestamp,
                                       native_calendar::window_calendar_memo(*calendar), &window);
    int64_t input_close = input_interval->last_traded_close_ms;
    // On a listed date an input within the day has its own length, also behind the usual close, and one of a day
    // ends with the hours of that date.
    if (by_date) input_close = input->is_fixed()
        ? calendar_sum(input_bar.timestamp, native_calendar::fixed_bucket_ms(*input))
        : std::max(input_close, own->bounds.close);
    // The interval has the usual hours: a listed date can end the period earlier or later.
    // Reading the list can end the loan of `calendar`, so it comes after its last use.
    if (single_period && listed) {
        target_interval->last_traded_close_ms = listed->bounds.close;
    } else if (single_period) {
        using Days = internal::TradingPeriod;
        const auto* days = Days::charted_days(anchor_tz_, anchor_session_);
        if (const int k = days ? native_day_partition_index(*days, input_bar.timestamp) : -1; k >= 0) {
            const auto n = static_cast<std::size_t>(k);
            // One that goes on into the next day stands apart all the same if the rows count that day for a
            // later date: then the night behind it is the one in front of a day off.
            const auto apart = [days](std::size_t at) {
                const auto kind = Days::extra_day(*days, at);
                return kind == Days::ExtraDay::apart
                    || (kind == Days::ExtraDay::goes_on && at + 1 < days->trade_day.size()
                        && Days::requested_day(*days, at + 1) != Days::requested_day(*days, at));
            };
            const auto closes = internal::partition_day_close_ms(*days, n);
            auto& whole = *target_interval;
            if (apart(n)) {
                // A date that the hours leave out is a day of its own, with the night before it. They
                // give no end to a bar on it.
                whole.open_ms = days->stamps[n];
                whole.last_traded_close_ms = closes;
                whole.next_period_open_ms = days->stamps[n + 1];
                input_close = std::max(input_close, calendar_sum(input_bar.timestamp, input_seconds_ * int64_t{1000}));
            } else {
                // Without an entry the chart's own bars show a day off: the night before it counts for
                // the next day with trading. The period then holds both, also where a date in between goes
                // on into that day. But a night that belongs to a day of its own is over.
                whole.open_ms = n > 0 && apart(n - 1) ? days->stamps[n]
                    : std::min(whole.open_ms, days->stamps[Days::first_requested_day(*days, n)]);
                whole.last_traded_close_ms = std::max(whole.last_traded_close_ms, closes);
                whole.next_period_open_ms = std::max(whole.next_period_open_ms, days->stamps[n + 1]);
            }
        }
    } else if (internal::TradingCalendarScope::lists_days(anchor_tz_, anchor_session_)) {
        // A listed Saturday can open the next period, ahead of the first day that the usual hours have in it.
        auto next = target_interval->next_period_open_ms;
        if (cal_period_ >= CalendarPeriod::WEEK)
            next = std::min(next, period_group(instant, anchor_tz_, anchor_session_, cal_period_, target->count(),
                                               week_count_).next_open_ms(anchor_tz_, anchor_session_));
        if (const auto close = internal::TradingPeriod::dated_close(filed_at, next, anchor_tz_, anchor_session_))
            target_interval->last_traded_close_ms = *close;
    }
    if (single_period) s.period_open = internal::TradingCalendarScope::evening_open(
        input_bar.timestamp, target_interval->open_ms, anchor_tz_, anchor_session_);
    FeedPeriod bounds;
    if (one_window) {
        // The inputs of one window have the same period, and only its last ones can end
        // it: on a day that begins at night the last whole slot before the close.
        const bool night = cal_period_ == CalendarPeriod::DAY
            && session_grid_policy::night_leg_first(anchor_session_, anchor_tz_, input_bar.timestamp);
        bounds.shared_until = std::min(window.second,
            target_interval->last_traded_close_ms - (night ? input_seconds_ * 1000 : 0));
    }
    return feed_calendar_mode(input_bar, s, cal_period_, input_seconds_,
                              next_input_ms, calling_close_ms, bounds,
                              &*target_interval, input_close);
}

Bar TimeframeAggregator::current() const {
    return current_bar_;
}

Bar TimeframeAggregator::last_completed() const {
    return last_completed_bar_;
}

bool TimeframeAggregator::has_pending_partial() const {
    // The time-bucket ratio path is the one whose completions are all
    // guarded by current_emitted_complete_ (feed_ratio_mode), so a bucket
    // finalized here is never emitted a second time; the count-only
    // fallback would re-complete it by count.
    return mode_ == Mode::RATIO && target_seconds_ > 0
        && sub_bar_count_ > 0 && !current_emitted_complete_;
}

AggregatedBar TimeframeAggregator::complete_pending_partial() {
    AggregatedBar result;
    result.bar = current_bar_;
    result.sub_bar_count = sub_bar_count_;
    result.is_complete = false;
    if (!has_pending_partial()) return result;
    last_completed_bar_ = current_bar_;
    current_emitted_complete_ = true;
    result.is_complete = true;
    return result;
}

bool TimeframeAggregator::has_pending_bucket() const {
    return mode_ == Mode::CALENDAR ? sub_bar_count_ > 0 && !current_emitted_complete_
                                   : has_pending_partial();
}

AggregatedBar TimeframeAggregator::complete_pending_bucket() {
    if (mode_ != Mode::CALENDAR || !has_pending_bucket()) return complete_pending_partial();
    last_completed_bar_ = current_bar_;
    current_emitted_complete_ = true;
    return {current_bar_, true, sub_bar_count_};
}

bool TimeframeAggregator::is_active() const {
    return mode_ != Mode::PASSTHROUGH;
}

CalendarPeriod TimeframeAggregator::calendar_period() const {
    return mode_ == Mode::CALENDAR ? cal_period_ : CalendarPeriod::NONE;
}

void internal::TradeInstants::reserve(std::size_t n, const std::string& directory, ScratchIoPolicy io) {
    const auto& memory = detail::StoreMemory::current();
    if (!memory || !memory->limited()) return plain_.reserve(n);
    rows_ = std::make_shared<detail::NativeRows<int64_t>>(
        memory->limit(detail::Store::calendar), directory, io, nullptr, detail::Store::calendar);
    rows_->reserve(n);
}

void internal::TradeInstants::push_back(int64_t instant) {
    if (rows_) rows_->push_back(instant);
    else plain_.push_back(instant);
}

std::size_t internal::TradeInstants::size() const noexcept {
    return rows_ ? rows_->size() : plain_.size();
}

int64_t internal::TradeInstants::operator[](std::size_t index) const {
    return rows_ ? (*rows_)[index] : plain_[index];
}

void TimeframeAggregator::set_native_periods(const internal::PeriodStamps& stamps,
                                             const internal::TradeInstants& trade_instants,
                                             CalendarPeriod feed_period,
                                             const std::string& directory,
                                             const std::vector<int64_t>& evenings) {
    native_stamps_.clear();
    native_group_open_.clear();
    native_evenings_.clear();
    native_source_.reset();
    native_last_bound_ = 0;
    if (mode_ != Mode::CALENDAR || stamps.empty()
        || stamps.size() != trade_instants.size()) {
        return;
    }
    if (!stamps.ordered()) return;
    native_group_open_.reserve(stamps.size(), directory);
    // A daily bar's W / M group is the nominal period of its TRADE DATE --
    // the session-day it completes on (its last input bar), not the
    // session-day of its stamp: the ES1! bar stamped Thu 07-03 17:00 CT that
    // TradingView runs through the Independence-Day session to Mon 07-07
    // 15:45 is Monday's bar and Monday's week. Consecutive stamps of one
    // nominal period share the group's first stamp as their open; DAY
    // groups are the stamps themselves.
    int64_t prev_period = 0;
    const bool several = cal_period_ >= CalendarPeriod::WEEK && ratio_ > 1;
    const auto unit = feed_period == CalendarPeriod::NONE ? cal_period_ : feed_period;
    const auto dated = [&](int64_t stamp) {
        const auto instant = internal::TradingPeriod::row_instant(stamp, unit, anchor_tz_, anchor_session_);
        return unit != CalendarPeriod::DAY || unit == cal_period_ ? instant : with_next_session(stamp, instant);
    };
    const auto period_of = [&](int64_t instant) -> int64_t {
        return several
            ? period_group(instant, anchor_tz_, anchor_session_, cal_period_, ratio_, week_count_).first_day
            : session_period_open_ms(instant, anchor_tz_, anchor_session_, cal_period_);
    };
    // The feed and the lists count an evening that the feed lacks for the date before it. Its own one follows
    // from the hours alone, or from the run's word on a date with hours of its own, such as a Saturday.
    const auto period_by_hours = [&](int64_t instant) {
        const auto told = internal::TradingCalendarScope::corrected_day(instant, anchor_tz_, anchor_session_);
        const NativeDayPartitionScope no_days(nullptr);
        const internal::TradingCalendarScope no_lists(nullptr, nullptr, nullptr);
        const auto date = told && !told->carried ? told->date
            : internal::session_period_key(instant, anchor_tz_, anchor_session_, cal_period_);
        return internal::joined_period(date, cal_period_, ratio_, week_count_).first;
    };
    if (unit < cal_period_) native_evenings_ = evenings;
    int64_t before = 0;           // the instant that dates the stamp before
    bool behind_evening = false;  // whether that one is such an evening
    for (std::size_t k = 0; k < stamps.size(); ++k) {
        int64_t open = stamps[k];
        // An exact feed already supplies the group opens, also where a week goes on
        // with a Saturday; daily bars instead belong to the group of their trade date.
        if (unit < cal_period_) {
            // The opening of a chart bar inside a day on file has an instant of its own (native_feed_periods).
            const bool evening = trade_instants[k] == open
                && std::binary_search(evenings.begin(), evenings.end(), open);
            const int64_t instant = evening ? open
                : trade_instants[k] == open ? dated(open) : input_instant_ms(trade_instants[k]);
            const int64_t period = period_of(instant);
            const bool same = evening || behind_evening ? period_by_hours(before) == period_by_hours(instant)
                                                        : period == prev_period;
            if (k > 0 && same) open = native_group_open_.back();
            prev_period = period;
            before = instant;
            behind_evening = evening;
        }
        native_group_open_.push_back(open);
    }
    // The last group reaches at least the end of the nominal period that holds
    // its last input bar, also where the daily bars of a week or a month stop
    // before. Round the clock it ends with the last of these. A later input
    // bar has no stamp to prove more and keeps the nominal calendar.
    const auto reached = has_trading_session(anchor_session_) ? cal_period_ : unit;
    const auto last = std::max(dated(stamps.back()), trade_instants[trade_instants.size() - 1]);
    native_last_bound_ = std::max(last + 1, several && reached == cal_period_
        ? period_group(last, anchor_tz_, anchor_session_, cal_period_, ratio_, week_count_)
              .next_open_ms(anchor_tz_, anchor_session_)
        : session_period_close_ms(last, anchor_tz_, anchor_session_, reached));
    native_stamps_ = stamps;
    native_group_open_.discard_pages();
}

bool TimeframeAggregator::evening_begins_period(int64_t ms) const {
    const int own = native_evenings_.empty() ? -1 : native_index(ms);
    if (own < 0) return false;
    const auto open = native_group_open_[static_cast<std::size_t>(own)];
    if (std::binary_search(native_evenings_.begin(), native_evenings_.end(), open)) return true;
    const auto next = std::upper_bound(native_evenings_.begin(), native_evenings_.end(), ms);
    const int behind = next == native_evenings_.end() ? 0 : native_index(*next);
    return behind > 0 && native_group_open_[static_cast<std::size_t>(behind)] == *next
        && native_group_open_[static_cast<std::size_t>(behind) - 1] == open;
}

bool TimeframeAggregator::night_begins_period(int64_t ms, int64_t opens, std::optional<int64_t> next) const {
    const int own = native_index(ms);
    if (own < 0) return false;
    const auto open = native_group_open_[static_cast<std::size_t>(own)];
    const auto* const behind = std::upper_bound(native_group_open_.begin(), native_group_open_.end(), open);
    const bool last = behind == native_group_open_.end();
    // Nearly every period is the same one by the stamps.
    if (open == opens && (last || !next || *behind == *next)) return false;
    // An exchange can have opened its evenings earlier when these bars were made than by the hours of today. On file a
    // period opens in the pause ahead of such an evening then, and has its stamp there. A stamp at a close isn't such
    // an opening, nor is one that only writes a date.
    const auto in_pause = [&] {
        if (open >= opens || internal::TradingPeriod::only_a_date(open, anchor_tz_)) return false;
        const NativeDayPartitionScope no_days(nullptr);
        const internal::TradingCalendarScope no_lists(nullptr, nullptr, nullptr);
        const auto trades_from = [&](int64_t at) {
            return session_covered_instant_ms(at, anchor_tz_, anchor_session_);
        };
        return trades_from(open) == opens && trades_from(open - 1) == opens;
    };
    if (in_pause()) return true;
    // By the chart's rows a date that leads into the next one, such as a Saturday behind a night, opens the later
    // period (TradingPeriod::goes_into). The exchange's own week or month can hold it all the same. Then that one
    // goes on over its night, and the one behind it opens later, with the exchange's own bar.
    const auto held_on_file = [&](int64_t night) {
        const int at = native_index(night);
        const auto its_open = at < 0 ? night : native_group_open_[static_cast<std::size_t>(at)];
        return its_open < night && its_open < native_group_open_.back() && internal::TradingPeriod::goes_into(
            session_day_index_nominal(night, anchor_tz_, anchor_session_) + trading_date_shift(anchor_session_),
            anchor_tz_, anchor_session_).has_value();
    };
    if (held_on_file(opens) || (next && held_on_file(*next))) return true;
    // Whether the hours open a day with the bar on file at `night`, and count it for the period of the bar before. The
    // night can lie apart from its day. Or the whole day opens on the evening before its date in one piece, as with
    // 1900-1850, and by the hours and the lists the period opens elsewhere (`by_hours`). Each evening does so where a
    // night is cut at midnight, as in 0845-1345,1500-0000,0000-0500, and tells nothing of the period. Nor does a day
    // that has hours of its own, a place on the list of all trading days or a bar on file: a month that carries the
    // date of its opening lies on the last day before it. But where the days on file make the week or the month
    // themselves, they have told already for which of them the night counts, and by finer rows than the list of days
    // knows. Several entries end each period by themselves, and so a day off that trades tells it there on its own
    // date, too, also if it opens later than its usual hours do. That is for a file of weeks or months, and for months
    // that the days on file make, if such a day opens by the hours. But each morning can seem to begin a week of these
    // days, where the hours and the file don't agree about that week.
    const auto* const hours = native_calendar::kept_calendar(anchor_session_, anchor_tz_);
    const auto moved = [&](int64_t night, std::optional<int64_t> by_hours) {
        const int at = native_index(night);
        if (at <= 0) return false;
        // In a file of weeks or months each stamp begins one of them.
        const auto place = static_cast<std::size_t>(at);
        const auto begins = [&](std::size_t stamp) { return native_group_open_[stamp] == native_stamps_[stamp]; };
        const bool of_days = !begins(place - 1) || (place + 1 < native_stamps_.size() && !begins(place + 1));
        const bool several = (!of_days || cal_period_ == CalendarPeriod::MONTH) && hours && hours->dated();
        // The row of a day can be stamped ahead of its opening, as at midnight. A night that lies apart from its day
        // keeps its stamp: behind a day off that was told, such as a Friday, the next period opens with it.
        if (several && !in_opening_night(night, anchor_tz_, anchor_session_))
            night = session_covered_instant_ms(night, anchor_tz_, anchor_session_);
        const bool apart = in_opening_night(night, anchor_tz_, anchor_session_);
        const bool ahead = apart || (by_hours != night
            && (several || floor_div_day(calendar_clock_ms(night, anchor_tz_))
                < session_day_index_nominal(night, anchor_tz_, anchor_session_) + trading_date_shift(anchor_session_)));
        if (!ahead) return false;
        // Bars of whole days can't tell it: one that opens on the evening before a day off can stand for a later date.
        const bool within_days = input_seconds_ > 0 && input_seconds_ < kSecPerDay;
        const auto trades = within_days && !of_days
            ? internal::trading_day_at(night, anchor_tz_, anchor_session_) : std::nullopt;
        using By = internal::TradingDay::By;
        const bool told = trades && trades->by != By::rows && trades->by != By::hours;
        const NativeDayPartitionScope no_days(nullptr);
        const internal::TradingCalendarScope no_lists(nullptr, nullptr, nullptr);
        const auto whole = apart ? std::nullopt : internal::trading_day_at(night, anchor_tz_, anchor_session_);
        // Where a day opens on the date of the one in front, as with an evening, a file can stamp a month with that
        // date alone. The stamp stands for this day then, which is still of the month before. A Monday that opens on
        // its Saturday has no such date.
        const auto on_date_before = [&] {
            const auto front = internal::trading_day_before(whole->date, anchor_tz_, anchor_session_);
            return front && floor_div_day(calendar_clock_ms(whole->opens, anchor_tz_)) <= front->date;
        };
        if (whole && whole->parts.size() > 1 && (!several || on_date_before())) return false;
        const auto first_of = [&](int64_t date) {
            return internal::joined_period(date, cal_period_, ratio_, week_count_).first;
        };
        const auto first_date = [&](int64_t instant) {
            return first_of(internal::session_period_key(instant, anchor_tz_, anchor_session_, cal_period_));
        };
        const auto before = first_date(native_stamps_[place - 1]);
        const bool opens_day = session_period_open_ms(night, anchor_tz_, anchor_session_, CalendarPeriod::DAY) == night;
        return (opens_day || (several && !of_days && whole)) && first_date(night) == before
            && !(told && first_of(trades->date) == before);
    };
    return moved(open, opens) || (!last && moved(*behind, next));
}

bool TimeframeAggregator::set_native_period_source(std::shared_ptr<PeriodSource> source) {
    native_stamps_.clear();
    native_group_open_.clear();
    native_evenings_.clear();
    native_source_.reset();
    native_last_bound_ = 0;
    if (mode_ != Mode::CALENDAR || cal_period_ != CalendarPeriod::DAY || !source) {
        return false;
    }
    // A DAY partition's group open is the stamp itself, and the last period
    // reaches at least its nominal close (set_native_periods' last bound).
    native_last_bound_ = session_period_close_ms(
        source->last_stamp(), anchor_tz_, anchor_session_, CalendarPeriod::DAY);
    native_source_ = std::move(source);
    return true;
}

std::size_t TimeframeAggregator::native_period_stamps_held() const {
    if (native_source_) return native_source_->stamps_held();
    return native_stamps_.size() + native_group_open_.size();
}

void TimeframeAggregator::observe_owned_storage(OwnedStorage& out) const noexcept {
    if (!out.visit(*this)) return;
    observe_owned_members(out, anchor_tz_, anchor_session_, native_stamps_,
                          native_group_open_, native_evenings_, native_late_opens_);
    if (periods_) observe_owned_members(out, periods_->clock.standalone_root);
    // trade_instants passed to set_native_periods is temporary, not retained.
    // The source's public hook owns its shared allocation and descendants;
    // arbitrary shared_ptr/control layouts cannot be inferred here.
    if (native_source_) pineforge::observe_owned_storage(out, *native_source_);
}

void TimeframeAggregator::set_native_day_opens(const internal::PeriodStamps& late_opens) {
    cell_ = internal::FeedCell{};
    native_late_opens_.clear();
    if (mode_ != Mode::RATIO || target_seconds_ <= 0) return;
    if (!late_opens.ordered()) return;
    native_late_opens_ = late_opens;
}

int TimeframeAggregator::native_index(int64_t ms) const {
    return stamp_index(native_stamps_, native_last_bound_, ms);
}

int64_t TimeframeAggregator::native_index_until(int64_t ms) const {
    // Within the day the feed has told the late opens alone, and no stamps (period_changes).
    if (mode_ == Mode::RATIO && !native_late_opens_.empty()) {
        const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
        return same_bucket_until(ms, target_seconds_, anchor_tz_, anchor_session_, &native_late_opens_);
    }
    // Behind a bar that lasts by the stamps on file the next one can begin with a row ahead of its own opening.
    if (const auto* const own = own_period(ms)) return own->second;
    int64_t open = 0, following = 0;
    if (native_source_) return native_source_->period_bounds(ms, open, following) ? following : ms;
    return stamp_index_until(native_stamps_, native_last_bound_, ms);
}

std::optional<int64_t> TimeframeAggregator::counted_day_close(
        int64_t ms, std::optional<int64_t> next_input_ms) const {
    // A later input that is known says itself whether it leaves the period.
    if (!counts_days() || (next_input_ms && *next_input_ms > ms)) return std::nullopt;

    // The partition counts trading dates and cuts the last group at year end.
    int64_t next = 0;
    if (native_source_) {
        int64_t open = 0;
        if (!native_source_->period_bounds(ms, open, next)) return std::nullopt;
        // Where the bars tell the dates, the period ends with the last one that counts, also in front of a weekday off.
        if (const auto date = native_source_->last_date(ms))
            next = std::min(next, usual_opening_ms(*date + 1, anchor_tz_, anchor_session_));
    } else {
        const auto after = std::upper_bound(native_stamps_.begin(), native_stamps_.end(), ms);
        if (after == native_stamps_.begin()) return std::nullopt;
        if (after != native_stamps_.end()) {
            next = *after;
        } else if (ms < native_last_bound_) {
            // No stamp ends the last bar of a file. It is over with the last of its days.
            const auto date = internal::session_trading_date(native_last_bound_, anchor_tz_, anchor_session_);
            next = usual_opening_ms(date + 1, anchor_tz_, anchor_session_);
        } else {
            return std::nullopt;
        }
    }
    // The next period can begin with a day that has no bar, which the chart's own bars don't
    // show. Where days are listed, the hours and the list name it.
    const NativeDayPartitionScope by_hours(
        internal::TradingCalendarScope::lists_days(anchor_tz_, anchor_session_)
                && internal::TradingPeriod::charted_days(anchor_tz_, anchor_session_)
            ? nullptr : active_native_day_partition());
    if (const auto close = internal::TradingPeriod::dated_close(ms, next, anchor_tz_, anchor_session_))
        return close;
    const auto next_day = opening_session_day(next, anchor_tz_, anchor_session_);
    // Continuous days include weekends, even when several windows meet.
    const auto* calendar = native_calendar::kept_calendar(anchor_session_, anchor_tz_);
    const auto continuous = [](const auto& hours) {
        if (hours.day_mask() != 0xFE || hours.origin_minutes() != 0
            || session_grid_policy::regular_end(hours) != 1440) return false;
        SessionDaySchedule windows;
        return !parse_session_breaks(&hours, windows) || windows.count == 1;
    };
    if (!calendar || calendar->every_schedule(continuous))
        return session_day_close_real_ms(next_day - 1, anchor_tz_, anchor_session_);
    // The walk stops at this bar's own session-day, which closes the group
    // when no later day before the next group trades.
    const auto day = calendar_session_day(ms, anchor_tz_, anchor_session_);
    if (const auto close = last_traded_close_before(next_day, day, anchor_tz_, anchor_session_))
        return *close;
    return session_day_close_real_ms(day, anchor_tz_, anchor_session_);
}

bool TimeframeAggregator::native_source_period(int64_t ms, int64_t& stamp) const {
    bool last = false;
    if (!native_source_->stamp_at(ms, stamp, last)) return false;
    // The final period reaches at least its nominal close (native_index's
    // last bound): an instant at or after both keeps the nominal calendar.
    return !(last && ms >= native_last_bound_);
}

void TimeframeAggregator::open_with_rows_ahead(int64_t from, const SessionDates& listed) {
    if (mode_ != Mode::CALENDAR || !own_periods_ || own_periods_->empty()) return;
    const auto [begins, ends] = own_periods_->front();
    if (begins <= from) return;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    // The file can cut a bar some hours beside the day, week or month that it is. Its middle lies in that one.
    const auto middle = std::min(
        session_covered_instant_ms(begins + (ends - begins) / 2, anchor_tz_, anchor_session_), ends - 1);
    const auto* const day = std::upper_bound(listed.begin(), listed.end(), middle,
        [](int64_t ms, const auto& one) { return ms < one.second; });
    const auto on_list = day == listed.end() || day->first >= ends || !periods_ || !periods_->target ? std::nullopt
        : dated_period(listed, *day, std::max(middle, day->first), *periods_->target, anchor_tz_, anchor_session_);
    const auto opens = on_list ? on_list->open
        : ratio_ > 1 ? period_group(middle, anchor_tz_, anchor_session_, cal_period_, ratio_, week_count_)
                           .open_ms(anchor_tz_, anchor_session_)
                     : session_period_open_ms(middle, anchor_tz_, anchor_session_, cal_period_);
    if (opens >= begins) return;
    SessionDates::Values periods(own_periods_->begin(), own_periods_->end());
    const auto ahead = std::max(opens, from);
    // One that is cut inside a session begins with a part of one. With an opening of the hours, also with that of a day
    // behind its night, it has left out what trades ahead of it. But the row of a day can have its stamp hours ahead of
    // its trading, and with that the file begins.
    if (session_period_open_ms(begins, anchor_tz_, anchor_session_, CalendarPeriod::DAY) < begins
        && session_trades_at(anchor_session_, anchor_tz_, begins - 1)) periods.front().first = ahead;
    else if (input_seconds_ < kSecPerDay) periods.emplace(periods.begin(), ahead, begins);
    else return;
    own_periods_ = std::make_shared<const SessionDates>(std::move(periods));
}

int64_t TimeframeAggregator::opens_behind_own(int64_t open, int64_t ms) const {
    const auto* const before = own_period(open);
    if (!before || ms < before->second) return open;
    if (all_on_file_) return before->second;
    // The bar on file that holds the input can open behind its day by the hours, as a Monday whose night didn't trade.
    const auto day = internal::TradingCalendarScope::usual_day(ms, anchor_tz_, anchor_session_);
    const int held = native_index(ms);
    const auto on_file = held < 0 ? before->second : native_group_open_[static_cast<std::size_t>(held)];
    return std::max({before->second, on_file, day ? day->from : before->second});
}

bool TimeframeAggregator::period_changes(int64_t prev_ms, int64_t curr_ms) const {
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    if (mode_ == Mode::RATIO && !native_late_opens_.empty()) {
        return different_buckets(prev_ms, curr_ms, target_seconds_, anchor_tz_,
                                 anchor_session_, &native_late_opens_);
    }
    if (mode_ != Mode::CALENDAR) return false;
    const auto *const own = own_period(prev_ms), *const other = own_period(curr_ms);
    if (own || other) return own != other;
    prev_ms = input_instant_ms(prev_ms);
    curr_ms = input_instant_ms(curr_ms);
    if (native_stamps_.empty() && !native_source_ && ratio_ == 1) {
        if (cal_period_ == CalendarPeriod::DAY) {
            const auto* cal = native_calendar::window_mask_calendar(anchor_session_, anchor_tz_, curr_ms);
            // Trading on a day off opens with its own window and counts for the next date.
            // Where the run lists the date, the trading dates below decide.
            if (cal && native_calendar::extends_past_midnight(native_calendar::schedule_at(*cal, curr_ms))
                && !internal::TradingCalendarScope::corrected_day(curr_ms, anchor_tz_, anchor_session_))
                return bucket_open_ms(prev_ms) != bucket_open_ms(curr_ms);
        }
        return crosses_boundary(prev_ms, curr_ms, cal_period_, anchor_tz_,
                                anchor_session_);
    }
    // Their first date tells several weeks or months apart. Of hours with several entries the one for the weekday at
    // hand says where they open, so behind a Saturday with hours of its own two inputs can name two openings.
    if (native_stamps_.empty() && !native_source_ && !has_own_periods() && cal_period_ >= CalendarPeriod::WEEK) {
        const auto first_day = [&](int64_t ms) {
            return period_group(ms, anchor_tz_, anchor_session_, cal_period_, ratio_, week_count_).first_day;
        };
        return first_day(prev_ms) != first_day(curr_ms);
    }
    return bucket_open_ms(prev_ms) != bucket_open_ms(curr_ms);
}

int64_t TimeframeAggregator::bucket_open_ms(int64_t ms, int64_t& until) const {
    until = ms;
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    if (mode_ == Mode::RATIO) {
#ifndef NDEBUG
        ++tz_util::ZoneRestoreScope::buckets_asked_for_test;
#endif
        internal::FeedCell cell;
        IntradayClock anchor{anchor_tz_, anchor_session_, nullptr, hours_end_bars_};
        const auto bucket = intraday_bucket(ms, target_seconds_, anchor, &native_late_opens_,
            sub_bar_count_ > 0 && observed_first_ms_ <= ms ? observed_first_ms_ : ms, nullptr, &cell);
        until = cell.until;
        // The zone can change its offset inside a cell.
        if (const auto* hours = cell.offset ? anchor.calendar() : nullptr)
            until = std::min(until, native_calendar::offset_until(*hours, ms));
        else if (cell.offset) until = ms;
        return bucket.open_ms;
    }
    const auto open = bucket_open_ms(ms);
    if (mode_ == Mode::CALENDAR) {
        // A later instant never lies in an earlier period: when the end of the
        // session day has the same opening, the time up to there has it too.
        int64_t end = ms;
        (void)internal::session_trading_day_index(ms, anchor_tz_, anchor_session_, end);
        end = std::min(end, internal::TradingCalendarScope::unchanged_until(ms, anchor_tz_, anchor_session_));
        if (end - 1 > ms && bucket_open_ms(end - 1) == open) until = end;
    }
    return open;
}

int64_t TimeframeAggregator::bucket_open_ms(int64_t ms, internal::BarGrid& grid) const {
    grid = {};
    if (mode_ != Mode::RATIO) return bucket_open_ms(ms);
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::buckets_asked_for_test;
#endif
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    IntradayClock anchor{anchor_tz_, anchor_session_, nullptr, hours_end_bars_};
    return intraday_bucket(ms, target_seconds_, anchor, &native_late_opens_,
                           sub_bar_count_ > 0 && observed_first_ms_ <= ms ? observed_first_ms_ : ms,
                           nullptr, nullptr, &grid).open_ms;
}

int64_t TimeframeAggregator::bucket_open_ms(int64_t ms) const {
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::buckets_asked_for_test;
#endif
    const auto* const own = own_period(ms);
    return own ? own->first : behind_own_periods(counted_open_ms(ms));
}

int64_t TimeframeAggregator::counted_open_ms(int64_t ms) const {
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    switch (mode_) {
        case Mode::CALENDAR: {
            ms = input_instant_ms(ms);
            // Holiday trading is on file with its trading date.
            int64_t filed = ms;
            if (cal_period_ == CalendarPeriod::DAY && periods_->target && periods_->target->count() == 1) {
                if (const auto day = internal::TradingCalendarScope::corrected_day(ms, anchor_tz_, anchor_session_);
                    day && day->carried) filed = day->filed_at;
            }
            // The native period's W / M group open (its stamp for DAY) when
            // a native feed installed the partition; nominal before the
            // first stamp and without one.
            int64_t generated = 0;
            if (native_source_ && native_source_period(filed, generated)) return generated;
            const int k = native_index(filed);
            if (k >= 0) return native_group_open_[static_cast<std::size_t>(k)];
            if (ratio_ > 1)
                return period_group(ms, anchor_tz_, anchor_session_, cal_period_, ratio_, week_count_)
                    .open_ms(anchor_tz_, anchor_session_);
            // An extra date can go on into this day.
            if (const auto* days = cal_period_ == CalendarPeriod::DAY
                    ? internal::TradingPeriod::charted_days(anchor_tz_, anchor_session_) : nullptr) {
                const int held = native_day_partition_index(*days, ms);
                const auto n = static_cast<std::size_t>(std::max(held, 0));
                const auto first = internal::TradingPeriod::first_requested_day(*days, n);
                if (held >= 0 && first != n) return days->stamps[first];
            }
            return session_period_open_ms(ms, anchor_tz_, anchor_session_,
                                          cal_period_);
        }
        case Mode::RATIO: {
            // Supply the retained RAW first input, never current_bar_'s
            // grid label. The writer uses it only in its own late prefix.
            // Before feed(), the query is the sole available observation.
            IntradayClock anchor{anchor_tz_, anchor_session_, nullptr, hours_end_bars_};
            return intraday_bucket(ms, target_seconds_, anchor, &native_late_opens_,
                                   sub_bar_count_ > 0 && observed_first_ms_ <= ms
                                       ? observed_first_ms_ : ms).open_ms;
        }
        case Mode::PASSTHROUGH:
            return ms;
    }
    return ms;
}

int64_t TimeframeAggregator::bar_label_ms(int64_t ms) const {
    const auto* const own = own_period(ms);
    return own ? own->first : behind_own_periods(counted_label_ms(ms));
}

bool TimeframeAggregator::holds_both(int64_t one, int64_t other) const {
    if (mode_ != Mode::RATIO) return bucket_open_ms(one) == bucket_open_ms(other);
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    IntradayClock anchor{anchor_tz_, anchor_session_, nullptr, hours_end_bars_};
    const auto key = [&](int64_t ms) {
        return intraday_bucket(ms, target_seconds_, anchor, &native_late_opens_, ms).key;
    };
    return !(key(one) != key(other));
}

int64_t TimeframeAggregator::counted_label_ms(int64_t ms) const {
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    switch (mode_) {
        case Mode::RATIO:
            // The session-anchored intraday grid open (bucket_open_ms), which
            // is `ms` itself whenever the grid-opening sub-bar traded.
            return bucket_open_ms(ms);
        case Mode::CALENDAR: {
            // Daily groups and native bars already have their own stamps.
            if (cal_period_ == CalendarPeriod::DAY) return bucket_open_ms(ms);
            ms = input_instant_ms(ms);
            const int k = native_index(ms);
            // The feed's bars tell the first day of the period, also one that has no input.
            if (k >= 0) return native_group_open_[static_cast<std::size_t>(k)];
            const auto day = session_period_open_ms(ms, anchor_tz_, anchor_session_, CalendarPeriod::DAY);
            // The first trading day can fall inside the preceding chart bar. With days on the calendar,
            // and for inputs longer than a day, ask for the same opening as the chart.
            const bool listed = internal::TradingCalendarScope::run_lists_days(anchor_tz_, anchor_session_);
            const bool longer = input_seconds_ > kSecPerDay && periods_->input;
            const bool by_year = periods_->target && week_count_ == internal::WeekCount::each_year;
            // Several weeks or months count a day's row that is stamped at a close for the session behind it. Its own
            // date can lie in the period before then.
            const bool dated_before = ratio_ > 1 && input_seconds_ >= kSecPerDay
                && internal::TradingCalendarScope::counted_at(ms, anchor_tz_, anchor_session_) != ms;
            if (longer || (listed && (ratio_ == 1 || (by_year && !dated_before)))) {
                const auto opening = [&](const std::string& tf) {
                    return timeframe_time(ms, tf, "", "", "1", anchor_tz_, anchor_session_);
                };
                // time() begins to count several weeks or months anew in each year.
                const auto open = ratio_ == 1 ? opening(cal_period_ == CalendarPeriod::WEEK ? "W" : "M")
                    : by_year ? opening(periods_->target->literal())
                    : first_session_open_ms(bucket_open_ms(ms), cal_period_, anchor_tz_, anchor_session_, ms);
                // Without a list the input that begins the period shows by its stamp that the days before were off.
                if (!listed && opening(periods_->input->literal()) <= open) return std::max(open, day);
                if (open <= ms) return open;
                // An input before that opening trades on a holiday that counts for the first day.
            }
            // Otherwise the first input identifies the day, even if it traded late.
            return day;
        }
        case Mode::PASSTHROUGH:
            return ms;
    }
    return ms;
}

std::optional<SessionPeriod> TimeframeAggregator::late_open_period(
        int64_t first_ms, const SessionDates& dates) const {
    if (native_late_opens_.empty()) return std::nullopt;
    const auto cell = intraday_bucket(first_ms, target_seconds_, anchor_tz_, anchor_session_,
                                      &native_late_opens_, first_ms, dated_session(dates, first_ms));
    if (!cell.late_open || first_ms >= cell.end_ms) return std::nullopt;
    return SessionPeriod{cell.open_ms, cell.end_ms};
}

// ─── Calendar limits and clock-change dates ──────────────────────────────────
/// a + b on the int64 millisecond line. ONE rule at both ends and in every zone: a date, a clock
/// value or a day boundary that is not a millisecond timestamp is refused with the coded EOVERFLOW
/// the first representable instant's midnight raises; nothing wraps.
static int64_t calendar_sum(int64_t a, int64_t b) {
    if (b < 0 ? a < std::numeric_limits<int64_t>::min() - b : a > std::numeric_limits<int64_t>::max() - b)
        return calendar_day_open_local_ms(std::numeric_limits<int64_t>::min(), "UTC");
    return a + b;
}

/// The session-day that opened last at `ms`, given its ordinal `d` on the per-UTC-date clock. The
/// two agree except beside a clock change, where that clock and an opening are up to the change
/// apart (New York 2025-03-09 04:30Z is 23:30 EST on Saturday; the ordinal already reads Sunday),
/// and in an hour that a clock shows twice: the day opens the first time.
static int64_t civil_session_day(int64_t ms, int64_t d, const std::string& tz,
                                 const std::string& session, DaySpan* span = nullptr) {
    // The openings of the first and the last dates can have no millisecond timestamp.
    constexpr int64_t last = std::numeric_limits<int64_t>::max() / kMsPerDay - 2;
    if (is_utc_tz(tz) || d < -last || d > last) return d;
    const auto before = [&](int64_t edge) {
        if (span) {
            if (ms < edge) span->end = std::min(span->end, edge);
            else span->begin = std::max(span->begin, edge);
        }
        return ms < edge;
    };
    // Several entries: this day was found at the instant itself.
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (calendar && calendar->dated()) return d;
    const int64_t opens = d * 1440 + (calendar ? calendar->origin_minutes() : 0);
    if (before(session_wall_minute_ms(opens, tz))) return d - 1;
    return before(session_wall_minute_ms(opens + 1440, tz)) ? d : d + 1;
}

/// The session-day of `ms` by the hours, for an instant that no day with bars dates. A night counts
/// for the next day part that trades, and that one need not have come. Hours that keep a night and
/// its day together have nothing to decide here.
static std::optional<int64_t> day_by_hours(int64_t ms, const std::string& tz, const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar || !native_calendar::splits_overnight(native_calendar::schedule_at(*calendar, ms)))
        return std::nullopt;
    const auto date = native_calendar::session_day_ordinal(
        *calendar, ms, native_calendar::window_calendar_memo(*calendar));
    if (!date) return std::nullopt;
    return *date - trading_date_shift(session);
}

/// The session-day the D/W/M readers and the D/W/M keys attribute `ms` to, so that a period's
/// open, close and covered instant hold the instant asked about: session_day_index under the
/// chart's native daily partition, the nominal ordinal otherwise.
static int64_t calendar_session_day(int64_t ms, const std::string& tz, const std::string& session) {
    if (const auto filed = internal::TradingCalendarScope::corrected_day(ms, tz, session))
        return filed->date - trading_date_shift(session);
    if (const auto day = partition_trade_day(ms, tz, session)) return *day;
    return session_day_index_nominal(ms, tz, session);
}

/// The session clock moved by whole days onto civil_session_day: the clock crosses_boundary's D and
/// session-less W keys decompose, so they split where session_period_open_ms opens.
static int64_t calendar_key_clock_ms(int64_t ms, const std::string& tz, const std::string& session) {
    const int64_t clock = intraday_clock_ms(ms, tz, session), d = floor_div_day(clock);
    return calendar_sum(clock, (civil_session_day(ms, d, tz, session) - d) * kMsPerDay);
}

int64_t internal::period_open_until(int64_t ms, const std::string& tz, const std::string& session,
                                    CalendarPeriod period, FeedCalendar& clock, int64_t& until) {
    const auto open = session_period_open_ms(ms, tz, session, period);
    until = ms;
    if (period == CalendarPeriod::NONE) return open;
    // A day partition and several entries have no kept clock. A day that begins
    // on another evening, and a leg that trades for the next date, follow the
    // calendar's own windows.
    if (!feed_calendar(ms, tz, session, clock) || (period == CalendarPeriod::DAY ? clock.masked : clock.split)) {
        until = trading_day_until(ms, tz, session, period);
        return open;
    }
    // What is left depends on the session day and on the lists.
    (void)FeedPeriod{&clock, false, &tz, &session}.first_day(ms, CalendarPeriod::DAY);
    for (const auto& span : clock.spans)
        if (span.begin <= ms && ms < span.end)
            until = std::min(span.end, TradingCalendarScope::settled_until(ms, tz, session, period));
    return open;
}

int tf_to_seconds(const std::string& tf) {
    const int seconds = internal::tf_to_clock_seconds(tf);
    if (!tf_is_monthly(tf)) return seconds;

    const auto month = native_calendar::parse_timeframe(tf);
    if (!month || month->count() > std::numeric_limits<int>::max() / kNominalSecondsPerMonth)
        return -1;
    return month->count() * kNominalSecondsPerMonth;
}

namespace {

/// On a session whose day begins with a night apart from its day parts
/// (session_grid_policy::night_leg_first): the close of the
/// session-day holding the input bar at `ms` when that bar fills the
/// session-day's last whole input slot (no further whole slot fits between
/// its end and the close), else 0. -1 on every other session and for unknown
/// input widths, where neither use below applies.
///
/// The bar that fills the last whole slot ends its session-day: a day leg
/// whose last 15-minute bar opens 13:30 ends a session-day that the template
/// closes at 13:46 (the day key rolls only at the next open), so its D bucket
/// completes on that bar once the next input is known to lie behind it. Any other
/// last input of a period (a thin day whose last slot holds no bar) does not
/// close the period early when the next input leaves it: the period closes
/// on the next period's first input.
int64_t last_slot_close_ms(int64_t ms, int64_t input_seconds, const std::string& tz,
                           const std::string& session) {
    if (input_seconds <= 0 || !session_grid_policy::night_leg_first(session, tz, ms)) return -1;
    const auto left_out = left_out_day_at(ms, tz, session);
    const int64_t close = left_out ? left_out->closes : session_period_close_ms(ms, tz, session, CalendarPeriod::DAY);
    return fills_day(ms, input_seconds, close) ? close : 0;
}

/// Until when an input with a successor inside this time cannot end the cell that holds it: the cell,
/// its session day and the lists stay the same, and the close that cuts the cell short lies ahead.
/// `ms` where that is not known: hours of several entries, a day on file, a listed date nearby.
int64_t cell_settled_until(int64_t ms, const std::string& tz, const std::string& session, int64_t bucket_ms,
                           const internal::FeedCell& cell, internal::FeedCalendar& kept) {
    if (!cell.generation || cell.active || cell.offset || ms >= cell.until) return ms;
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (!hours) return ms;
    if (!has_trading_session(*hours)) return cell.until;
    const FeedPeriod period{feed_calendar(ms, tz, session, kept), false, &tz, &session,
                            internal::TradingCalendarScope::quiet_around(ms, tz, session)};
    if (!period.quiet.holds(ms)) return ms;
    const auto* day = period.clock ? period.day_span(ms) : nullptr;
    const auto day_end = day ? day->end : trading_day_until(ms, tz, session, CalendarPeriod::DAY);
    const auto until = std::min({cell.until, day_end, period.quiet.until});
    if (until <= ms) return ms;
    const auto close = hours->has_grid_marks() || !day
        ? session_window_close_ms(ms, tz, session, bucket_ms, cell.completion, std::nullopt)
        : period.nominal_end(ms, CalendarPeriod::DAY);
    return ms < close ? std::min(until, close) : until;
}

int64_t trading_day_until(int64_t ms, const std::string& tz, const std::string& session, CalendarPeriod period) {
    auto until = internal::TradingCalendarScope::settled_until(ms, tz, session, period);
    if (const auto* days = matching_day_partition(tz, session))
        until = std::min(until, native_day_partition_until(*days, ms));
    std::pair<int64_t, int64_t> window{ms, ms};
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (!hours || !native_calendar::in_session(*hours, ms, native_calendar::window_calendar_memo(*hours), &window))
        return ms;
    return std::min(until, window.second);
}

// two_leg_trading_day_stamps for hours of several entries: each day of the list (trading_day.hpp) that holds a row.
// Such a text names the date of every night itself. But a single date can have hours of its own in between, such as a
// Saturday that has taken the night of the Monday behind it.
internal::PeriodStamps listed_day_stamps(const std::string& tz, const std::string& session, const Bar* bars, int n,
                                         const std::string& directory) {
    using Scope = internal::TradingCalendarScope;
    SymInfo hours_alone;
    hours_alone.timezone = tz;
    hours_alone.session = session;
    const auto* const symbol = Scope::symbol_in_force(tz, session);
    // They show a day off of which nobody has told the run, and trading behind the hours of one. Two of them alone, as
    // on both sides of a night, don't say how long they are. Rows of a day or longer show nothing.
    const int width = n > 2 ? tf_to_seconds(detect_timeframe(bars, n)) : 0;
    internal::RowsOfRun rows;
    rows.take_history(bars, static_cast<std::size_t>(n),
                      width < kSecPerDay ? int64_t{1000} * (width > 0 ? width : 60) : 0);
    const Scope shown(nullptr, symbol ? Scope::days_in_force() : nullptr, symbol ? symbol : &hours_alone, nullptr,
                      nullptr, nullptr, nullptr, nullptr, nullptr, false, nullptr, &rows);
    const NativeDayPartitionScope by_list(nullptr);
    internal::PeriodStamps stamps;
    if (const auto& memory = detail::StoreMemory::current(); memory && memory->limited())
        stamps.reserve(static_cast<std::size_t>(n) + 1, directory);
    // Whether a row lies in a night, or in the pause behind it: the part of its day that has opened last by then does
    // so ahead of the date, at the hour of a night or later.
    const auto by_night = [&](const internal::TradingDay& of, int64_t ms) {
        const auto* const behind = std::find_if(of.parts.begin(), of.parts.end(),
                                                [ms](const auto& part) { return ms < part.from; });
        if (behind == of.parts.begin() || wall_minute_ms(of.date * 1440, tz) <= behind[-1].from) return false;
        const auto clock = calendar_clock_ms(behind[-1].from, tz, true);
        const auto& hours = native_calendar::schedule_at(*native_calendar::kept_calendar(session, tz), ms);
        return hours.origin_minutes() * int64_t{60000} <= clock - floor_div_day(clock) * kMsPerDay;
    };
    using By = internal::TradingDay::By;
    std::optional<internal::TradingDay> day, next;
    for (const Bar* bar = bars; bar != bars + n; ++bar) {
        if (next && bar->timestamp < next->opens) continue;
        const auto before = day;
        day = internal::trading_day_at(bar->timestamp, tz, session);
        next = day ? internal::trading_day_behind(day->date, tz, session) : std::nullopt;
        if (!next || !session_grid_policy::night_leg_first(session, tz, bar->timestamp)) return {};
        // Right behind a night the rows can go on by day on a later date. Nobody has traded between them, so the dates
        // there were off, and the night counts for this one, unless the run was told of the night's own date.
        const bool goes_on = before && before->by != By::own_hours && before->by != By::list
            && by_night(*before, bar[-1].timestamp) && !by_night(*day, bar->timestamp);
        if (!goes_on) stamps.push_back(day->opens);
    }
    // The last stamp ends the last day. No row shows yet for which day part a night at the end counts.
    const auto last = bars[n - 1].timestamp, midnight = wall_minute_ms(day->date * 1440, tz);
    if (std::any_of(day->parts.begin(), day->parts.end(),
                    [&](const auto& part) { return midnight <= part.from && part.from <= last; }))
        stamps.push_back(next->opens);
    return stamps;
}

}  // namespace

internal::PeriodStamps internal::two_leg_trading_day_stamps(const std::string& tz,
        const std::string& session, const Bar* bars, int n, const std::string& directory, bool by_file) {
    PeriodStamps stamps;
    if (bars == nullptr || n <= 0) return stamps;
    if (const auto* const text = native_calendar::kept_calendar(session, tz); text && text->dated())
        return listed_day_stamps(tz, session, bars, n, directory);
    // The night of a Monday lies before the weekend, and where it has no bar the hours say so.
    // If they open on Friday's evening and on Sunday's, the bars of another weekend tell which.
    struct Weekends {
        SymInfo symbol;
        EarlyOpenings openings;
    };
    std::optional<Weekends> shown;
    const auto opens_without_night = [&](int i, int64_t stamp) {
        const int64_t ms = bars[i].timestamp;
        const auto open = masked_overnight_day_open(ms, tz, session);
        if (!open || *open >= stamp || (i > 0 && *open <= bars[i - 1].timestamp)) return stamp;
        if (!shown) {
            const auto* hours = native_calendar::kept_calendar(session, tz);
            auto& [symbol, openings] = shown.emplace();
            symbol.timezone = tz;
            symbol.session = session;
            openings.evenings = hours && native_calendar::opens_both_evenings(*hours);
            TradingCalendarScope::find_early_openings(symbol, bars, static_cast<std::size_t>(n), openings);
        }
        const TradingCalendarScope weekends(nullptr, nullptr, &shown->symbol, &shown->openings);
        return TradingCalendarScope::evening_open(ms, *open, tz, session);
    };
    // The date for which trading on a listed day off counts: the next one that trades. Both are one
    // trading day.
    const auto counts_for = [&](int64_t ms) {
        const auto off = TradingCalendarScope::corrected_day(ms, tz, session);
        return off && off->carried ? std::optional<int64_t>(off->date) : std::nullopt;
    };
    // The session-day of a bar. One behind the day part can lie in the hours that a later date has of its own,
    // where its night opens earlier than usual. Then it begins the next one.
    const auto* const symbol = TradingCalendarScope::symbol_in_force(tz, session);
    const bool own_hours = symbol && !symbol->session_corrections.empty();
    const auto day_of = [&](int64_t ms) {
        const int64_t day = session_day_index_nominal(ms, tz, session);
        const auto* hours = own_hours ? native_calendar::kept_calendar(session, tz) : nullptr;
        if (!hours || native_calendar::in_session(*hours, ms, native_calendar::window_calendar_memo(*hours)))
            return day;
        const auto own = TradingCalendarScope::corrected_day(ms, tz, session);
        const bool holds = own && own->date > day + trading_date_shift(session)
            && own->held.value_or(!own->carried && own->bounds.open <= ms);
        return holds ? day + 1 : day;
    };
    int64_t prev_day = 0, day_part = 0, night_end = 0;
    bool prev_night = false;
    // Not so a date that the hours leave out, such as a Saturday, once a bar in its day part shows that it
    // trades. It ends a trading day of its own, whatever comes behind it.
    bool extra_date = false, ends_apart = false;
    // But one that goes on into the next date is no day of its own (TradingPeriod::goes_into). The trading day
    // runs from the night in front of it to the close of that date, over every night between them, once a bar by
    // day shows that the next date trades. If a bar of a later one comes first, the next one is a day off, and
    // both stand apart. Beside a file that file tells which of its bars holds the date.
    std::optional<int64_t> leads, next_day;  // where this session-day leads, and one that has traded by day
    int64_t own_day = 0;                     // which of them that is
    std::vector<int64_t> nights;             // the openings behind it, up to the next bar by day
    for (int i = 0; i < n; ++i) {
        const int64_t ms = bars[i].timestamp;
        const int64_t day = day_of(ms);
        if (i == 0 || day != prev_day) {
            const auto* hours = session_grid_policy::night_leg_first(session, tz, ms)
                ? numbered_day(session, tz, day).hours : nullptr;
            const auto* first = hours ? native_calendar::first_day_part(*hours) : nullptr;
            if (!first) return {};
            day_part = session_grid_policy::offset(*hours, first->start_minutes()) * int64_t{60000};
            night_end = 0;
            for (const auto& window : hours->windows()) {
                const int64_t opens = session_grid_policy::offset(*hours, window.start_minutes()) * int64_t{60000};
                const int minutes = session_grid_policy::grid_minutes(window, window.extended_end_minutes());
                if (opens < day_part) night_end = std::max(night_end, opens + minutes * int64_t{60000});
            }
        }
        // The night runs from the session-day's open to the open of its first day part, with the break between them.
        const int64_t into = calendar_clock_ms(ms, tz) - session_day_open_nominal_ms(day, session);
        const bool night = into < day_part, in_break = night && into >= night_end;
        const bool behind_extra = next_day && day != own_day && (!night || day > *next_day);
        const bool joins = behind_extra && day <= *next_day;
        if (behind_extra) {
            if (!joins)
                for (const int64_t open : nights) stamps.push_back(open);
            nights.clear();
            own_day = day;  // it can be another such date, a Sunday
            if (day >= *next_day) next_day.reset();
        }
        // A new session-day opens a trading day, except a day part right after
        // a night: that night belongs to the day part's trading day, unless the
        // run's list names an earlier date for it. The list also comes first for
        // the opening of a date with hours of its own.
        if (i == 0 && detail::StoreMemory::current() && detail::StoreMemory::current()->limited())
            stamps.reserve(static_cast<std::size_t>(n) + 1, directory);
        if (i == 0 || day != prev_day) {
            const auto own = TradingCalendarScope::corrected_day(ms, tz, session);
            // A bar in the break of a day whose own night has none, as on a Monday off, goes on with the night that
            // came last. That one still waits for its day part.
            const bool behind_night = prev_night && (!night || in_break);
            const auto named = behind_night ? date_by_list(bars[i - 1].timestamp, tz, session) : std::nullopt;
            // Nor does it open one where the bar before lies on a day off that counts for the same date.
            const auto off = i > 0 && !ends_apart ? counts_for(bars[i - 1].timestamp) : std::nullopt;
            const bool goes_on = off && *off
                == (own ? own->date : day_by_hours(ms, tz, session).value_or(day) + trading_date_shift(session));
            if (!joins && !goes_on
                && (!behind_night || (named && *named < (own ? own->date : day + trading_date_shift(session))))) {
                auto open = session_day_stamp_real_ms(day, tz, session);
                // A bar that comes before these hours lies in the date all the same.
                if (own && !own->carried && (i == 0 || own->bounds.open > bars[i - 1].timestamp))
                    open = std::min(own->bounds.open, ms);
                // Trading on a day off opens with its own window, not with a night that had no bar. A night that
                // the usual hours don't have there is the later date's own. So is a day part that the run was told of
                // with that date, and then nobody has traded in the night ahead of it either.
                else if (own && own->carried)
                    open = TradingCalendarScope::early_open(ms, tz, session, own)
                               .value_or(own->held.value_or(false) ? own->bounds.open
                                                                   : std::min(open, own->bounds.open));
                else if (!night)
                    open = opens_without_night(i, open);
                if (next_day) nights.push_back(open);
                else stamps.push_back(open);
            }
            const int64_t date = day + trading_date_shift(session);
            const auto kind = TradingPeriod::extra_day(date, tz, session);
            extra_date = kind == TradingPeriod::ExtraDay::apart;
            ends_apart = false;
            leads.reset();
            if (kind == TradingPeriod::ExtraDay::goes_on && !by_file)
                leads = TradingPeriod::goes_into(date, tz, session);
        }
        if (extra_date && !night && !ends_apart) ends_apart = TradingCalendarScope::holds_extra_date(ms, tz, session);
        if (leads && !night && TradingCalendarScope::holds_extra_date(ms, tz, session, true)) {
            next_day = *leads - trading_date_shift(session);
            own_day = day;
            leads.reset();
        }
        prev_day = day;
        prev_night = night;
    }
    // No bar shows yet for which day part a night at the end counts, and trading on a day off goes on
    // with a later day, as does a date that leads into the next one. Its own stamp ends the day before,
    // and the hours and the list date it.
    if (!next_day && !prev_night && (ends_apart || !counts_for(bars[n - 1].timestamp)))
        stamps.push_back(session_day_stamp_real_ms(prev_day + 1, tz, session));
    return stamps;
}

namespace internal {
int64_t partition_day_close_ms(const NativeDayPartition& days, std::size_t index) {
    return session_day_close_real_ms(days.trade_day[index], days.tz, days.session);
}

std::optional<int64_t> last_chart_slot_close(int64_t ms, int64_t chart_seconds, const std::string& tz,
                                             const std::string& session) {
    if (chart_seconds <= 0 || !session_grid_policy::night_leg_first(session, tz, ms)) return std::nullopt;
    if (chart_seconds < kSecPerDay) ms = session_intraday_bucket_open_ms(ms, chart_seconds, tz, session);
    const int64_t close = last_slot_close_ms(ms, chart_seconds, tz, session);
    return close > 0 ? std::optional<int64_t>(close) : std::nullopt;
}

// The calling thread's requested bar (runtime_ambient.hpp, RequestedBarScope).
thread_local const RequestedBar* tl_requested_bar = nullptr;
}  // namespace internal

bool TimeframeAggregator::close_ahead(int64_t ms, int64_t end_ms) const {
    if (const auto* const own = own_period(ms)) return end_ms < own->second;
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    ms = input_instant_ms(ms);
    // On hours that begin at night the last whole slot ends a day.
    const auto slot_end = last_slot_close_ms(ms, input_seconds_, anchor_tz_, anchor_session_);
    return closes_after(ms, slot_end > 0 ? std::max(end_ms, slot_end) : end_ms);
}

bool TimeframeAggregator::closes_after(int64_t ms, int64_t end_ms) const {
    if (mode_ == Mode::PASSTHROUGH || (mode_ == Mode::RATIO && target_seconds_ <= 0)) return false;
    const native_calendar::CalendarUse use(calendar_, anchor_session_, anchor_tz_);
    // The list of all trading days ends the bars of its days. A date with hours of its own is
    // asked below, and so is every day that no list names.
    using Days = internal::TradingCalendarScope;
    if (periods_ && periods_->target && !Days::corrected_day(ms, anchor_tz_, anchor_session_))
        if (const auto bar = Days::listed_bar(ms, periods_->target->literal(), anchor_tz_, anchor_session_))
            return end_ms < bar->close;
    if (mode_ == Mode::RATIO && target_seconds_ != kSecPerDay) {
        IntradayClock anchor{anchor_tz_, anchor_session_, nullptr, hours_end_bars_};
        const auto end = intraday_bucket(ms, target_seconds_, anchor, &native_late_opens_,
            sub_bar_count_ > 0 && observed_first_ms_ <= ms ? observed_first_ms_ : ms).completion_end_ms;
        return end_ms < (anchor.trading_session() ? clip_intraday_end(ms, end, session_window_close_ms(
            ms, anchor_tz_, anchor_session_, target_seconds_ * 1000, end, std::nullopt)) : end);
    }
    // A bar of a whole day reaches the end of that day, whenever the day began.
    if (input_seconds_ >= kSecPerDay)
        end_ms = std::max(end_ms, session_period_close_ms(ms, anchor_tz_, anchor_session_, CalendarPeriod::DAY));
    // Several days, weeks or months have one close, that of their last trading day.
    if (const auto counted = counted_day_close(ms, std::nullopt)) return end_ms < *counted;
    const auto period = mode_ == Mode::CALENDAR ? cal_period_ : CalendarPeriod::DAY;
    const int count = mode_ == Mode::CALENDAR && periods_->target ? periods_->target->count() : 1;
    const auto before_close = [&] {
        auto close = period_last_traded_close_ms(ms, anchor_tz_, anchor_session_, period, count, week_count_);
        // The trading of a day off is a bar of 1440 minutes of its own. It ends ahead of the next date.
        if (mode_ == Mode::RATIO)
            if (const auto off = Days::corrected_day(ms, anchor_tz_, anchor_session_); off && off->carried)
                close = Days::part_close(ms, close, anchor_tz_, anchor_session_);
        return end_ms < close;
    };
    if (period < CalendarPeriod::WEEK || internal::TradingPeriod::charted_days(anchor_tz_, anchor_session_))
        return before_close();
    // A daily feed has no row for a day without a bar, so it can't name the last day of a
    // week or a month: the hours and the lists do.
    const NativeDayPartitionScope scheduled(nullptr);
    const auto scheduled_dates = internal::TradingCalendarScope::scheduled(anchor_tz_, anchor_session_);
    return before_close();
}

bool TimeframeAggregator::leaves_out(int64_t ms) const {
    if (mode_ != Mode::CALENDAR || own_period(ms)) return false;
    const int held = cal_period_ >= CalendarPeriod::WEEK ? native_index(ms) : -1;
    const auto own = held < 0 ? std::nullopt
                              : std::optional<int64_t>(native_stamps_[static_cast<std::size_t>(held)]);
    return internal::TradingPeriod::left_out(ms, anchor_tz_, anchor_session_, cal_period_,
                                             several_days() ? periods_->target->count() : ratio_, week_count_, own);
}

bool TimeframeAggregator::lacks_date(int64_t ms) const {
    if (mode_ != Mode::CALENDAR || cal_period_ != CalendarPeriod::DAY || native_stamps_.empty()
        || ms < native_stamps_.front() || ms >= native_last_bound_ || own_period(ms)) return false;
    const auto day = internal::TradingCalendarScope::usual_day(ms, anchor_tz_, anchor_session_);
    if (!day) return false;
    // A stamp behind the midnight that ends the evening is that of the next date, which can open early.
    const auto until = internal::TradingCalendarScope::evening_until(ms, anchor_tz_, anchor_session_, true)
                           .value_or(day->until);
    const auto* const stamp = std::lower_bound(native_stamps_.begin(), native_stamps_.end(), day->from);
    return stamp == native_stamps_.end() || *stamp >= until;
}

bool TimeframeAggregator::takes(int64_t ms, int64_t chart_open_ms) const {
    if (mode_ == Mode::PASSTHROUGH || (mode_ == Mode::RATIO && target_seconds_ <= 0)) return true;
    if (own_period(ms)) return true;  // it has all that trades up to the next stamp
    ms = input_instant_ms(ms);
    const auto close = internal::TradingCalendarScope::passed_close(ms, anchor_tz_, anchor_session_);
    // A chart bar that opens ahead of the close reaches it, with all of its inputs.
    if (!close || chart_open_ms < *close) return true;
    // A bar within the day that opens behind the close is one of its own. Of the longer ones only
    // those go on that end with a later day.
    return mode_ == Mode::RATIO ? bucket_open_ms(ms) >= *close : closes_after(*close - 1, chart_open_ms);
}

} // namespace pineforge
