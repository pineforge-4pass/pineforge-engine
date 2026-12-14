#include <pineforge/timeframe.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/run_failure.hpp>
#include "engine_internal.hpp"
#include "native_calendar_memo.hpp"
#include "session_grid_policy.hpp"
#include "runtime_ambient.hpp"
#include <cctype>
#include <ctime>
#include <algorithm>
#include <vector>
#include <string>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <limits>
#include "timezone.hpp"
namespace pineforge {
namespace native_calendar { inline namespace native_calendar_v2 { const SessionCalendar* kept_calendar(std::string_view, std::string_view); } }
// ─── Auto-detect timeframe from bar timestamps ────────────────────────────────

std::string detect_timeframe(const Bar* bars, int n, int max_samples) {
    if (n < 2) return "1";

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

    if (deltas.empty()) return "1";

    // The upper median in whole seconds fits in int64_t even for the widest gap.
    std::sort(deltas.begin(), deltas.end());
    const int64_t secs = static_cast<int64_t>(deltas[deltas.size() / 2] / 1000);

    // Map to nearest standard TF (TradingView format)
    // Standard TFs in seconds: 1m=60, 3m=180, 5m=300, 15m=900, 30m=1800,
    //   1h=3600, 2h=7200, 4h=14400, 1D=86400, 1W=604800
    struct TFEntry { int64_t seconds; const char* label; };
    static const TFEntry standard_tfs[] = {
        {60,     "1"},
        {180,    "3"},
        {300,    "5"},
        {900,    "15"},
        {1800,   "30"},
        {3600,   "60"},
        {7200,   "120"},
        {14400,  "240"},
        {86400,  "D"},
        {604800, "W"},
    };

    // Find the closest standard TF
    int64_t best_diff = std::abs(secs - standard_tfs[0].seconds);
    const char* best_label = standard_tfs[0].label;

    for (const auto& tf : standard_tfs) {
        int64_t diff = std::abs(secs - tf.seconds);
        if (diff < best_diff) {
            best_diff = diff;
            best_label = tf.label;
        }
    }

    return std::string(best_label);
}

// ─── TF string parsing ────────────────────────────────────────────────────────

namespace {

// std::stoi of a timeframe's count. A timeframe the script builds at run time
// can fail it: the same exception type and text as ever, coded
// pine_invalid_argument. Valid input takes exactly the path it always took.
int timeframe_count(const std::string& text) {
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

int internal::tf_to_clock_seconds(const std::string& tf) {  // Months use the calendar marker.
    if (tf.empty()) return 0;

    // Check for trailing letter
    const auto last = detail::input_code(tf.back());

    if (last == DiagnosticCode::monthly) {
        return -1;  // calendar-based (monthly)
    }

    if (last == DiagnosticCode::daily) {
        // "D" or "1D" or "2D" etc.
        if (tf.size() == 1) return 86400;
        int n = timeframe_count(tf.substr(0, tf.size() - 1));
        // A duration that cannot fit this legacy int API is calendar-only,
        // like M. Its parsed day count still drives the generated partition;
        // this is not a limit on the number of dates a bucket can hold.
        if (n > std::numeric_limits<int>::max() / 86400) return -1;
        return timeframe_seconds(n, 86400, tf);
    }

    if (last == DiagnosticCode::weekly) {
        // "W" or "1W" etc.
        if (tf.size() == 1) return 604800;
        int n = timeframe_count(tf.substr(0, tf.size() - 1));
        // Calendar-only past the int too, as a day count is above.
        if (n > std::numeric_limits<int>::max() / 604800) return -1;
        return timeframe_seconds(n, 604800, tf);
    }

    if (last == DiagnosticCode::seconds) {
        // Pine sub-minute literals: "15S", "30S", etc. Bare "S" has no
        // canonical meaning in Pine; reject by returning 0 so callers
        // treat it as a parse failure.
        if (tf.size() == 1) return 0;
        int n = timeframe_count(tf.substr(0, tf.size() - 1));
        return n;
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
static int64_t session_wall_minute_ms(int64_t minute, const std::string& tz) {
    if (is_utc_tz(tz) && minute >= std::numeric_limits<int64_t>::min() / 60000
        && minute <= std::numeric_limits<int64_t>::max() / 60000) return minute * 60000;
    struct Slot { int64_t minute = 0, ms = 0; std::string tz; };
    thread_local Slot cache[8];
    const auto key = static_cast<uint64_t>(minute);
    Slot& slot = cache[(key ^ (key / 1440)) % 8];  // Separate neighbouring midnights.
    if (slot.minute == minute && slot.tz == tz) return slot.ms;
    const int64_t ms = wall_minute_ms(minute, tz);
    slot.tz = tz;
    slot.minute = minute;
    slot.ms = ms;
    return ms;
}

/// Minutes from symbol-local midnight to the first session window's open
/// ("0930-1600..." -> 570). Empty/"24x7" sessions anchor nothing.
static int session_open_offset_minutes(const std::string& session) {
    if (session.empty() || session == "24x7") return 0;
    int digits = 0, value = 0;
    for (char c : session) {
        if (c >= '0' && c <= '9') {
            value = value * 10 + (c - '0');
            if (++digits >= 4) break;
        } else if (digits > 0) {
            break;
        }
    }
    return (value / 100) * 60 + (value % 100);
}

struct SessionGridWindow {
    int open_minute = 0;
    int next_open_minute = 1440;
};

static int session_length_minutes(const std::string& session, int64_t into = 0,
                                  SessionGridWindow* grid_window = nullptr);
static int64_t floor_div_day(int64_t ms);
static int64_t calendar_sum(int64_t a, int64_t b);  // a + b, or the coded EOVERFLOW past int64

/// Timestamp moved onto the exchange clock (tz offset only), the clock for CALENDAR periods: TV splits
/// D/W/M at symbol-local midnight, and subtracting the session open here too would SHIFT each session
/// instead of anchoring it. A named zone reads ONE offset per UTC date, its noon's, so on the date of
/// a clock change it steps at 00:00 UTC; `at_instant` reads `ts`. The first and the last UTC date are
/// partial (no midnight, no noon): the per-date clock refuses both, as it does a value past int64.
static int64_t calendar_clock_ms(int64_t ts, const std::string& tz, bool at_instant = false) {
    if (is_utc_tz(tz)) return ts;
    const int64_t date = ts / kMsPerDay - (ts % kMsPerDay < 0);  // the UTC date, floored
    constexpr int64_t kLast = std::numeric_limits<int64_t>::max() / kMsPerDay;  // the last UTC date
    if (!at_instant && (date < -kLast || date >= kLast)) return calendar_sum(kLast * kMsPerDay, kMsPerDay);
    std::tm local{};
    decompose_ms_local(at_instant ? ts : date * kMsPerDay + kMsPerDay / 2, tz, local);
    return calendar_sum(ts, static_cast<int64_t>(local.tm_gmtoff) * 1000);
}

/// Minutes from symbol-local midnight to the symbol's DAY STAMP: the instant its daily bar
/// starts and where the session-day ordinal rolls. It also anchors the default intraday
/// grid; a recorded lead or window grid can choose a different origin.
/// For every declared session that is the session open -- 09:30 ET on NYSE
/// RTH, 09:15 IST on NSE, 17:00 CT on CME 1700-1600, 17:00 ET on OANDA forex
/// 1700-1700, midnight on 24x7 -- with ONE exception the engine has to know
/// by its session string: OANDA's 1800-1700 metals / CFD session (XAUUSD,
/// XAGUSD, ...). It trades from 18:00 ET, but OANDA aligns every
/// instrument's day at the 17:00 ET forex roll -- the stamp its native daily
/// bars carry (engine_aux_security.cpp routes them by the session they
/// COVER for that reason) -- and TradingView inherits that alignment.
/// Pinned with `lab tv` on OANDA:XAUUSD 15, 2025-04-01..04-15
/// (pin-xau-grid-240 / -45: entries on ta.change(time("<tf>"))): "240"
/// buckets open 21:00Z / 01:00Z / 05:00Z / 09:00Z / 13:00Z / 17:00Z -- 17:00
/// EDT, the 17:00-21:00 bucket holding only the 18:00-20:45 bars -- and "45"
/// buckets 21:00Z / 21:45Z / 22:30Z / 23:15Z; the 18:00 ET session-open
/// anchor put them at 22:00Z / 02:00Z / ... and 22:00Z / 22:45Z / 23:30Z.
/// Every third-party XAUUSD DCA probe (request.security "240" RSI gate) shows
/// the same 17:00-ET grid on TV against the engine's 18:00-ET one, the DCA
/// legs agreeing to 1e-6 once the grid does. The stamp is also where the
/// symbol's D bar OPENS -- time("D") on OANDA:XAUUSD 15 reads 17:00 ET on
/// 147/147 entries of pin-time-hours (2025-04-01..07-01), never the 18:00
/// ET session open -- so session_period_open_ms and the D/W/M bucket label
/// sit on it (session_day_stamp_real_ms). The session OPEN keeps the
/// trading window: session_day_open_real_ms / session_covered_instant_ms
/// (where a native 17:00-stamped bar's content lies) and the close
/// arithmetic (open + length = the next 17:00 stamp). No 1800-1700 bar
/// trades in the 17:00-18:00 hour the two clocks attribute differently.
/// The lead applies to the complete window list, with or without a day mask.
static int session_day_stamp_offset_minutes(const std::string& session) {
    return session_open_offset_minutes(session) - internal::declared_stamp_lead(session_grid_policy::stamp_lead_minutes(session));
}

/// Session clock: exchange-tz milliseconds since (local-midnight + the symbol's day stamp).
/// Intraday widths partition each day separately. The session-day ordinal (session_day_index)
/// runs on the same clock: the day rolls at the stamp, and the nominal session open is added
/// back per day by session_day_open_nominal_ms.
static int64_t intraday_clock_ms(int64_t ts, const std::string& tz, const std::string& session) {
    return calendar_sum(calendar_clock_ms(ts, tz), -int64_t{60000} * session_day_stamp_offset_minutes(session));
}

namespace {

/// The chart symbol's late day opens (NativeDayPartition::late_opens) when
/// the calling thread's partition keys this clock; nullptr otherwise.
const std::vector<int64_t>* chart_late_day_opens(const std::string& tz, const std::string& session);
int64_t session_grid_lead_ms(const std::string& session);  // a recorded lead; defined last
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

/// One pure boundary writer. The key floors the WITHIN-session-day clock, never a continuous multi-day
/// clock; consumers count encountered key changes globally, without counting empty overnight buckets.
///
/// Stamp-only readers and recorded window grids resolve boundaries on the civil clock.
/// For other grids the aggregator in a named zone keeps the per-UTC-date clock.
///
/// A declared late open owns bucket zero, including earlier inputs in the same grid.
/// A window or session close clips a cell only when it lies between the input and the next key.
/// The exceptions to origin-anchored opens: under a recorded lead (session_grid_lead_ms) the day's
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
IntradayBucket intraday_bucket(int64_t ms, int64_t bucket_sec, const std::string& tz,
                               const std::string& session, const std::vector<int64_t>* late_opens,
                               int64_t prefix_open_ms, bool civil = false,
                               const SessionDates::value_type* listed = nullptr) {
    if (bucket_sec <= 0) return {{0, 0}, ms, ms, ms, ms};
    const int64_t bucket_ms = bucket_sec * 1000;
    const int stamp_minutes = session_day_stamp_offset_minutes(session);
    const bool window_grid = bucket_sec <= kSecPerDay &&
        session_grid_policy::windows_anchor_own_grid(session);
    // A named session's intraday grid measures elapsed time from its
    // session-day open. Reading one UTC-date offset would insert or remove a
    // cell when the zone changes offset inside that session day.
    const bool timed_session = session.size() >= 9 && session[4] == '-'
        && hhmm_to_minutes(session.substr(0, 4)) >= 0
        && hhmm_to_minutes(session.substr(5, 4)) >= 0;
    const bool dated = !civil && !window_grid && !is_utc_tz(tz) && !timed_session;
    const int64_t clock = calendar_sum(
        calendar_clock_ms(ms, tz, !dated), -int64_t{60000} * stamp_minutes);
    const int64_t day = floor_div_day(clock), stamp = day * 1440 + stamp_minutes;
    const int64_t into = (clock % kMsPerDay + kMsPerDay) % kMsPerDay;  // elapsed since the day's stamp
    SessionGridWindow grid_window;
    const int close_minute = std::min(1440, session_open_offset_minutes(session) - stamp_minutes +
        session_length_minutes(session, into, window_grid ? &grid_window : nullptr));
    const int64_t day_start = dated ? calendar_sum(ms, -into) : session_wall_minute_ms(stamp, tz);
    const auto at_minute = [&](int minute) {
        return dated ? calendar_sum(day_start, minute * int64_t{60000})
                     : session_wall_minute_ms(stamp + minute, tz);
    };
    int64_t grid_start = window_grid && grid_window.open_minute != 0
        ? at_minute(grid_window.open_minute) : day_start;
    int64_t grid_end = at_minute(close_minute);
    if (listed) {
        grid_start = window_grid ? std::max(grid_start, listed->first) : listed->first;
        const auto close = window_grid || session.find(',') != session.npos
            ? std::min(grid_end, listed->second) : listed->second;
        grid_end = std::max(grid_start, close);
    }
    int64_t origin = window_grid ? grid_start : grid_start - session_grid_lead_ms(session);
    if (late_opens != nullptr) {
        // An earlier query includes the declared open: prefix and post-open members share key/end.
        const auto it = std::lower_bound(late_opens->begin(), late_opens->end(), grid_start);
        if (it != late_opens->end() && *it < grid_end) origin = *it;
    }
    // A point in a break, or in a final minute that joins it, uses the window's final cell.
    const int64_t last_open = session_grid_policy::last_cell_open(origin, grid_end, bucket_ms);
    const int64_t grid_at = window_grid ? std::min(ms, last_open) : ms;
    const int64_t ordinal = grid_at < origin ? 0 : (grid_at - origin) / bucket_ms;
    const int64_t grid_open = std::max(origin + ordinal * bucket_ms, grid_start);
    // Validate the caller's prefix-open context; do not infer a first input. A query outside the
    // retained observation's day/bucket has only its own point context, like a stamp-only caller.
    const bool observed_prefix = ordinal == 0 && origin > grid_start
        && prefix_open_ms >= grid_start && prefix_open_ms < origin && prefix_open_ms <= ms;
    const int64_t actual_open = observed_prefix ? prefix_open_ms : std::min(ms, grid_open);
    // The grid restarts at the next day stamp or leg open. A window's final key owns
    // the break up to that restart, including any joined final minute.
    // A listed session can extend beyond the nominal restart.
    const int64_t restart = std::max(grid_end, at_minute(grid_window.next_open_minute));
    const int64_t cell_end = origin + (ordinal + 1) * bucket_ms;
    const int64_t key_end = window_grid && grid_open == last_open
        ? restart : std::min(cell_end, restart);
    const int64_t end = clip_intraday_end(ms, key_end, grid_end);
    const int64_t completion_end = clip_intraday_end(ms, end, std::min(cell_end, grid_end));
    return {{day, window_grid ? grid_open : ordinal}, actual_open,
            end, completion_end, grid_end, origin > grid_start};
}

/// Open of the `bucket_sec`-wide bucket holding `ms` on that grid clock.
int64_t intraday_bucket_open_ms(int64_t ms, int64_t bucket_sec,
                                const std::string& tz,
                                const std::string& session,
                                const std::vector<int64_t>* late_opens,
                                int64_t prefix_open_ms) {
    return intraday_bucket(ms, bucket_sec, tz, session, late_opens, prefix_open_ms).open_ms;
}

}  // namespace

int64_t session_intraday_bucket_open_ms(int64_t ms, int64_t bucket_sec,
                                        const std::string& tz,
                                        const std::string& session) {
    return intraday_bucket(ms, bucket_sec, tz, session,
                           chart_late_day_opens(tz, session), ms, true).open_ms;
}

int64_t session_intraday_bucket_end_ms(int64_t ms, int64_t bucket_sec,
                                       const std::string& tz,
                                       const std::string& session) {
    return intraday_bucket(ms, bucket_sec, tz, session,
                           chart_late_day_opens(tz, session), ms, true).session_end_ms();
}

namespace {

/// Session-day trading windows, as minute offsets over [0, 1440) from the
/// first declared open (session_open_offset_minutes and native_calendar).
/// "0900-1130,1230-1500" -> [0, 150), [210, 360). End <= start wraps a
/// window into the next civil day; equal ends mean a whole day. Opens
/// before the origin fall on the next civil day, and pieces beyond the
/// cycle end continue at its start. Overlapping or touching windows merge.
/// The last close ends the day; earlier closes are breaks. Arrays keep the
/// base stack path; heap buffers are populated only past kMaxWindows.
struct SessionDaySchedule {
    static constexpr int kMaxWindows = 8;
    int count = 0;
    int open[2 * kMaxWindows] = {};
    int close[2 * kMaxWindows] = {};
    std::vector<int> heap_open, heap_close;
    const int* opens() const { return heap_open.empty() ? open : heap_open.data(); }
    const int* closes() const { return heap_close.empty() ? close : heap_close.data(); }
    bool parse_many(const std::string& session);
};

/// Parse "HHMM-HHMM,HHMM-HHMM[,...][:days]". False for a session without
/// breaks (one window, ""/"24x7"), a clock that is not HHMM (HH <= 24,
/// MM <= 59, 2400 only as an end), or any other character. Past the inline
/// capacity, parsing uses heap scratch; false keeps first-window arithmetic,
/// which is exact for a single window.
bool parse_session_breaks(const std::string& session, SessionDaySchedule& out) {
    out = SessionDaySchedule{};
    if (session.find(',') == std::string::npos) return false;
    constexpr int kMax = SessionDaySchedule::kMaxWindows;
    int starts[kMax];
    int ends[kMax];
    int declared = 0;
    std::size_t at = 0;
    const std::size_t n = session.size();
    const auto clock = [&](int& minutes) {
        if (at + 4 > n) return false;
        int value = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            const char c = session[at + k];
            if (c < '0' || c > '9') return false;
            value = value * 10 + (c - '0');
        }
        at += 4;
        const int hh = value / 100;
        const int mm = value % 100;
        if (hh > 24 || mm > 59 || (hh == 24 && mm != 0)) return false;
        minutes = hh * 60 + mm;
        return true;
    };
    for (;;) {
        if (declared == kMax) return at < n && out.parse_many(session);
        int start = 0;
        int end = 0;
        if (!clock(start) || start >= 1440 || at >= n || session[at] != '-') return false;
        ++at;
        if (!clock(end)) return false;
        starts[declared] = start;
        ends[declared] = end;
        ++declared;
        if (at == n || session[at] == ':') break;
        if (session[at] != ',') return false;
        ++at;
    }
    if (declared < 2) return false;
    int opens[2 * kMax];
    int closes[2 * kMax];
    int pieces = 0;
    for (int i = 0; i < declared; ++i) {
        const int open = ((starts[i] - starts[0]) % 1440 + 1440) % 1440;
        int length = ends[i] - starts[i];
        if (length <= 0) length += 1440;
        if (open + length <= 1440) {
            opens[pieces] = open;
            closes[pieces++] = open + length;
        } else {
            opens[pieces] = open;
            closes[pieces++] = 1440;
            opens[pieces] = 0;
            closes[pieces++] = open + length - 1440;
        }
    }
    for (int i = 1; i < pieces; ++i) {
        const int open = opens[i];
        const int close = closes[i];
        int j = i;
        for (; j > 0 && opens[j - 1] > open; --j) {
            opens[j] = opens[j - 1];
            closes[j] = closes[j - 1];
        }
        opens[j] = open;
        closes[j] = close;
    }
    for (int i = 0; i < pieces; ++i) {
        if (out.count > 0 && opens[i] <= out.close[out.count - 1]) {
            out.close[out.count - 1] = std::max(out.close[out.count - 1], closes[i]);
            continue;
        }
        out.open[out.count] = opens[i];
        out.close[out.count] = closes[i];
        ++out.count;
    }
    return true;
}

}  // namespace

/// Minutes from symbol-local midnight to the session day's CLOSE
/// ("0930-1600..." -> 960; "0900-1130,1230-1500" -> 900, its last window's).
/// Returns -1 when the session is none/24x7/wrapped (a single window with
/// end<=start, a day with breaks that closes past midnight), in which case
/// eager session-close completion is unavailable and callers fall back to the
/// next-bar-crossing rule.
static int session_close_offset_minutes(const std::string& session) {
    if (session.empty() || session == "24x7") return -1;
    SessionDaySchedule breaks;
    if (parse_session_breaks(session, breaks)) {
        const int close = session_open_offset_minutes(session) + breaks.closes()[breaks.count - 1];
        return close <= 1440 ? close : -1;
    }
    int values[2] = {-1, -1};
    int idx = 0, digits = 0, value = 0;
    for (char c : session) {
        if (c >= '0' && c <= '9') {
            value = value * 10 + (c - '0');
            if (++digits == 4) {
                if (idx < 2) values[idx] = value;
                ++idx;
                digits = 0;
                value = 0;
                if (idx > 2) break;
            }
        } else if (digits > 0) {
            digits = 0; value = 0;
        }
        if (idx >= 2) break;
    }
    if (values[0] < 0 || values[1] < 0) return -1;
    int start = (values[0] / 100) * 60 + (values[0] % 100);
    int end = (values[1] / 100) * 60 + (values[1] % 100);
    if (end <= start) return -1;  // wrapped/overnight window: no eager rule
    return end;
}

static const std::string& anchor_utc() {
    static const std::string s = "UTC";
    return s;
}
static const std::string& empty_session() {
    static const std::string s;
    return s;
}

/// Epoch day (days since 1970-01-01) of a proleptic-Gregorian civil date
/// (native_calendar::native_civil_days; m is 1-based).
static long days_from_civil(int y, int m, int d) {
    return static_cast<long>(native_calendar::native_civil_days(y, m, d));
}

// ─── Session-day anchors (shared by security keys, VWAP, tf_change, time()) ──

static int64_t floor_div_day(int64_t ms) {
    int64_t d = ms / kMsPerDay;
    if (ms < 0 && ms % kMsPerDay != 0) --d;
    return d;
}

/// Length of the first session window in minutes: 0930-1600 -> 390,
/// 1700-1700 -> 1440 (wraps midnight), 24x7/empty -> 1440.
static int first_window_length_minutes(const std::string& session) {
    if (session.empty() || session == "24x7") return 1440;
    int values[2] = {-1, -1};
    int idx = 0, digits = 0, value = 0;
    for (char c : session) {
        if (c >= '0' && c <= '9') {
            value = value * 10 + (c - '0');
            if (++digits == 4) {
                if (idx < 2) values[idx] = value;
                ++idx;
                digits = 0;
                value = 0;
            }
        } else if (digits > 0) {
            digits = 0; value = 0;
        }
        if (idx >= 2) break;
    }
    if (values[0] < 0 || values[1] < 0) return 1440;
    int start = (values[0] / 100) * 60 + (values[0] % 100);
    int end = (values[1] / 100) * 60 + (values[1] % 100);
    int len = end - start;
    if (len <= 0) len += 1440;   // wraps midnight (1700-1700, 1800-1700)
    return len;
}

/// Length of the session DAY in minutes, from its open to its close: the
/// single window's length (0930-1600 -> 390, 1700-1700 -> 1440, 24x7/empty
/// -> 1440), and from the first window's open to the last window's close for a
/// session with breaks (0900-1130,1230-1500 -> 360, not the first window's
/// 150). With a window grid, measure to the selected leg's close instead
/// and return the two opens that bound its grid.
static int session_length_minutes(const std::string& session, int64_t into,
                                  SessionGridWindow* grid_window) {
    SessionDaySchedule breaks;
    if (parse_session_breaks(session, breaks)) {
        if (grid_window != nullptr) {
            int window_index = 0;
            while (window_index + 1 < breaks.count &&
                   breaks.opens()[window_index + 1] * int64_t{60000} <= into)
                ++window_index;
            grid_window->open_minute = breaks.opens()[window_index];
            if (window_index + 1 < breaks.count)
                grid_window->next_open_minute = breaks.opens()[window_index + 1];
            return breaks.closes()[window_index];
        }
        return breaks.closes()[breaks.count - 1];
    }
    return first_window_length_minutes(session);
}

/// Days from a session-day's nominal OPEN date to its TradingView trading
/// date: the local date the session closes on (last instant before the
/// close). 1700-1700 -> +1 (the Sunday-17:00 open is Monday's bar);
/// 0930-1600, 0000-0000 and 24x7 -> 0.
int internal::session_trading_date_shift_days(const std::string& session) {
    const int start = session_open_offset_minutes(session);
    const int len = session_length_minutes(session);
    return (start + len - 1) / 1440;
}

/// Wall-clock instant (UTC-encoded local time) at which session-day `d`
/// opens: d * day + session open. Pure integer math on the exchange clock.
static int64_t session_day_open_nominal_ms(int64_t d, const std::string& session) {
    return d * kMsPerDay
         + static_cast<int64_t>(session_open_offset_minutes(session)) * 60000;
}

/// Real epoch of a session boundary (UTC-encoded local time, minute-aligned).
static int64_t nominal_to_real_ms(int64_t nominal, const std::string& tz) {
    return session_wall_minute_ms(nominal / 60000, tz);
}

/// Real epoch of session-day `d`'s OPEN: the first traded instant.
static int64_t session_day_open_real_ms(int64_t d, const std::string& tz,
                                        const std::string& session) {
    return session_wall_minute_ms(d * 1440 + session_open_offset_minutes(session), tz);
}

/// Real epoch of session-day `d`'s DAY STAMP: where the symbol's D bar
/// opens (session_day_stamp_offset_minutes) -- the session open everywhere
/// but 1800-1700, whose bar is stamped 17:00 ET an hour before it trades.
static int64_t session_day_stamp_real_ms(int64_t d, const std::string& tz,
                                         const std::string& session) {
    return session_wall_minute_ms(d * 1440 + session_day_stamp_offset_minutes(session), tz);
}

// ─── Native daily partition (chart-level; see timeframe.hpp) ──────────────────

namespace {

/// The active partition when it keys the very clock a caller asks about:
/// tz and session equal to the partition's (the chart symbol's), so another
/// symbol's request.security clock, and every run without an installed
/// partition, read the nominal rules. The active partition is the calling
/// thread's (internal::runtime_ambient).
const NativeDayPartition* matching_day_partition(const std::string& tz,
                                                 const std::string& session) {
    const NativeDayPartition* p = internal::runtime_ambient().day_partition;
    if (p == nullptr || p->stamps.empty() || p->tz != tz || p->session != session) {
        return nullptr;
    }
    return p;
}

/// The nominal session-day ordinal: floor of the intraday clock's day.
int64_t session_day_index_nominal(int64_t ms, const std::string& tz,
                                  const std::string& session) {
    return floor_div_day(intraday_clock_ms(ms, tz, session));
}

const std::vector<int64_t>* chart_late_day_opens(const std::string& tz,
                                                 const std::string& session) {
    const NativeDayPartition* p = internal::runtime_ambient().day_partition;
    if (p == nullptr || p->late_opens.empty() || p->tz != tz || p->session != session) {
        return nullptr;
    }
    return &p->late_opens;
}

}  // namespace

static int64_t session_day_close_real_ms(int64_t d, const std::string& tz, const std::string& session);
static int64_t calendar_session_day(int64_t ms, const std::string& tz, const std::string& session);

std::vector<int64_t> native_late_day_opens(const std::string& tz,
                                           const std::string& session,
                                           const std::vector<int64_t>& stamps,
                                           const Bar* input_bars, int n_input) {
    std::vector<int64_t> late;
    if (input_bars == nullptr || n_input < 0) n_input = 0;
    // Both sequences are sorted, and a stamp's session-day stamp never
    // decreases along the stamps, so one pass over the input bars serves
    // every stamp.
    int j = 0;
    int64_t prev = 0;
    for (std::size_t k = 0; k < stamps.size(); ++k) {
        const int64_t stamp = stamps[k];
        if (k > 0 && stamp <= prev) return {};
        prev = stamp;
        const int64_t day = session_day_index_nominal(stamp, tz, session);
        const int64_t day_stamp = session_day_stamp_real_ms(day, tz, session);
        // Inside the session-day's scheduled hours only: a stamp at or after
        // its close dates no late open the template could hold (a venue that
        // dates its daily bars at midnight or at the close).
        if (stamp <= day_stamp || stamp >= session_day_close_real_ms(day, tz, session)) {
            continue;
        }
        while (j < n_input && input_bars[j].timestamp < day_stamp) ++j;
        // An input bar between the day stamp and the native stamp traded
        // before the stamp: the day did not open there.
        if (j < n_input && input_bars[j].timestamp < stamp) continue;
        late.push_back(stamp);
    }
    return late;
}

int native_day_partition_index(const NativeDayPartition& p, int64_t ms) {
    const auto it = std::upper_bound(p.stamps.begin(), p.stamps.end(), ms);
    if (it == p.stamps.begin()) return -1;
    if (it == p.stamps.end() && ms >= p.last_bound) return -1;
    return static_cast<int>(it - p.stamps.begin()) - 1;
}

const NativeDayPartition* set_active_native_day_partition(const NativeDayPartition* p) {
    internal::RuntimeAmbient& ambient = internal::runtime_ambient();
    const NativeDayPartition* prev = ambient.day_partition;
    ambient.day_partition = internal::active_day_partition_value(p);
    return prev;
}

const NativeDayPartition* active_native_day_partition() {
    return internal::runtime_ambient().day_partition;
}

namespace internal {
int64_t session_trading_day_index(int64_t ms, const std::string& tz,
                                  const std::string& session) {
    return session_day_index_nominal(ms, tz, session);
}
} // namespace internal

// An overnight day can start several civil dates before its final window.
// Use its interval open for both grouping and labelling the unstamped series.
static std::optional<int64_t> masked_overnight_day_open(int64_t ms, const std::string& tz,
                                                        const std::string& session) {
    const auto* calendar = native_calendar::window_mask_calendar(session, tz);
    if (!calendar || !native_calendar::extends_past_midnight(*calendar)) return std::nullopt;
    static const auto daily = *native_calendar::parse_timeframe("D");
    auto& memo = native_calendar::window_calendar_memo(*calendar);
    if (const auto interval = native_calendar::interval_containing(*calendar, daily, ms, memo))
        return interval->open_ms;
    return std::nullopt;
}

static int64_t partition_day_index(int64_t ms, const std::string& tz,
                                   const std::string& session, bool use_interval_open) {
    // Under the chart's native daily partition the ordinal is the period's
    // TRADE day -- the session-day of its last chart bar -- so the merged
    // Memorial-Day bar (Sun 17:00 CT through Tue 16:00) is one day for
    // ta.vwap's anchor and the D/W/M keys, and a period's ordinal equals the
    // nominal one wherever the two calendars agree.
    if (const NativeDayPartition* p = matching_day_partition(tz, session)) {
        const int k = native_day_partition_index(*p, ms);
        if (k >= 0) return p->trade_day[static_cast<std::size_t>(k)];
    }
    if (use_interval_open) {
        if (const auto open = masked_overnight_day_open(ms, tz, session))
            return session_day_index_nominal(*open, tz, session);
    }
    return session_day_index_nominal(ms, tz, session);
}

int64_t session_day_index(int64_t ms, const std::string& tz,
                          const std::string& session) {
    return partition_day_index(ms, tz, session, true);
}

/// Epoch day (days since 1970-01-01) of the first session-day of the
/// D/W/M period containing session-day `d`.
static int64_t session_period_first_day(int64_t d, const std::string& session,
                                        CalendarPeriod period) {
    if (period == CalendarPeriod::DAY || period == CalendarPeriod::NONE) return d;
    const int shift = internal::session_trading_date_shift_days(session);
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

static int64_t period_open_ms(int64_t ms, const std::string& tz, const std::string& session,
                              CalendarPeriod period, bool use_interval_open) {
    if (period == CalendarPeriod::NONE) return ms;
    if (const auto group = internal::TradingPeriod::at(ms, tz, session, period)) return group->open;
    if (period == CalendarPeriod::DAY) {
        if (const NativeDayPartition* p = matching_day_partition(tz, session)) {
            const int k = native_day_partition_index(*p, ms);
            if (k >= 0) return p->stamps[static_cast<std::size_t>(k)];
        }
        if (use_interval_open) {
            if (const auto open = masked_overnight_day_open(ms, tz, session)) return *open;
        }
    }
    // The period's bar opens where its first session-day's D bar does: the
    // day stamp (the session open on every session but 1800-1700).
    const int64_t d = calendar_session_day(ms, tz, session);
    return session_day_stamp_real_ms(session_period_first_day(d, session, period),
                                     tz, session);
}

int64_t session_period_open_ms(int64_t ms, const std::string& tz,
                               const std::string& session,
                               CalendarPeriod period) {
    return period_open_ms(ms, tz, session, period, true);
}

int64_t internal::session_day_stamp_open_ms(int64_t ms, const std::string& tz,
                                            const std::string& session) {
    return period_open_ms(ms, tz, session, CalendarPeriod::DAY, false);
}

/// Epoch day of the first session-day of the W/M period FOLLOWING the one
/// that contains session-day `d`.
static int64_t session_period_next_first_day(int64_t d, const std::string& session,
                                             CalendarPeriod period) {
    const int64_t first = session_period_first_day(d, session, period);
    if (period == CalendarPeriod::WEEK) return first + 7;
    // First session-day of the NEXT month: step a trading date into the
    // following month and re-anchor.
    const int shift = internal::session_trading_date_shift_days(session);
    const int64_t td = first + shift;
    time_t secs = static_cast<time_t>(td * kSecPerDay);
    struct tm g {};
    gmtime_r(&secs, &g);
    int y = g.tm_year + 1900, m = g.tm_mon + 2;   // next month, 1-based
    if (m > 12) { m = 1; ++y; }
    return days_from_civil(y, m, 1) - shift;
}

/// Exclusive close (real epoch ms) of session-day `d`: its open plus the
/// session length (16:00 ET on equities, the next 17:00 ET on forex).
static int64_t session_day_close_real_ms(int64_t d, const std::string& tz,
                                         const std::string& session) {
    return session_wall_minute_ms(d * 1440 + session_open_offset_minutes(session)
                                 + session_length_minutes(session), tz);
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
            week_open = std::min(stamp, session_day_stamp_real_ms(week, p.tz, p.session));
            month_open = std::min(stamp, session_day_stamp_real_ms(month, p.tz, p.session));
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
                                const std::vector<int64_t>& stamps,
                                const Bar* input_bars, int n_input, const std::string& scratch_directory) {
    return build_native_day_partition(out, tz, session, stamps, input_bars,
                                      n_input, detail::kFeedProjectionCacheBytes, scratch_directory);
}

int64_t calendar_trade_instant(const std::vector<std::pair<int64_t, int64_t>>& days,
                               int64_t stamp, int64_t fallback) {
    for (const auto& day : days) {
        if (day.second > stamp) return day.second - 1;
    }
    return fallback;
}

int64_t session_close_date(int64_t close, const std::string& tz) {
    return floor_div_day(calendar_clock_ms(close - 1, tz, true));
}

const SessionDates::value_type* dated_session(const SessionDates& dates, int64_t ms) {
    const auto day = std::upper_bound(dates.begin(), dates.end(), ms,
        [](int64_t t, const auto& row) { return t < row.second; });
    return day != dates.end() && day->first <= ms ? &*day : nullptr;
}

std::optional<SessionPeriod> dated_period(const SessionDates& dates, int64_t ms,
        const native_calendar::Timeframe& tf, const std::string& tz, const std::string& session) {
    const auto* day = dated_session(dates, ms);
    if (!day) return std::nullopt;
    if (tf.is_fixed()) {
        const auto width = internal::tf_to_clock_seconds(tf.literal());
        const auto cell = intraday_bucket(ms, width, tz, session, chart_late_day_opens(tz, session),
                                          ms, false, day);
        return SessionPeriod{cell.open_ms, cell.session_end_ms()};
    }
    // Counted days start with the year's first scheduled date. Count roster
    // rows, including dates with no price. A roster beginning midyear has
    // no count phase for that year; keep the run's supplied partition there.
    if (tf.unit() == native_calendar::TimeframeUnit::Day) {
        if (tf.count() == 1) return SessionPeriod{day->first, day->second};
        const auto ordinal = session_close_date(day->second, tz);
        const auto year = native_calendar::native_civil_date(ordinal).year;
        const auto start = native_calendar::native_civil_days(year, 1, 1);
        if (session_close_date(dates.front().second, tz) > start)
            return std::nullopt;
        const auto in_year = std::lower_bound(dates.begin(), dates.end(), start,
            [&](const auto& row, int64_t d) { return session_close_date(row.second, tz) < d; });
        const auto offset = day - &*in_year;
        const auto first = in_year + offset - offset % tf.count();
        const auto next_year = native_calendar::native_civil_days(year + 1, 1, 1);
        const auto after_year = std::lower_bound(first, dates.end(), next_year,
            [&](const auto& row, int64_t d) { return session_close_date(row.second, tz) < d; });
        const auto remaining = after_year - first;
        if (remaining < tf.count() && after_year == dates.end()) return std::nullopt;
        const auto last = first + std::min<std::ptrdiff_t>(remaining, tf.count()) - 1;
        return SessionPeriod{first->first, last->second};
    }
    // Use the same trading dates as the chart and time_tradingday. A served
    // daily feed owns the dates it covers; the roster supplies the rest.
    const auto group = internal::TradingPeriod::at(ms, tz, session,
        calendar_period_for(tf.literal()), tf.count(), &dates);
    if (!group || !group->last_close) return std::nullopt;
    return SessionPeriod{group->open, *group->last_close};
}

bool build_native_day_partition(NativeDayPartition& out,
                                const std::string& tz,
                                const std::string& session,
                                const std::vector<int64_t>& stamps,
                                const Bar* input_bars, int n_input,
                                std::size_t projection_cache_bytes,
                                const std::string& scratch_directory,
                                const std::vector<std::pair<int64_t, int64_t>>& days) {
    out = NativeDayPartition{};
    if (stamps.empty()) return false;
    for (std::size_t k = 1; k < stamps.size(); ++k) {
        if (stamps[k] <= stamps[k - 1]) return false;
    }
    if (input_bars == nullptr || n_input < 0) n_input = 0;
    NativeDayPartition p;
    p.tz = tz;
    p.session = session;
    p.stamps = stamps;
    // The last native bar reaches at least its own nominal session-day; a
    // later input bar has no stamp to prove more and keeps the nominal
    // calendar (TimeframeAggregator::set_native_periods' last bound).
    p.last_bound = session_day_close_real_ms(
        session_day_index_nominal(stamps.back(), tz, session), tz, session);
    const std::size_t n = stamps.size();
    // Trade instants in one merge pass: the last input bar before the next
    // stamp (before the last bound for the last stamp), the stamp itself
    // when no input bar lies in the period.
    int j = 0;
    project_day_partition(p, [&](std::size_t k) {
        const int64_t stamp = stamps[k];
        const int64_t next = (k + 1 < n) ? stamps[k + 1] : p.last_bound;
        int64_t last_in_period = stamp;
        while (j < n_input && input_bars[j].timestamp < next) {
            if (input_bars[j].timestamp >= stamp) {
                last_in_period = input_bars[j].timestamp;
            }
            ++j;
        }
        // The last stamp has no next stamp to end its day: a given calendar
        // dates it by the listed day holding it, so a night window before a
        // non-trading day is the next trading day's.
        if (k + 1 == n && !days.empty())
            last_in_period = calendar_trade_instant(days, stamp, last_in_period);
        return session_day_index_nominal(last_in_period, tz, session);
    }, projection_cache_bytes, scratch_directory);
    p.late_opens = native_late_day_opens(tz, session, p.stamps, input_bars, n_input);
    out = std::move(p);
    return true;
}

void internal::build_calendar_day_partition(
    NativeDayPartition& out, const std::string& tz, const std::string& session,
    const std::vector<std::pair<int64_t, int64_t>>& days,
    std::size_t projection_cache_bytes, const std::string& scratch_directory) {
    out = NativeDayPartition{};
    NativeDayPartition p;
    p.tz = tz;
    p.session = session;
    p.stamps.reserve(days.size());
    for (const auto& day : days) p.stamps.push_back(day.first);
    p.last_bound = days.back().second;
    const int shift = internal::session_trading_date_shift_days(session);
    project_day_partition(p, [&](std::size_t k) {
        // Use the date of the day's last instant on the local clock. The
        // partition stores session ordinals, so undo their trading date shift.
        return session_close_date(days[k].second, tz) - shift;
    }, projection_cache_bytes, scratch_directory);
    out = std::move(p);
}

int64_t session_covered_instant_ms(int64_t ms, const std::string& tz,
                                   const std::string& session) {
    const int64_t d = calendar_session_day(ms, tz, session);
    // Before the session-day's open -- the 17:00-18:00 ET hour between the
    // 1800-1700 day stamp and its session open, where OANDA stamps the daily
    // bar: the stamp covers the session about to open.
    const int64_t open = session_day_open_real_ms(d, tz, session);
    if (ms < open) return open;
    // Inside the session-day (before its exclusive close): covered as-is.
    // ""/24x7 sessions close exactly at the next open, so the gap is empty
    // and every timestamp takes this branch.
    if (ms < session_day_close_real_ms(d, tz, session)) return ms;
    // In the gap after the close: the stamp covers the next session.
    return session_day_open_real_ms(d + 1, tz, session);
}

int64_t session_period_close_ms(int64_t ms, const std::string& tz,
                                const std::string& session,
                                CalendarPeriod period) {
    if (period == CalendarPeriod::NONE) return ms;
    if (const auto group = internal::TradingPeriod::at(ms, tz, session, period); group && group->next_open)
        return *group->next_open;
    const int64_t d = calendar_session_day(ms, tz, session);
    if (period == CalendarPeriod::DAY) return session_day_close_real_ms(d, tz, session);
    // W/M close on the next period's first D bar open -- its day stamp.
    return session_day_stamp_real_ms(session_period_next_first_day(d, session, period),
                                     tz, session);
}

/// True when the run declares a real exchange session (equities RTH, forex
/// 1700-1700). ""/"24x7" feeds anchor nothing and keep every integer fast
/// path — the corpus regime must stay bit-identical.
static bool has_trading_session(const std::string& session) {
    return !session.empty() && session != "24x7";
}

/// Exclusive close (real epoch ms) of the LAST TRADED session-day of the
/// D/W/M period containing `ms`. TradingView finalizes a D/W/M bar on the
/// last chart bar that belongs to it, and on exchange-calendar symbols the
/// period's last calendar day is frequently not a trading day: an equity
/// week ends Friday 16:00 (Saturday holds no session), a month closing on a
/// weekend ends on its last Friday, and the forex week's Friday-17:00-ET
/// open (Saturday trading date) never trades, so the week ends Friday
/// 17:00 ET. Weekend TRADING dates (Sat/Sun) are skipped; exchange
/// holidays are not modelled (the period then completes lazily on the next
/// period's first bar, exactly as before).
int64_t session_period_last_traded_close_ms(int64_t ms, const std::string& tz,
                                            const std::string& session,
                                            CalendarPeriod period) {
    if (period == CalendarPeriod::NONE) return ms;
    if (const auto group = internal::TradingPeriod::at(ms, tz, session, period); group && group->last_close)
        return *group->last_close;
    // ""/"24x7" markets trade every calendar day: nothing to skip.
    if (!has_trading_session(session)) return session_period_close_ms(ms, tz, session, period);
    const int64_t d = calendar_session_day(ms, tz, session);
    if (period == CalendarPeriod::DAY) return session_day_close_real_ms(d, tz, session);
    const int shift = internal::session_trading_date_shift_days(session);
    int64_t last = session_period_next_first_day(d, session, period) - 1;
    const auto* schedule = session.find(':') != session.npos
        ? native_calendar::kept_calendar(session, tz) : nullptr;
    for (int guard = 0; guard < 7; ++guard) {
        const int64_t td = last + shift;                          // trading date
        const int wday = static_cast<int>(((td + 4) % 7 + 7) % 7);   // 0=Sun..6=Sat
        if (schedule ? (schedule->day_mask() & (1u << (wday + 1))) != 0
                     : wday != 0 && wday != 6) break;
        --last;
    }
    return session_day_close_real_ms(last, tz, session);
}

/// Exclusive close (real epoch ms) of the session WINDOW that holds `ms`, where an intraday bucket
/// that ends at `bucket_end_ms` is clipped: the session-day's close for a session without breaks
/// and for the day's last window; the break that ends an earlier window otherwise -- 11:30 for a
/// 10:45 bar of 0900-1130,1230-1500, and 15:00 for its 12:45 bar. A break the bucket trades past
/// does not clip it: in that session's "240" 09:00 bucket, which ends at 13:00, the 10:45 bar
/// reads 15:00 as well. If a known successor is at or beyond the bucket's end, no further input
/// can join it, so every break ahead clips it. A bar inside a break reads the break it
/// follows, as a bar after the day's close reads that close.
static int64_t session_window_close_ms(int64_t ms, const std::string& tz,
                                       const std::string& session, int64_t bucket_end_ms,
                                       std::optional<int64_t> next_input_ms) {
    const int64_t day_close =
        session_period_last_traded_close_ms(ms, tz, session, CalendarPeriod::DAY);
    SessionDaySchedule breaks;
    if (!parse_session_breaks(session, breaks) || breaks.count < 2) return day_close;
    const int64_t origin =
        session_day_open_nominal_ms(session_day_index_nominal(ms, tz, session), session);
    const int64_t at = calendar_clock_ms(ms, tz) - origin;
    const bool last_input = next_input_ms && *next_input_ms >= bucket_end_ms;
    for (int i = 0; i + 1 < breaks.count; ++i) {
        const int64_t reopen = origin + static_cast<int64_t>(breaks.opens()[i + 1]) * 60000;
        if (at < reopen - origin && (nominal_to_real_ms(reopen, tz) >= bucket_end_ms || last_input))
            return nominal_to_real_ms(
                origin + static_cast<int64_t>(breaks.closes()[i]) * 60000, tz);
    }
    return day_close;
}

/// Period key for D/W/M attribution by SESSION-DAY: every bar belongs to the
/// session that contains it, and that session belongs to the calendar period
/// of its TRADING date (see session_trading_date_shift_days). Forex weeks
/// therefore start at the weekend-open session (TV's Sun-17:00-ET week) and
/// forex months at the session closing on the 1st, while equity/24x7 feeds —
/// whose sessions open and close on one local date — resolve exactly as
/// before (weeks stay Monday-partitioned over traded days; months unchanged).
int64_t internal::session_period_key(int64_t ms, const std::string& tz, const std::string& session,
                                     CalendarPeriod period) {
    if (const auto group = internal::TradingPeriod::at(ms, tz, session, period)) return group->first_date;
    return session_period_first_day(calendar_session_day(ms, tz, session), session, period)
        + internal::session_trading_date_shift_days(session);
}
static int64_t calendar_key_clock_ms(int64_t ms, const std::string& tz, const std::string& session);

// The PF_SEC_TRACE diagnostic switch (stderr traces of the calendar
// aggregator's boundary and completion decisions), read from the environment
// once per process, on first use. Both readers run on the per-bar path of
// every calendar bucket, and the switch is a process-start setting, so no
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
    // Calendar periods split on the SESSION-DAY clock: TradingView's forex
    // daily candle runs 17:00-ET -> 17:00-ET, so the day key must advance at
    // the session open, not at symbol-local midnight (equities coincide,
    // which is why an AAPL-only probe cannot discriminate this).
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
            // Under the chart's native daily partition two instants share a
            // D period exactly when their partitioned ordinals agree (the
            // Mon 05-26 17:00 CT reopen stays in Sunday's stamp); an instant
            // the partition does not hold keeps its nominal ordinal, which a
            // held period's trade day never repeats.
            if (const NativeDayPartition* p = matching_day_partition(tz, session)) {
                if (native_day_partition_index(*p, prev_ms) >= 0
                    || native_day_partition_index(*p, curr_ms) >= 0) {
                    return session_day_index(prev_ms, tz, session)
                           != session_day_index(curr_ms, tz, session);
                }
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
    if (prev_ms == 0 || curr_ms == 0) return false;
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
    const std::vector<int64_t>* late_opens = chart_late_day_opens(tz, session);
    return intraday_bucket(prev_ms, secs, tz, session, late_opens, prev_ms).key !=
           intraday_bucket(curr_ms, secs, tz, session, late_opens, curr_ms).key;
}

// ─── TimeframeAggregator ───────────────────────────────────────────────────────

TimeframeAggregator::TimeframeAggregator()
    : mode_(Mode::PASSTHROUGH), ratio_(1) {}

TimeframeAggregator::TimeframeAggregator(int ratio)
    : mode_(Mode::RATIO), ratio_(ratio < 1 ? 1 : ratio) {}

TimeframeAggregator::TimeframeAggregator(const std::string& target_tf,
                                         const std::string& input_tf) {
    CalendarPeriod target_period = calendar_period_for(target_tf);

    if (target_period != CalendarPeriod::NONE) {
        // Calendar-based aggregation (D, W, M targets, or ratio targets
        // that also have calendar semantics like daily from intraday).
        mode_ = Mode::CALENDAR;
        cal_period_ = target_period;
        if (cal_period_ == CalendarPeriod::WEEK && target_tf.size() > 1)
            ratio_ = std::max(1, timeframe_count(target_tf));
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
    : TimeframeAggregator(target_tf, input_tf) {
    anchor_tz_ = tz.empty() ? "UTC" : tz;
    anchor_session_ = session;
    if (cal_period_ == CalendarPeriod::DAY) {
        if (const auto* cal = native_calendar::window_mask_calendar(anchor_session_, anchor_tz_))
            (void)native_calendar::window_calendar_memo(*cal);
    }
}

void TimeframeAggregator::reset_current(const Bar& bar) {
    current_bar_ = bar;
    observed_first_ms_ = bar.timestamp;
    sub_bar_count_ = 1;
    current_bar_.timestamp = bar_label_ms(bar.timestamp);
    current_emitted_complete_ = false;
}

void TimeframeAggregator::merge_into_current(const Bar& bar) {
    // open stays from the first bar, timestamp stays from first bar
    if (bar.high > current_bar_.high) current_bar_.high = bar.high;
    if (bar.low < current_bar_.low)   current_bar_.low = bar.low;
    current_bar_.close = bar.close;
    current_bar_.volume += bar.volume;
    ++sub_bar_count_;
}

bool TimeframeAggregator::supports_fixed_completion() const {
    return mode_ == Mode::RATIO && input_seconds_ > 0
        && target_seconds_ > input_seconds_;
}

void TimeframeAggregator::observe_fixed(
        FixedPeriodClock& clock, const Bar& bar) const {
    if (!supports_fixed_completion() || !clock.cursor_ms) return;
    const auto prefix = clock.observed_count > 0
        ? clock.observed.timestamp : bar.timestamp;
    const auto pending = intraday_bucket(*clock.cursor_ms, target_seconds_,
        anchor_tz_, anchor_session_, &native_late_opens_, prefix);
    const auto incoming = intraday_bucket(bar.timestamp, target_seconds_,
        anchor_tz_, anchor_session_, &native_late_opens_, prefix);
    if (incoming.key != pending.key) return;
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

// Only zero means the caller supplied no successor or no chart close.
static std::optional<int64_t> known_timestamp(int64_t ms) {
    return ms == 0 ? std::nullopt : std::optional<int64_t>{ms};
}

std::optional<AggregatedBar> TimeframeAggregator::next_fixed_completion(
        FixedPeriodClock& clock, int64_t horizon_ms,
        int64_t input_ms, int64_t next_input) const {
    return next_fixed_completion(clock, horizon_ms, input_ms, next_input, nullptr);
}

std::optional<AggregatedBar> TimeframeAggregator::next_fixed_completion(
        FixedPeriodClock& clock, int64_t horizon_ms,
        int64_t input_ms, int64_t next_input, const SessionDates* dates) const {
    const auto next_input_ms = known_timestamp(next_input);
    if (!supports_fixed_completion() || !clock.cursor_ms) return std::nullopt;
    while (*clock.cursor_ms < horizon_ms) {
        const auto cursor = *clock.cursor_ms;
        if (clock.observed_count == 0 && has_trading_session(anchor_session_)) {
            auto next_open = session_covered_instant_ms(cursor, anchor_tz_, anchor_session_);
            SessionDaySchedule windows;
            if (next_open == cursor && parse_session_breaks(anchor_session_, windows)) {
                const auto origin = session_day_open_nominal_ms(
                    session_day_index_nominal(cursor, anchor_tz_, anchor_session_),
                    anchor_session_);
                const auto at = calendar_clock_ms(cursor, anchor_tz_) - origin;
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
        const auto bucket = intraday_bucket(cursor, target_seconds_,
            anchor_tz_, anchor_session_, &native_late_opens_, prefix, false, day);
        const auto session_end = bucket.session_end_ms();
        auto close = session_end;
        if (target_seconds_ < kSecPerDay && has_trading_session(anchor_session_)
            && (!day || anchor_session_.find(',') != anchor_session_.npos))
            close = std::min(close, session_window_close_ms(cursor, anchor_tz_, anchor_session_,
                                                           close, next_input_ms));
        if (day) close = std::min(close, day->second);
        if (close <= cursor) return std::nullopt;
        if (close > horizon_ms) {
            // Exchange early close: feed_ratio_mode's rule for a merged bucket
            // and for a singleton, on this clock. The accepted input the
            // horizon closes was observed into this bucket, and its accepted
            // successor opens a later session-day: that input was the
            // session-day's last, so the bucket ends with it, at the horizon,
            // not at a nominal close the session never reached. Everything
            // else keeps waiting: an OTC stream
            // (set_early_close_completes(false)), an unknown successor, a
            // successor of the same session-day (a hole is not a close), and a
            // bucket that input was not observed into.
            const bool session_final = !day && clock.observed_count > 0
                && early_close_completes_ && target_seconds_ < kSecPerDay
                && has_trading_session(anchor_session_)
                && input_ms < horizon_ms && next_input_ms && *next_input_ms > input_ms
                && !(intraday_bucket(input_ms, target_seconds_, anchor_tz_, anchor_session_,
                                     &native_late_opens_, prefix).key != bucket.key)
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
// ``feed()`` populates from its own (private) members. ``feed_reset_current``
// / ``feed_merge_into_current`` mirror the private member-method versions
// above; the duplication is local and trivial (3-5 lines each).

namespace {

// Session-day bounds of an nW bucket. Week zero starts on the trading
// date Monday 1969-12-29, including for sessions that open the prior day.
struct WeekGroup {
    int64_t first_day;
    int64_t next_day;
};

WeekGroup week_group(int64_t ms, const std::string& tz, const std::string& session,
                     int weeks) {
    const int64_t day = partition_day_index(ms, tz, session, false);
    const int64_t width = static_cast<int64_t>(weeks) * 7;
    const int64_t offset = day + internal::session_trading_date_shift_days(session) + 3;
    const int64_t first = day - (offset % width + width) % width;
    return {first, first + width};
}

struct FeedState {
    Bar& current_bar;
    int64_t& observed_first_ms;
    int& sub_bar_count;
    bool& current_emitted_complete;
    Bar& last_completed_bar;
    bool& has_completed;
    const std::string* anchor_tz = nullptr;
    const std::string* anchor_session = nullptr;
    // Owner, for bar_label_ms(): the bucket a sub-bar opens is stamped with
    // its grid / session-day open, never with the sub-bar's own timestamp.
    const TimeframeAggregator* agg = nullptr;
    // RATIO: the late day opens the intraday grid starts from
    // (TimeframeAggregator::set_native_day_opens); null: none.
    const std::vector<int64_t>* late_opens = nullptr;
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
    s.current_emitted_complete = false;
}

void feed_merge_into_current(FeedState s, const Bar& bar) {
    // open stays from the first bar, timestamp stays from first bar
    if (bar.high > s.current_bar.high) s.current_bar.high = bar.high;
    if (bar.low  < s.current_bar.low)  s.current_bar.low  = bar.low;
    s.current_bar.close = bar.close;
    s.current_bar.volume += bar.volume;
    ++s.sub_bar_count;
}

AggregatedBar feed_passthrough_mode(const Bar& input_bar, FeedState s) {
    AggregatedBar result;
    result.bar = input_bar;
    result.is_complete = true;
    result.sub_bar_count = 1;
    s.last_completed_bar = input_bar;
    s.has_completed = true;
    s.current_bar = input_bar;
    s.observed_first_ms = input_bar.timestamp;
    s.sub_bar_count = 1;
    return result;
}

AggregatedBar feed_ratio_mode(const Bar& input_bar, FeedState s,
                               int ratio, int64_t target_seconds,
                               int64_t input_seconds,
                               std::optional<int64_t> next_input_ms,
                               std::optional<int64_t> calling_close_ms) {
    AggregatedBar result;
    const std::string& atz = s.anchor_tz ? *s.anchor_tz : anchor_utc();
    const std::string& asess = s.anchor_session ? *s.anchor_session : empty_session();
    const bool has_later_input = next_input_ms && *next_input_ms > input_bar.timestamp;
    const bool has_close_hint = input_seconds > 0 && calling_close_ms && has_later_input && s.agg;
    const auto leaves_bucket = [&](const IntradayBucket& bucket, int64_t ms) {
        return intraday_bucket(ms, target_seconds, atz, asess, s.late_opens, ms).key != bucket.key;
    };
    const auto reaches_end = [](const IntradayBucket& bucket, int64_t close_ms) {
        return close_ms >= bucket.end_ms;
    };
    const auto reaches_window_close = [&](int64_t end_ms) {
        const auto close = session_window_close_ms(
            input_bar.timestamp, atz, asess, end_ms, next_input_ms);
        return input_bar.timestamp + input_seconds * 1000 >=
            clip_intraday_end(input_bar.timestamp, end_ms, close);
    };
    const auto closed_by_caller = [&](const IntradayBucket& bucket) {
        return has_close_hint && reaches_end(bucket, *calling_close_ms)
            && leaves_bucket(bucket, *next_input_ms);
    };
    if (target_seconds > 0 && s.sub_bar_count > 0) {
        // Time-bucket aware ratio mode:
        // - emit completed bars at the LAST sub-bar of the bucket (count hit),
        // - still emit at boundary for sparse/irregular data (partial bucket).
        const IntradayBucket current_bucket = intraday_bucket(
            s.observed_first_ms, target_seconds, atz, asess, s.late_opens, s.observed_first_ms);
        const IntradayBucket input_bucket = intraday_bucket(
            input_bar.timestamp, target_seconds, atz, asess, s.late_opens, s.observed_first_ms);
        const bool boundary = input_bucket.key != current_bucket.key;

        if (boundary) {
            // The first input of a coarser bucket can also reach its end.
            const bool reaches_bucket_end = input_seconds > 0 && target_seconds > input_seconds
                && reaches_end(input_bucket, input_bar.timestamp + input_seconds * 1000);
            if (s.current_emitted_complete) {
                feed_reset_current(s, input_bar);
                // The incoming bar can be both the first child of a fresh HTF
                // bucket and the final chart bar of a declared session.  The
                // normal session-close check below is reached only after a
                // same-bucket merge, so this singleton shape used to remain
                // partial until the next session's first bar crossed the
                // boundary.  TradingView finalizes the clipped HTF bucket on
                // this caller. The session-close rule needs a genuinely
                // coarser fixed intraday target on a declared session.
                // A session with breaks clips at the window's close
                // (session_window_close_ms), the rule below.
                bool singleton_session_final = false;
                if (ratio > 1 && input_seconds > 0
                    && target_seconds < kSecPerDay
                    && has_trading_session(asess)) {
                    singleton_session_final = reaches_window_close(input_bucket.end_ms);
                    // Early close (round 8, family U): the session's last
                    // chart bar can also be the FIRST bar of the bucket it
                    // leaves open -- the 12:00 CT bar of a 12:15 CT
                    // CME_MINI:NQ1! early close is the whole 12:00 "60"
                    // bucket (2025-07-03, 11-28, 12-24, 2026-04-02). The
                    // nominal session close (16:00 CT) is hours away, so the
                    // singleton rule above misses it and the bucket waited
                    // for the 17:00 CT reopen -- one chart bar late, where
                    // TradingView's ta.change(time) fires on the 12:00 bar
                    // (lab tv u-lati-levels-nq15, 2026-09-05). The merged-
                    // bucket path below already completes on the next input
                    // bar opening a later session-day (early_close_completes,
                    // family P); apply the same rule to the singleton.
                    if (!singleton_session_final
                        && has_later_input
                        && (!s.agg || s.agg->early_close_completes())
                        && crosses_boundary(input_bar.timestamp, *next_input_ms,
                                            CalendarPeriod::DAY, atz, asess)) {
                        singleton_session_final = true;
                    }
                }
                const bool complete = reaches_bucket_end || singleton_session_final
                    || (ratio > 1 && closed_by_caller(input_bucket));
                if (complete) {
                    s.last_completed_bar = s.current_bar;
                    s.has_completed = true;
                    s.current_emitted_complete = true;
                }
                result.bar = s.current_bar;
                result.is_complete = complete;
                result.sub_bar_count = s.sub_bar_count;
                return result;
            }
            s.last_completed_bar = s.current_bar;
            s.has_completed = true;
            result.bar = s.last_completed_bar;
            result.is_complete = true;
            result.sub_bar_count = s.sub_bar_count;
            feed_reset_current(s, input_bar);
            result.current_reached_end = reaches_bucket_end;
            return result;
        }

        feed_merge_into_current(s, input_bar);
        // A bucket finalizes exactly once. The count rule is the gap-free
        // fast path; the two rules below catch buckets the count never
        // reaches. Guarding all of them on !current_emitted_complete keeps a
        // bucket that was finalized early (real end / session close) from
        // being emitted a second time should its count still be reached by
        // later same-bucket bars (feeds with after-close bars, a DST
        // fall-back hour on a 24x7 non-UTC clock); for a count-finalized
        // bucket the count is never matched again.
        bool complete = false;
        if (!s.current_emitted_complete) {
            // Count proves completion only for an exact ratio and a bucket
            // no wider than usual (a folded prefix can extend bucket zero).
            complete = (s.sub_bar_count == ratio && ratio * input_seconds == target_seconds
                && input_bucket.completion_end_ms - input_bucket.open_ms <= target_seconds * 1000);
            // Real-end completion (finding 467): TradingView finalizes an
            // intraday HTF bucket on the chart bar whose close reaches the
            // bucket's end, whether or not every sub-bar traded. A thin
            // bucket — the 60m 17:00-18:00 ET bucket on Dec 25 with
            // 22:00-22:03Z missing holds 56 of 60 minutes — never hits its
            // count, and waiting for the NEXT bucket's first bar (the
            // boundary test above) exposes it one chart bar late: 23:00:00Z
            // lies inside the 23:00 chart bar, not the 22:45 one whose close
            // IS the bucket end. Complete on the input bar whose end
            // (timestamp + input duration) reaches the writer's absolute
            // bucket end. For a full bucket the last sub-bar's end is the
            // bucket end, so this fires on exactly
            // the bar the count rule fires on. Daily restart also caps a
            // non-dividing width's final bucket. A bucket whose LAST sub-bar
            // is missing still completes on the boundary bar; each input bar reaches the
            // request.security aggregators before the chart aggregator (the
            // execution consumer offers it to the host's on_native_input and
            // delivers its subscription buckets before aggregating it), so
            // the chart bar whose close reaches the bucket end still sees it.
            if (!complete && input_seconds > 0) {
                complete = reaches_end(input_bucket, input_bar.timestamp + input_seconds * 1000);
            }
            // Session-close completion: the writer already caps at the
            // session-day close; retain the existing window-close control
            // for declared sessions. A session with breaks closes a window
            // at each break the same way: the "60" 11:00 bucket of
            // 0900-1130,1230-1500 is clipped at 11:30
            // and finalized on the 11:15 bar, while the buckets after the
            // 12:30 reopen run to their count, real end or the day's close
            // (session_window_close_ms; the day's own close for one window).
            // A bucket that trades on after a break is not clipped; with no input to come, it is.
            if (!complete && input_seconds > 0 && target_seconds < kSecPerDay
                && has_trading_session(asess)) {
                complete = reaches_window_close(input_bucket.completion_end_ms);
            }
            // Chart-close completion (round 8, family P): TradingView
            // finalizes an intraday HTF bucket -- and the chart timeframe's
            // own bucket -- on the chart bar whose close reaches the bucket
            // end, whatever the finer slice holds. On the split-feed path
            // the slice's last minute may not have printed (NYSE:F 1m
            // feed: the 04-17 18:00Z bar ends 18:13Z), so neither the count
            // nor the real-end rule fires and the bucket waited for the
            // next chart bar's first auxiliary bar -- one chart bar late
            // (a third-party F@15 strategy: 20 '15', 6 '60' and 5 '240'
            // bars; lab tv famp-sense-f15full vs the engine trace,
            // 2026-09-05). The caller names the calling chart bar's nominal
            // close and the next input bar: when that next bar lies beyond
            // this bucket and the calling close reaches the bucket end,
            // this input bar is the bucket's last and the bucket completes
            // here. A single-feed run passes no calling close (0) and is
            // bit-identical: its input bar is the chart bar, whose own end
            // the real-end rule already tests.
            if (!complete) complete = closed_by_caller(input_bucket);
            // Early-close completion (round 8, family P): on an exchange
            // calendar the session's last chart bar finalizes the intraday
            // HTF bucket it leaves open, early closes included -- the
            // nominal session-close rule above cannot see a 12:15 CT
            // Good Friday or a 12:00 CT Juneteenth / Independence Day /
            // Black Friday / Christmas Eve close on CME_MINI:ES1! (the '60'
            // and '240' series read one session late on 2025-06-19, 07-03,
            // 11-28, 12-24, 2026-01-19 and 04-03: TradingView's famp-sense-
            // es15full / nq15full tapes vs the engine trace, 2026-09-05).
            // The caller's next input bar tells where the session ends:
            // when it opens a later session-day, this bar was the day's
            // last. Declared exchange sessions only; an OTC quote stream
            // (set_early_close_completes(false)) keeps waiting for the
            // period's nominal close exactly as its D/W/M buckets do.
            if (!complete && input_seconds > 0 && target_seconds < kSecPerDay
                && has_trading_session(asess)
                && has_later_input
                && (!s.agg || s.agg->early_close_completes())
                && crosses_boundary(input_bar.timestamp, *next_input_ms,
                                    CalendarPeriod::DAY, atz, asess)) {
                complete = true;
            }
        }
        if (complete) {
            s.last_completed_bar = s.current_bar;
            s.has_completed = true;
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

    bool complete = (s.sub_bar_count >= ratio);
    if (!complete && has_close_hint && target_seconds > 0) {
        // The first observed bucket can also start and finish on one input.
        complete = closed_by_caller(intraday_bucket(input_bar.timestamp, target_seconds,
            atz, asess, s.late_opens, input_bar.timestamp));
    }
    if (complete) {
        s.last_completed_bar = s.current_bar;
        s.has_completed = true;
        s.current_emitted_complete = true;
    }

    result.bar = s.current_bar;
    result.is_complete = complete;
    result.sub_bar_count = s.sub_bar_count;
    return result;
}

AggregatedBar feed_calendar_mode(const Bar& input_bar, FeedState s,
                                  CalendarPeriod cal_period,
                                  int64_t input_seconds,
                                  std::optional<int64_t> next_input_ms,
                                  std::optional<int64_t> calling_close_ms,
                                  const native_calendar::NativeInterval* interval = nullptr,
                                  int64_t input_close_ms = 0, int weeks = 1) {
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
    // An explicit interval retains the target's unit AND count. Compare the
    // actual first input, rather than a compatibility bar label in a session
    // gap, with these bounds.
    const auto in_interval = [&](int64_t stamp) {
        const int64_t instant = s.period_open ? stamp : session_covered_instant_ms(stamp, atz, asess);
        return interval->open_ms <= instant && instant < interval->next_period_open_ms;
    };
    // Prefer an explicit target interval. Otherwise the aggregator compares
    // the installed stamp groups or the requested nominal calendar period.
    const bool boundary = s.sub_bar_count > 0 && (interval
        ? !in_interval(s.observed_first_ms)
        : s.agg->period_changes(s.current_bar.timestamp, input_bar.timestamp));
    if (s.sub_bar_count == 0) {
        // Very first bar
        feed_reset_current(s, input_bar);
        if (!interval && weeks == 1) {
            result.bar = s.current_bar;
            result.is_complete = false;
            result.sub_bar_count = s.sub_bar_count;
            return result;
        }

    } else if (boundary) {
        if (s.current_emitted_complete) {
            feed_reset_current(s, input_bar);
            if (!interval && weeks == 1) {
                result.bar = s.current_bar;
                result.is_complete = false;
                result.sub_bar_count = s.sub_bar_count;
                return result;
            }
        } else {
            // First actual bar of the next period: retain lazy completion
            // when no prior input reached the previous period's natural end.
            int completed_subs = s.sub_bar_count;
            s.last_completed_bar = s.current_bar;
            s.has_completed = true;

            feed_reset_current(s, input_bar);

            result.bar = s.last_completed_bar;
            result.is_complete = true;
            result.sub_bar_count = completed_subs;
            if (pf_tr) { // PF_SEC_TRACE: the next bucket triggered completion.
                std::fprintf(stderr,
                    "[calmode] BOUNDARY-COMPLETE trigger_ts=%lld bucket_first=%lld close=%.6f subs=%d\n",
                    (long long)input_bar.timestamp,
                    (long long)s.last_completed_bar.timestamp,
                    s.last_completed_bar.close, completed_subs);
            }
            return result;
        }
    } else {
        feed_merge_into_current(s, input_bar);
    }

    // After a reset or same-period merge, the aggregated period is
    // complete once we have processed a bar such that the *next* bar of input_tf
    // duration would cross the calendar boundary (e.g. last 1m of the session
    // completes the daily bar). This matches request.security HTF behavior used
    // in validation; "complete only on the next period's first bar" shifts all HTF
    // series and breaks TV parity.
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
    if (s.current_emitted_complete) {
        result.bar = s.current_bar;
        result.is_complete = false;
        result.sub_bar_count = s.sub_bar_count;
        return result;
    }
    const auto nominal_close = [&] {
        int64_t instant = input_bar.timestamp;
        if (weeks > 1) {
            const auto group = week_group(instant, atz, asess, weeks);
            instant = session_day_stamp_real_ms(group.next_day - 7, atz, asess);
        }
        return session_period_last_traded_close_ms(instant, atz, asess, cal_period);
    };
    bool complete = false;
    if (interval) {
        // A calendar-only input supplies its own natural close, including
        // on a bucket's first input. A served interval can also run out of
        // inputs before that close: the next input opens a later period.
        // Both identify the last served bar. Neither says whether the
        // schedule permits confirmation there; the same rule below applies
        // to explicit intervals and to groups of native stamps.
        complete = input_close_ms >= interval->last_traded_close_ms
            || (native_periods && has_later_input && !in_interval(*next_input_ms));
    } else if (native_periods && has_later_input) {
        // TradingView's own period partition is installed and the next input
        // bar is known: the bucket completes on the last input bar before
        // the next native stamp -- and only there. The nominal rules below
        // are not consulted: they would close a CME holiday session at its
        // 12:00 CT pause or split it from the 17:00 reopen, where TradingView
        // keeps one daily bar (lab tv esd pin, 2026-09-05).
        complete = s.agg->period_changes(input_bar.timestamp, *next_input_ms);
        if (complete && !calling_close_ms && s.confirmation.confirm
            && cal_period == CalendarPeriod::DAY) {
            // A confirmed day of a night-first two-leg session ends on the bar
            // that fills its last whole input slot, as without a native feed
            // (#1285): a day whose last slot holds no bar completes on the
            // next day's first input, not on its own last bar (#1421). Other
            // sessions (last_slot_close_ms -1) keep the stamps' answer.
            NativeDayPartitionScope scheduled(nullptr);
            complete = last_slot_close_ms(input_bar.timestamp, input_seconds, atz, asess) != 0;
        }
    } else if (weeks > 1) {
        // Only the final week's close can seal this group. With an installed
        // partition and a known successor, its stamps have precedence above.
        complete = input_seconds > 0 && input_bar.timestamp + input_seconds * 1000 >= nominal_close();
    } else if (input_seconds > 0) {
        const std::string& atz = s.anchor_tz ? *s.anchor_tz : anchor_utc();
        const std::string& asess = s.anchor_session ? *s.anchor_session : empty_session();
        int64_t next_ms = input_bar.timestamp + input_seconds * 1000;
        complete = crosses_boundary(input_bar.timestamp, next_ms, cal_period, atz, asess) || (cal_period
            == CalendarPeriod::DAY && last_slot_close_ms(input_bar.timestamp, input_seconds, atz, asess) > 0);
        if (!complete && cal_period != CalendarPeriod::NONE) {
            // Eager session-close completion applies only to the period's
            // FINAL session: today's session must be the last one in this
            // day/week/month (same-wall-clock-tomorrow starts a new period).
            const int end_min = session_close_offset_minutes(asess);
            if (end_min > 0
                && crosses_boundary(input_bar.timestamp,
                                    input_bar.timestamp + kMsPerDay,
                                    cal_period, atz, asess)) {
                const int64_t local = calendar_clock_ms(input_bar.timestamp, atz);
                const int64_t pos_ms = local - (local / kMsPerDay) * kMsPerDay
                                     + input_seconds * 1000;
                if (pos_ms >= static_cast<int64_t>(end_min) * 60000) {
                    complete = true;
                }
            }
        }
        // The last traded close can precede the next period's open.
        // This includes a day that closes before its overnight roll:
        // the input reaches the close without changing the day key.
        if (!complete && has_trading_session(asess)) {
            // W/M on an exchange-calendar session: the rule above asks
            // whether the same wall clock TOMORROW starts a new period, but
            // Friday + 24h is Saturday — still this week (and a weekend
            // month-end is still this month) — so the week completed on
            // Monday 09:30 instead of Friday 15:45, where TradingView
            // finalizes it (its last chart bar). Complete when the bar's
            // end reaches the close of the period's last TRADED session-day
            // (weekend trading dates skipped).
            //
            // Wrapped sessions (forex 1700-1700) need the same rule: the
            // next-bar crossing above sees Friday 17:00 ET as the
            // Friday-open session-day (Saturday's trading date, same
            // week/month), so W/M completed on Sunday 17:00 and a
            // crossover filled 17:15 where TradingView signals on Friday
            // 16:45 and fills Sunday 17:00. The last traded session-day of
            // the forex week is the Thursday-open one, closing Friday
            // 17:00 ET.
            complete = next_ms >= session_period_last_traded_close_ms(
                input_bar.timestamp, atz, asess, cal_period);
        }
    }
    // Recorded short days end on a listed session's last bar. On a quote
    // stream the intraday chart waits for the next open, but the daily
    // chart reaches the scheduled close even when prints stop early.
    // In either case the next input must leave this period.
    const bool has_successor = has_later_input && has_trading_session(asess);
    const bool last_print_closes = has_successor && s.agg->early_close_completes();
    const bool caller_can_close = has_successor && calling_close_ms;
    if (!complete && !native_periods && (last_print_closes || caller_can_close)) {
        // Use the same period boundary as the merge above. Native stamps
        // already established the last input in the partition path.
        const bool last = interval ? !in_interval(*next_input_ms)
            : s.agg->period_changes(input_bar.timestamp, *next_input_ms);
        if (last) {
            // An earlier leg cannot fill a missing final slot. The caller
            // can reach the interval's last traded close, or the nominal
            // close when the calendar supplies no interval.
            complete = (last_print_closes
                        && last_slot_close_ms(input_bar.timestamp, input_seconds, atz, asess) != 0)
                || (caller_can_close && *calling_close_ms >=
                    (interval ? interval->last_traded_close_ms : nominal_close()));
        }
    }

    if (!complete && native_periods && cal_period == CalendarPeriod::DAY
        && input_seconds > 0 && !has_later_input) {
        // The feed's last bar under a native period partition (no next bar
        // to compare): a bar whose close reaches its session-day's close is
        // the day's last chart bar on a wrapped session too -- ES1! "D"
        // completes on a chart ending at Fri 15:45 CT (16:00 close), as
        // TradingView's tape does on that bar (esd-aug, 08-15 15:45). The
        // nominal rules above cannot see it: a 1700-1600 session-day rolls
        // at 17:00, not at its 16:00 close. Without a native feed the feed's
        // last bar keeps the nominal rules bit-identical.
        const std::string& atz = s.anchor_tz ? *s.anchor_tz : anchor_utc();
        const std::string& asess = s.anchor_session ? *s.anchor_session : empty_session();
        complete = input_bar.timestamp + input_seconds * 1000
            >= session_period_last_traded_close_ms(input_bar.timestamp, atz,
                                                   asess, CalendarPeriod::DAY);
    }
    // Nor is a period over while the next known input bar still belongs to
    // it. The nominal rules end a period at its session template's last
    // traded close, and a template knows no trading day it does not declare:
    // an exchange that trades on a weekend date has more of its week after
    // Friday's close (NSE's Budget-day session of Sun 2026-02-01 is part of
    // the week Tue 01-27 .. Sun 02-01, and TradingView's weekly bar completes
    // on that Sunday's last bar, lab tv w14-htf-w-nifty15). A historical run
    // holds the next input bar, and when it lies in this period this bar is
    // not the period's last; its own period key decides, the same key the
    // boundary branch above splits on.
    if (complete && has_later_input) {
        if (native_periods && !last_print_closes
            && s.agg->requires_native_period_close(s.confirmation)) {
            // The stamps establish membership. On a quote stream they
            // do not shorten the scheduled session.
            // Read the schedule without the chart's or the request's served days.
            NativeDayPartitionScope scheduled(nullptr);
            internal::TradingCalendarScope scheduled_dates(nullptr, nullptr, atz, asess);
            const auto close = calling_close_ms ? *calling_close_ms : s.confirmation.daily_input
                ? session_period_close_ms(input_bar.timestamp, atz, asess, CalendarPeriod::DAY)
                : calendar_sum(input_bar.timestamp, input_seconds * 1000);
            complete = close >= nominal_close();
        }
        const bool next_in_later_period = interval ? *next_input_ms >= interval->last_traded_close_ms
            : s.agg != nullptr
            ? s.agg->period_changes(input_bar.timestamp, *next_input_ms)
            : crosses_boundary(input_bar.timestamp, *next_input_ms, cal_period,
                               atz, asess);
        if (!next_in_later_period) complete = false;
    }
    if (complete) {
        s.last_completed_bar = s.current_bar;
        s.has_completed = true;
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
    result.bar = s.current_bar;
    result.is_complete = false;
    result.sub_bar_count = s.sub_bar_count;
    return result;
}

}  // namespace

AggregatedBar TimeframeAggregator::feed(const Bar& input_bar) {
    return feed(input_bar, 0, 0);
}

AggregatedBar TimeframeAggregator::feed(const Bar& bar, const SessionPeriod& period, int64_t horizon) {
    AggregatedBar result{};
    if (sub_bar_count_ == 0 || current_bar_.timestamp != period.open) {
        if (sub_bar_count_ && !current_emitted_complete_) {
            result.earlier_completion = AggregatedBar::Completion{current_bar_, sub_bar_count_};
            last_completed_bar_ = current_bar_;
            has_completed_ = true;
        }
        reset_current(bar);
        current_bar_.timestamp = period.open;
    } else {
        merge_into_current(bar);
    }
    if (!current_emitted_complete_ && horizon >= period.close) {
        last_completed_bar_ = current_bar_;
        has_completed_ = current_emitted_complete_ = true;
        result.is_complete = true;
    } else if (result.earlier_completion) {
        return {last_completed_bar_, true, result.earlier_completion->sub_bar_count};
    }
    result.bar = current_bar_;
    result.sub_bar_count = sub_bar_count_;
    return result;
}

AggregatedBar TimeframeAggregator::feed(const Bar& input_bar,
                                        int64_t next_input_ms) {
    return feed(input_bar, next_input_ms, 0);
}

AggregatedBar TimeframeAggregator::feed(const Bar& input_bar,
                                        int64_t next_input,
                                        int64_t calling_close,
                                        const NativeCloseConfirmation& confirmation) {
    const auto next_input_ms = known_timestamp(next_input);
    const auto calling_close_ms = known_timestamp(calling_close);
    FeedState s{current_bar_, observed_first_ms_, sub_bar_count_, current_emitted_complete_,
                last_completed_bar_, has_completed_,
                &anchor_tz_, &anchor_session_, this, &native_late_opens_, confirmation};
    switch (mode_) {
        case Mode::PASSTHROUGH:
            return feed_passthrough_mode(input_bar, s);
        case Mode::RATIO:
            return feed_ratio_mode(input_bar, s, ratio_, target_seconds_,
                                   input_seconds_, next_input_ms,
                                   calling_close_ms);
        case Mode::CALENDAR:
            return feed_calendar_mode(input_bar, s, cal_period_, input_seconds_,
                                      next_input_ms, calling_close_ms, nullptr, 0, ratio_);
    }

    // Unreachable
    AggregatedBar result;
    result.bar = input_bar;
    result.is_complete = true;
    result.sub_bar_count = 1;
    return result;
}
AggregatedBar TimeframeAggregator::feed(const Bar& input_bar, int64_t next_input_ms,
                                        int64_t calling_close_ms, const std::string& input_tf,
                                        const std::string& target_tf,
                                        const NativeCloseConfirmation& confirmation) {
    if (mode_ != Mode::CALENDAR) return feed(input_bar, next_input_ms, calling_close_ms, confirmation);
    const auto group = cal_period_ >= CalendarPeriod::WEEK ? internal::TradingPeriod::at(
        input_bar.timestamp, anchor_tz_, anchor_session_, cal_period_, tf_multiplier(target_tf)) : std::nullopt;
    if (input_seconds_ > 0 && group && group->last_close && group->next_open) {
        const int64_t horizon = calling_close_ms > 0 ? calling_close_ms
            : calendar_sum(input_bar.timestamp, input_seconds_ * int64_t{1000});
        const int64_t end = next_input_ms > input_bar.timestamp ? std::min(horizon, next_input_ms) : horizon;
        const native_calendar::NativeInterval interval{
            group->open, group->open, *group->last_close, *group->next_open, 0};
        FeedState s{current_bar_, observed_first_ms_, sub_bar_count_, current_emitted_complete_,
                    last_completed_bar_, has_completed_, &anchor_tz_, &anchor_session_, this,
                    &native_late_opens_, confirmation, group->open};
        return feed_calendar_mode(input_bar, s, cal_period_, input_seconds_, known_timestamp(next_input_ms),
                                  known_timestamp(calling_close_ms), &interval, end);
    }
    if (has_native_periods()) {
        return feed(input_bar, next_input_ms, calling_close_ms, confirmation);
    }
    const auto input = native_calendar::parse_timeframe(input_tf);
    const auto target = native_calendar::parse_timeframe(target_tf);
    // One period from fixed-duration bars keeps the existing path and its last-traded-bar close.
    // A daily period with a multi-window mask takes its bounds from the calendar instead.
    if (!input || !target || !target->is_calendar()) {
        return feed(input_bar, next_input_ms, calling_close_ms, confirmation);
    }
    const bool single_period = input_seconds_ > 0 && target->count() == 1;
    const native_calendar::SessionCalendar* calendar;
    if (single_period) {
        if (!input->is_fixed() || target->unit() != native_calendar::TimeframeUnit::Day)
            return feed(input_bar, next_input_ms, calling_close_ms, confirmation);
        calendar = native_calendar::window_mask_calendar(anchor_session_, anchor_tz_);
    } else {
        calendar = native_calendar::kept_calendar(anchor_session_, anchor_tz_);
    }
    if (!calendar) return feed(input_bar, next_input_ms, calling_close_ms, confirmation);
    const int64_t instant = single_period ? input_bar.timestamp : session_covered_instant_ms(
        input_bar.timestamp, anchor_tz_, anchor_session_);
    auto* memo = single_period ? &native_calendar::window_calendar_memo(*calendar) : nullptr;
    const auto input_interval = memo ? native_calendar::interval_containing(*calendar, *input, instant, *memo)
                                     : native_calendar::interval_containing(*calendar, *input, instant);
    const auto target_interval = memo ? native_calendar::interval_containing(*calendar, *target, *input, instant, *memo)
                                      : native_calendar::interval_containing(*calendar, *target, *input, instant);
    if (!input_interval || !target_interval) {
        return feed(input_bar, next_input_ms, calling_close_ms, confirmation);
    }
    FeedState s{current_bar_, observed_first_ms_, sub_bar_count_, current_emitted_complete_,
                last_completed_bar_, has_completed_,
                &anchor_tz_, &anchor_session_, this, &native_late_opens_, confirmation};
    if (single_period) s.period_open = target_interval->open_ms;
    return feed_calendar_mode(input_bar, s, cal_period_, input_seconds_,
                              known_timestamp(next_input_ms), known_timestamp(calling_close_ms),
                              &*target_interval, input_interval->last_traded_close_ms);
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
    has_completed_ = true;
    current_emitted_complete_ = true;
    result.is_complete = true;
    return result;
}

bool TimeframeAggregator::is_active() const {
    return mode_ != Mode::PASSTHROUGH;
}

CalendarPeriod TimeframeAggregator::calendar_period() const {
    return mode_ == Mode::CALENDAR ? cal_period_ : CalendarPeriod::NONE;
}

void TimeframeAggregator::set_native_periods(std::vector<int64_t> stamps,
                                             std::vector<int64_t> trade_instants,
                                             CalendarPeriod feed_period) {
    native_stamps_.clear();
    native_group_open_.clear();
    native_source_.reset();
    native_last_bound_ = 0;
    if (mode_ != Mode::CALENDAR || stamps.empty()
        || stamps.size() != trade_instants.size()) {
        return;
    }
    for (std::size_t k = 1; k < stamps.size(); ++k) {
        if (stamps[k] <= stamps[k - 1]) return;
    }
    native_group_open_.reserve(stamps.size());
    // A native bar's W / M group is the nominal period of its TRADE DATE --
    // the session-day it completes on (its last input bar), not the
    // session-day of its stamp: the ES1! bar stamped Thu 07-03 17:00 CT that
    // TradingView runs through the Independence-Day session to Mon 07-07
    // 15:45 is Monday's bar and Monday's week. Consecutive stamps of one
    // nominal period share the group's first stamp as their open; DAY
    // groups are the stamps themselves.
    int64_t prev_period = 0;
    const bool multiweek = cal_period_ == CalendarPeriod::WEEK && ratio_ > 1;
    for (std::size_t k = 0; k < stamps.size(); ++k) {
        int64_t open = stamps[k];
        // For nW, an exact feed already supplies the group opens; daily
        // bars instead belong to the n-week group of their trade date.
        if (cal_period_ != CalendarPeriod::DAY
            && (!multiweek || feed_period == CalendarPeriod::DAY)) {
            const int64_t period = multiweek
                ? week_group(trade_instants[k], anchor_tz_, anchor_session_, ratio_).first_day
                : session_period_open_ms(trade_instants[k], anchor_tz_, anchor_session_, cal_period_);
            if (k > 0 && period == prev_period) open = native_group_open_.back();
            prev_period = period;
        }
        native_group_open_.push_back(open);
    }
    // The last native bar reaches at least its nominal period; a later
    // input bar has no stamp to prove more and keeps the nominal calendar.
    const auto unit = feed_period == CalendarPeriod::NONE ? cal_period_ : feed_period;
    native_last_bound_ = multiweek && unit == CalendarPeriod::WEEK
        ? session_day_stamp_real_ms(week_group(stamps.back(), anchor_tz_, anchor_session_,
                                               ratio_).next_day, anchor_tz_, anchor_session_)
        : session_period_close_ms(stamps.back(), anchor_tz_, anchor_session_, unit);
    native_stamps_ = std::move(stamps);
}

bool TimeframeAggregator::set_native_period_source(std::shared_ptr<PeriodSource> source) {
    native_stamps_.clear();
    native_group_open_.clear();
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
                          native_group_open_, native_late_opens_);
    // trade_instants passed to set_native_periods is temporary, not retained.
    // The source's public hook owns its shared allocation and descendants;
    // arbitrary shared_ptr/control layouts cannot be inferred here.
    if (native_source_) pineforge::observe_owned_storage(out, *native_source_);
}

void TimeframeAggregator::set_native_day_opens(std::vector<int64_t> late_opens) {
    native_late_opens_.clear();
    if (mode_ != Mode::RATIO || target_seconds_ <= 0) return;
    for (std::size_t k = 1; k < late_opens.size(); ++k) {
        if (late_opens[k] <= late_opens[k - 1]) return;
    }
    native_late_opens_ = std::move(late_opens);
}

int TimeframeAggregator::native_index(int64_t ms) const {
    const auto it = std::upper_bound(native_stamps_.begin(),
                                     native_stamps_.end(), ms);
    if (it == native_stamps_.begin()) return -1;
    if (it == native_stamps_.end() && ms >= native_last_bound_) return -1;
    return static_cast<int>(it - native_stamps_.begin()) - 1;
}

bool TimeframeAggregator::native_source_period(int64_t ms, int64_t& stamp) const {
    bool last = false;
    if (!native_source_->stamp_at(ms, stamp, last)) return false;
    // The final period reaches at least its nominal close (native_index's
    // last bound): an instant at or after both keeps the nominal calendar.
    return !(last && ms >= native_last_bound_);
}

bool TimeframeAggregator::period_changes(int64_t prev_ms, int64_t curr_ms) const {
    if (mode_ == Mode::RATIO && !native_late_opens_.empty()) {
        return intraday_bucket(prev_ms, target_seconds_, anchor_tz_, anchor_session_,
                               &native_late_opens_, prev_ms).key !=
               intraday_bucket(curr_ms, target_seconds_, anchor_tz_, anchor_session_,
                               &native_late_opens_, curr_ms).key;
    }
    if (mode_ != Mode::CALENDAR) return false;
    if (native_stamps_.empty() && !native_source_
        && !(cal_period_ == CalendarPeriod::WEEK && ratio_ > 1)) {
        if (cal_period_ == CalendarPeriod::DAY) {
            const auto* cal = native_calendar::window_mask_calendar(anchor_session_, anchor_tz_);
            if (cal && native_calendar::extends_past_midnight(*cal))
                return bucket_open_ms(prev_ms) != bucket_open_ms(curr_ms);
        }
        return crosses_boundary(prev_ms, curr_ms, cal_period_, anchor_tz_,
                                anchor_session_);
    }
    return bucket_open_ms(prev_ms) != bucket_open_ms(curr_ms);
}

int64_t TimeframeAggregator::bucket_open_ms(int64_t ms) const {
    switch (mode_) {
        case Mode::CALENDAR: {
            // The native period's W / M group open (its stamp for DAY) when
            // a native feed installed the partition; nominal before the
            // first stamp and without one.
            int64_t generated = 0;
            if (native_source_ && native_source_period(ms, generated)) return generated;
            const int k = native_index(ms);
            if (k >= 0) return native_group_open_[static_cast<std::size_t>(k)];
            if (cal_period_ == CalendarPeriod::WEEK && ratio_ > 1)
                return session_day_stamp_real_ms(
                    week_group(ms, anchor_tz_, anchor_session_, ratio_).first_day,
                    anchor_tz_, anchor_session_);
            return session_period_open_ms(ms, anchor_tz_, anchor_session_,
                                          cal_period_);
        }
        case Mode::RATIO:
            // Supply the retained RAW first input, never current_bar_'s
            // grid label. The writer uses it only in its own late prefix.
            // Before feed(), the query is the sole available observation.
            return intraday_bucket_open_ms(ms, target_seconds_, anchor_tz_,
                                           anchor_session_, &native_late_opens_,
                                           sub_bar_count_ > 0 && observed_first_ms_ <= ms
                                               ? observed_first_ms_ : ms);
        case Mode::PASSTHROUGH:
            return ms;
    }
    return ms;
}

int64_t TimeframeAggregator::bar_label_ms(int64_t ms) const {
    switch (mode_) {
        case Mode::RATIO:
            // The session-anchored intraday grid open (bucket_open_ms), which
            // is `ms` itself whenever the grid-opening sub-bar traded.
            return bucket_open_ms(ms);
        case Mode::CALENDAR: {
            // The D/W/M bar is dated by its first TRADED session-day (a
            // holiday-Monday equity week is Tuesday's bar, exactly as the
            // first-present sub-bar already implied), but within that
            // session-day by the DAY STAMP: the forex daily / weekly bar
            // whose tape starts at 17:04 ET is still the 17:00 ET bar, and
            // the 1800-1700 day that trades from 18:00 ET is its 17:00 ET
            // stamped bar (session_day_stamp_offset_minutes). Under a
            // native partition the day stamp IS the native stamp of the
            // period holding `ms` (the Sun 17:00 CT stamp of a merged
            // Labor-Day bar, through Tuesday).
            int64_t generated = 0;
            if (native_source_ && native_source_period(ms, generated)) return generated;
            const int k = native_index(ms);
            if (k >= 0) return native_stamps_[static_cast<std::size_t>(k)];
            return session_period_open_ms(ms, anchor_tz_, anchor_session_,
                                          CalendarPeriod::DAY);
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
                                      &native_late_opens_, first_ms, false, dated_session(dates, first_ms));
    if (!cell.late_open || first_ms >= cell.end_ms) return std::nullopt;
    return SessionPeriod{cell.open_ms, cell.end_ms};
}

namespace {

// Keep the base parser above unchanged for up to eight windows. Reparse only
// when it reaches another window; none of these sized vectors exist otherwise.
bool SessionDaySchedule::parse_many(const std::string& session) {
    const auto capacity = static_cast<std::size_t>(std::count(session.begin(), session.end(), ',')) + 1;
    std::vector<int> starts(capacity);
    std::vector<int> ends(capacity);
    std::size_t declared = 0;
    std::size_t at = 0;
    const std::size_t n = session.size();
    const auto clock = [&](int& minutes) {
        if (at + 4 > n) return false;
        int value = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            const char c = session[at + k];
            if (c < '0' || c > '9') return false;
            value = value * 10 + (c - '0');
        }
        at += 4;
        const int hh = value / 100;
        const int mm = value % 100;
        if (hh > 24 || mm > 59 || (hh == 24 && mm != 0)) return false;
        minutes = hh * 60 + mm;
        return true;
    };
    for (;;) {
        if (at == n) return false;
        int start = 0;
        int end = 0;
        if (!clock(start) || start >= 1440 || at >= n || session[at] != '-') return false;
        ++at;
        if (!clock(end)) return false;
        starts[declared] = start;
        ends[declared] = end;
        ++declared;
        if (at == n || session[at] == ':') break;
        if (session[at] != ',') return false;
        ++at;
    }
    if (declared < 2) return false;
    std::vector<int> opens(2 * declared);
    std::vector<int> closes(2 * declared);
    std::size_t pieces = 0;
    for (std::size_t i = 0; i < declared; ++i) {
        const int open = ((starts[i] - starts[0]) % 1440 + 1440) % 1440;
        int length = ends[i] - starts[i];
        if (length <= 0) length += 1440;
        if (open + length <= 1440) {
            opens[pieces] = open;
            closes[pieces++] = open + length;
        } else {
            opens[pieces] = open;
            closes[pieces++] = 1440;
            opens[pieces] = 0;
            closes[pieces++] = open + length - 1440;
        }
    }
    for (std::size_t i = 1; i < pieces; ++i) {
        const int open = opens[i];
        const int close = closes[i];
        std::size_t j = i;
        for (; j > 0 && opens[j - 1] > open; --j) {
            opens[j] = opens[j - 1];
            closes[j] = closes[j - 1];
        }
        opens[j] = open;
        closes[j] = close;
    }
    heap_open.resize(2 * declared);
    heap_close.resize(2 * declared);
    for (std::size_t i = 0; i < pieces; ++i) {
        if (count > 0 && opens[i] <= heap_close[count - 1]) {
            heap_close[count - 1] = std::max(heap_close[count - 1], closes[i]);
            continue;
        }
        heap_open[count] = opens[i];
        heap_close[count] = closes[i];
        ++count;
    }
    return true;
}

// A recorded lead of the intraday grid ahead of the day stamp, in ms; 0 for
// every session but one. The grid of "0930-1200,1300-1600" counts from 09:00,
// thirty minutes before its 09:30 day stamp, and the day's first bucket opens
// at the stamp: 60-minute bars open 09:30, 10:00, 11:00, 13:00, 14:00, 15:00
// and 240-minute bars 09:30, 13:00, as TradingView's 60- and 240-minute charts
// of HKEX:700 open them. Counted from the 09:30 open they opened 09:30, 10:30
// .. 15:30 and 09:30, 13:30: one inside the lunch break, one across it.
// Only those two widths are read; every other width that does not divide
// thirty minutes follows the same grid by extension. The entry reads the
// literal windows, alone or before a ":days" list, as the 1800-1700 day stamp
// reads its own: any other spelling, and every other session with a break,
// keeps its grid at the day stamp. The native calendar uses the same
// session_grid_policy entry for its fixed buckets.
int64_t session_grid_lead_ms(const std::string& session) {
    return session_grid_policy::grid_lead_minutes(session) * 60000;
}

}  // namespace

// ─── Calendar limits and clock-change dates ──────────────────────────────────
/// a + b on the int64 millisecond line. ONE rule at both ends and in every zone: a date, a clock
/// value or a day boundary that is not a millisecond timestamp is refused with the coded EOVERFLOW
/// the first representable instant's midnight raises; nothing wraps.
static int64_t calendar_sum(int64_t a, int64_t b) {
    if (b < 0 ? a < std::numeric_limits<int64_t>::min() - b : a > std::numeric_limits<int64_t>::max() - b)
        return calendar_day_open_local_ms(std::numeric_limits<int64_t>::min(), "UTC");
    return a + b;
}

/// The session-day whose hours hold `ms`, given its ordinal `d` on the per-UTC-date clock. The two
/// agree except on a clock-change date, where that clock and a day's civil stamp and close are up
/// to the change apart: an instant before `d`'s civil stamp and inside the day before, or past
/// `d`'s civil close and inside the day after, belongs to that neighbour (New York 2025-03-09
/// 04:30Z is 23:30 EST on Saturday; the ordinal already reads Sunday). An instant in no day's
/// hours, a gap, keeps `d`.
static int64_t civil_session_day(int64_t ms, int64_t d, const std::string& tz,
                                 const std::string& session) {
    if (is_utc_tz(tz)) return d;
    if (ms < session_day_stamp_real_ms(d, tz, session))
        return ms < session_day_close_real_ms(d - 1, tz, session) ? d - 1 : d;
    if (ms < session_day_close_real_ms(d, tz, session)
        || ms < session_day_stamp_real_ms(d + 1, tz, session)) return d;
    return ms < session_day_close_real_ms(d + 1, tz, session) ? d + 1 : d;
}

/// The session-day the D/W/M readers and the D/W/M keys attribute `ms` to, so that a period's
/// open, close and covered instant hold the instant asked about: session_day_index under the
/// chart's native daily partition, civil_session_day of the nominal ordinal otherwise.
static int64_t calendar_session_day(int64_t ms, const std::string& tz, const std::string& session) {
    if (const NativeDayPartition* p = matching_day_partition(tz, session)) {
        const int k = native_day_partition_index(*p, ms);
        if (k >= 0) return p->trade_day[static_cast<std::size_t>(k)];
    }
    return civil_session_day(ms, session_day_index_nominal(ms, tz, session), tz, session);
}

/// The session clock moved by whole days onto civil_session_day: the clock crosses_boundary's D and
/// session-less W keys decompose, so they split where session_period_open_ms opens.
static int64_t calendar_key_clock_ms(int64_t ms, const std::string& tz, const std::string& session) {
    const int64_t clock = intraday_clock_ms(ms, tz, session), d = floor_div_day(clock);
    return calendar_sum(clock, (civil_session_day(ms, d, tz, session) - d) * kMsPerDay);
}

/// The stamp-only bucket open on the clock the aggregator keys on (intraday_bucket without `civil`).
int64_t internal::aggregate_bucket_open_ms(int64_t ms, int64_t bucket_sec, const std::string& tz,
                                           const std::string& session) {
    return intraday_bucket_open_ms(ms, bucket_sec, tz, session, chart_late_day_opens(tz, session), ms);
}

int64_t internal::aggregate_grid_close_ms(int64_t ms, int64_t bucket_sec, const std::string& tz,
                                          const std::string& session) {
    return intraday_bucket(ms, bucket_sec, tz, session, nullptr, ms).grid_end_ms;
}

int tf_to_seconds(const std::string& tf) {
    if (!tf_is_monthly(tf)) return internal::tf_to_clock_seconds(tf);

    const auto month = native_calendar::parse_timeframe(tf);
    if (!month || month->count() > std::numeric_limits<int>::max() / kNominalSecondsPerMonth)
        return -1;
    return month->count() * kNominalSecondsPerMonth;
}

namespace {

/// On a two-leg session whose windows put the night leg first
/// (session_grid_policy::night_leg_first): the close of the
/// session-day holding the input bar at `ms` when that bar fills the
/// session-day's last whole input slot (no further whole slot fits between
/// its end and the close), else 0. -1 on every other session and for unknown
/// input widths, where neither use below applies.
///
/// The bar that fills the last whole slot ends its session-day: a day leg
/// whose last 15-minute bar opens 13:30 ends a session-day that the template
/// closes at 13:46 (the day key rolls only at the next open), so its D bucket
/// completes on that bar. Any other
/// last input of a period (a thin day whose last slot holds no bar) does not
/// close the period early when the next input leaves it: the period closes
/// on the next period's first input.
int64_t last_slot_close_ms(int64_t ms, int64_t input_seconds, const std::string& tz,
                           const std::string& session) {
    if (input_seconds <= 0 || !session_grid_policy::night_leg_first(session)) return -1;
    const int64_t close = session_period_close_ms(ms, tz, session, CalendarPeriod::DAY);
    return ms + 2 * input_seconds * 1000 > close ? close : 0;
}

}  // namespace

std::vector<int64_t> internal::two_leg_trading_day_stamps(const std::string& tz,
                                                          const std::string& session,
                                                          const Bar* bars, int n) {
    std::vector<int64_t> stamps;
    SessionDaySchedule legs;
    if (bars == nullptr || n <= 0 || !session_grid_policy::night_leg_first(session)
        || !parse_session_breaks(session, legs) || legs.count != 2)
        return stamps;
    int64_t prev_day = 0;
    bool prev_night = false;
    for (int i = 0; i < n; ++i) {
        const int64_t ms = bars[i].timestamp;
        const int64_t day = session_day_index_nominal(ms, tz, session);
        // The night leg runs from the session-day's open to the day leg's open.
        const bool night = calendar_clock_ms(ms, tz) - session_day_open_nominal_ms(day, session)
            < static_cast<int64_t>(legs.opens()[1]) * 60000;
        // A new session-day opens a trading day, except a day leg right after
        // a night leg: that night leg belongs to the day leg's trading day.
        if (i == 0 || (day != prev_day && !(prev_night && !night)))
            stamps.push_back(session_day_stamp_real_ms(day, tz, session));
        prev_day = day;
        prev_night = night;
    }
    stamps.push_back(session_day_stamp_real_ms(prev_day + 1, tz, session));
    return stamps;
}

namespace internal {
int64_t partition_day_close_ms(const NativeDayPartition& days, std::size_t index) {
    return session_day_close_real_ms(days.trade_day[index], days.tz, days.session);
}

// The calling thread's declared day roll (runtime_ambient.hpp, DayRollScope):
// kDayRollUnset outside every scope, the session string's rule.
thread_local signed char tl_day_roll = kDayRollUnset;
}  // namespace internal

} // namespace pineforge
