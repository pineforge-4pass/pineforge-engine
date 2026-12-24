#include <pineforge/session_time.hpp>
#include "engine_internal.hpp"
#include <pineforge/native_calendar.hpp>
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/timeframe.hpp>
#include "memory_plan.hpp"
#include "native_calendar_memo.hpp"
#include "runtime_ambient.hpp"
#include "session_grid_policy.hpp"
#include "timezone.hpp"
#include <algorithm>
#include <array>
#include <bitset>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <ctime>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace pineforge {

namespace {

// Calendar fields by integer arithmetic (Howard Hinnant's civil_from_days on
// the floor day) for every second within +/-2^40 of the epoch, about 34,800
// years each way; libc answers the rest.
constexpr int64_t kCivilSpan = int64_t{1} << 40;

bool in_civil_span(int64_t secs) {
    return secs > -kCivilSpan && secs < kCivilSpan;
}

int64_t floor_div(int64_t a, int64_t b) {
    const int64_t q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

// gmtime_r's nine ISO fields of `secs` (in_civil_span only): the date is
// native_calendar::native_civil_date of the floor day.
void civil_fields(int64_t secs, struct tm& out) {
    const int64_t days = secs / 86400 - (secs % 86400 < 0 ? 1 : 0);
    const int64_t second_of_day = secs - days * 86400;
    const native_calendar::NativeCivilDate date = native_calendar::native_civil_date(days);
    out.tm_sec = static_cast<int>(second_of_day % 60);
    out.tm_min = static_cast<int>(second_of_day / 60 % 60);
    out.tm_hour = static_cast<int>(second_of_day / 3600);
    out.tm_mday = date.day;
    out.tm_mon = date.month - 1;
    out.tm_year = static_cast<int>(date.year - 1900);
    out.tm_wday = static_cast<int>(((days + 4) % 7 + 7) % 7);  // 1970-01-01: Thursday
    out.tm_yday = static_cast<int>(days - native_calendar::native_civil_days(date.year, 1, 1));
    out.tm_isdst = 0;
}

bool same_civil_fields(const struct tm& a, const struct tm& b) {
    return a.tm_sec == b.tm_sec && a.tm_min == b.tm_min && a.tm_hour == b.tm_hour
        && a.tm_mday == b.tm_mday && a.tm_mon == b.tm_mon && a.tm_year == b.tm_year
        && a.tm_wday == b.tm_wday && a.tm_yday == b.tm_yday;
}

// Days from 1970-01-01 to (year, month 1-12, day): civil_fields' inverse.
int64_t days_from_civil(int64_t year, int64_t month, int64_t day) {
    return native_calendar::native_civil_days(year, static_cast<int>(month), static_cast<int>(day));
}

// Keep the platform's UTC spelling without retaining a library pointer.
char* utc_zone_name() {
    thread_local char name[16]{};
    if (!name[0]) {
        struct tm probe {};
        const time_t zero = 0;
        if (!gmtime_r(&zero, &probe) || !probe.tm_zone
            || std::strlen(probe.tm_zone) >= sizeof(name)) return nullptr;
        std::strcpy(name, probe.tm_zone);
    }
    return name;
}

// gmtime_r, every field.
void utc_fields(time_t secs, struct tm& out) {
    if (!in_civil_span(static_cast<int64_t>(secs))) {
        out.tm_zone = gmtime_r(&secs, &out) ? utc_zone_name() : nullptr;
        return;
    }
    civil_fields(static_cast<int64_t>(secs), out);
    out.tm_gmtoff = 0;
    out.tm_zone = utc_zone_name();
}

// A zone's offset intervals, memoised per thread: [lo, hi] is a span of
// seconds over which localtime_r gave one (tm_gmtoff, tm_isdst, tm_zone), and
// the fields of any second in it are the civil fields of that second plus
// tm_gmtoff. Read with no libc call, no process lock and no TZ switch while a
// stamp stays inside; every edge is a localtime_r answer under the zone's
// ScopedTimezone, taken while answering a stamp outside every interval.
//
// A stamp outside costs what it always did, one localtime_r, and opens a
// one-second interval. A stamp that lands within kBridgeSteps probe gaps of an
// interval in the same state joins it -- a run reading bar after bar, a daily
// bar included -- once localtime_r confirms that state every kProbeGap across
// the gap, and the interval then reaches up to kReachSteps gaps further in the
// direction the reads moved, stopping at the exact transition second (bisected)
// when a probe reads another state. So localtime_r was asked about a second at
// most kProbeGap from any second an interval holds, and an interval can only
// miss a pair of transitions closer together than that which restore the same
// offset, flag and abbreviation. The shortest time between two transitions of
// one zone in the tz database is 6.9 days (1970-2100 in 2026c), more than twice
// the gap. A shorter gap would cost a chart of days several reads a bar, as each
// bar there lies a day or more behind the last. A zone whose libc fields are
// not civil-plus-offset (leap-second "right/" zones) is never memoised:
// localtime_r answers each of its calls. A thread holds kZoneSlots intervals,
// the least recently read one giving way.
constexpr int64_t kProbeGap = 3 * 86400;
constexpr int kBridgeSteps = 1;   // a gap of up to 72 h is bridged
constexpr int kReachSteps = 10;   // an interval grows by up to 30 days per miss
constexpr int kZoneSlots = 8;

struct ZoneInterval {
    char zone[48];           // the caller's spelling (zone_size bytes)
    std::size_t zone_size;   // 0: slot unused
    bool utc;                // normalize_timezone_for_posix(zone) is UTC
    int64_t lo, hi;          // lo > hi: no interval
    long gmtoff;
    int isdst;
    char abbr[16];
    std::uint64_t last_read;
};

thread_local ZoneInterval tl_zones[kZoneSlots] = {};
thread_local std::uint64_t tl_zone_clock = 0;

bool plain_utc_spelling(const std::string& tz) {
    return tz.empty() || tz == "UTC" || tz == "Etc/UTC" || tz == "GMT" || tz == "Etc/GMT";
}

bool holds_zone(const ZoneInterval& slot, const std::string& tz) {
    return slot.zone_size != 0 && slot.zone_size == tz.size()
        && std::memcmp(slot.zone, tz.data(), tz.size()) == 0;
}

bool normalizes_to_utc(const std::string& tz) {
    const std::string t = normalize_timezone_for_posix(tz);
    return t.empty() || t == "UTC" || t == "Etc/UTC";
}

// Whether `tz` reads as UTC (its POSIX normalization is "UTC"), asked of the
// memo for a spelling it holds.
bool utc_zone(const std::string& tz) {
    if (plain_utc_spelling(tz)) return true;
    for (const ZoneInterval& slot : tl_zones) {
        if (holds_zone(slot, tz)) return slot.utc;
    }
    return normalizes_to_utc(tz);
}

ZoneInterval& claim_zone_slot(const std::string& tz, bool utc) {
    ZoneInterval* slot = &tl_zones[0];
    for (ZoneInterval& candidate : tl_zones) {
        if (candidate.zone_size == 0) {
            slot = &candidate;
            break;
        }
        if (candidate.last_read < slot->last_read) slot = &candidate;
    }
    std::memcpy(slot->zone, tz.data(), tz.size());
    slot->zone_size = tz.size();
    slot->utc = utc;
    slot->lo = 1;
    slot->hi = 0;
    slot->last_read = ++tl_zone_clock;
    return *slot;
}

// The thread's interval that answers for second `at` of this zone. Null: none does.
ZoneInterval* interval_at(const std::string& tz, int64_t at) {
    for (ZoneInterval& slot : tl_zones) {
        if (!holds_zone(slot, tz) || !(slot.utc || (slot.lo <= at && at <= slot.hi))) continue;
        slot.last_read = ++tl_zone_clock;
        return &slot;
    }
    return nullptr;
}

bool same_state(const struct tm& t, long gmtoff, int isdst, const char* abbr) {
    return t.tm_zone != nullptr && t.tm_gmtoff == gmtoff && t.tm_isdst == isdst
        && std::strcmp(t.tm_zone, abbr) == 0;
}

// localtime_r at `secs` reads the slot's state, and the civil fields of `secs`
// plus its offset are libc's. Under the zone's ScopedTimezone only.
bool state_holds(const ZoneInterval& slot, int64_t secs) {
    const time_t t = static_cast<time_t>(secs);
    struct tm probe {};
    if (localtime_r(&t, &probe) == nullptr
        || !same_state(probe, slot.gmtoff, slot.isdst, slot.abbr)) {
        return false;
    }
    struct tm civil {};
    civil_fields(secs + slot.gmtoff, civil);
    return same_civil_fields(civil, probe);
}

// Every kProbeGap strictly between two seconds already in the slot's state
// (`from` < `to`, at most kBridgeSteps gaps apart) reads that state too.
bool bridges(const ZoneInterval& slot, int64_t from, int64_t to) {
    for (int64_t probe = from + kProbeGap; probe < to; probe += kProbeGap) {
        if (!state_holds(slot, probe)) return false;
    }
    return true;
}

// The farthest second from `from` (in the slot's state) in `direction` (+1 or
// -1), at most kReachSteps gaps on, that is still in it: the last probe that
// read the state, or the transition edge bisected after it.
int64_t reach(const ZoneInterval& slot, int64_t from, int64_t direction) {
    int64_t inside = from;
    for (int step = 0; step < kReachSteps; ++step) {
        int64_t outside = inside + direction * kProbeGap;
        if (state_holds(slot, outside)) {
            inside = outside;
            continue;
        }
        while (inside - outside > 1 || outside - inside > 1) {
            const int64_t mid = inside + (outside - inside) / 2;
            if (state_holds(slot, mid))
                inside = mid;
            else
                outside = mid;
        }
        break;
    }
    return inside;
}

}  // namespace

// Decompose a Unix-ms timestamp into local calendar fields for `tz` -- every
// field gmtime_r (UTC) or localtime_r under the zone's ScopedTimezone gives --
// WITHOUT per-call libc on the hot path (hour()/minute()/... each bar). A zone
// that normalizes to UTC is civil arithmetic (utc_fields). Another zone reads
// the thread's offset intervals while the stamp is inside one, and asks
// localtime_r under the CACHED tz_util::ScopedTimezone only for a stamp outside
// them, so a run pays neither the process lock nor a tzset per call: each
// changed-TZ tzset() on macOS is a notifyd Mach-IPC round trip (~173us; ~888k/run
// over the full feed -> minutes of apparent "hang"). DST stays exact:
// every interval edge is a localtime_r answer. Aggregation uses this same
// clock, and tests/test_local_time_fields.cpp compares it with libc field by
// field. Not part of the installed API.
void decompose_ms_local(int64_t bar_ms, const std::string& tz, struct tm& out) {
    const time_t secs = static_cast<time_t>(floor_div(bar_ms, 1000));
    if (plain_utc_spelling(tz)) {
        utc_fields(secs, out);
        return;
    }
    const int64_t at = static_cast<int64_t>(secs);
    ZoneInterval* const known = interval_at(tz, at);
    bool utc = known && known->utc;
    if (known && !utc) {
        civil_fields(at + known->gmtoff, out);
        out.tm_isdst = known->isdst;
        out.tm_gmtoff = known->gmtoff;
        out.tm_zone = known->abbr;
        return;
    }
    if (!known && std::none_of(std::begin(tl_zones), std::end(tl_zones),
                               [&](const ZoneInterval& slot) { return holds_zone(slot, tz); })) {
        // Detect UTC on the NORMALIZED string, but hand the RAW tz to
        // ScopedTimezone — it normalizes internally (timezone.cpp), so passing
        // an already-normalized string double-normalizes and flips the sign of
        // fixed offsets ("UTC+2" -> "UTC-2" -> "UTC+2" => wrong hour).
        utc = normalizes_to_utc(tz);
        if (utc && tz.size() <= sizeof(ZoneInterval::zone)) claim_zone_slot(tz, true);
    }
    if (utc) {
        utc_fields(secs, out);
        return;
    }
    tz_util::ScopedTimezone guard(tz);
    if (localtime_r(&secs, &out) == nullptr || out.tm_zone == nullptr) {
        out.tm_zone = nullptr;
        return;
    }
    const int64_t margin = (kBridgeSteps + kReachSteps + 1) * kProbeGap + 2 * 86400;
    if (tz.size() > sizeof(ZoneInterval::zone) || !in_civil_span(at - margin)
        || !in_civil_span(at + margin)
        || std::strlen(out.tm_zone) >= sizeof(ZoneInterval::abbr)) {
        out.tm_zone = nullptr;
        return;
    }
    struct tm civil {};
    civil_fields(at + out.tm_gmtoff, civil);
    if (!same_civil_fields(civil, out)) {
        out.tm_zone = nullptr;
        return;
    }
    const int64_t bridge = kBridgeSteps * kProbeGap;
    for (ZoneInterval& slot : tl_zones) {
        if (!holds_zone(slot, tz) || slot.lo > slot.hi
            || !same_state(out, slot.gmtoff, slot.isdst, slot.abbr)) {
            continue;
        }
        if (at > slot.hi && at - slot.hi <= bridge && bridges(slot, slot.hi, at)) {
            slot.hi = reach(slot, at, +1);
            slot.last_read = ++tl_zone_clock;
            out.tm_zone = slot.abbr;
            return;
        }
        if (at < slot.lo && slot.lo - at <= bridge && bridges(slot, at, slot.lo)) {
            slot.lo = reach(slot, at, -1);
            slot.last_read = ++tl_zone_clock;
            out.tm_zone = slot.abbr;
            return;
        }
    }
    ZoneInterval& slot = claim_zone_slot(tz, false);
    slot.gmtoff = out.tm_gmtoff;
    slot.isdst = out.tm_isdst;
    out.tm_zone = std::strcpy(slot.abbr, out.tm_zone);
    slot.lo = at;
    slot.hi = at;
}

// The interval that answers for `ms` ends with its last whole second.
int64_t local_offset_until(int64_t ms, const std::string& tz) {
    if (plain_utc_spelling(tz)) return std::numeric_limits<int64_t>::max();
    const int64_t at = floor_div(ms, 1000);
    for (const ZoneInterval& slot : tl_zones) {
        if (!holds_zone(slot, tz)) continue;
        if (slot.utc) return std::numeric_limits<int64_t>::max();
        if (slot.lo <= at && at <= slot.hi) return (slot.hi + 1) * 1000;
    }
    return ms;
}

namespace {
// Those of decompose_ms_local's fields that need no date. Scripts ask for them on every bar.
struct ClockFields {
    int hour, minute, second, weekday;
};

ClockFields clock_fields(int64_t bar_ms, const std::string& tz) {
    const int64_t at = floor_div(bar_ms, 1000);
    const bool plain = plain_utc_spelling(tz);
    const ZoneInterval* const known = plain ? nullptr : interval_at(tz, at);
    const bool utc = plain || (known && known->utc);
    if (utc ? in_civil_span(at) : known != nullptr) {
        const int64_t wall = utc ? at : at + known->gmtoff;
        const int64_t day = floor_div(wall, 86400);
        const int second = static_cast<int>(wall - day * 86400);
        return {second / 3600, second / 60 % 60, second % 60, static_cast<int>(((day + 4) % 7 + 7) % 7)};
    }
    struct tm t;
    decompose_ms_local(bar_ms, tz, t);
    return {t.tm_hour, t.tm_min, t.tm_sec, t.tm_wday};
}
}  // namespace

// Pine time/date extraction — value-identical to the codegen's former inline
// setenv+tzset lambda (pineforge-codegen tables.py TIME_FIELD_EXPRS) but
// churn-free. hour()/minute()/... route through these instead of open-coding it.
int local_hour(int64_t bar_ms, const std::string& tz) {
    return clock_fields(bar_ms, tz_util::resolve_script_timezone(tz, "hour")).hour;
}
int local_minute(int64_t bar_ms, const std::string& tz) {
    return clock_fields(bar_ms, tz_util::resolve_script_timezone(tz, "minute")).minute;
}
int local_second(int64_t bar_ms, const std::string& tz) {
    return clock_fields(bar_ms, tz_util::resolve_script_timezone(tz, "second")).second;
}
int local_dayofmonth(int64_t bar_ms, const std::string& tz) {
    struct tm t;
    decompose_ms_local(bar_ms, tz_util::resolve_script_timezone(tz, "dayofmonth"), t);
    return t.tm_mday;
}
int local_dayofweek(int64_t bar_ms, const std::string& tz) {
    return clock_fields(bar_ms, tz_util::resolve_script_timezone(tz, "dayofweek")).weekday + 1;
}
int local_month(int64_t bar_ms, const std::string& tz) {
    struct tm t;
    decompose_ms_local(bar_ms, tz_util::resolve_script_timezone(tz, "month"), t);
    return t.tm_mon + 1;
}
int local_year(int64_t bar_ms, const std::string& tz) {
    struct tm t;
    decompose_ms_local(bar_ms, tz_util::resolve_script_timezone(tz, "year"), t);
    return t.tm_year + 1900;
}
int local_weekofyear(int64_t bar_ms, const std::string& tz) {
    struct tm t;
    decompose_ms_local(bar_ms, tz_util::resolve_script_timezone(tz, "weekofyear"), t);
    return iso_week_of_year(t);
}

int iso_week_of_year(const std::tm& date) {
    // A week has the year and the number of its Thursday.
    const int64_t thursday = days_from_civil(int64_t{date.tm_year} + 1900, 1, 1) + date.tm_yday
        - (date.tm_wday + 6) % 7 + 3;
    const int64_t year = native_calendar::native_civil_date(thursday).year;
    return static_cast<int>((thursday - days_from_civil(year, 1, 1)) / 7) + 1;
}

static int64_t calendar_boundary_ms_from_seconds(int64_t seconds) {
    if (seconds < std::numeric_limits<int64_t>::min() / 1000
        || seconds > std::numeric_limits<int64_t>::max() / 1000) {
        throw coded<std::system_error>(RunFailureCode::engine_unclassified_error, {},
            std::system_error(EOVERFLOW, std::generic_category(), "calendar boundary in milliseconds"));
    }
    return seconds * 1000;
}

// Under the caller's ScopedTimezone. Resolve the offset at the boundary;
// the bar (or preceding period) may be on the other side of a clock change.
static int64_t zoned_calendar_boundary_ms(const std::tm& date, int retry_hours = 0,
                                          int minute_of_day = 0) {
    for (int hour = 0; ; ++hour) {
        std::tm fields = date;
        fields.tm_hour = minute_of_day / 60 + hour;
        fields.tm_min = minute_of_day % 60;
        fields.tm_sec = 0;
        fields.tm_isdst = -1;
        // A successful conversion can return Unix second -1.
        errno = 0;
        const time_t seconds = std::mktime(&fields);
        const int error = errno;
        if (seconds != static_cast<time_t>(-1) || error == 0)
            return calendar_boundary_ms_from_seconds(seconds);
        if (hour == retry_hours)
            throw coded<std::system_error>(RunFailureCode::engine_unclassified_error, {},
                std::system_error(error, std::generic_category(), "mktime"));
    }
}

static int64_t calendar_day_open_local_ms_tz(int64_t bar_ms, const std::string& tz);

static int64_t utc_day_open_ms(int64_t bar_ms) {
    return calendar_boundary_ms_from_seconds(floor_div(bar_ms, kMsPerDay) * kSecPerDay);
}

int64_t calendar_day_open_local_ms(int64_t bar_ms, const std::string& tz) {
    // UTC needs no tzset: local midnight is exact integer floor. Avoiding
    // ScopedTimezone(UTC) here keeps the process TZ from flipping to UTC every
    // bar (which would re-slow the strategy's hour()/minute() zone).
    if (utc_zone(tz)) return utc_day_open_ms(bar_ms);
    return calendar_day_open_local_ms_tz(bar_ms, tz);
}

static int64_t calendar_day_open_local_ms_tz(int64_t bar_ms, const std::string& tz) {
    tz_util::ScopedTimezone guard(tz);
    const time_t secs = static_cast<time_t>(floor_div(bar_ms, 1000));
    struct tm local_tm {};
    localtime_r(&secs, &local_tm);
    return zoned_calendar_boundary_ms(local_tm, /*retry_hours=*/2);
}

// =========================================================================
// File-private helpers (anonymous namespace — file-local only)
// =========================================================================


namespace {

static int64_t calendar_week_open_local_ms_tz(int64_t bar_ms, const std::string& tz);

static int64_t calendar_week_open_local_ms(int64_t bar_ms, const std::string& tz) {
    // UTC needs no tzset: the Monday-00:00 week floor is exact integer
    // arithmetic on the epoch day number (1970-01-01 = day 0 was a THURSDAY,
    // tm_wday 4; the slow path opens weeks on Monday via (tm_wday + 6) % 7).
    // Avoiding ScopedTimezone(UTC) here keeps the process TZ from flipping to
    // UTC every bar (which would re-slow the strategy's hour()/minute() zone)
    // — time("W") under UTC alternating with hour(time, tz) defeats
    // the same-zone skip of setenv/tzset and pays a tzset->notifyd round trip
    // per bar.
    if (utc_zone(tz)) {
        const int64_t days = floor_div(bar_ms, kMsPerDay);
        int wday = static_cast<int>(((days + 4) % 7 + 7) % 7);  // 0=Sun, == tm_wday
        int days_from_mon = (wday + 6) % 7;
        return calendar_boundary_ms_from_seconds((days - days_from_mon) * kSecPerDay);
    }
    return calendar_week_open_local_ms_tz(bar_ms, tz);
}

static int64_t calendar_week_open_local_ms_tz(int64_t bar_ms, const std::string& tz) {
    tz_util::ScopedTimezone guard(tz);
    const time_t secs = static_cast<time_t>(floor_div(bar_ms, 1000));
    struct tm local_tm {};
    localtime_r(&secs, &local_tm);
    int wday = local_tm.tm_wday;  // 0=Sun
    int days_from_mon = (wday + 6) % 7;
    local_tm.tm_mday -= days_from_mon;
    return zoned_calendar_boundary_ms(local_tm);
}

static int64_t calendar_month_open_local_ms_tz(int64_t bar_ms, const std::string& tz);

static int64_t calendar_month_open_local_ms(int64_t bar_ms, const std::string& tz) {
    // UTC needs no tzset: gmtime_r's day-of-month (utc_fields), and every UTC
    // day is exactly 86400 s, so the month open is the day floor minus
    // (tm_mday - 1) days. Avoiding ScopedTimezone(UTC) here keeps the process
    // TZ from flipping to UTC every bar (which would re-slow the strategy's
    // hour()/minute() zone).
    if (utc_zone(tz)) {
        const time_t secs = static_cast<time_t>(floor_div(bar_ms, 1000));
        const int64_t days = floor_div(bar_ms, kMsPerDay);
        struct tm g {};
        utc_fields(secs, g);
        return calendar_boundary_ms_from_seconds((days - (g.tm_mday - 1)) * kSecPerDay);
    }
    return calendar_month_open_local_ms_tz(bar_ms, tz);
}

static int64_t calendar_month_open_local_ms_tz(int64_t bar_ms, const std::string& tz) {
    tz_util::ScopedTimezone guard(tz);
    const time_t secs = static_cast<time_t>(floor_div(bar_ms, 1000));
    struct tm local_tm {};
    localtime_r(&secs, &local_tm);
    local_tm.tm_mday = 1;
    return zoned_calendar_boundary_ms(local_tm);
}

// D/W/M open on the `tz` calendar; an intraday tf on the SYMBOL's
// day-stamp-anchored HTF grid (session_intraday_bucket_open_ms — the grid
// request.security aggregates on), which with sym_tz "UTC" and no
// sym_session is the epoch grid the five-argument forms keep.
static int64_t compute_tf_open_ms(int64_t bar_ms,
                                  const std::string& tf,
                                  const std::string& tz,
                                  const std::string& sym_tz,
                                  const std::string& sym_session) {
    if (tf.empty())
        return bar_ms;

    CalendarPeriod cp = calendar_period_for(tf);
    if (cp == CalendarPeriod::DAY)
        return calendar_day_open_local_ms(bar_ms, tz);
    if (cp == CalendarPeriod::WEEK)
        return calendar_week_open_local_ms(bar_ms, tz);
    if (cp == CalendarPeriod::MONTH)
        return calendar_month_open_local_ms(bar_ms, tz);

    int sec = internal::tf_to_clock_seconds(tf);
    if (sec > 0 && sec <= kSecPerDay)
        return session_intraday_bucket_open_ms(bar_ms, sec, sym_tz, sym_session);
    return bar_ms;
}

static int64_t compute_tf_close_ms(int64_t bar_ms,
                                   const std::string& tf,
                                   const std::string& tz,
                                   const std::string& sym_tz,
                                   const std::string& sym_session) {
    CalendarPeriod cp = calendar_period_for(tf);
    int sec = internal::tf_to_clock_seconds(tf);

    if (cp == CalendarPeriod::NONE && sec > 0 && sec <= kSecPerDay) {
        // Intraday time_close is the exclusive end of the bar, capped
        // at the end of the symbol's session day. As recorded on TradingView,
        // a 15m bar starting at 15:15 closes at 15:30:00.000. That makes
        // minute(time_close) == 30, so a condition such as
        // `minute(time_close) >= 30` holds. Subtracting one millisecond
        // would give 15:29:59.999 and minute 29.
        //
        // The DAY/WEEK/MONTH branches below also use exact boundaries.
        // On a 24x7 UTC chart, time_close("D") - time("D") is 86400000
        // milliseconds, not 86399999.
        // Query the shared writer with the input stamp, not a grid label:
        // a short final bucket or late-open prefix cannot use open + width.
        // The valid nonempty session-argument path returns before this helper.
        return session_intraday_bucket_end_ms(bar_ms, sec, sym_tz, sym_session);
    }

    const int64_t open_ms = compute_tf_open_ms(bar_ms, tf, tz, sym_tz, sym_session);
    time_t osec = static_cast<time_t>(open_ms / 1000);
    if (cp != CalendarPeriod::NONE && utc_zone(tz) && in_civil_span(static_cast<int64_t>(osec))) {
        // What mktime answers below under TZ=UTC, where it is civil arithmetic:
        // the next period's 00:00 (the next day, seven days on, the first of the
        // next month), without switching the process TZ to UTC.
        const int64_t days = static_cast<int64_t>(osec) / 86400
            - (static_cast<int64_t>(osec) % 86400 < 0 ? 1 : 0);
        int64_t next = days + (cp == CalendarPeriod::DAY ? 1 : 7);
        if (cp == CalendarPeriod::MONTH) {
            struct tm fields {};
            civil_fields(static_cast<int64_t>(osec), fields);
            next = fields.tm_mon == 11
                ? days_from_civil(fields.tm_year + 1900 + 1, 1, 1)
                : days_from_civil(fields.tm_year + 1900, fields.tm_mon + 2, 1);
        }
        return next * 86400 * 1000;
    }

    tz_util::ScopedTimezone guard(tz);
    struct tm local_tm {};
    localtime_r(&osec, &local_tm);

    if (cp == CalendarPeriod::DAY) {
        local_tm.tm_mday += 1;
        return zoned_calendar_boundary_ms(local_tm);
    }
    if (cp == CalendarPeriod::WEEK) {
        local_tm.tm_mday += 7;
        return zoned_calendar_boundary_ms(local_tm);
    }
    if (cp == CalendarPeriod::MONTH) {
        local_tm.tm_mon += 1;
        local_tm.tm_mday = 1;
        return zoned_calendar_boundary_ms(local_tm);
    }
    return open_ms;
}

struct ArgWindow {
    int start = 0;
    int length = 0;
    int day_offset = 0;
};

struct ArgSession {
    detail::NativeRows<ArgWindow> windows{CacheDefaults::calendar_argument_bytes / 4, {}, {}};
    std::unordered_set<int> days;
    // Only an argument reports an unreadable entry. A symbol can use the
    // other windows of the very same text.
    std::string invalid_entry;
    // A window that starts from this minute on belongs to the next date's
    // evening before, whichever date it opens on (opens_both_evenings).
    int evening_from = std::numeric_limits<int>::max();
    // The most days one of the windows opens before its date, one at least.
    // No market closes for longer than a month: a window that reaches back
    // further is not read.
    static constexpr int kDaysBackLimit = 31;
    int days_back = 1;
};

// The day whose hours an instant reads in a session with several entries: an
// unlisted date's own window while it runs, else the listed day in force. With
// `listed_only` it is always the listed day.
std::optional<native_calendar::ListedDay> entry_day(
        const native_calendar::SessionCalendar* calendar, int64_t ms, bool listed_only = false) {
    if (!calendar || !calendar->dated()) return std::nullopt;
    if (!listed_only)
        if (const auto own = native_calendar::day_at_hand(*calendar, ms)) return own;
    return native_calendar::opened_day(*calendar, ms);
}

const native_calendar::SessionCalendar* session_at(const std::string& session,
                                                    const std::string& tz, int64_t ms) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    const auto day = entry_day(calendar, ms);
    return day ? day->hours : calendar;
}

// The session day's first open and last close, in minutes of the local day,
// over EVERY "HHMM-HHMM" window of `windows` (the session without its day
// mask), in whatever order they are written: what session.ispremarket and
// session.ispostmarket are measured from. False when the session has no
// pre- or post-market: no window parses, one spans 24 hours (start == end, as
// TradingView spells it on OANDA forex, or "0000-2400"), or one wraps
// midnight, so the session day opens on the previous date. TradingView flags
// no bar of such a session pre- or post-market (CME_MINI:ES1!, CBOT:ZC1!,
// OANDA:XAUUSD / EURUSD, BINANCE:ETHUSDT.P; lane K-SESSION-WINDOWS F6).
static bool extended_hours_bounds(const ArgSession& hours, int& first_open,
                                  int& last_close) {
    bool any = false;
    for (const auto& window : hours.windows) {
        const int sm = window.start;
        const int em = sm + window.length;
        if (window.day_offset || window.length >= 1440 || em > 1440)
            return false;
        if (!any || sm < first_open) first_open = sm;
        if (!any || em > last_close) last_close = em;
        any = true;
    }
    return any;
}

// Whether the local time of `local_tm` lies in a window of `windows` whose
// session day is in `days` (1 = Sunday .. 7 = Saturday). A window's session
// day is its start date unless the end time wraps back to or before the
// start time, in which case it is the end date. As recorded on TradingView,
// "1700-1700:23456" opens Monday's session on Sunday at 17:00.
// "1800-0200:23456" admits Sunday 18:00 but not Friday 18:00.
// "2330-2430:23456" keeps Friday's 00:00-00:30 tail on Saturday.
// "0000-0000:23456" follows the calendar's weekdays. A window with explicit
// day offsets counts from its session date: "1830F-2130F:23456" opens for
// Monday on Sunday at 18:30.
bool local_time_in_session_days(const ArgSession& hours, const struct tm& local_tm,
                                const std::unordered_set<int>& days) {
    const int mod = local_tm.tm_hour * 60 + local_tm.tm_min;
    for (const auto& window : hours.windows) {
        const int sm = window.start, em = sm + window.length;
        const int days_ahead = -window.day_offset;
        // `back` days ago the window opened that holds this time of day.
        int back = 0;
        for (int t = mod; t < em; t += 24 * 60, ++back) {
            if (t < sm)
                continue;
            if (days.empty()) return true;
            const int day = ((local_tm.tm_wday - back + days_ahead) % 7 + 7) % 7 + 1;
            if (days.count(day) != 0)
                return true;
        }
    }
    return false;
}

// Project the selected calendar's regular windows into the argument clock.
bool read_arg_session(const std::string& text, const native_calendar::SessionCalendar* calendar,
                      ArgSession& out) {
    const auto append = [&](int sm, int em, int opens, int closes) {
        const int64_t length = session_grid_policy::window_minutes(sm, em, opens, closes);
        if (length <= 0 || length > ArgSession::kDaysBackLimit * 24 * 60
            || opens < -ArgSession::kDaysBackLimit) return;
        out.windows.push_back({sm, static_cast<int>(length), opens});
        out.days_back = std::max(out.days_back, -opens);
    };
    std::uint8_t mask = 0;
    if (calendar) {
        mask = calendar->declared_days();
        if (native_calendar::opens_both_evenings(*calendar)) out.evening_from = calendar->origin_minutes();
        if (calendar->all_day()) append(0, 1440, 0, 0);
        for (const auto& w : calendar->windows())
            append(w.start_minutes(), w.end_minutes(), w.start_day_offset(), w.end_day_offset());
    } else {
        // Arguments may contain overflowing clocks or empty entries.
        native_calendar::WindowText input;
        native_calendar::read_windows(text, input);
        out.invalid_entry = std::move(input.invalid_entry);
        mask = input.mask;
        for (const auto& w : input.windows) append(w.open, w.close, w.start_day_offset, w.end_day_offset);
    }
    if (!mask && out.windows.size() > 1) mask = native_calendar::SessionCalendar::weekdays();
    for (int day = 1; day <= 7; ++day)
        if (mask & (1u << day)) out.days.insert(day);
    return !out.windows.empty();
}

} // namespace

// The epoch instant of a wall-clock minute in `tz` (days since 1970-01-01 *
// 1440 + minutes), read through the offsets decompose_ms_local holds (no
// zone switch per call): the offsets in force a day before and a day after
// give the candidates, and a candidate whose own wall clock reads `minute` is
// the instant -- the first of two in a repeated hour. A minute a switch skips
// reads the first instant after it (native_calendar::resolve_civil, as the
// kernel calendar resolves one).
int64_t wall_minute_ms(int64_t minute, const std::string& tz) {
    if (utc_zone(tz))
        return calendar_boundary_ms_from_seconds(minute * 60);
    // The native civil resolver covers years 1..9999. Outside that range
    // use libc, checking the epoch in seconds before multiplying by 1000.
    if (minute < native_calendar::native_civil_days(1, 1, 1) * 1440
        || minute >= native_calendar::native_civil_days(10000, 1, 1) * 1440) {
        const int64_t day = floor_div(minute, 1440);
        const auto date = native_calendar::native_civil_date(day);
        std::tm fields{};
        fields.tm_year = static_cast<int>(date.year - 1900);
        fields.tm_mon = date.month - 1;
        fields.tm_mday = date.day;
        tz_util::ScopedTimezone guard(tz);
        return zoned_calendar_boundary_ms(fields, 0, static_cast<int>(minute - day * 1440));
    }
    // Mostly the offset in force a day before still holds at the instant. Then no earlier one
    // reads `minute`, and nothing else has to be asked.
    const int64_t seconds = minute * 60;
    if (const auto* stretch = interval_at(tz, seconds - 86400)) {
        const int64_t instant = seconds - stretch->gmtoff;
        if (stretch->lo <= instant && instant <= stretch->hi) return instant * 1000;
    }
    const int64_t naive = minute * 60000;
    bool found = false;
    int64_t best = 0;
    for (const int64_t probe : {naive - kMsPerDay, naive + kMsPerDay}) {
        struct tm at {};
        decompose_ms_local(probe, tz, at);
        const int64_t candidate = naive - static_cast<int64_t>(at.tm_gmtoff) * 1000;
        struct tm back {};
        decompose_ms_local(candidate, tz, back);
        const int64_t wall =
            days_from_civil(back.tm_year + 1900, back.tm_mon + 1, back.tm_mday) * 24 * 60
            + back.tm_hour * 60 + back.tm_min;
        if (wall == minute && back.tm_sec == 0 && (!found || candidate < best)) {
            best = candidate;
            found = true;
        }
    }
    if (found)
        return best;
    const int64_t day = floor_div(minute, 1440);
    const int of_day = static_cast<int>(minute - day * 1440);
    const auto date = native_calendar::native_civil_date(day);
    if (const auto r = native_calendar::resolve_civil(tz, static_cast<int>(date.year), date.month,
                                                      date.day, of_day / 60, of_day % 60)) {
        return r->epoch_ms;
    }
    return naive;
}

namespace {

struct ArgDayBar {
    bool traded = false;
    int64_t open_ms = 0;
    int64_t close_ms = 0;
};

// The offset switch whose wall time, read on the offset before it, falls on a
// local date: the first instant on the new offset, both offsets in seconds
// east of UTC, and the
// switch's pre-transition wall time -- 02:00 in New York both ways, 02:00 in
// London in autumn and 01:00 in spring.
struct DaySwitch {
    bool has = false;
    int64_t at_ms = 0;
    long pre_s = 0;
    long post_s = 0;
    int pre_wall_minute = 0;
};

// One window of a session argument on one session day, as TradingView's
// session clock reads it across a switch (session_argument_intraday_bar).
// `clock`: the window opens before 24:00 and lasts less than a day, so the
// clock reads it; any other spelling keeps its plain wall-clock instance
// [open_ms, end_ms). `deviates`: it starts or ends at the date's switch's
// pre-transition wall time and reads the post-transition offset throughout.
struct WallOccurrence {
    bool traded = false;
    bool clock = false;
    bool overnight = false;
    bool deviates = false;
    int start_minute = 0;
    int end_minute = 0;
    int64_t length_ms = 0;
    int64_t start_wall = 0;  // wall clock, ms since 1970-01-01 read as UTC
    int64_t end_wall = 0;
    long post_s = 0;
    int64_t open_ms = 0;     // the first instant in the window
    int64_t end_ms = 0;      // its end instant
};

// One session argument in one zone, read once per run: its windows and day
// list, and each session day's D bar (per chart kind) and window instances,
// resolved once. A script's several session sites, in several zones, keep one
// entry each, so reading one never evicts another's days. The session clock's
// switch and occurrences of a day are kept apart from the plain instances, so
// the two readings never mix.
struct WallWindow { int64_t first, second; };
using DayWindows = detail::NativeRows<WallWindow>;
using Occurrences = detail::NativeRows<WallOccurrence>;

// A period of `count` days: its first date, and the first one after it.
struct ArgDates {
    int64_t first = 0, next = 0;
    int count = 0;
};

// Reading a text is independent of the bar and timeframe. A calendar is
// borrowed only for its generation, including the answer that the strict
// calendar could not read the text. The argument clock can still read it.
enum class SessionForm { Unknown, Hours, NoHours, Zone };

struct ArgCache {
    struct Day {
        int64_t day = 0;
        bool used = false;
        bool bar_done[2] = {false, false};
        ArgDayBar bar[2];
        std::unique_ptr<DayWindows> windows[2];
        bool switch_done = false;
        DaySwitch day_switch;
        std::unique_ptr<Occurrences> occurrences;
    };
    static constexpr std::size_t kEntries = 32;
    static constexpr int kDays = 64;
    static constexpr auto list_bytes = CacheDefaults::calendar_argument_bytes / 4 / kDays;
    std::string session;
    std::string tz;
    uint64_t generation = 0;
    std::optional<const native_calendar::SessionCalendar*> calendar;
    SessionForm form = SessionForm::Unknown;
    bool parsed_ready = false;
    bool ok = false;
    // utc_zone(tz), once asked (arg_cache_utc).
    bool utc_known = false;
    bool utc = false;
    ArgSession parsed;
    Day days[kDays];
    ArgDates dates;  // the last answer of arg_dates
    uint64_t used_at = 0;
};

ArgCache& arg_entry(const std::string& session, const std::string& tz, uint64_t generation) {
    thread_local std::vector<std::unique_ptr<ArgCache>> entries;
    thread_local uint64_t clock = 0;
    for (auto& entry : entries) {
        if (entry->generation == generation && entry->session == session && entry->tz == tz) {
            entry->used_at = ++clock;
            // The next bar usually asks for the same text. Move the owner,
            // not the object that a caller may be using.
            if (&entry != &entries.front()) std::swap(entry, entries.front());
            return *entries.front();
        }
    }
    if (entries.size() < ArgCache::kEntries) {
        entries.push_back(std::make_unique<ArgCache>());
    } else {
        auto oldest = std::min_element(entries.begin(), entries.end(),
                                       [](const std::unique_ptr<ArgCache>& a,
                                          const std::unique_ptr<ArgCache>& b) {
                                           return a->used_at < b->used_at;
                                       });
        std::swap(*oldest, entries.back());
        entries.back() = std::make_unique<ArgCache>();
    }
    ArgCache& entry = *entries.back();
    entry.session = session;
    entry.tz = tz;
    entry.generation = generation;
    entry.used_at = ++clock;
    return entry;
}

// The entry of a text whose hours at the instant (session_at) are known.
ArgCache& arg_cache_of(const std::string& text, const std::string& tz,
                       const native_calendar::SessionCalendar* calendar) {
    // Share a selected schedule by its literal. With no matching weekday,
    // keep the full argument as the key: the empty literal means all day.
    const auto& session = calendar && calendar->day_mask() ? calendar->literal() : text;
    ArgCache& entry = arg_entry(session, tz, tz_util::ZoneRestoreScope::calendar_generation());
    if (!entry.parsed_ready) {
        entry.ok = read_arg_session(session, calendar, entry.parsed);
        entry.parsed_ready = true;
    }
    return entry;
}

ArgCache* arg_text(const std::string& session, const std::string& tz) {
    const auto generation = tz_util::ZoneRestoreScope::calendar_generation();
    return generation ? &arg_entry(session, tz, generation) : nullptr;
}

const native_calendar::SessionCalendar* arg_calendar(const std::string& session, const std::string& tz) {
    auto* text = arg_text(session, tz);
    if (!text) return native_calendar::kept_calendar(session, tz);
    if (!text->calendar) text->calendar = native_calendar::kept_calendar(session, tz);
    return *text->calendar;
}

ArgCache& arg_cache(const std::string& text, const std::string& tz, int64_t ms) {
    return arg_cache_of(text, tz, session_at(text, tz, ms));
}

ArgCache::Day& arg_cache_day(ArgCache& cache, int64_t day) {
    ArgCache::Day& slot =
        cache.days[static_cast<std::size_t>(((day % ArgCache::kDays) + ArgCache::kDays)
                                            % ArgCache::kDays)];
    if (!slot.used || slot.day != day) {
        slot = ArgCache::Day{};
        slot.used = true;
        slot.day = day;
    }
    return slot;
}

// Session day `day` (days since 1970-01-01, the date in the zone) of the
// cached session: its D bar, not traded on a day the list leaves out. On a
// daily-or-higher chart a Saturday window that does not wrap ends at the
// week's end.
ArgDayBar arg_day_bar(ArgCache& cache, int64_t day, bool daily_chart) {
    ArgCache::Day& slot = arg_cache_day(cache, day);
    const int kind = daily_chart ? 1 : 0;
    if (slot.bar_done[kind])
        return slot.bar[kind];
    const ArgSession& s = cache.parsed;
    ArgDayBar bar;
    const int weekday = static_cast<int>(((day + 4) % 7 + 7) % 7) + 1;  // 1970-01-01: Thursday
    if (s.days.empty() || s.days.count(weekday) != 0) {
        int64_t first = 0;
        int64_t last = 0;
        for (std::size_t k = 0; k < s.windows.size(); ++k) {
            const ArgWindow& w = s.windows[k];
            const int64_t start = (day + w.day_offset) * 24 * 60 + w.start;
            int64_t end = start + w.length;
            if (daily_chart && weekday == 7 && w.day_offset == 0)
                end = std::min(end, (day + 1) * 24 * 60);
            if (k == 0 || start < first) first = start;
            if (k == 0 || end > last) last = end;
        }
        bar.open_ms = wall_minute_ms(first, cache.tz);
        bar.close_ms = wall_minute_ms(last, cache.tz);
        bar.traded = bar.close_ms > bar.open_ms;
    }
    slot.bar_done[kind] = true;
    slot.bar[kind] = bar;
    return bar;
}

using native_calendar::night_from;
using native_calendar::opening_day;

// Session day `day` of a symbol's own hours.
ArgDayBar symbol_day_bar(ArgCache& cache, int64_t day, int night) {
    const auto& windows = cache.parsed.windows;
    ArgDayBar bar = arg_day_bar(cache, day, false);
    if (!bar.traded || std::all_of(windows.begin(), windows.end(), [&](const ArgWindow& w) {
            return opening_day(w.day_offset, w.start, night) == w.day_offset;
        })) return bar;
    int64_t first = std::numeric_limits<int64_t>::max();
    int64_t last = std::numeric_limits<int64_t>::min();
    for (const ArgWindow& w : windows) {
        const int64_t start = (day + opening_day(w.day_offset, w.start, night)) * 24 * 60 + w.start;
        first = std::min(first, start);
        last = std::max(last, start + w.length);
    }
    bar.open_ms = wall_minute_ms(first, cache.tz);
    bar.close_ms = wall_minute_ms(last, cache.tz);
    return bar;
}

// The key of the D / W / M period a session day's date falls in: the day, its
// Monday-start week (1969-12-29 is day -3), or year * 12 + month - 1.
int64_t arg_period_key(int64_t day, CalendarPeriod period) {
    if (period == CalendarPeriod::WEEK)
        return floor_div(day + 3, 7);
    if (period == CalendarPeriod::MONTH) {
        const native_calendar::NativeCivilDate date = native_calendar::native_civil_date(day);
        return static_cast<int64_t>(date.year) * 12 + (date.month - 1);
    }
    return day;
}

// The first date of period `key`.
int64_t arg_period_first_day(int64_t key, CalendarPeriod period) {
    if (period == CalendarPeriod::WEEK)
        return key * 7 - 3;
    if (period == CalendarPeriod::MONTH) {
        const int64_t year = floor_div(key, 12);
        return days_from_civil(year, key - year * 12 + 1, 1);
    }
    return key;
}

// The period of `count` days that holds `day`. The text counts the weekdays it names,
// from 1 January of each year on, so the last period of a year can hold fewer.
const ArgDates& arg_dates(ArgCache& cache, int64_t day, int count) {
    ArgDates& held = cache.dates;
    if (held.count == count && held.first <= day && day < held.next)
        return held;
    const auto& named = cache.parsed.days;
    const int64_t year = native_calendar::native_civil_date(day).year;
    const int64_t end = days_from_civil(year + 1, 1, 1);
    held = {day, end, count};
    int left = 1;  // named dates up to the next period's first
    for (int64_t date = days_from_civil(year, 1, 1); date < end; ++date) {
        const int weekday = static_cast<int>(((date + 4) % 7 + 7) % 7) + 1;  // 1970-01-01: Thursday
        if ((!named.empty() && named.count(weekday) == 0) || --left != 0)
            continue;
        if (date > day) {
            held.next = date;
            break;
        }
        held.first = date;
        left = count;
    }
    return held;
}

enum class IntradaySession { Argument, Symbol };

// The window instances of session day `day` of the cached session in epoch
// ms, [open, close) each, none on a day the list leaves out.
// For a masked multi-window symbol, test each window's opening day instead of `day`.
const DayWindows& arg_day_windows(
        ArgCache& cache, int64_t day, bool mask_by_open) {
    ArgCache::Day& slot = arg_cache_day(cache, day);
    if (slot.windows[mask_by_open]) return *slot.windows[mask_by_open];
    auto windows = std::make_unique<DayWindows>(ArgCache::list_bytes, "", ScratchIoPolicy{});
    const ArgSession& s = cache.parsed;
    const auto listed = [&](int64_t date) {  // 1970-01-01: Thursday
        return s.days.empty() || s.days.count(static_cast<int>(((date + 4) % 7 + 7) % 7) + 1) != 0;
    };
    for (const ArgWindow& w : s.windows) {
        const auto mask_day = mask_by_open ? day + w.day_offset : day;
        const bool evening = mask_by_open && w.start >= s.evening_from && listed(mask_day + 1);
        if (!listed(mask_day) && !evening)
            continue;
        const int64_t start = (day + w.day_offset) * 24 * 60 + w.start;
        const int64_t open_ms = wall_minute_ms(start, cache.tz);
        const int64_t close_ms = wall_minute_ms(start + w.length, cache.tz);
        if (close_ms > open_ms)
            windows->push_back({open_ms, close_ms});
    }
    slot.windows[mask_by_open] = std::move(windows);
    return *slot.windows[mask_by_open];
}

// ---------------------------------------------------------------------------
// TradingView's session clock across an offset switch (TradingView tapes of
// synthetic BINANCE:ETHUSDT.P 15 scripts: ten controls exported twice,
// byte-identical, and one earlier overnight tape;
// tests/fixtures/session_transition_clock). In the zone, a window's
// occurrence is a day window on its date D, or an overnight window ending on
// D.
//  1. An occurrence deviates when D has a switch and the window starts or
//     ends at the switch's pre-transition wall time (New York 02:00 both ways,
//     London 02:00 in autumn and 01:00 in spring).
//  2. A deviating occurrence reads the post-transition offset throughout: it
//     ends at D@end - post offset, owns the bars after the previous date's
//     occurrence's end up to and including its own end, and such a bar is in
//     the session when its time of day on the post-transition offset is in
//     the window -- so New York's 1800-0200 opens at 18:00 EST (23:00 UTC) on
//     2025-11-01, not 18:00 EDT, and reads 06:15-06:45 UTC that morning.
//  3. Any other bar: a day window holds [I(D, start), I(D, end)), a repeated
//     wall time on its earlier instant and a skipped one on the
//     post-transition offset unmoved (wall - post offset); an overnight window
//     holds the wall clock [(D-1)@start, D@end) before I(D, end), a repeated
//     end on its later instant -- both passes of the repeated hour, cut at a
//     skipped end unmoved.
// The bar's value is its tf bar counted from the occurrence's first instant,
// as before; a deviating occurrence opens at D'@start - post offset (D' the
// start's date), and a bar it owns before that reads the window instance on
// the post-transition offset that holds it.
// What the tapes pin: a script's own session argument to time() /
// time_close() (a 24x7 UTC symbol, New York and London switches). Other zones
// follow the same form untaped, and so does a symbol with such hours of its
// own, because one text of hours means the same hours, whoever gives it: the
// Pine host reads the chart's own bar close here (symbol_session_time_close).
// No tape has a symbol session with an endpoint at its zone's switch hour.
// ---------------------------------------------------------------------------

namespace detail_clock {

constexpr int64_t kMsPerMinute = 60000;
constexpr int64_t kMsPerHour = 3600000;

long offset_at(int64_t ms, const std::string& tz) {
    struct tm at {};
    decompose_ms_local(ms, tz, at);
    return static_cast<long>(at.tm_gmtoff);
}

// The switch of local date `day` in `tz` (one at most a day: switches of a
// zone are months apart), by the offsets read before and after every
// instant of the date and the exact second bisected between them.
DaySwitch find_day_switch(int64_t day, const std::string& tz) {
    DaySwitch out;
    const int64_t midnight = day * kMsPerDay;
    const int64_t lo = midnight - 16 * kMsPerHour;              // offsets reach +14 h
    const int64_t hi = midnight + kMsPerDay + 14 * kMsPerHour;  // and -12 h
    const long before = offset_at(lo, tz);
    if (offset_at(hi, tz) == before)
        return out;
    int64_t a = lo / 1000;
    int64_t b = hi / 1000;
    while (b - a > 1) {
        const int64_t mid = a + (b - a) / 2;
        if (offset_at(mid * 1000, tz) == before)
            a = mid;
        else
            b = mid;
    }
    const int64_t wall = b * 1000 + static_cast<int64_t>(before) * 1000;
    if (floor_div(wall, kMsPerDay) != day)
        return out;
    out.has = true;
    out.at_ms = b * 1000;
    out.pre_s = before;
    out.post_s = offset_at(out.at_ms, tz);
    out.pre_wall_minute = static_cast<int>((wall - midnight) / kMsPerMinute);
    return out;
}

}  // namespace detail_clock

const DaySwitch& arg_day_switch(ArgCache& cache, int64_t day) {
    ArgCache::Day& slot = arg_cache_day(cache, day);
    if (!slot.switch_done) {
        slot.day_switch = detail_clock::find_day_switch(day, cache.tz);
        slot.switch_done = true;
    }
    return slot.day_switch;
}

// The instant of wall-clock minute `minute` (days since 1970-01-01 * 1440 +
// minutes) on the session clock: the one instant whose wall clock reads it,
// the earlier of a repeated one (the later when `later`), and a skipped one
// on the post-transition offset, unmoved; `skipped` reports the last.
int64_t clock_wall_instant(ArgCache& cache, int64_t minute, bool later, bool* skipped) {
    const int64_t naive = minute * detail_clock::kMsPerMinute;
    const int64_t date = floor_div(minute, 24 * 60);
    const DaySwitch& sw = arg_day_switch(cache, date);
    long offsets[2] = {0, 0};
    int count = 0;
    if (sw.has) {
        offsets[count++] = sw.pre_s;
        offsets[count++] = sw.post_s;
    } else {
        const int64_t noon = date * kMsPerDay + 12 * detail_clock::kMsPerHour;
        const long guess = detail_clock::offset_at(noon, cache.tz);
        offsets[count++] =
            detail_clock::offset_at(noon - static_cast<int64_t>(guess) * 1000, cache.tz);
    }
    bool found = false;
    int64_t instant = 0;
    for (int k = 0; k < count; ++k) {
        const int64_t candidate = naive - static_cast<int64_t>(offsets[k]) * 1000;
        if (detail_clock::offset_at(candidate, cache.tz) != offsets[k])
            continue;
        instant = candidate;
        found = true;
        if (!later)
            break;
    }
    if (skipped != nullptr)
        *skipped = !found;
    if (found)
        return instant;
    return naive - static_cast<int64_t>(sw.has ? sw.post_s : offsets[0]) * 1000;
}

// Every window's occurrence on session day `day` of the cached session, in
// the order of its windows.
const Occurrences& arg_day_occurrences(ArgCache& cache, int64_t day) {
    ArgCache::Day& slot = arg_cache_day(cache, day);
    if (slot.occurrences) return *slot.occurrences;
    const ArgSession& s = cache.parsed;
    const int weekday = static_cast<int>(((day + 4) % 7 + 7) % 7) + 1;  // 1970-01-01: Thursday
    const bool traded = s.days.empty() || s.days.count(weekday) != 0;
    auto out = std::make_unique<Occurrences>(ArgCache::list_bytes, "", ScratchIoPolicy{});
    for (std::size_t k = 0; k < s.windows.size(); ++k) {
        const ArgWindow& w = s.windows[k];
        WallOccurrence o{};
        o.traded = traded;
        const int64_t start = (day + w.day_offset) * 24 * 60 + w.start;
        const int64_t end = start + w.length;
        o.start_wall = start * detail_clock::kMsPerMinute;
        o.end_wall = end * detail_clock::kMsPerMinute;
        o.length_ms = static_cast<int64_t>(w.length) * detail_clock::kMsPerMinute;
        // The clock knows a window by its own date's switch, so not one that
        // names other days: that one keeps its plain instances.
        const bool past_midnight = w.start + w.length > 24 * 60;
        o.clock = w.start >= 0 && w.start < 24 * 60 && w.length > 0 && w.length < 24 * 60
            && (w.day_offset == 0 || (w.day_offset == -1 && past_midnight));
        if (!o.clock) {
            o.open_ms = wall_minute_ms(start, cache.tz);
            o.end_ms = wall_minute_ms(end, cache.tz);
            out->push_back(o);
            continue;
        }
        // The window's date D is the session day: the day it opens, or the
        // day it ends for one past midnight (read_arg_session's day_offset).
        o.overnight = past_midnight;
        o.start_minute = w.start;
        o.end_minute = o.overnight ? w.start + w.length - 24 * 60 : w.start + w.length;
        const DaySwitch& sw = arg_day_switch(cache, day);
        o.deviates = sw.has && (sw.pre_wall_minute == o.end_minute
                                || sw.pre_wall_minute == o.start_minute);
        if (o.deviates) {
            o.post_s = sw.post_s;
            o.open_ms = o.start_wall - static_cast<int64_t>(sw.post_s) * 1000;
            o.end_ms = o.end_wall - static_cast<int64_t>(sw.post_s) * 1000;
            out->push_back(o);
            continue;
        }
        o.end_ms = clock_wall_instant(cache, end, o.overnight, nullptr);
        bool skipped = false;
        o.open_ms = clock_wall_instant(cache, start, false, &skipped);
        // An overnight window opens where the wall clock first reads its
        // start: the switch itself for a start the switch skips.
        if (o.overnight && skipped)
            o.open_ms = arg_day_switch(cache, floor_div(start, 24 * 60)).at_ms;
        out->push_back(o);
    }
    ArgCache::Day& kept = arg_cache_day(cache, day);
    kept.occurrences = std::move(out);
    return *kept.occurrences;
}

// The occurrences of session day `day` when its ring slot already holds them
// (arg_day_occurrences then returns them and changes nothing), else null.
const Occurrences* resolved_occurrences(const ArgCache& cache, int64_t day) {
    const ArgCache::Day& slot =
        cache.days[static_cast<std::size_t>(((day % ArgCache::kDays) + ArgCache::kDays)
                                            % ArgCache::kDays)];
    return slot.used && slot.day == day ? slot.occurrences.get() : nullptr;
}

// utc_zone(cache.tz), asked once per entry: the answer depends on the zone's
// spelling alone, as every memo slot holding a spelling records
// normalize_timezone_for_posix's reading of it. Asked where the reading
// first needs it, so a spelling that throws still throws there.
bool arg_cache_utc(ArgCache& cache) {
    if (!cache.utc_known) {
        cache.utc = utc_zone(cache.tz);
        cache.utc_known = true;
    }
    return cache.utc;
}

// The stretch of time around an instant in which a reading finds the same
// window, or none. On one local date with one offset, only the opening or the
// close of a window that the reading looked at can end it.
struct Steady {
    int64_t from = 0;
    int64_t until = 0;
    // The bars in it: `step` each from `opens` on, the last one up to `closes`.
    // Without a step they are one bar.
    int64_t opens = 0;
    int64_t closes = 0;
    int64_t step = 0;

    static Steady everywhere() {
        Steady all;
        all.from = std::numeric_limits<int64_t>::min();
        all.until = std::numeric_limits<int64_t>::max();
        return all;
    }
    void look_at(int64_t ms, int64_t open, int64_t close) {
        for (const int64_t edge : {open, close}) {
            if (edge <= ms) from = std::max(from, edge);
            else until = std::min(until, edge);
        }
    }
    // More than such windows decides, so the reading holds for its instant only.
    void none() { from = until = 0; }
};

// session_argument_intraday_bar on the session clock (the rule above): the
// latest occurrence that holds `bar_ms` -- by session day, then by open, as
// the plain reading picks -- cut into tf bars from its first instant.
bool clock_intraday_bar(int64_t bar_ms, ArgCache& cache, int64_t tf_ms, int64_t& open_ms,
                        int64_t& close_ms, Steady& steady) {
    struct tm local {};
    decompose_ms_local(bar_ms, cache.tz, local);
    const int64_t today = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    const int64_t wall = bar_ms + static_cast<int64_t>(local.tm_gmtoff) * 1000;
    // The scans below read days today - 5 .. today + 2. Each day's occurrences
    // are asked of the cache at its first read, in the order the scans reach
    // it; a later read is the same vector, since resolving a day touches only
    // the days next to it and no two days within ten share a ring slot.
    const Occurrences* asked[8] = {};
    const auto occurrences = [&](int64_t d) -> const Occurrences& {
        const Occurrences*& entry = asked[d - (today - 5)];
        if (entry == nullptr) {
            entry = resolved_occurrences(cache, d);
            if (entry == nullptr)
                entry = &arg_day_occurrences(cache, d);
        }
        return *entry;
    };
    bool found = false;
    int64_t best_day = 0;
    int64_t best_start = 0;
    int64_t best_end = 0;
    for (std::size_t k = 0; k < cache.parsed.windows.size(); ++k) {
        bool held = false;
        int64_t day = 0;
        int64_t start = 0;
        int64_t end = 0;
        if (!occurrences(today)[k].clock) {
            // A window the clock does not read: its plain instances, as the
            // plain reading scans them (one spelled past a day reaches back).
            // Its date can lie beyond the days the other scans hold.
            for (int64_t d = today + cache.parsed.days_back; d >= today - 5 && !held; --d) {
                const WallOccurrence& o = arg_day_occurrences(cache, d)[k];
                if (o.traded) steady.look_at(bar_ms, o.open_ms, o.end_ms);
                if (o.traded && o.end_ms > o.open_ms && o.open_ms <= bar_ms && bar_ms < o.end_ms) {
                    held = true;
                    day = d;
                    start = o.open_ms;
                    end = o.end_ms;
                }
            }
        } else {
            // Rule 2: a deviating occurrence owns (previous end, own end].
            bool owned = false;
            for (int64_t d = today - 1; d <= today + 2 && !owned; ++d) {
                const WallOccurrence& o = occurrences(d)[k];
                if (!o.traded || !o.deviates || bar_ms > o.end_ms)
                    continue;
                if (occurrences(d - 1)[k].end_ms >= bar_ms)
                    continue;
                owned = true;
                const int64_t post_wall = bar_ms + static_cast<int64_t>(o.post_s) * 1000;
                const int64_t post_day = floor_div(post_wall, kMsPerDay);
                const int64_t of_day = post_wall - post_day * kMsPerDay;
                const int64_t from = o.start_minute * detail_clock::kMsPerMinute;
                const int64_t to = o.end_minute * detail_clock::kMsPerMinute;
                const bool in = o.overnight ? (of_day >= from || of_day < to)
                                            : (of_day >= from && of_day < to);
                if (in) {
                    const int64_t opened = o.overnight && of_day < from ? post_day - 1 : post_day;
                    held = true;
                    day = d;
                    start = opened * kMsPerDay + from - static_cast<int64_t>(o.post_s) * 1000;
                    end = start + o.length_ms;
                }
            }
            // Rule 3: the other occurrences.
            for (int64_t d = today + 2; d >= today - 2 && !owned && !held; --d) {
                const WallOccurrence& o = occurrences(d)[k];
                if (!o.traded || o.deviates)
                    continue;
                steady.look_at(bar_ms, o.open_ms, o.end_ms);
                const bool in = o.overnight
                    ? o.start_wall <= wall && wall < o.end_wall && bar_ms < o.end_ms
                    : o.open_ms <= bar_ms && bar_ms < o.end_ms;
                if (in) {
                    held = true;
                    day = d;
                    start = o.open_ms;
                    end = o.end_ms;
                }
            }
        }
        if (held && (!found || day > best_day || (day == best_day && start > best_start))) {
            found = true;
            best_day = day;
            best_start = start;
            best_end = end;
        }
    }
    if (!found)
        return false;
    open_ms = best_start + (bar_ms - best_start) / tf_ms * tf_ms;
    close_ms = std::min(open_ms + tf_ms, best_end);
    steady.opens = best_start;
    steady.closes = best_end;
    steady.step = tf_ms;
    return true;
}

// The session argument's intraday bar of `tf_ms` that holds `bar_ms`: the
// latest window instance that holds it, cut into tf bars from its open, the
// last one closing at the window's close. False (na) when no window holds it.
// Outside UTC it follows the offset change, for a session argument and for
// the symbol's own hours alike. Where the symbol's grid counts a break, a bar
// can open in the break and trade only behind it.
bool session_argument_intraday_bar(int64_t bar_ms, const std::string& session,
                                   const std::string& tz, int64_t tf_ms, int64_t& open_ms,
                                   int64_t& close_ms, IntradaySession use, Steady& steady) {
    const auto* calendar = arg_calendar(session, tz);
    if (calendar && calendar->dated()) steady.none();
    const auto entry = entry_day(calendar, bar_ms);
    if (entry) calendar = entry->hours;
    ArgCache& cache = arg_cache_of(session, tz, calendar);
    if (tf_ms <= 0 || !cache.ok)
        return false;
    if (!entry && !arg_cache_utc(cache)
        && (!calendar || !calendar->has_grid_marks()))
        return clock_intraday_bar(bar_ms, cache, tf_ms, open_ms, close_ms, steady);
    bool found = false;
    bool reopens = false;  // trading begins inside the bar, behind its open
    int64_t start = 0;
    int64_t end = 0;
    const auto hold = [&](int64_t first, int64_t second) {
        steady.look_at(bar_ms, first, second);
        if (bar_ms < first && first - bar_ms < tf_ms) reopens = true;
        if (first <= bar_ms && bar_ms < second && (!found || first > start)) {
            found = true;
            start = first;
            end = second;
        }
    };
    if (entry) {
        // Several entries: the day in force knows when its windows open.
        for (const auto& w : calendar->windows()) {
            const int64_t opens = entry->open_of(w);
            const int64_t closes = opens + session_grid_policy::window_minutes(w);
            hold(wall_minute_ms(opens, tz), wall_minute_ms(std::min(closes, entry->closes), tz));
        }
        if (calendar->all_day()) hold(wall_minute_ms(entry->opens, tz), wall_minute_ms(entry->closes, tz));
    } else {
        const bool mask_by_open = use == IntradaySession::Symbol &&
            native_calendar::window_mask_calendar(session, tz, bar_ms) != nullptr;
        struct tm local {};
        decompose_ms_local(bar_ms, tz, local);
        const int64_t today = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
        // A window past midnight opens the day before its day, or as many days
        // before as it names; one spelled longer than a day ("0000-9959")
        // reaches a few days on.
        for (int64_t d = today + cache.parsed.days_back; d >= today - 5 && !found; --d)
            for (const auto& window : arg_day_windows(cache, d, mask_by_open))
                hold(window.first, window.second);
    }
    const bool marked = calendar && calendar->has_grid_marks();
    const bool in_break = !found && reopens && marked && use == IntradaySession::Symbol;
    if (!found && !in_break) return false;
    if (marked) {
        // By this text alone, also where it is the symbol's: a script's own
        // hours don't follow the dates that the run lists.
        const internal::TradingCalendarScope text(nullptr, nullptr, nullptr);
        open_ms = session_intraday_bucket_open_ms(bar_ms, tf_ms / 1000, tz, cache.session);
        close_ms = session_intraday_bucket_end_ms(bar_ms, tf_ms / 1000, tz, cache.session);
        steady.none();  // the feed's late opens count here too
        // Ahead of the day's first open the grid is still the one that has ended.
        if (in_break && close_ms <= bar_ms) return false;
    } else {
        open_ms = start + (bar_ms - start) / tf_ms * tf_ms;
        close_ms = std::min(open_ms + tf_ms, end);
        steady.opens = start;
        steady.closes = end;
        steady.step = tf_ms;
    }
    return true;
}

// What a symbol lists for one date. A session of its own counts on any weekday
// and comes before a holiday on the same date, as on the symbol's clock
// (TradingCalendarScope::corrected_day).
enum class ListedDate { None, Session, Holiday };

ListedDate listed_date(const SymInfo& symbol, int64_t day) {
    const auto date = native_calendar::native_civil_date(day);
    const auto key = date.year * 10000 + date.month * 100 + date.day;
    const auto& rows = symbol.session_corrections;
    if (std::any_of(rows.begin(), rows.end(),
                    [key](const auto& row) { return row.first == key; }))
        return ListedDate::Session;
    const auto& holidays = symbol.session_holidays;
    if (std::find(holidays.begin(), holidays.end(), key) != holidays.end())
        return ListedDate::Holiday;
    return ListedDate::None;
}

// The session argument's bar of `period` that holds `bar_ms`: its open and its
// close (time_close's, which depends on `daily_chart` for W and M). False
// (na) when no bar holds it. `count` joins several days, weeks or months into one bar.
// With `symbol` the text is that symbol's own hours, read on its calendar: Monday
// to Friday unless the text names its days, and no session on a listed holiday.
// A day with hours of its own changes them, too: those of the chart are that
// day's, and others end as much earlier or later as the chart's do. A text that
// names dates says itself when such others end.
// `steady` gets the stretch in which the same bar answers.
bool session_argument_bar(int64_t bar_ms, const std::string& session, const std::string& tz,
                          CalendarPeriod period, bool daily_chart, int64_t& open_ms,
                          int64_t& close_ms, int count = 1, const SymInfo* symbol = nullptr,
                          Steady* steady = nullptr) {
    const auto* calendar = arg_calendar(session, tz);
    const bool dated = calendar && calendar->dated();
    if (steady && dated) steady->none();
    ArgCache* hours = &(dated ? arg_cache(session, tz, bar_ms) : arg_cache_of(session, tz, calendar));
    if (!hours->ok)
        return false;
    const int days_back = hours->parsed.days_back;
    const auto entry = entry_day(calendar, bar_ms, symbol != nullptr);
    // The bar of session day `d` by the text, whether or not the symbol lists a holiday.
    const auto text_bar = [&](int64_t d) {
        if (entry) {
            // Every dated day can have a text of its own. Enough of them end the
            // loan of this calendar, so ask for it again.
            calendar = native_calendar::kept_calendar(session, tz);
            if (const auto listed = native_calendar::listed_from(*calendar, d); listed && listed->date == d)
                return ArgDayBar{true, wall_minute_ms(listed->opens, tz), wall_minute_ms(listed->closes, tz)};
            if (!calendar->on_day(d).valid()) return ArgDayBar{};  // no entry holds this date
        }
        // Without dates every day has the hours found above.
        ArgDayBar bar = arg_day_bar(
            dated ? arg_cache(calendar->on_day(d).literal(), tz, bar_ms) : *hours, d, daily_chart);
        if (symbol && calendar && listed_date(*symbol, d) != ListedDate::Session) {
            const auto weekday = ((d + 4) % 7 + 7) % 7 + 1;  // 1970-01-01: Thursday
            if (!(calendar->on_day(d).trading_days() & (1u << weekday)))
                bar.traded = false;
        }
        return bar;
    };
    // The same bar with the hours that the run gives this date.
    const bool of_chart = symbol && session == symbol->session && tz == symbol->timezone;
    const auto day_bar = [&](int64_t d) {
        ArgDayBar bar = text_bar(d);
        if (!symbol || (dated && !of_chart)) return bar;
        const auto listed = internal::TradingCalendarScope::listed_day(d, symbol->timezone, symbol->session);
        if (listed && of_chart) {
            bar = {true, listed->bounds.open, listed->bounds.close};
        } else if (listed) {
            // Hours that would be left without a minute end with the chart's.
            const int64_t close = bar.close_ms + listed->bounds.close - listed->usual_close;
            bar.close_ms = close > bar.open_ms ? close : std::min(bar.close_ms, listed->bounds.close);
        }
        // Hours of single dates are texts of their own. Enough of them end the
        // loan of these, so ask for them again.
        if (!symbol->session_corrections.empty()) {
            calendar = native_calendar::kept_calendar(session, tz);
            if (!dated) hours = &arg_cache_of(session, tz, calendar);
        }
        return bar;
    };
    // The same bar, not traded on a listed holiday.
    const auto session_bar = [&](int64_t d) {
        ArgDayBar bar = day_bar(d);
        if (symbol && listed_date(*symbol, d) == ListedDate::Holiday)
            bar.traded = false;
        return bar;
    };
    struct tm local {};
    decompose_ms_local(bar_ms, tz, local);
    const int64_t today = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    // The latest session day opened by the bar; a window past midnight opens
    // the day before its day, or as many days before as it names, and a list
    // skips at most six days. Of several entries, the day in force opened last;
    // only a session that the symbol lists for a date of its own can follow it.
    int64_t day = 0;
    ArgDayBar held;
    bool found = false;
    const int64_t oldest = entry ? entry->date : today - 8;
    const int64_t newest = entry && !symbol ? entry->date : std::max(oldest, today + days_back);
    for (int64_t d = newest; d >= oldest && !found; --d) {
        const ArgDayBar bar = day_bar(d);
        if (steady && bar.traded) steady->look_at(bar_ms, bar.open_ms, bar.close_ms);
        if (bar.traded && bar.open_ms <= bar_ms) {
            day = d;
            held = bar;
            found = true;
        }
    }
    if (!found)
        return false;
    if (period == CalendarPeriod::DAY && count == 1) {
        if (!session_bar(day).traded || bar_ms >= held.close_ms)
            return false;
        open_ms = held.open_ms;
        close_ms = held.close_ms;
        return true;
    }
    // A holiday still begins its week or month. The period opens at the first
    // session that takes place in it, and has no bar before that.
    const int64_t key = arg_period_key(day, period);
    int64_t first = arg_period_first_day(key, period);
    int64_t next_first = arg_period_first_day(key + 1, period);
    if (period == CalendarPeriod::DAY) {
        const auto& dates = arg_dates(dated ? arg_cache(session, tz, bar_ms) : *hours, day, count);
        first = dates.first;
        next_first = dates.next;
    } else if (count > 1) {
        const auto dates = internal::joined_period(day, period, count);
        first = dates.first;
        next_first = dates.last + 1;
    }
    found = false;
    for (int64_t d = first; d <= day && !found; ++d) {
        const ArgDayBar bar = session_bar(d);
        if (bar.traded) {
            open_ms = bar.open_ms;
            found = true;
        }
    }
    if (!found)
        return false;
    close_ms = held.close_ms;
    if (daily_chart) {
        for (int64_t d = next_first - 1; d >= first; --d) {
            const ArgDayBar bar = session_bar(d);
            if (bar.traded) {
                close_ms = bar.close_ms;
                break;
            }
        }
        return true;
    }
    for (int64_t d = next_first; d < next_first + 62; ++d) {
        const ArgDayBar bar = session_bar(d);
        if (bar.traded) {
            close_ms = bar.open_ms;
            break;
        }
    }
    return true;
}

// The local date that holds `ms`, from its midnight to the next one. Empty
// when a clock changes within two days of it: the changes of one zone lie at
// least six days apart (tl_zones), so one offset at both ends rules them out.
struct LocalDate {
    int64_t from = 0;
    int64_t until = 0;
};

LocalDate quiet_date(int64_t ms, const std::string& tz) {
    if (!in_civil_span(floor_div(ms, 1000)))
        return {};
    const auto offset = [&](int64_t at) {
        return static_cast<int64_t>(detail_clock::offset_at(at, tz)) * 1000;
    };
    const int64_t own = offset(ms);
    const int64_t midnight = floor_div(ms + own, kMsPerDay) * kMsPerDay - own;
    if (offset(midnight - 2 * kMsPerDay) != own || offset(midnight + 3 * kMsPerDay) != own)
        return {};
    return {midnight, midnight + kMsPerDay};
}

// A script's question to its hours, time() or time_close(): all that decides
// the answer besides the instant.
struct SessionQuestion {
    // The bits of `kind`. The session or the zone in the call's own words has
    // to pass the checks of an argument; the same text from the symbol has not.
    static constexpr std::uint8_t kSymbolHours = 1;  // `symbol` is set
    static constexpr std::uint8_t kOwnSession = 2;
    static constexpr std::uint8_t kOwnZone = 4;
    static constexpr std::uint8_t kSymbolReading = 8;  // IntradaySession::Symbol

    static constexpr std::size_t kTexts = 4;
    const std::string* texts[kTexts];  // session, its zone, timeframe, chart's timeframe
    const SymInfo* symbol;
    const internal::TradingSessions* days;  // the list of all trading days of that symbol
    std::uint8_t kind;

    const std::string& session() const { return *texts[0]; }
    const std::string& zone() const { return *texts[1]; }
    const std::string& timeframe() const { return *texts[2]; }
    const std::string& chart_timeframe() const { return *texts[3]; }
    IntradaySession use() const {
        return kind & kSymbolReading ? IntradaySession::Symbol : IntradaySession::Argument;
    }
    // Whether the call wrote these hours itself. They count days of their own.
    bool written() const { return (kind & kOwnSession) != 0; }
};

// A question asked before in this engine call, with the stretch of time in
// which its last answer holds. The zone database and the lists of a symbol do
// not change during a call, so a list is known by its place and length.
struct KeptQuestion {
    uint64_t generation = 0;  // ZoneRestoreScope::calendar_generation, 0 for a free place
    uint64_t used_at = 0;
    Steady stretch;
    const void* lists[3] = {};  // the symbol's corrections, holidays and trading days
    std::size_t listed[3] = {};
    std::uint8_t lengths[SessionQuestion::kTexts] = {};
    std::uint8_t kind = 0;
    bool held = false;  // a bar holds the stretch
    char texts[106] = {};

    bool asks(const SessionQuestion& asked) const {
        if (kind != asked.kind)
            return false;
        const char* own = texts;
        for (std::size_t i = 0; i < SessionQuestion::kTexts; ++i) {
            const std::string& text = *asked.texts[i];
            if (lengths[i] != text.size() || std::memcmp(own, text.data(), text.size()) != 0)
                return false;
            own += text.size();
        }
        return !asked.symbol
            || (lists[0] == asked.symbol->session_corrections.data()
                && listed[0] == asked.symbol->session_corrections.size()
                && lists[1] == asked.symbol->session_holidays.data()
                && listed[1] == asked.symbol->session_holidays.size()
                && lists[2] == asked.days
                && listed[2] == (asked.days ? asked.days->size() : 0));
    }
    bool covers(int64_t ms) const { return stretch.from <= ms && ms < stretch.until; }
    int64_t answer(int64_t ms, bool close) const {
        if (!held)
            return na<int64_t>();
        if (stretch.step == 0)
            return close ? stretch.closes : stretch.opens;
        const int64_t open = stretch.opens + (ms - stretch.opens) / stretch.step * stretch.step;
        return close ? std::min(open + stretch.step, stretch.closes) : open;
    }

    // Keeps the texts of a question that was answered, where they have room.
    // How long the answer holds is worked out when the question comes again: a
    // text that a script makes up for one bar does not.
    void note(const SessionQuestion& asked, uint64_t of_call, uint64_t now) {
        std::size_t length = 0;
        for (const std::string* text : asked.texts)
            length += text->size();
        if (length > sizeof(texts))
            return;
        *this = KeptQuestion{};
        generation = of_call;
        used_at = now;
        kind = asked.kind;
        if (asked.symbol) {
            lists[0] = asked.symbol->session_corrections.data();
            listed[0] = asked.symbol->session_corrections.size();
            lists[1] = asked.symbol->session_holidays.data();
            listed[1] = asked.symbol->session_holidays.size();
            lists[2] = asked.days;
            listed[2] = asked.days ? asked.days->size() : 0;
        }
        char* own = texts;
        for (std::size_t i = 0; i < SessionQuestion::kTexts; ++i) {
            const std::string& text = *asked.texts[i];
            lengths[i] = static_cast<std::uint8_t>(text.size());
            std::memcpy(own, text.data(), text.size());
            own += text.size();
        }
    }
};

struct KeptQuestions {
    KeptQuestion questions[16];
    uint64_t clock = 0;

    // The place that keeps the question. Else null, and `spare` is the place
    // that was not used for the longest time.
    KeptQuestion* find(const SessionQuestion& asked, uint64_t generation, KeptQuestion*& spare) {
        spare = questions;
        for (KeptQuestion& question : questions) {
            if (question.generation == generation && question.asks(asked)) {
                question.used_at = ++clock;
                return &question;
            }
            if (question.used_at < spare->used_at)
                spare = &question;
        }
        return nullptr;
    }
};

// One record for a thread. A call asks for it once and hands it on.
KeptQuestions& kept_questions() noexcept {
    thread_local KeptQuestions kept;
    return kept;
}

}  // anonymous namespace

// ---------------------------------------------------------------------------
// Public session predicate helpers (exposed via session_time.hpp)
// ---------------------------------------------------------------------------

std::size_t native_calendar::argument_window_bytes(const std::string& text, const std::string& tz,
                                                  std::int64_t ms) {
    const auto& cache = arg_cache(text, tz, ms);
    auto bytes = cache.parsed.windows.capacity() * sizeof(ArgWindow);
    for (const auto& day : cache.days) {
        for (const auto& list : day.windows)
            if (list) bytes += list->capacity() * sizeof(WallWindow);
        if (day.occurrences) bytes += day.occurrences->capacity() * sizeof(WallOccurrence);
    }
    return bytes;
}

bool local_time_in_session_windows(const std::string& windows_body,
                                   const struct tm& local_tm) {
    const auto date = days_from_civil(local_tm.tm_year + 1900, local_tm.tm_mon + 1, local_tm.tm_mday);
    const auto ms = (date * 1440 + local_tm.tm_hour * 60 + local_tm.tm_min) * 60000;
    return local_time_in_session_days(arg_cache(windows_body, {}, ms).parsed, local_tm, {});
}

bool passes_session_filter(const std::string& session,
                           const std::string& tz_in,
                           int64_t bar_ms) {
    const std::string& tz = tz_util::resolve_script_timezone(tz_in, "time");
    const auto* cal = arg_calendar(session, tz);
    if (cal && (cal->dated() || native_calendar::masks_window_opens(*cal)))
        return native_calendar::in_session(*cal, bar_ms, native_calendar::window_calendar_memo(*cal))
            || native_calendar::day_at_hand(*cal, bar_ms);
    const auto& hours = arg_cache_of(session, tz, cal).parsed;
    struct tm local_tm {};
    decompose_ms_local(bar_ms, tz, local_tm);  // gmtime_r for UTC (no TZ flip)
    return local_time_in_session_days(hours, local_tm, hours.days);
}

bool session_trades_at(const std::string& session, const std::string& tz, int64_t bar_ms) {
    if (internal::TradingCalendarScope::evening_shut(bar_ms, tz, session)) return false;
    if (const auto day = internal::TradingCalendarScope::corrected_day(bar_ms, tz, session))
        return day->trades_at(bar_ms, tz);
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar) return passes_session_filter(session, tz, bar_ms);
    // A walk asks minute by minute: read each day of several entries once.
    return calendar->dated()
        ? native_calendar::in_session(*calendar, bar_ms, native_calendar::window_calendar_memo(*calendar))
        : native_calendar::in_session(*calendar, bar_ms);
}

// ---------------------------------------------------------------------------
// Session predicate public free functions
// ---------------------------------------------------------------------------
// These predicates share time()'s session calendar; session.is* variables have
// no timezone-taking Pine function of their own.
bool session_in_market(const std::string& session,
                           const std::string& tz,
                           int64_t bar_ms) {
    return passes_session_filter(
        session, tz_util::resolve_script_timezone(tz, "time"), bar_ms);
}

// The hours of a bar's own date, which pre- and post-market surround: before
// the first open the day before is still in force.
static const ArgSession& hours_on_date(const std::string& session, const std::string& tz, int64_t ms) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar || !calendar->dated()) return arg_cache_of(session, tz, calendar).parsed;
    struct tm local {};
    decompose_ms_local(ms, tz, local);
    const auto& hours = calendar->on_day(
        days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday));
    static const ArgSession closed{};
    return hours.valid() ? arg_cache(hours.literal(), tz, ms).parsed : closed;
}

namespace {
int64_t recurring_date(int64_t ms, const std::string& tz, const std::string& session);
ArgDayBar recurring_day(int64_t date, const std::string& tz, const std::string& session);
int64_t open_behind_own_dates(int64_t open, int64_t day, const std::string& tz, const std::string& session,
                              const SymInfo& symbol);

// The extended hours of a bar's own date. Overnight ones begin the evening before.
ArgDayBar extended_day(const std::string& hours, const std::string& tz, const struct tm& local) {
    return recurring_day(days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday), tz, hours);
}
} // namespace

bool session_in_premarket(const std::string& session,
                              const std::string& tz_in,
                              int64_t bar_ms,
                              const std::string& chart_tf,
                              const std::string& extended_hours) {
    const std::string& tz = tz_util::resolve_script_timezone(tz_in, "time");
    if (tf_is_daily_or_higher(chart_tf))
        return false;
    // The days it trades are the in-market predicate's:
    // a Saturday of a session of several windows and no list is no day of
    // it. The session day of a bar before its open is the bar's own date:
    // an overnight session has no pre-market (extended_hours_bounds).
    const auto& hours = hours_on_date(session, tz, bar_ms);
    const auto& day_filter = hours.days;

    // Up to the session day's first open, over every window: a
    // break between two windows is not before the open.
    int first_open = 0;
    int last_close = 0;
    if (!extended_hours_bounds(hours, first_open, last_close))
        return false;

    struct tm local_tm {};
    decompose_ms_local(bar_ms, tz, local_tm);  // gmtime_r for UTC (no TZ flip)

    int day_of_week_sun1 = local_tm.tm_wday + 1;
    if (!day_filter.empty() && day_filter.count(day_of_week_sun1) == 0)
        return false;

    int mod = local_tm.tm_hour * 60 + local_tm.tm_min;
    if (mod >= first_open)
        return false;
    // It begins with the extended hours, or at 04:00 where none are given.
    if (extended_hours.empty())
        return mod >= 4 * 60;
    const auto day = extended_day(extended_hours, tz, local_tm);
    return day.traded && bar_ms >= day.open_ms;
}

bool session_in_postmarket(const std::string& session,
                               const std::string& tz_in,
                               int64_t bar_ms,
                               const std::string& chart_tf,
                               const std::string& extended_hours) {
    const std::string& tz = tz_util::resolve_script_timezone(tz_in, "time");
    if (tf_is_daily_or_higher(chart_tf))
        return false;
    // The days it trades are the in-market predicate's,
    // and a bar after the close is on its session day's own date.
    const auto& hours = hours_on_date(session, tz, bar_ms);
    const auto& day_filter = hours.days;

    // From the session day's last close on, over every window: a
    // break between two windows is not after the close.
    int first_open = 0;
    int last_close = 0;
    if (!extended_hours_bounds(hours, first_open, last_close))
        return false;

    struct tm local_tm {};
    decompose_ms_local(bar_ms, tz, local_tm);  // gmtime_r for UTC (no TZ flip)

    int day_of_week_sun1 = local_tm.tm_wday + 1;
    if (!day_filter.empty() && day_filter.count(day_of_week_sun1) == 0)
        return false;

    int mod = local_tm.tm_hour * 60 + local_tm.tm_min;
    if (mod < last_close)
        return false;
    // It ends with the extended hours, or at 20:00 where none are given.
    if (extended_hours.empty())
        return mod < 20 * 60;
    const auto day = extended_day(extended_hours, tz, local_tm);
    return day.traded && bar_ms < day.close_ms;
}

// Chart-timeframe forms (see session_time.hpp): a D/W/M chart bar is the
// symbol's regular-session bar whatever time of day its stamp reads.
bool session_in_market(const std::string& session,
                           const std::string& tz_in,
                           int64_t bar_ms,
                           const std::string& chart_tf) {
    const std::string& tz = tz_util::resolve_script_timezone(tz_in, "time");
    if (tf_is_daily_or_higher(chart_tf))
        return true;
    return session_in_market(session, tz, bar_ms);
}

bool session_in_premarket(const std::string& session,
                              const std::string& tz,
                              int64_t bar_ms,
                              const std::string& chart_tf) {
    return session_in_premarket(session, tz, bar_ms, chart_tf, {});
}

bool session_in_premarket(const std::string& session,
                              const std::string& tz,
                              int64_t bar_ms) {
    return session_in_premarket(session, tz, bar_ms, {}, {});
}

bool session_in_postmarket(const std::string& session,
                               const std::string& tz,
                               int64_t bar_ms,
                               const std::string& chart_tf) {
    return session_in_postmarket(session, tz, bar_ms, chart_tf, {});
}

bool session_in_postmarket(const std::string& session,
                               const std::string& tz,
                               int64_t bar_ms) {
    return session_in_postmarket(session, tz, bar_ms, {}, {});
}

// ---------------------------------------------------------------------------
// timeframe_time / timeframe_time_close (existing public API)
// ---------------------------------------------------------------------------
// =========================================================================
// Public functions
// =========================================================================
// The spelling of an argument is checked without a zone. The calendar
// treats that as UTC, so a UTC bar can use the same reading.
static const std::string& argument_utc() {
    static const std::string utc = "UTC";
    return utc;
}

// A 2-argument time()/time_close() call binds its second string to the
// `session` parameter, but scripts commonly pass a TIMEZONE there — e.g.
// `time("D", "America/New_York")`. TradingView does NOT reinterpret that
// string as the timezone: a value that is not a valid session spec (IANA
// "Area/Location" or a GMT/UTC specifier) is an invalid session that TV
// ignores entirely, rolling the daily boundary at the chart/exchange
// (UTC in the engine's model) timezone — NOT at the string's tz. We detect
// such a string here only so we can drop it (no session filter, tz left at
// the chart/UTC default). A real session window ("0930-1600") never contains
// '/' nor starts with GMT/UTC, and a 3-arg call supplies tz_in, so neither is
// affected.
static bool session_arg_is_timezone(const std::string& s) {
    if (s.empty())
        return false;
    if (s.find('/') != std::string::npos && !arg_calendar(s, argument_utc()))
        return true;
    if (s.rfind("GMT", 0) == 0 || s.rfind("UTC", 0) == 0)  // GMT / UTC / ±offset
        return true;
    return false;
}

// Hours and lists of days are written in digits: a text without one, such as
// "extended", is no session. "regular" stands for the symbol's hours, and the
// calendar reads a blank as the whole day.
static bool session_arg_without_hours(const std::string& s) {
    return !s.empty() && s != "regular" && s.find_first_of("0123456789") == std::string::npos
        && !arg_calendar(s, argument_utc());
}

static SessionForm session_form(const std::string& session) {
    if (session.empty()) return SessionForm::Hours;
    auto* text = arg_text(session, argument_utc());
    if (text && text->form != SessionForm::Unknown) return text->form;
    const auto form = session_arg_without_hours(session) ? SessionForm::NoHours
                    : session_arg_is_timezone(session) ? SessionForm::Zone : SessionForm::Hours;
    if (text) text->form = form;
    return form;
}

// Only argument calls surface a malformed entry as a script error.
static void check_session_argument(const std::string& session, const std::string& tz) {
    if (session.empty() || arg_calendar(session, argument_utc())
        || (tz.empty() && session_form(session) == SessionForm::Zone)) return;
    const auto& invalid = arg_cache_of(session, argument_utc(), nullptr).parsed.invalid_entry;
    if (!invalid.empty())
        throw coded<std::invalid_argument>(RunFailureCode::pine_invalid_argument,
            {{"argument", "session"}, {"rule", "unparseable"}},
            invalid == session ? "bad session - " + session : "incorrect entry syntax - " + invalid);
}

// Resolve the session / timezone triple for a time()/time_close() call.
//
// Two distinct timezones come out of this:
//
//   session_tz — the zone the SESSION window ("0930-1600") is read in.
//     Pine: "To interpret the time zone of the specified session, time() and
//     time_close() use the time zone of the exchange by default, unless a
//     timezone argument is specified" (i.e. the default is syminfo.timezone).
//     So an explicit tz argument wins; otherwise the caller-supplied
//     syminfo_tz (codegen passes ``syminfo_.timezone``); otherwise UTC (the
//     historical engine default, still what an unknown/empty syminfo yields).
//
//   tf_tz — the zone the five-argument forms' D/W/M calendar floor is
//     computed in when there is no session argument: explicit tz argument,
//     else UTC. A valid session argument's D/W/M period is the session's own
//     bar, in session_tz (session_argument_bar); intraday timeframes sit
//     on the symbol's own HTF grid (the seven-argument forms) or the epoch
//     grid (these) and never depend on tz.
//
// When a 2-arg call passes a timezone-looking string in the session slot (and
// no explicit tz), TV treats it as an invalid session and ignores it: drop the
// session (no filter) but leave tz at the chart/UTC default — do NOT adopt the
// string as the timezone. The daily boundary then rolls at the chart/exchange
// (UTC) timezone, matching TradingView.
//
// The words in syminfo.session, "regular" and "extended", stand for the hours
// the symbol gives for them (SymInfo::regular_hours, extended_hours). They are
// read as if the call had written them, so a timezone argument moves both
// alike, but on the symbol's calendar: `symbol` hands session_argument_bar its
// weekdays and holidays. "extended" whose hours are the chart's own, in the
// symbol's own zone, stays on the symbol's clock and reads like a call without
// a session. A word without hours of its own reads as before: "regular" names
// the symbol's session, and "extended" is no argument.
// Each text is one of the call's own strings, a text of the symbol in force or
// a constant, named by reference, so a call (once per bar per site) copies
// none.
struct SessionTzTriple {
    const std::string& session;
    const std::string& session_tz;
    const std::string& tf_tz;
    // The symbol whose word the session is; null for any other session.
    const SymInfo* symbol;
};

static SessionTzTriple resolve_session_tz(const std::string& session, const std::string& tz_in,
        const std::string& syminfo_tz, const std::string* symbol_hours = nullptr) {
    static const std::string kNoSession;
    static const std::string kUtc = "UTC";
    const bool explicit_tz = !tz_in.empty();
    const bool regular = symbol_hours && session == "regular";
    const bool extended = session == "extended";
    const std::string& symbol_tz = !syminfo_tz.empty() ? syminfo_tz : kUtc;
    const std::string& session_tz = explicit_tz ? tz_in : symbol_tz;
    const std::string& tf_tz = explicit_tz ? tz_in : kUtc;
    const SymInfo* symbol = nullptr;
    if (symbol_hours && (regular || extended))
        symbol = internal::TradingCalendarScope::symbol_in_force(syminfo_tz, *symbol_hours);
    if (symbol) {
        const std::string& hours = regular ? symbol->regular_hours : symbol->extended_hours;
        const bool chart_clock = extended && hours == *symbol_hours && session_tz == symbol_tz;
        if (!hours.empty())
            return {chart_clock ? kNoSession : hours, session_tz, tf_tz, symbol};
    }
    if (regular)
        return {*symbol_hours, session_tz, tf_tz, nullptr};
    const auto form = session_form(session);
    const bool ignored = form == SessionForm::NoHours
        || (!explicit_tz && form == SessionForm::Zone);
    return {ignored ? kNoSession : session, session_tz, tf_tz, nullptr};
}

bool internal::writes_own_hours(const std::string& session, const std::string& tz) {
    static const std::string none;
    return !session.empty() && &resolve_session_tz(session, tz, none, &none).session == &session;
}

// For the clock, a day written in minutes has the same boundaries as a
// day written in days. Keep the original spelling for the timeframe's name.
static const std::string& call_timeframe(const std::string& tf_in, const std::string& chart_tf) {
    static const std::string kOneMinute = "1", kDay = "1D";
    internal::require_timeframe(tf_in);
    const auto& tf = !tf_in.empty() ? tf_in : !chart_tf.empty() ? chart_tf : kOneMinute;
    return tf == "1440" ? kDay : tf;
}

// Whether a call without hours of its own asks for a day in minutes: for the part of the day
// that holds the bar (TradingCalendarScope::part_open).
static bool asks_for_part(const std::string& tf_in, const std::string& session, const std::string& chart_tf) {
    return session.empty() && (tf_in.empty() ? chart_tf : tf_in) == "1440";
}

// How many weeks or months a timeframe of unit `cp` joins: 1 for every other unit.
static int joined_periods(const std::string& tf, CalendarPeriod cp) {
    return cp >= CalendarPeriod::WEEK ? tf_multiplier(tf) : 1;
}

// ---------------------------------------------------------------------------
// A session argument's own D / W / M bars.
// As recorded on TradingView, time(tf, session, tz) and
// time_close(tf, session, tz) use the session's hours to build daily,
// weekly and monthly bars. The explicit tz sets the session's timezone;
// otherwise it uses syminfo.timezone. The session sets the boundaries:
//  - Every session day -- a window's day is the day it starts, the day it
//    ends for one past midnight, and a list (given, or Monday to Friday for
//    several windows) leaves days out, as local_time_in_session_days reads
//    them -- is one D bar, from its first window's open to its last window's
//    close. time("D", "1700-2400", "America/New_York") opens at 17:00 New
//    York, time("D", "1800-1700") at 18:00 the day before, and a bar in the
//    break of "0930-1130,1300-1500" reads the day that opened at 09:30. A bar
//    no day bar holds reads na.
//  - A W or M bar opens at the first session day of its Monday-start week or
//    calendar month, by the session day's date, and holds every instant until
//    the next one opens: it is never na. Several weeks or months are one bar,
//    counted in each year as the symbol's own are (internal::joined_period).
//  - A bar of several days goes like that of a week. It takes that many session
//    days of the text, counted from 1 January of each year on.
//  - The hours of "regular" and "extended" are read on the symbol's calendar
//    instead. A listed holiday has no D or intraday bar. It still begins its
//    week or month, which opens at the first session that takes place in it
//    and reads na before that. On a date with hours of its own, those that are
//    the chart's are the date's, and others end as much earlier or later as the
//    chart's do.
//  - time_close("D") is the day bar's close. time_close("W"/"M") is the next
//    period's open on an intraday chart, and the close of the period's last
//    session day on a daily-or-higher chart.
//  - On a daily-or-higher chart a window spelled past midnight without
//    wrapping ("2330-2430", "2300-2500") stops at the week's end when it opens
//    on a Saturday. On a 24x7 daily chart, time("D", "2330-2430") reads na
//    on Sunday's 00:00 bar. The 60-minute chart reads Saturday's 23:30
//    open at that same instant. A wrapping window ("2330-0030") belongs
//    to its end day and is never cut.
// The bar is the session's on every chart: on a D chart, time(timeframe.period,
// session, tz) is the day bar that holds the chart bar's time.
//
// An intraday tf is built on the session too: its bars open at each window's
// open and every tf after it, the last cut at the window's close, so
// time(timeframe.period, "0930-1600") on a 24x7 hourly chart reads 09:30 for
// the 10:00 bar, time("240", "0930-1600") 09:30 then 13:30, and a second
// window opens its own grid ("0930-1130,1245-1500": 12:45, 13:45); a bar in
// no window reads na, in agreement with passes_session_filter.
// When a window opens on the chart's grid, each chart bar reads its
// own opening time.
// ---------------------------------------------------------------------------
// Hours can go on for a moment behind their close, as in 0845-1345E0845-1346. The last instant
// before that close for one in this moment, and any other instant itself.
static int64_t before_the_close(int64_t ms, const std::string& session, const std::string& tz) {
    const auto* hours = session_at(session, tz, ms);
    if (!hours) return ms;
    struct tm local {};
    decompose_ms_local(ms, tz, local);
    const int minute = local.tm_hour * 60 + local.tm_min;
    for (const auto& window : hours->windows())
        if (window.end_minutes() <= minute && minute < window.extended_end_minutes())
            return (floor_div(ms, 60000) - (minute - window.end_minutes())) * 60000 - 1;
    return ms;
}

// time() / time_close() of a valid session argument: the session's own bar of
// the timeframe (session_argument_bar for D / W / M,
// session_argument_intraday_bar for an intraday one), na when no bar holds
// `bar_ms`. False when the timeframe is neither. The hours of a word (`symbol`
// set) have no intraday bar on a day without a session, such as a holiday, and
// those of the chart are on each date the ones that the run gives it.
// `steady` gets the stretch around `bar_ms` in which the answer holds as long
// as the local date does, and `held` whether a bar holds it.
static bool session_argument_time(int64_t bar_ms, const SessionQuestion& asked, bool close,
                                  int64_t& out, Steady& steady, bool& held) {
    const std::string& tf = asked.timeframe();
    const bool daily_chart = tf_is_daily_or_higher(asked.chart_timeframe());
    int64_t open_ms = 0;
    int64_t close_ms = 0;
    held = false;
    steady = Steady::everywhere();
    const CalendarPeriod cp = calendar_period_for(tf);
    // The moment behind the close of the symbol's hours belongs to the bar before it, so
    // time_close reads that bar there. time() has none, and the two share no kept answer.
    const bool goes_on = cp == CalendarPeriod::NONE && asked.session().find('E') != std::string::npos
        && (!asked.written() || asked.use() == IntradaySession::Symbol);
    const int64_t at = goes_on && close ? before_the_close(bar_ms, asked.session(), asked.zone()) : bar_ms;
    if (cp != CalendarPeriod::NONE) {
        const int count = cp == CalendarPeriod::DAY && asked.written() ? tf_multiplier(tf)
                                                                       : joined_periods(tf, cp);
        held = session_argument_bar(bar_ms, asked.session(), asked.zone(), cp, daily_chart,
                                    open_ms, close_ms, count, asked.symbol, &steady);
        steady.opens = open_ms;
        steady.closes = close_ms;
    } else if (!asked.symbol
               || session_argument_bar(at, asked.session(), asked.zone(), CalendarPeriod::DAY,
                                       daily_chart, open_ms, close_ms, 1, asked.symbol, &steady)) {
        const int sec = internal::tf_to_clock_seconds(tf);
        if (sec <= 0 || sec > kSecPerDay)
            return false;
        const int64_t day_close = close_ms;
        const auto listed = asked.symbol ? internal::TradingCalendarScope::corrected_day(
            bar_ms, asked.zone(), asked.session()) : std::nullopt;
        const bool own = listed && !listed->carried;
        const std::string& hours = own ? listed->hours : asked.session();
        held = session_argument_intraday_bar(at, hours, asked.zone(), static_cast<int64_t>(sec) * 1000,
                                             open_ms, close_ms, asked.use(), steady);
        // The day can close before its text does. The moment behind the text's own close still counts.
        if (asked.symbol && before_the_close(day_close, hours, asked.zone()) == day_close) {
            close_ms = std::min(close_ms, day_close);
            steady.closes = std::min(steady.closes, day_close);
        }
        if (own) steady.none();  // the next date has other hours
    }
    if (goes_on) steady.none();
    out = !held ? na<int64_t>() : close ? close_ms : open_ms;
    return true;
}

// The same for a call whose session and zone are `resolved`: from the kept
// answer where that holds. False without a valid session. An argument call
// surfaces a malformed text or zone here, which a kept question has not.
// `holds` gets the stretch in which the answer holds.
static bool session_question_time(int64_t bar_ms, const std::string& tf, const std::string& session,
                                  const std::string& tz_in, const SessionTzTriple& resolved,
                                  const std::string& chart_tf, bool close, int64_t& out,
                                  IntradaySession use = IntradaySession::Argument, Steady* holds = nullptr) {
    int kind = 0;
    if (resolved.symbol) kind |= SessionQuestion::kSymbolHours;
    if (&resolved.session == &session) kind |= SessionQuestion::kOwnSession;
    if (!tz_in.empty()) kind |= SessionQuestion::kOwnZone;
    if (use == IntradaySession::Symbol) kind |= SessionQuestion::kSymbolReading;
    const SessionQuestion asked{
        {&resolved.session, &resolved.session_tz, &tf, &chart_tf}, resolved.symbol,
        resolved.symbol ? internal::TradingCalendarScope::days_in_force() : nullptr,
        static_cast<std::uint8_t>(kind)};
    const bool valid = !resolved.session.empty();
    // Outside an engine call nothing is kept.
    const auto generation = valid ? tz_util::ZoneRestoreScope::calendar_generation() : 0;
    KeptQuestions* const all = generation != 0 ? &kept_questions() : nullptr;
    KeptQuestion* spare = nullptr;
    KeptQuestion* const kept = all ? all->find(asked, generation, spare) : nullptr;
    if (kept && kept->covers(bar_ms)) {
        out = kept->answer(bar_ms, close);
        if (holds) *holds = kept->stretch;
        return true;
    }
    if (!kept) {
        if (use == IntradaySession::Argument) check_session_argument(session, tz_in);
        tz_util::resolve_script_timezone(tz_in, close ? "time_close" : "time");
    }
    Steady steady;
    bool held = false;
    if (!valid || !session_argument_time(bar_ms, asked, close, out, steady, held))
        return false;
    if ((kept || holds) && steady.from < steady.until) {
        const LocalDate date = quiet_date(bar_ms, asked.zone());
        steady.from = std::max(steady.from, date.from);
        steady.until = std::min(steady.until, date.until);
    }
    if (holds) *holds = steady;
    if (kept) {
        kept->stretch = steady;
        kept->held = held;
    } else if (all) {
        spare->note(asked, generation, ++all->clock);
    }
    return true;
}

// Several weeks or months on the `tz` calendar, without a symbol's hours: midnight
// of their first date or, for `close`, of the date after them.
static int64_t calendar_group_ms(int64_t bar_ms, const std::string& tz, CalendarPeriod unit,
                                 int count, bool close) {
    struct tm local {};
    decompose_ms_local(bar_ms, tz, local);
    const auto dates = internal::joined_period(
        days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday), unit, count);
    return wall_minute_ms((close ? dates.last + 1 : dates.first) * 1440, tz);
}

int64_t timeframe_time(int64_t bar_ms,
                  const std::string& tf_in,
                  const std::string& session,
                  const std::string& tz_in,
                  const std::string& chart_tf,
                  const std::string& syminfo_tz) {
    const std::string& tf = call_timeframe(tf_in, chart_tf);

    const SessionTzTriple resolved = resolve_session_tz(session, tz_in, syminfo_tz);
    const std::string& sess = resolved.session;
    const std::string& session_tz = resolved.session_tz;
    const std::string& tf_tz = resolved.tf_tz;

    int64_t value = 0;
    if (session_question_time(bar_ms, tf, session, tz_in, resolved, chart_tf, false, value))
        return value;
    if (!sess.empty() && !passes_session_filter(sess, session_tz, bar_ms))
        return na<int64_t>();

    const CalendarPeriod cp = calendar_period_for(tf);
    if (const int count = joined_periods(tf, cp); count > 1)
        return calendar_group_ms(bar_ms, tf_tz, cp, count, false);
    return compute_tf_open_ms(bar_ms, tf, tf_tz, "UTC", "");
}

static int64_t session_time_close_reading(int64_t bar_ms,
                                         const std::string& tf_in,
                                         const std::string& session,
                                         const std::string& tz_in,
                                         const std::string& chart_tf,
                                         const std::string& syminfo_tz,
                                         IntradaySession use) {
    const std::string& tf = call_timeframe(tf_in, chart_tf);

    const SessionTzTriple resolved = resolve_session_tz(session, tz_in, syminfo_tz);
    const std::string& sess = resolved.session;
    const std::string& session_tz = resolved.session_tz;
    const std::string& tf_tz = resolved.tf_tz;

    int64_t value = 0;
    if (session_question_time(bar_ms, tf, session, tz_in, resolved, chart_tf, true, value, use))
        return value;
    if (!sess.empty() && !passes_session_filter(sess, session_tz, bar_ms))
        return na<int64_t>();

    const CalendarPeriod cp = calendar_period_for(tf);
    if (const int count = joined_periods(tf, cp); count > 1)
        return calendar_group_ms(bar_ms, tf_tz, cp, count, true);
    // A symbol without hours counts its own bars from midnight of its zone.
    static const std::string kUtc = "UTC";
    return compute_tf_close_ms(bar_ms, tf, tf_tz, use == IntradaySession::Symbol ? tf_tz : kUtc, "");
}

int64_t timeframe_time_close(int64_t bar_ms,
                        const std::string& tf_in,
                        const std::string& session,
                        const std::string& tz_in,
                        const std::string& chart_tf,
                        const std::string& syminfo_tz) {
    return session_time_close_reading(bar_ms, tf_in, session, tz_in, chart_tf, syminfo_tz,
                                     IntradaySession::Argument);
}

// Hours can go on for a moment behind their close, as in 0845-1345E0845-1346. The last bar of a
// day that closes with them shows the end of that moment, on every timeframe in minutes. The bar
// is over at the close all the same.
static int64_t last_moment(int64_t close, const native_calendar::SessionCalendar& hours, const std::string& tz) {
    struct tm local {};
    decompose_ms_local(close, tz, local);
    for (const auto& window : hours.windows())
        if (window.end_minutes() == local.tm_hour * 60 + local.tm_min
            && window.extended_end_minutes() > window.end_minutes())
            return close + (window.extended_end_minutes() - window.end_minutes()) * int64_t{60000};
    return close;
}

int64_t last_moment(int64_t close, const std::string& tz, const std::string& session) {
    // A date with hours of its own says itself whether it goes on.
    const auto filed = internal::TradingCalendarScope::corrected_day(close - 1, tz, session);
    const auto& text = filed ? filed->hours : session;
    // Only an E lets hours do that, and few have one: look for it before the hours are read.
    const auto* hours = text.find('E') == text.npos ? nullptr : session_at(text, tz, close - 1);
    return hours ? last_moment(close, *hours, tz) : close;
}

// The end of a bar on a day that the run lists, as time_close shows it.
static std::optional<int64_t> shown_listed_close(int64_t ms, const std::string& timeframe,
                                                 const std::string& tz, const std::string& session) {
    using Days = internal::TradingCalendarScope;
    const auto close = Days::listed_close(ms, timeframe, tz, session);
    if (!close || calendar_period_for(timeframe) != CalendarPeriod::NONE) return close;
    const auto day = Days::corrected_day(ms, tz, session);
    const auto* hours = session_at(day ? day->hours : session, tz, ms);
    static const std::string kDay = "1D";
    if (!hours || !hours->has_grid_marks() || close != Days::listed_close(ms, kDay, tz, session)) return close;
    return last_moment(*close, *hours, tz);
}

int64_t shown_close(int64_t ms, int64_t close, const std::string& tz, const std::string& session) {
    using Days = internal::TradingCalendarScope;
    const auto* days = Days::symbol_in_force(tz, session) ? Days::days_in_force() : nullptr;
    const auto* day = days && !days->empty() ? dated_session(*days, ms) : nullptr;
    if (!day || day->second - day->first <= kMsPerDay || Days::corrected_day(ms, tz, session)) return close;
    // Where U joins a night and a day, a pause inside a long day cuts no bar. Recorded on TradingView.
    const auto* hours = session_at(session, tz, ms);
    int64_t open = 0, end = 0;
    if (!hours || session_grid_policy::joined_over_night(*hours)
        || !session_argument_bar(ms, session, tz, CalendarPeriod::DAY, false, open, end)) return close;
    // The last of the joined dates ends with the listed day.
    const auto next = session_covered_instant_ms(end, tz, session);
    return end < next && next < day->second ? std::min(close, end) : close;
}

std::optional<SessionDates::value_type> date_in_long_day(
        const SessionDates::value_type& day, int64_t ms, const std::string& tz,
        const std::string& session) {
    using Days = internal::TradingCalendarScope;
    if (day.second - day.first <= kMsPerDay || !Days::symbol_in_force(tz, session)) return day;
    // Hours of its own end a date themselves. A day off that is listed by its date, too, keeps the usual ones.
    if (const auto own = Days::corrected_day(ms, tz, session);
        own && (!own->carried || own->held.value_or(false))) return day;
    // Where U joins a night and a day, a pause inside a long day cuts no bar, as above.
    const auto* hours = session_at(session, tz, ms);
    if (!hours || session_grid_policy::joined_over_night(*hours)) return day;
    const auto date = Days::usual_day(ms, tz, session);
    // The hours tell no close of a date that doesn't trade, nor ahead of the first opening.
    if (!date || !date->trades_in(day) || date->close <= day.first) return day;
    const auto before = date->from > day.first
        ? Days::usual_day(date->from - 1, tz, session) : std::nullopt;
    const SessionDates::value_type own{
        before && before->close > day.first ? date->from : day.first,
        date->until < day.second ? date->close : day.second};
    return ms < own.second ? std::optional(own) : std::nullopt;
}

namespace detail {

int64_t symbol_session_time_close(int64_t bar_ms, const std::string& tf,
                                  const std::string& session, const std::string& tz,
                                  const std::string& chart_tf) {
    if (const auto end = shown_listed_close(bar_ms, call_timeframe(tf, chart_tf), tz, session)) return *end;
    if (const auto end = internal::TradingCalendarScope::close_beside(
            bar_ms, call_timeframe(tf, chart_tf), tz, session)) return *end;
    return session_time_close_reading(bar_ms, tf, session, tz, chart_tf, std::string(),
                                     IntradaySession::Symbol);
}

}  // namespace detail

// Symbol-clock forms. Without a session argument the D/W/M bar open is the
// symbol's bar (session-day keyed — 17:00 ET for forex, 09:30 ET RTH on
// equities, UTC midnight on a 24x7 UTC symbol), never a UTC calendar-day
// floor. A VALID session argument defines the bar itself: the session's own
// D/W/M bar in its timezone (session_argument_bar) -- `time("D",
// "0000-2359", "America/New_York")` rolls at New York midnight even on
// a 24x7 UTC symbol. As recorded on TradingView, a VWAP anchored to
// ta.change() of that time resets at New York midnight, not UTC midnight.
// With New York as the symbol's timezone, `time("D", "1700-2400")` opens
// at 17:00 New York. A timezone-looking
// string in the session slot is an invalid session (dropped by
// resolve_session_tz) and falls back to the symbol clock. An intraday tf
// without a session argument is the symbol's day-stamp-anchored HTF grid
// bucket. On 15-minute bars over 2025-04-01..07-01, time("60") gives
// 09:30 / 10:30 / .. / 15:30 ET for regular equity hours. Depending on
// the day stamp, time("240") gives 09:15 / 13:15 IST, 17:00 ET + 4h*k,
// or 00:00 UTC + 4h*k on a 24x7 UTC chart. This is the grid used by
// request.security (session_intraday_bucket_open_ms). A session argument
// selects its own grid (session_argument_intraday_bar).
static bool symbol_clock_applies(const std::string& resolved_session,
                                 CalendarPeriod cp) {
    return cp != CalendarPeriod::NONE && resolved_session.empty();
}

// The close of the symbol's D / W / M period containing `bar_ms` on a
// daily-or-higher chart. As recorded on TradingView, the period ends at
// its last traded close, to the millisecond, whatever the stamp reads.
// A day stamped at 17:00 ET, an hour before the first trade, closes at
// the next 17:00 ET and its week closes on Friday at 17:00 ET. Regular
// equity sessions close at 16:00 ET and their weeks on Friday at 16:00 ET.
// On a 24x7 UTC chart the day closes at the next 00:00 UTC.
// The chart's time_close (PineStrategyHost::chart_time_close) and
// time_close("D"/"W"/"M") read that same close.
// A stamp outside its session -- a daily bar a
// feed stamps at midnight, before the open or after the close -- is the bar
// of the session it opens
// (session_covered_instant_ms), so it closes with that session, never before
// its own time, and a stamp exactly at a close is the bar of the session that
// closes there; a week or month dated on a weekend its session does not trade
// (a Sunday-dated equity week) sits after its period's last traded close and
// is the next period's. Holidays and early closes are the run's lists' to name:
// a listed day closes by its own hours (TradingCalendarScope::listed_close), any
// other day by the usual ones.
// The stamp of the first session day at or after the symbol-clock D stamp
// `stamp` that trades: its trading date is a day of the session's list, or,
// for a session with trading hours and no list, a weekday (the weekday rule
// of session_period_last_traded_close_ms). As recorded on TradingView, a
// month opens at its first traded session, even when the 1st is a day off.
// February 2025 opened on Sunday 02-02 at 17:00 ET for a weekday session,
// but on Friday 01-31 at 17:00 ET for a 1700-1700 session that trades every
// day. For regular equity hours, March opened on Monday 03-03 at 09:30 ET.
// On an intraday chart the month closes when the next month's first
// traded session opens. A week whose Monday the hours leave out does the same.
static int64_t first_traded_day_stamp_ms(int64_t stamp, const std::string& tz,
                                         const std::string& session) {
    const auto* calendar = session_at(session, tz, stamp);
    if (calendar && calendar->all_day() && !calendar->declared_days())
        return stamp;
    // Every bar of a week or a month asks for the same few stamps (its open, and
    // the next one's for time_close): the last answers are kept. The days a symbol
    // lists, the trading on them and its days on file belong to one run: ask again.
    using Days = internal::TradingCalendarScope;
    const bool lists = Days::corrects_days(tz, session);
    const auto* filed = active_native_day_partition();
    const bool kept = !lists && !(filed && !filed->empty() && filed->tz == tz && filed->session == session);
    struct Memo {
        bool used = false;
        int64_t stamp = 0;
        int64_t answer = 0;
        std::string tz;
        std::string session;
    };
    constexpr int kMemos = 4;
    thread_local Memo memos[kMemos];
    thread_local int next_memo = 0;
    for (const Memo& memo : memos) {
        if (kept && memo.used && memo.stamp == stamp && memo.tz == tz && memo.session == session)
            return memo.answer;
    }
    const int64_t asked = stamp;
    for (int guard = 0; guard < 7; ++guard) {
        // A list says itself when its dates trade, one on a weekend too.
        if (lists && Days::corrected_day(stamp, tz, session)) break;
        const auto* active = session_at(session, tz, stamp);
        const auto day_close = [&] { return session_period_close_ms(stamp, tz, session, CalendarPeriod::DAY); };
        int64_t close = day_close();
        // The bar of a day on file lasts up to the opening of the next one, over a weekend too. A date
        // behind its close is none of its own: the hours alone tell it.
        std::optional<NativeDayPartitionScope> by_hours;
        if (close <= stamp) {
            by_hours.emplace(nullptr);
            close = day_close();
        }
        const int64_t date = internal::session_trading_date(close, tz, session);
        if (!active || (active->trading_days() & (1u << (((date + 4) % 7 + 7) % 7 + 1))))
            break;
        const int64_t next = session_period_open_ms(session_covered_instant_ms(close, tz, session), tz, session,
                                                    CalendarPeriod::DAY);
        // A night before a weekend opens the trading day behind it.
        if (next == stamp) break;
        stamp = next;
    }
    if (!kept) return stamp;
    Memo& memo = memos[next_memo];
    next_memo = (next_memo + 1) % kMemos;
    memo.used = true;
    memo.stamp = asked;
    memo.answer = stamp;
    memo.tz = tz;
    memo.session = session;
    return stamp;
}

// Whether a day on file holds `ms`, one that the exchange's daily bars or the chart's own bars show.
static bool held_by_day_on_file(int64_t ms, const std::string& tz, const std::string& session) {
    const auto* days = active_native_day_partition();
    return days && days->tz == tz && days->session == session && native_day_partition_index(*days, ms) >= 0;
}

// The symbol's D bar when its session day lasts 24 hours on the wall clock --
// 24x7 or empty, or one window whose end is its start (1700-1700,
// 0000-0000) -- in a zone with daylight saving: the day from one wall-clock
// open to the next can last 23 or 25 hours. Adding 24 hours to the open
// would miss the change of offset. As recorded on TradingView, for a
// 1700-1700 session every day in New York, the Saturday 2025-03-08
// 17:00 EST bar closes on Sunday at 17:00 EDT. In Europe/Amsterdam,
// the Sunday 2025-03-30 00:00 CET bar closes on Monday at 00:00 CEST.
// Return false and use the runtime's session day for any
// other session, in UTC, on a day the session's list leaves out, and where
// the chart's native daily partition holds the bar: the feed's stamps and
// merged days are the symbol's D bars there (session_period_open_ms). A day
// of 24 hours reads here too: the runtime's midnight floor puts New York's
// Saturday 23:00 EST before a spring switch in Sunday's day.
static bool wall_clock_day_bar(int64_t bar_ms, const std::string& tz,
                               const std::string& session, int64_t& open_ms,
                               int64_t& close_ms) {
    if (utc_zone(tz) || held_by_day_on_file(bar_ms, tz, session))
        return false;
    const ArgCache& cache = arg_cache(session, tz, bar_ms);
    if (!cache.ok || cache.parsed.windows.size() != 1
        || cache.parsed.windows[0].length != 24 * 60) {
        return false;
    }
    const auto day = internal::TradingCalendarScope::corrected_day(bar_ms, tz, session);
    if (day) {
        open_ms = day->bounds.open;
        close_ms = day->bounds.close;
    } else if (!session_argument_bar(bar_ms, session, tz, CalendarPeriod::DAY, false, open_ms,
                                     close_ms)) {
        return false;
    }
    open_ms = internal::TradingCalendarScope::early_open(bar_ms, tz, session, day).value_or(open_ms);
    return true;
}

// The trading date that the label of a daily bar names when it carries only a date: at
// midnight, by the exchange's clock or by UTC. Empty for every other label.
static std::optional<int64_t> date_by_label(int64_t label, const std::string& tz) {
    if (label % 1000 != 0) return std::nullopt;
    struct tm local {};
    decompose_ms_local(label, tz, local);
    if (local.tm_hour == 0 && local.tm_min == 0 && local.tm_sec == 0)
        return days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    return label % kMsPerDay == 0 ? std::optional<int64_t>(label / kMsPerDay) : std::nullopt;
}
bool internal::TradingPeriod::only_a_date(int64_t label, const std::string& tz) {
    return date_by_label(label, tz).has_value();
}

// Whether the hours alone tell the day of `ms`: nobody has listed a date, and no day is on file.
static bool told_by_hours(int64_t ms, const std::string& tz, const std::string& session) {
    using Days = internal::TradingCalendarScope;
    static const internal::TradingSessions none;
    const auto* const dates = Days::days_in_force();
    const auto mark = Days::mark(dates ? *dates : none);
    return std::all_of(std::begin(mark.lengths), std::end(mark.lengths), [](std::size_t rows) { return rows == 0; })
        && !Days::input_day(ms, tz, session);
}

// Each bar of a chart of days asks for its own day. Where the hours alone answer, the answer of another week tells
// it. `ask` works it out.
template <class Ask>
static int64_t day_edge(native_calendar::DayEdge edge, int64_t stamp, const std::string& tz,
                        const std::string& session, const Ask& ask) {
    const auto* hours = told_by_hours(stamp, tz, session) ? native_calendar::kept_calendar(session, tz) : nullptr;
    if (!hours) return ask();
    if (const auto kept = native_calendar::day_edge_of_another_week(
            *hours, edge, stamp, native_calendar::window_calendar_memo(*hours))) return *kept;
    const int64_t at = ask();
    // Other hours read in between can end the loan of the calendar: ask for it again.
    if ((hours = native_calendar::kept_calendar(session, tz)))
        native_calendar::keep_day_edge(*hours, edge, stamp, at, native_calendar::window_calendar_memo(*hours));
    return at;
}

// Whether the usual hours open a trading day at this very time.
static bool opens_usual_day(int64_t ms, const std::string& tz, const std::string& session) {
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    return ms == day_edge(native_calendar::DayEdge::UsualOpening, ms, tz, session,
                          [&] { return session_period_open_ms(ms, tz, session, CalendarPeriod::DAY); });
}

// The hours whose trading day begins with a night that opens on the trading date before, as in
// 1500-0500,0845-1345. Null for others, as for a day in front of its night and for hours by date.
static const native_calendar::SessionCalendar* night_ahead(const std::string& tz, const std::string& session) {
    const auto* hours = native_calendar::kept_calendar(session, tz);
    return hours && !hours->dated() && native_calendar::splits_overnight(*hours)
        && native_calendar::first_day_part(*hours) ? hours : nullptr;
}

// The opening of the trading day `date` behind days off on such hours: the night in front of the
// first of them, or behind a date with hours of its own that lies there (open_behind_own_dates).
// Bars within a day show it by themselves, a stamp that carries only a date can't.
// None on other hours, without such a day off, and where the date has hours of its own.
static std::optional<int64_t> night_before_days_off(int64_t date, const std::string& tz,
                                                    const std::string& session, const SymInfo& symbol) {
    const auto* hours = night_ahead(tz, session);
    if (!hours || listed_date(symbol, date) == ListedDate::Session) return std::nullopt;
    const auto weekdays = hours->trading_days();
    auto first = date;
    for (auto d = date - 1; d > first - 8; --d) {
        if (!(weekdays & (1u << (((d + 4) % 7 + 7) % 7 + 1)))) continue;
        if (listed_date(symbol, d) != ListedDate::Holiday) break;
        first = d;
    }
    if (first == date) return std::nullopt;
    // The hours tell it, and not a daily bar of the exchange with a stamp of its own.
    const NativeDayPartitionScope nominal(nullptr);
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const auto night = session_period_open_ms(recurring_day(first, tz, session).close_ms - 1, tz, session,
                                              CalendarPeriod::DAY);
    return open_behind_own_dates(night, first, tz, session, symbol);
}

// Whether the usual hours close here, in one stretch, and open again on the same date.
static bool opens_again(int64_t close, const std::string& tz, const std::string& session) {
    const auto* hours = session_at(session, tz, close);
    if (!hours || hours->windows().size() != 1) return false;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto next = session_covered_instant_ms(close, tz, session);
    struct tm closes {}, opens {};
    decompose_ms_local(close, tz, closes);
    decompose_ms_local(next, tz, opens);
    return next > close && opens.tm_yday == closes.tm_yday;
}

// The session that the label of a daily bar stands for: the one that closes at the label,
// else the one that holds it or opens next. A bar stamped at a close of hours in one stretch
// that open again on the same date counts for the session that opens next: a bar that opens
// where the market closes can only hold what trades behind it. Where the file itself says which of
// the two it is (`stamps`), that counts. A label that carries only a date stands for the session of
// that date, also where the one of the day before still runs or closes there.
struct LabelledSession {
    int64_t inside;  // an instant of that session
    bool closing;    // it closes at the label
};
static LabelledSession labelled_session(int64_t label, const std::string& tz, const std::string& session,
                                        internal::RowStamps stamps = internal::RowStamps::plain) {
    static const std::string kDay = "1D";
    constexpr auto day = CalendarPeriod::DAY;
    // A listed day excludes its close. Read the last instant inside the
    // session, unless the next session opens at the stamp itself.
    const auto before = label == std::numeric_limits<int64_t>::min() ? label : label - 1;
    const auto listed = internal::TradingCalendarScope::listed_close(before, kDay, tz, session);
    const auto day_end = listed ? *listed : session_period_close_ms(before, tz, session, day);
    // A day that the hours leave out, as a Sunday, ends without a session, also where they name no
    // days. So the stamp is that of the next one, if that one trades. This can have opened before
    // the stamp all the same, with the trading on a day off. Behind a Saturday no day trades: its bar
    // shows that it has traded itself.
    const auto traded = [&] {
        const auto opens = session_period_open_ms(before, tz, session, day);
        const auto next = session_period_open_ms(session_covered_instant_ms(label, tz, session), tz, session, day);
        return first_traded_day_stamp_ms(session_trades_at(session, tz, before) ? opens : next, tz, session) != next;
    };
    const bool closing = day_end == label && session_period_open_ms(label, tz, session, day) != label
        && stamps != internal::RowStamps::close_before && (listed || traded())
        && (stamps == internal::RowStamps::own_close || !opens_again(label, tz, session));
    const auto inside = session_covered_instant_ms(closing ? before : label, tz, session);
    if (const auto date = date_by_label(label, tz);
        date && internal::session_period_key(inside, tz, session, day) < *date
        && session_period_open_ms(label, tz, session, day) != label)
        return {session_covered_instant_ms(session_period_close_ms(inside, tz, session, day), tz, session), false};
    return {inside, closing};
}

// The list of all trading days of this symbol, if one is in force.
static const SessionDates* listed_days(const std::string& tz, const std::string& session) {
    using Days = internal::TradingCalendarScope;
    return Days::symbol_in_force(tz, session) ? Days::days_in_force() : nullptr;
}

std::optional<int64_t> internal::TradingPeriod::opening_of_ended(
        int64_t stamp, CalendarPeriod unit, const std::string& tz, const std::string& session,
        const SessionDates* listed) {
    if (date_by_label(stamp, tz)) return std::nullopt;
    const auto last = stamp - 1;
    const auto day = [&]() -> std::optional<int64_t> {
        if (const auto* const own = listed ? dated_session(*listed, last) : nullptr) return own->first;
        const auto by_hours = [&]() -> std::optional<int64_t> {
            const TradingCalendarScope usual(nullptr, nullptr, nullptr);
            if (session_covered_instant_ms(last, tz, session) != last) return std::nullopt;
            return session_period_open_ms(last, tz, session, CalendarPeriod::DAY);
        };
        const auto own = TradingCalendarScope::corrected_day(last, tz, session);
        if (!own || own->carried) return by_hours();
        // A file can have the usual close as its stamp also on a date that ends early.
        const bool ends = own->bounds.open <= last && (last < own->bounds.close || by_hours());
        return ends ? std::optional<int64_t>(own->bounds.open) : std::nullopt;
    }();
    if (!day || unit < CalendarPeriod::WEEK) return day;
    if (const auto own = listed ? at(*day, tz, session, unit, 1, listed) : std::nullopt) return own->open;
    static const std::string week = "W", month = "M", minute = "1", none;
    return timeframe_time(*day, unit == CalendarPeriod::WEEK ? week : month, none, none, minute, tz, session);
}

int64_t internal::TradingPeriod::labelled(int64_t label, CalendarPeriod unit, const std::string& tz,
                                          const std::string& session, RowStamps stamps) {
    constexpr auto day = CalendarPeriod::DAY;
    // Round the clock such a bar opens where the one before it ends, and that is a stamp, too. The instant behind
    // it isn't.
    const bool ends = stamps == RowStamps::own_close;
    if (const auto* const listed = ends ? listed_days(tz, session) : nullptr;
        const auto opened = ends ? opening_of_ended(label, unit, tz, session, listed) : std::nullopt)
        return opening_of_ended(*opened, unit, tz, session, listed) ? *opened + 1 : *opened;
    // A day off can have a bar of its own, which the lists count for a later date. It stays
    // where the usual hours open its date.
    if (unit < CalendarPeriod::WEEK && opens_usual_day(label, tz, session)) return label;
    // The rows of a file of weeks or months can show that one of them opens the next week or month.
    if (unit >= CalendarPeriod::WEEK)
        if (const auto own = TradingCalendarScope::own_period(label, tz, session)) return *own;
    const auto instant = [&]() -> int64_t {
        const auto date = date_by_label(label, tz);
        const auto date_of = [&](int64_t ms) { return session_period_key(ms, tz, session, day); };
        // The lists can give a stamp its later date already, while the day on file before it still lasts.
        const auto on_file_for = [&] {
            const TradingCalendarScope usual(nullptr, nullptr, nullptr);
            return date_of(label);
        };
        if (at(label, tz, session, CalendarPeriod::WEEK) && !(date && on_file_for() < *date)) return label;
        const auto inside = labelled_session(label, tz, session, stamps).inside;
        // A time of day inside its hours shows that it trades, wherever they open.
        if (const auto listed = !date && inside > label ? TradingCalendarScope::corrected_day(label, tz, session)
                                                        : std::nullopt; listed && listed->carried) {
            const TradingCalendarScope usual(nullptr, nullptr, nullptr);
            if (session_trades_at(session, tz, label)) return label;
        }
        if (unit >= CalendarPeriod::WEEK) return first_traded_day_stamp_ms(inside, tz, session);
        if (!date || date_of(inside) <= *date) return inside;
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        return labelled_session(label, tz, session, stamps).inside;
    };
    // The kept answers of the hours know nothing of the file.
    return unit < CalendarPeriod::WEEK && stamps == RowStamps::plain
        ? day_edge(native_calendar::DayEdge::Instant, label, tz, session, instant) : instant();
}

// The day of `date` on the list of all trading days, if one is in force.
static const SessionDates::value_type* day_on_list(int64_t date, const std::string& tz, const std::string& session) {
    const auto* const days = listed_days(tz, session);
    if (!days) return nullptr;
    const auto* const day = std::upper_bound(days->begin(), days->end(), wall_minute_ms(date * 1440, tz),
        [](int64_t ms, const auto& listed) { return ms < listed.second; });
    return day != days->end() && internal::session_trading_date(day->second, tz, session) == date ? day : nullptr;
}

int64_t internal::TradingPeriod::row_instant(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                             const std::string& session, RowStamps stamps) {
    // A stamp that carries only a date can lie in the night that the hours put ahead of the day. By the list
    // the day can open behind it all the same, with its day part: then that night doesn't trade.
    if (const auto date = night_ahead(tz, session) ? date_by_label(stamp, tz) : std::nullopt) {
        const auto* const listed = day_on_list(*date, tz, session);
        if (listed && stamp < listed->first) return listed->first;
    }
    const auto instant = labelled(stamp, unit, tz, session, stamps);
    return stamps == RowStamps::own_close ? instant : std::max(stamp, instant);
}

int64_t internal::TradingPeriod::counting_instant(int64_t stamp, const std::string& tz, const std::string& session) {
    const auto instant = row_instant(stamp, CalendarPeriod::DAY, tz, session);
    if (instant != stamp || !labelled_session(stamp, tz, session).closing) return instant;
    if (const auto* days = TradingCalendarScope::days_in_force(); days && !days->empty()) {
        const auto next = std::upper_bound(days->begin(), days->end(), stamp,
            [](int64_t ms, const auto& day) { return ms < day.second; });
        if (next != days->end() && stamp < next->first) return next->first;
    }
    return session_covered_instant_ms(stamp, tz, session);
}

int64_t internal::TradingPeriod::behind_its_day(int64_t stamp, const std::string& tz, const std::string& session) {
    // At an opening no day ends. On a date with hours of its own the time before it has that date already.
    const auto before = stamp - 1;
    if (session_covered_instant_ms(before, tz, session) != before) return counting_instant(stamp, tz, session);
    return counting_instant(std::max(stamp, session_period_close_ms(before, tz, session, CalendarPeriod::DAY)),
                            tz, session);
}

std::optional<int64_t> internal::TradingPeriod::next_close(int64_t stamp, const std::string& tz,
                                                           const std::string& session) {
    constexpr auto day = CalendarPeriod::DAY;
    if (!opening_of_ended(stamp, day, tz, session, listed_days(tz, session))
        || !labelled_session(stamp, tz, session, RowStamps::own_close).closing) return std::nullopt;
    if (const auto* days = TradingCalendarScope::days_in_force()) {
        const auto next = std::upper_bound(days->begin(), days->end(), stamp,
            [](int64_t ms, const auto& listed) { return ms < listed.second; });
        if (next != days->begin() && next != days->end()) return next->second;
    }
    const auto opens = first_traded_day_stamp_ms(session_covered_instant_ms(stamp, tz, session), tz, session);
    return session_period_close_ms(opens, tz, session, day);
}

int64_t internal::TradingPeriod::row_opening(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                             const std::string& session, RowStamps stamps) {
    const auto instant = row_instant(stamp, unit, tz, session, stamps);
    const auto date = date_by_label(stamp, tz);
    if (!date) return instant;
    // The lists count a day off for a later one, which opens behind this stamp.
    auto open = instant != stamp ? instant
        : std::min(stamp, session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY));
    // A date that the hours leave out, as a Saturday, can be a trading day of its own with its own night.
    if (const auto* hours = night_ahead(tz, session);
        hours && extra_day(*date, tz, session) == ExtraDay::apart) {
        const auto any_day = native_calendar::hours_on_any_day(*hours, native_calendar::window_calendar_memo(*hours));
        const auto part = wall_minute_ms(*date * 1440 + native_calendar::first_day_part(*hours)->start_minutes(), tz);
        if (const auto own = native_calendar::session_day_at(any_day.calendar, part, any_day.memo))
            open = own->origin_ms;
    }
    const auto* symbol = TradingCalendarScope::symbol_in_force(tz, session);
    if (!symbol || symbol->session_holidays.empty() || opens_usual_day(stamp, tz, session)) return open;
    const auto night = night_before_days_off(session_period_key(instant, tz, session, CalendarPeriod::DAY),
                                             tz, session, *symbol);
    return night ? std::min(open, *night) : open;
}

// Where the list of all trading days opens the day of a daily bar. A stamp that carries only a date names this day,
// one at a close of its own ends it, and any other lies in it or behind the day before. A date that the list leaves
// out stands for the next one on it. None where the list doesn't reach.
static std::optional<int64_t> opening_on_list(int64_t stamp, const SessionDates& listed, const std::string& tz,
                                              const std::string& session, internal::RowStamps stamps) {
    const auto date_of = [&](const auto& day) { return internal::session_trading_date(day.second, tz, session); };
    const auto ends_behind = [&](int64_t ms) {
        return std::upper_bound(listed.begin(), listed.end(), ms,
            [](int64_t at, const auto& day) { return at < day.second; });
    };
    auto date = date_by_label(stamp, tz);
    if (!date) {
        const bool ends = stamps == internal::RowStamps::own_close;
        const auto inside = ends ? stamp - 1 : stamp;
        const auto* const day = ends_behind(inside);
        if (day != listed.end() && (day->first <= inside || (!ends && day != listed.begin()))) return day->first;
        // The hours say whose the stamp is in front of the list, and on a date that the list ends early.
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        date = recurring_date(ends ? inside : session_covered_instant_ms(inside, tz, session), tz, session);
    }
    const auto* day = ends_behind(wall_minute_ms(*date * 1440, tz));
    while (day != listed.begin() && date_of(day[-1]) >= *date) --day;
    while (day != listed.end() && date_of(*day) < *date) ++day;
    if (day == listed.end() || (day == listed.begin() && date_of(*day) > *date)) return std::nullopt;
    return day->first;
}

int64_t internal::dated_opening(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                const std::string& session, const SessionDates* listed, RowStamps stamps,
                                bool counted) {
    if (counted && listed && !listed->empty() && unit == CalendarPeriod::DAY)
        if (const auto opens = opening_on_list(stamp, *listed, tz, session, stamps)) return *opens;
    const auto opened = stamps == RowStamps::own_close
        ? TradingPeriod::opening_of_ended(stamp, unit, tz, session, listed) : std::nullopt;
    return opened ? *opened : TradingPeriod::row_opening(stamp, unit, tz, session, stamps);
}

std::vector<Bar> internal::dated_rows(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                      const std::string& tz, const std::string& session,
                                      const SessionDates* listed, RowStamps stamps, bool counted) {
    std::vector<Bar> dated;
    int64_t before = std::numeric_limits<int64_t>::min();
    for (std::size_t i = 0; i < count; ++i) {
        const auto stamp = rows[i].timestamp;
        auto opens = dated_opening(stamp, unit, tz, session, listed, stamps, counted);
        // The rows keep their order, also where two of them name one date.
        if ((i > 0 && opens <= before) || (i + 1 < count && opens >= rows[i + 1].timestamp)) opens = stamp;
        before = opens;
        if (opens == stamp) continue;
        if (dated.empty()) dated.assign(rows, rows + count);
        dated[i].timestamp = opens;
    }
    return dated;
}

// Nothing trades on Friday's evening, so a day that is stamped at the close before it ends there.
static bool ends_the_week(int64_t stamp, const std::string& tz, const std::string& session) {
    const auto next = session_covered_instant_ms(stamp, tz, session);
    return next > stamp && session_trades_at(session, tz, stamp - 1)
        && first_traded_day_stamp_ms(next, tz, session) != next;
}

// The first month of a file's days tells how it stamps them: it has a Friday, also where one or two are off.
constexpr std::size_t first_month = 23;

bool internal::stamped_at_a_close(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                  const std::string& tz, const std::string& session) {
    return std::any_of(rows, rows + std::min(count, first_month), [&](const Bar& row) {
        const auto stamp = row.timestamp;
        return !date_by_label(stamp, tz)
            && (labelled_session(stamp, tz, session).closing
                || (unit == CalendarPeriod::DAY && ends_the_week(stamp, tz, session)));
    });
}

bool internal::stamped_at_the_close_before(const Bar* rows, std::size_t count, const std::string& tz,
                                           const std::string& session) {
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto trades = [&](int64_t opens) { return first_traded_day_stamp_ms(opens, tz, session) == opens; };
    // Where the night of a Monday opens on Friday's evening, it lasts over the weekend by the hours. There the date of
    // the stamp tells.
    const bool by_date = night_ahead(tz, session) != nullptr;
    const auto named = [&](int64_t date) {
        return TradingPeriod::extra_day(date, tz, session) == TradingPeriod::ExtraDay::none;
    };
    int fridays = 0, sundays = 0;
    std::for_each(rows, rows + std::min(count, first_month), [&](const Bar& row) {
        const auto stamp = row.timestamp, next = session_covered_instant_ms(stamp, tz, session);
        if (next <= stamp || date_by_label(stamp, tz)) return;
        struct tm local {};
        decompose_ms_local(stamp, tz, local);
        const auto date = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
        const bool ended = by_date ? named(date)
            : trades(session_period_open_ms(stamp - 1, tz, session, CalendarPeriod::DAY));
        const bool opens = by_date ? named(date + 1) : trades(next);
        fridays += ended && !opens;
        sundays += !ended && opens;
    });
    return sundays > 0 && sundays >= fridays;
}

internal::RowStamps internal::row_stamps(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                         const std::string& tz, const std::string& session) {
    if (!rows || unit == CalendarPeriod::NONE) return RowStamps::plain;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    if (stamped_at_the_close_before(rows, count, tz, session)) return RowStamps::close_before;
    const bool ends = unit == CalendarPeriod::DAY ? stamped_at_a_close(rows, count, unit, tz, session)
        : std::any_of(rows, rows + std::min(count, first_month), [&](const Bar& row) {
            return !date_by_label(row.timestamp, tz)
                && labelled_session(row.timestamp, tz, session, RowStamps::own_close).closing;
        });
    return ends ? RowStamps::own_close : RowStamps::plain;
}

std::vector<Bar> internal::opened_rows(const std::vector<Bar>& bars, CalendarPeriod unit, const std::string& tz,
                                       const std::string& session, const SessionDates& days, const Bar* rows, int n,
                                       const std::string& scratch_directory) {
    constexpr auto day = CalendarPeriod::DAY;
    std::vector<Bar> opened;
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (!hours || hours->all_day()) return opened;
    // Where the hours leave no close between two days, a row before the stamp can be of the day before
    // (behind_the_bar_before).
    const bool closes = !native_calendar::fills_the_day(*hours);
    const auto* const end = rows ? rows + std::max(n, 0) : nullptr;
    const NativeDayPartitionScope usual(nullptr);
    std::optional<NativeDayPartition> shown;  // the days on the list, or those that the rows show
    std::size_t known = 0;                    // so many of its stamps open a day
    const auto show_days = [&] {
        shown.emplace();
        if (!days.empty()) {
            build_calendar_day_partition(*shown, tz, session, days, 0, scratch_directory);
            known = shown->stamps.size();
        } else if (const auto stamps = two_leg_trading_day_stamps(tz, session, rows, n, scratch_directory);
                   !stamps.empty() && build_native_day_partition(*shown, tz, session, stamps, rows, n,
                                                                 scratch_directory)) {
            // The last of these stamps ends the last day and opens none.
            shown->last_bound = stamps.back();
            known = stamps.size() - 1;
        }
    };
    // The first of these days from `date` on, unless they begin only behind it.
    const auto shown_from = [&](int64_t date) -> std::optional<int64_t> {
        const auto date_of = [&](std::size_t at) {
            return shown->trade_day[at] + session_trading_date_shift_days(session);
        };
        std::size_t first = 0, last = known;
        while (first < last) {
            const auto middle = first + (last - first) / 2;
            if (date_of(middle) < date) first = middle + 1;
            else last = middle;
        }
        if (first == known || (first == 0 && date_of(0) != date)) return std::nullopt;
        return shown->stamps[first];
    };
    const auto opens_before = [](const Bar& bar, int64_t at) { return bar.timestamp < at; };
    // A date that the hours leave out stands for the next one that they name. But where rows trade on
    // it, as on a Saturday, it has a session of its own, also as the last one.
    const auto that_trades = [&](int64_t dated) {
        const auto named = first_traded_day_stamp_ms(dated, tz, session);
        const auto* const row = std::lower_bound(rows, end, dated, opens_before);
        return row != end && row->timestamp < named ? dated : named;
    };
    struct Place {
        int64_t opens;
        bool late;  // the stamp lies behind this opening, and the rows show nothing in between
        bool usual = false;  // the usual hours open a day at the stamp itself
    };
    const auto place = [&](int64_t stamp) -> Place {
        // Nearly every stamp is one, and then nothing else has to be known. But a list can leave out
        // the date that opens there, and what trades on a day off opens with each part of the hours.
        if (days.empty() && !TradingCalendarScope::corrected_day(stamp, tz, session)
            && session_period_open_ms(stamp, tz, session, day) == stamp) return {stamp, false, true};
        if (!shown) show_days();
        if (const auto date = date_by_label(stamp, tz)) {
            if (const auto open = shown_from(*date)) return {*open, false};
            const auto opens = that_trades(session_period_open_ms(
                TradingPeriod::labelled(stamp, unit, tz, session), tz, session, day));
            // Behind the rows the run's list tells the night of a date behind days off, unless the file has a
            // bar for one of these.
            const auto night = end == rows ? std::nullopt
                : TradingCalendarScope::night_over_days_off(opens, tz, session);
            const auto filed = std::lower_bound(bars.begin(), bars.end(), stamp, opens_before);
            const bool ahead = night && end[-1].timestamp < *night
                && (filed == bars.begin() || std::prev(filed)->timestamp < *night)
                && TradingCalendarScope::opens_over_weekends(rows, end, tz, session);
            return {ahead ? *night : opens, false};
        }
        std::optional<int64_t> opens;
        if (const int held = native_day_partition_index(*shown, stamp); held >= 0) {
            const NativeDayPartitionScope trading_days(&*shown);
            const auto at = static_cast<std::size_t>(held);
            // The day's own opening tells its close. A stamp behind it on a day off counts for a later date.
            const auto close = days.empty() ? session_period_close_ms(shown->stamps[at], tz, session, day)
                                            : days.begin()[held].second;
            if (stamp < close) opens = shown->stamps[at];
            else if (at + 1 < known) opens = shown->stamps[at + 1];
        }
        if (!opens) {
            const auto inside = session_covered_instant_ms(stamp, tz, session);
            opens = session_period_open_ms(inside, tz, session, day);
            if (inside > stamp) {
                const auto open = shown_from(session_period_key(inside, tz, session, day));
                opens = open ? *open : first_traded_day_stamp_ms(*opens, tz, session);
                // Rows can trade before that, on a date which the hours or the run's lists leave out.
                const TradingCalendarScope usual_days(nullptr, nullptr, nullptr);
                const auto usual_open = [&](int64_t ms) { return session_period_open_ms(ms, tz, session, day); };
                const auto next = usual_open(session_covered_instant_ms(stamp, tz, session));
                const auto* const row = std::lower_bound(rows, end, next, opens_before);
                if (row != end && usual_open(row->timestamp) < usual_open(*opens)) opens = usual_open(row->timestamp);
            }
        }
        // Between two sessions a stamp stands for the one that opens next. In the usual hours of a
        // date off, or of one that opens later, it stays.
        if (*opens > stamp) {
            const TradingCalendarScope usual_days(nullptr, nullptr, nullptr);
            return {session_trades_at(session, tz, stamp) ? stamp : *opens, false};
        }
        if (*opens == stamp || !closes) return {stamp, false};
        const auto* const row = std::lower_bound(rows, end, *opens, opens_before);
        return {*opens, row == end || row->timestamp >= stamp};
    };
    // The minutes of a day, by the exchange's clock and by UTC, at which other bars of the file are
    // stamped behind the first rows of their days. Such a time is the file's own habit, so a day
    // without an earlier row has not opened late there. Nor has it where the part behind a night
    // opens: it begins with the night, also if that has no row.
    using Minutes = std::bitset<1440>;
    std::optional<std::array<Minutes, 2>> habit;
    const auto minutes = [&](int64_t stamp) {
        struct tm local {};
        decompose_ms_local(stamp, tz, local);
        const auto by_utc = (stamp % kMsPerDay + kMsPerDay) % kMsPerDay / 60'000;
        return std::array<std::size_t, 2>{static_cast<std::size_t>(local.tm_hour * 60 + local.tm_min),
                                          static_cast<std::size_t>(by_utc)};
    };
    // A file can also stamp its bars on the evening before their dates while that evening still trades, as at
    // 18:00 beside 0400-2000. By itself such a stamp looks like one behind the first rows of the evening's own
    // date, as 09:30 is. The other bars at that time of day tell the two apart. The one for a Monday lies on a
    // Sunday then, a date that the hours leave out and on which nothing trades. With stamps on their own dates one
    // lies on a Friday, and the hours leave out the date behind it. The lists don't count here: a day off leaves a
    // gap in either file. Where neither is there, as in a file of a few days, one of another date tells it that lies
    // behind the hours, where nothing trades: it is the next day's. Else the stamp keeps its own date. The time
    // behind the hours belongs to them up to the next opening.
    const auto held_by_clock = [&](int64_t stamp) -> std::optional<native_calendar::NativeSessionDay> {
        const auto* const usual_hours = native_calendar::kept_calendar(session, tz);
        if (!usual_hours || usual_hours->dated() || date_by_label(stamp, tz)) return std::nullopt;
        const auto any_day = native_calendar::hours_on_any_day(
            *usual_hours, native_calendar::window_calendar_memo(*usual_hours));
        const TradingCalendarScope usual_days(nullptr, nullptr, nullptr);
        auto held = native_calendar::session_day_at(any_day.calendar, stamp, any_day.memo);
        return held && !held->spans.empty() && held->origin_ms < stamp ? held : std::nullopt;
    };
    std::optional<std::array<std::array<int, 1440>, 2>> evenings;  // Sundays' bars less Fridays', by both clocks
    std::array<Minutes, 2> behind_hours;  // the bars of other dates that lie there
    // The hours that hold the stamp, if it stands for the day behind them. From their close on it does so anyway.
    // But by the run's lists a date can trade there, in the evening alone or all day long: one that `opens` by then.
    const auto evening_before = [&](int64_t stamp, int64_t opens) -> std::optional<native_calendar::NativeSessionDay> {
        const auto held = held_by_clock(stamp);
        if (!held || (stamp >= held->spans.back().second && opens > stamp)) return std::nullopt;
        if (!evenings) {
            evenings = std::array<std::array<int, 1440>, 2>{};
            const auto named = [&](int64_t date) {
                return TradingPeriod::extra_day(date, tz, session) == TradingPeriod::ExtraDay::none;
            };
            for (const auto& bar : bars) {
                const auto its = held_by_clock(bar.timestamp);
                if (!its) continue;
                const auto close = its->spans.back().second;
                const bool own = named(its->ordinal);
                if (own == named(its->ordinal + 1)) {
                    if (bar.timestamp < close || place(bar.timestamp).opens <= bar.timestamp) continue;
                    const auto times = minutes(bar.timestamp);
                    for (std::size_t clock = 0; clock < times.size(); ++clock) behind_hours[clock].set(times[clock]);
                    continue;
                }
                const auto* const row = std::lower_bound(rows, end, its->origin_ms, opens_before);
                if (!own && row != end && row->timestamp < close) continue;
                const auto times = minutes(bar.timestamp);
                for (std::size_t clock = 0; clock < times.size(); ++clock)
                    (*evenings)[clock][times[clock]] += own ? -1 : 1;
            }
        }
        const auto times = minutes(stamp);
        const int by_exchange = (*evenings)[0][times[0]], by_utc = (*evenings)[1][times[1]];
        const bool ahead = by_exchange > 0 || by_utc > 0
            || (by_exchange == 0 && by_utc == 0
                && (behind_hours[0].test(times[0]) || behind_hours[1].test(times[1])));
        return ahead ? held : std::nullopt;
    };
    const auto opening = [&](int64_t stamp) {
        const auto at = place(stamp);
        if (at.usual) return stamp;
        if (const auto evening = evening_before(stamp, at.opens)) {
            // Such a date has the date of the stamp, and its bar would be stamped a day earlier.
            const auto behind = days.empty() ? std::nullopt : shown_from(evening->ordinal + 1);
            if (behind) return *behind;
            // Hours of its own can go on behind the usual close.
            const auto own = TradingCalendarScope::corrected_day(stamp, tz, session, evening->ordinal);
            const auto close = evening->spans.back().second;
            return place(own && !own->carried ? std::max(close, own->bounds.close) : close).opens;
        }
        if (!at.late) return at.opens;
        if (!habit) {
            habit.emplace();
            if (const auto* night = night_ahead(tz, session))
                (*habit)[0].set(static_cast<std::size_t>(native_calendar::first_day_part(*night)->start_minutes()));
            for (const auto& bar : bars) {
                const auto other = place(bar.timestamp);
                if (other.late || other.opens >= bar.timestamp) continue;
                const auto times = minutes(bar.timestamp);
                (*habit)[0].set(times[0]);
                (*habit)[1].set(times[1]);
            }
        }
        const auto times = minutes(stamp);
        return (*habit)[0].test(times[0]) || (*habit)[1].test(times[1]) ? at.opens : stamp;
    };
    int64_t before = std::numeric_limits<int64_t>::min();
    // Hours of a night and a day that name their days can leave out a date that trades, and nobody has told the
    // run of it (TradingPeriod::untold_date). Where the file has no bar for it, the next one's bar opens with it.
    const bool joins_dates = unit == day && days.empty() && native_calendar::has_split_night(*hours)
        && (hours->dated() || hours->declared_days());
    const auto with_dates_before = [&](int64_t opens) {
        if (!shown) show_days();
        std::size_t first = 0, last = known;
        while (first < last) {
            const auto middle = first + (last - first) / 2;
            if (shown->stamps[middle] < opens) first = middle + 1;
            else last = middle;
        }
        const auto shift = session_trading_date_shift_days(session);
        while (first > 0 && shown->stamps[first - 1] > before
               && TradingPeriod::untold_date(shown->trade_day[first - 1] + shift, tz, session)) --first;
        return first < known ? std::min(opens, shown->stamps[first]) : opens;
    };
    // Where the hours leave no close between two days, as 1700-1700 does, a daily bar can be stamped inside its
    // session. It lasts from there to the same time on the next day at most. So a Friday's bar of 18:00 holds no
    // row of a session that opens later, as that of 17:00 on the Sunday, and the bar behind it opens with that one.
    // But that session can be of another date, which has no bar of its own, as a Monday joined with a Friday off.
    // Then the bar before goes on over it.
    const auto behind_the_bar_before = [&](int64_t earlier, int64_t stamp) {
        const auto own_day = TradingCalendarScope::usual_day(stamp, tz, session);
        if (!own_day || own_day->from >= stamp) return stamp;
        struct tm local {};
        decompose_ms_local(earlier, tz, local);
        const auto date = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
        const auto ends = wall_minute_ms((date + 1) * 1440 + local.tm_hour * 60 + local.tm_min, tz);
        const auto* row = std::lower_bound(rows, end, ends, opens_before);
        while (row != end && row->timestamp < stamp) {
            const auto its = TradingCalendarScope::usual_day(row->timestamp, tz, session);
            if (!its) break;
            if (its->from > ends) {
                const auto date_of = [&](int64_t ms) { return session_period_key(ms, tz, session, day); };
                return date_of(row->timestamp) == date_of(stamp) ? std::min(its->from, row->timestamp) : stamp;
            }
            row = std::max(row + 1, std::lower_bound(row, end, its->until, opens_before));
        }
        return stamp;
    };
    auto own = bars.empty() ? before : opening(bars.front().timestamp);
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto stamp = bars[i].timestamp;
        const bool last = i + 1 == bars.size();
        const auto next = last ? std::numeric_limits<int64_t>::max() : opening(bars[i + 1].timestamp);
        auto opens = own;
        own = next;
        // Where two bars name one session, as one of a day off and the next one do, it is the later
        // one's, unless the earlier one is stamped inside it. And they keep their order.
        if ((next <= opens && stamp < next) || (i > 0 && opens <= before)
            || (!last && opens >= bars[i + 1].timestamp)) opens = stamp;
        else if (joins_dates) opens = with_dates_before(opens);
        if (!closes && unit == day && i > 0 && opens == stamp)
            opens = behind_the_bar_before(bars[i - 1].timestamp, stamp);
        before = opens;
        if (opens == stamp) continue;
        if (opened.empty()) opened = bars;
        opened[i].timestamp = opens;
    }
    return opened;
}

std::vector<Bar> internal::stamped_as_rows(const std::vector<Bar>& bars, CalendarPeriod unit, const std::string& tz,
                                           const std::string& session, const SessionDates& days, const Bar* rows,
                                           int n, const std::string& scratch_directory) {
    constexpr auto day = CalendarPeriod::DAY;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (bars.empty() || rows == nullptr || n <= 0 || !hours || hours->all_day()) return {};
    const auto* const end = rows + n;
    const NativeDayPartitionScope usual(nullptr);
    const auto date_of = [&](int64_t instant) { return session_period_key(instant, tz, session, day); };
    const auto how = row_stamps(rows, static_cast<std::size_t>(n), day, tz, session);
    const auto of_row = [&](const Bar& row) {
        return date_of(TradingPeriod::row_instant(row.timestamp, day, tz, session, how));
    };
    const auto of_bar = [&](const Bar& bar) {
        return date_of(TradingPeriod::file_instant(bar.timestamp, unit, tz, session));
    };
    // Nearly every file has the stamps of the rows, and then nothing else has to be known.
    const auto opens_before = [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; };
    const auto first = std::lower_bound(bars.begin(), bars.end(), rows->timestamp, opens_before);
    const auto behind = std::lower_bound(first, bars.end(), end[-1].timestamp + 1, opens_before);
    const bool as_rows = std::all_of(first, behind, [&](const Bar& bar) {
        return std::lower_bound(rows, end, bar.timestamp, opens_before)->timestamp == bar.timestamp;
    });
    if (as_rows && (first == bars.begin() || of_bar(*std::prev(first)) < of_row(*rows))
        && (behind == bars.end() || of_bar(*behind) > of_row(end[-1]))) return {};

    auto stamped = opened_rows(bars, unit, tz, session, days, nullptr, 0, scratch_directory);
    if (stamped.empty()) stamped = bars;
    std::vector<int64_t> dates, shown;  // of these bars, and of the rows
    for (const Bar& bar : stamped) dates.push_back(date_of(bar.timestamp));
    for (const auto* row = rows; row != end; ++row) shown.push_back(of_row(*row));
    // Where two bars or two rows name one date, nothing tells which row is whose.
    const auto alone = [](const std::vector<int64_t>& all, std::size_t at) {
        return (at == 0 || all[at - 1] != all[at]) && (at + 1 == all.size() || all[at + 1] != all[at]);
    };
    std::size_t row = 0;
    for (std::size_t i = 0; i < stamped.size(); ++i) {
        while (row < shown.size() && shown[row] < dates[i]) ++row;
        if (row < shown.size() && shown[row] == dates[i] && alone(dates, i) && alone(shown, row))
            stamped[i].timestamp = rows[row].timestamp;
    }
    const bool moved = !std::equal(stamped.begin(), stamped.end(), bars.begin(),
        [](const Bar& bar, const Bar& filed) { return bar.timestamp == filed.timestamp; });
    const bool ordered = std::adjacent_find(stamped.begin(), stamped.end(),
        [](const Bar& bar, const Bar& next) { return bar.timestamp >= next.timestamp; }) == stamped.end();
    if (!moved || !ordered) return {};
    return stamped;
}

std::optional<internal::RowStretches> internal::rows_in_hours(
        const Bar* rows, std::size_t count, int64_t seconds, const SymInfo& symbol,
        const SessionDates& trading_days, const native_calendar::SessionCalendar& hours, bool closing_prints) {
    using Days = TradingCalendarScope;
    if (seconds <= 0 || seconds >= kMsPerDay / 1000 || hours.all_day()
        || native_calendar::has_split_night(hours)) return std::nullopt;
    const auto &tz = symbol.timezone, &session = symbol.session;
    struct Given {
        const Bar* rows;
        std::size_t count;
        const SymInfo& symbol;
        bool announced;
    };
    const Given given{rows, count, symbol, closing_prints};
    EarlyOpenings openings;
    openings.hours = &hours;
    openings.width_ms = seconds * 1000;
    openings.evenings = native_calendar::opens_both_evenings(hours);
    Days::find_early_openings(symbol, rows, count, openings);
    const Days::AskPrint print = [](const void* all, int64_t close, int64_t at) {
        const auto& of = *static_cast<const Given*>(all);
        return at == close && Days::has_print(close, of.rows, of.count, of.symbol, of.announced);
    };
    const Days days(nullptr, &trading_days, &symbol, &openings, nullptr, print, &given);
    native_calendar::SessionDayMemo memo;
    // Whether the chart holds the row at `ms`, and from when on the rows behind it are asked for again.
    struct Answer {
        bool held;
        int64_t until;
    };
    // By the clock every date is alike. One that the hours leave out, such as a Saturday, keeps the rows
    // inside them. So does a date with other hours than the usual ones: a requested bar of whole hours
    // reads what trades behind an early close. So one answer is good for a whole window of the hours, and
    // one for the pause behind the last of them, up to where the hours or the list of all trading days
    // open again. A row at a close itself can be the print there, and one in a break can reach into the
    // trading. So each of these is asked for, and outside the windows so is each one beside a date with
    // hours of its own and where the hours have several entries. A date that trades behind its hours alone
    // keeps that, or the chart would have no bar of it.
    RowStretches kept;
    const auto answer = [&](int64_t ms) -> Answer {
        const auto any_day = native_calendar::hours_on_any_day(hours, memo);
        const auto day = hours.dated() ? native_calendar::session_day_at(hours, ms, memo)
                                       : native_calendar::session_day_at(any_day.calendar, ms, any_day.memo);
        if (day)
            for (const auto& [opens, closes] : day->spans)
                if (opens <= ms && ms < closes) return {true, closes};
        if (Days::holds_bar(ms, seconds, tz, session) || Days::opens_in_own_day(ms, seconds, tz, session))
            return {true, Days::chart_open_until(ms, tz, session)};
        if (hours.dated()) return {native_calendar::in_session_by_clock(hours, ms, memo), ms};
        const auto late = kept.parts.empty() ? std::nullopt
            : Days::late_alone_until(rows[kept.parts.back().second - 1].timestamp, ms, tz, session);
        if (late) return {true, *late};
        const auto quiet = Days::quiet_around(ms, tz, session);
        if (!day || day->spans.empty() || ms <= day->spans.back().second || !quiet.holds(ms)) return {false, ms};
        const auto* const next = std::upper_bound(trading_days.begin(), trading_days.end(), ms,
            [](int64_t at, const auto& listed) { return at < listed.first; });
        if (next != trading_days.begin() && ms <= next[-1].second) return {false, ms};
        // A row can open ahead of these hours and trade inside them.
        const auto opens = next != trading_days.end() ? next->first - seconds * 1000 + 1
                                                      : std::numeric_limits<int64_t>::max();
        return {false, std::min({day->next_origin_ms, quiet.until, opens})};
    };
    Answer now{false, std::numeric_limits<int64_t>::min()};
    for (std::size_t i = 0; i < count; ++i) {
        if (rows[i].timestamp >= now.until) now = answer(rows[i].timestamp);
        if (!now.held) continue;
        if (kept.parts.empty() || kept.parts.back().second != i) kept.parts.emplace_back(i, i);
        kept.parts.back().second = i + 1;
        ++kept.count;
    }
    if (kept.count == count) return std::nullopt;
    return kept;
}

static int64_t read_chart_close_ms(int64_t bar_ms, const std::string& tz,
                                   const std::string& session, CalendarPeriod period) {
    static const std::string kDay = "1D", kWeek = "1W", kMonth = "1M";
    const auto [covered, closing] = labelled_session(bar_ms, tz, session);
    if (closing && period == CalendarPeriod::DAY) return bar_ms;
    int64_t day_open = 0;
    int64_t day_close = 0;
    if (period == CalendarPeriod::DAY && wall_clock_day_bar(covered, tz, session, day_open, day_close))
        return day_close;
    const auto& unit = period == CalendarPeriod::DAY ? kDay : period == CalendarPeriod::WEEK ? kWeek : kMonth;
    if (const auto end = internal::TradingCalendarScope::listed_close(covered, unit, tz, session)) return *end;
    // A list that trades a Saturday or Sunday is read by the session's own
    // calendar (session_argument_bar): the period's last session day of the
    // list closes it, where the runtime's weekday rule stops on Friday.
    if (period != CalendarPeriod::DAY) {
        const auto& days = arg_cache(session, tz, covered).parsed.days;
        int64_t week_open = 0;
        int64_t week_close = 0;
        if ((days.count(1) != 0 || days.count(7) != 0)
            && session_argument_bar(covered, session, tz, period, true, week_open, week_close)) {
            return week_close;
        }
    }
    // The night in front of a weekend opens the day behind it, and that day ends with its day part.
    // A day on file has its own end: where a Saturday trades, the bars show that the night is its.
    auto within = covered;
    if (period == CalendarPeriod::DAY && night_ahead(tz, session) && !held_by_day_on_file(covered, tz, session))
        if (const auto day = recurring_day(recurring_date(covered, tz, session), tz, session); day.traded)
            within = std::max(covered, day.close_ms - 1);
    // A period whose last traded close is the stamp itself was over when the
    // stamp opened the next session; a close stamp keeps its own period.
    int64_t close = session_period_last_traded_close_ms(within, tz, session, period);
    if (closing ? close < bar_ms : close <= bar_ms) {
        close = session_period_last_traded_close_ms(
            session_period_close_ms(covered, tz, session, period), tz, session, period);
    }
    return close;
}

static int64_t chart_period_close_ms(int64_t bar_ms, const std::string& tz,
                                     const std::string& session, CalendarPeriod period) {
    using Edge = native_calendar::DayEdge;
    const auto close = [&] { return read_chart_close_ms(bar_ms, tz, session, period); };
    if (period != CalendarPeriod::DAY && period != CalendarPeriod::WEEK) return close();
    return day_edge(period == CalendarPeriod::DAY ? Edge::Close : Edge::WeekClose, bar_ms, tz, session, close);
}

// Whether the hours trade on Mondays, the first dates of all weeks.
static bool trades_mondays(const std::string& tz, const std::string& session) {
    const auto* hours = native_calendar::kept_calendar(session, tz);
    return hours && !hours->dated() && (hours->trading_days() & (1u << 2));
}

// One or several weeks or months open with the first session that takes place, and on
// an intraday chart the ones before them close there. `scheduled` is the opening of
// their first date, by the hours or by the days on file. The hours can leave that date
// out: then the next one that trades opens them, unless a bar at `bar_ms` before it
// shows that an earlier one does. A daily bar comes with an instant of its session, since
// its label can lie before the opening (TradingPeriod::labelled). A list can move the
// opening, too: from a holiday to the next day that trades, or to the trading on a holiday
// that counts for the first day. A day on file keeps the opening that it has there. Not so
// where the chart's own bars date its days: a date with hours of its own opens with them,
// also when a bar comes before.
int64_t first_session_open_ms(int64_t scheduled, CalendarPeriod unit, const std::string& tz,
                              const std::string& session, int64_t bar_ms) {
    using Days = internal::TradingCalendarScope;
    using Period = internal::TradingPeriod;
    if (unit < CalendarPeriod::WEEK) return scheduled;
    const auto on_file = Period::on_file(scheduled, tz, session);
    if (!on_file && (unit != CalendarPeriod::WEEK || !trades_mondays(tz, session))) {
        int64_t traded = first_traded_day_stamp_ms(scheduled, tz, session);
        // The date that trades can be on file, with an opening of its own.
        if (traded != scheduled && Period::on_file(traded, tz, session))
            traded = session_period_open_ms(traded, tz, session, CalendarPeriod::DAY);
        if (traded <= bar_ms) scheduled = traded;
    }
    if (!Days::corrects_days(tz, session)) return on_file.value_or(scheduled);
    const auto day = Days::corrected_day(scheduled, tz, session);
    const bool own = day && !day->carried && Period::charted_days(tz, session);
    if (day && day->bounds.open != scheduled && (own || !on_file)) {
        const auto open = session_period_open_ms(day->bounds.open, tz, session, CalendarPeriod::DAY);
        // Behind the last row none has shown yet what trades ahead of that, as the night in front of a day
        // off does. The time that asks can lie in it, and then the period has begun.
        const auto asked = day->carried && bar_ms < open ? Days::corrected_day(bar_ms, tz, session) : std::nullopt;
        if (!asked || !asked->carried) return open;
        return std::min(open, Days::early_open(bar_ms, tz, session, asked).value_or(open));
    }
    return Days::early_open(scheduled, tz, session, std::nullopt).value_or(on_file.value_or(scheduled));
}

// The opening of the week or month that begins on the date `first`. `behind_file`: for a bar in it that lies
// behind the days on file, where the hours alone tell the period.
static int64_t opening_from(int64_t first, const std::string& tz, const std::string& session,
                            CalendarPeriod unit, bool behind_file = false) {
    // The day on file that holds `ms`, if its date lies before `first`: the last one before a weekend or
    // before days off lasts up to the opening of the next one.
    const auto* days = active_native_day_partition();
    const auto held_from_before = [&](int64_t ms) -> std::optional<std::size_t> {
        const int held = days && days->tz == tz && days->session == session
            ? native_day_partition_index(*days, ms) : -1;
        if (held < 0) return std::nullopt;
        const auto at = static_cast<std::size_t>(held);
        const int64_t date = days->trade_day[at] + internal::session_trading_date_shift_days(session);
        return date < first ? std::optional<std::size_t>(at) : std::nullopt;
    };
    // Noon UTC two days later lies in that week or month in every zone. A list can
    // count it for a later one, and a day on file for the one before, so the usual
    // hours alone name the scheduled day.
    const int64_t inside = calendar_boundary_ms_from_seconds((first + 2) * kSecPerDay + kSecPerDay / 2);
    const int64_t scheduled = [&] {
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        std::optional<NativeDayPartitionScope> by_hours;
        if (held_from_before(inside)) by_hours.emplace(nullptr);
        return first_traded_day_stamp_ms(session_period_open_ms(inside, tz, session, unit), tz, session);
    }();
    // A date with hours of its own can lie ahead of that day, such as a Saturday on the first of a month.
    using Days = internal::TradingCalendarScope;
    if (Days::corrects_days(tz, session))
        for (auto date = first, until = recurring_date(scheduled, tz, session); date < until; ++date)
            if (const auto own = Days::corrected_day(scheduled, tz, session, date); own && !own->carried)
                return own->bounds.open;
    const int64_t open = first_session_open_ms(scheduled, unit, tz, session);
    if (behind_file) return open;
    // The exchange can have no bar of that date, although nobody told of a day off. Then the next one on file
    // opens the period.
    const auto before = held_from_before(open);
    if (!before || *before + 1 >= days->stamps.size() || days->stamps[*before + 1] >= days->last_bound) return open;
    return days->stamps[*before + 1];
}

// The opening of several weeks or months.
static int64_t joined_open_ms(int64_t bar_ms, const std::string& tz, const std::string& session,
                              CalendarPeriod unit, int count) {
    if (const auto listed = internal::TradingPeriod::around(bar_ms, tz, session, unit, count))
        return first_session_open_ms(listed->open, unit, tz, session, bar_ms);
    // Only the hours can answer, as for a single one.
    const int64_t own = internal::session_period_key(bar_ms, tz, session, unit);
    const int64_t open = opening_from(internal::joined_period(own, unit, count).first, tz, session, unit, true);
    // A bar before that day proves that an earlier one trades, as in a single month. The
    // label of a daily bar can lie before the opening of its own day.
    if (open <= bar_ms || open <= session_covered_instant_ms(bar_ms, tz, session)) return open;
    return first_session_open_ms(session_period_open_ms(bar_ms, tz, session, unit), unit, tz, session, bar_ms);
}

// As a single one does, several weeks or months close where the next ones open on an
// intraday chart, and with their last session on a daily or higher one.
static int64_t joined_close_ms(int64_t bar_ms, const std::string& tz, const std::string& session,
                               CalendarPeriod unit, int count, bool daily_chart) {
    // A daily label can lie outside its session: read the week or month it stands for.
    const int64_t own_close = daily_chart ? chart_period_close_ms(bar_ms, tz, session, unit) : 0;
    const auto inside_own = [&] {
        if (!daily_chart) return bar_ms;
        // The rows can show the last dates of that one as days off. With a night ahead of the day the evening
        // before them opens the next week or month, and the end by the hours lies in that one. Rows that begin
        // inside the bar don't tell where the next one opens: then the session of the bar's label counts, if
        // the label lies in one. A Sunday stands for the week that follows.
        const int64_t inside = labelled_session(bar_ms, tz, session).inside;
        const auto single = internal::TradingPeriod::around(inside, tz, session, unit, 1);
        const int64_t last = std::min(own_close, single && single->next_open ? *single->next_open : own_close) - 1;
        const auto first_date = [&](int64_t ms) {
            return internal::joined_period(internal::session_period_key(ms, tz, session, unit), unit, 1).first;
        };
        return inside == bar_ms && first_date(last) > first_date(inside) ? inside : last;
    };
    const int64_t at = inside_own();
    const int64_t own = internal::session_period_key(at, tz, session, unit);
    const int64_t next = internal::joined_period(own, unit, count).last + 1;
    const auto listed = internal::TradingPeriod::around(at, tz, session, unit, count);
    const bool ended = listed && listed->next_open;
    if (!daily_chart)
        return ended ? first_session_open_ms(*listed->next_open, unit, tz, session)
                     : opening_from(next, tz, session, unit);
    if (ended) {
        if (const auto dated = internal::TradingPeriod::dated_close(at, tz, session, unit, count)) return *dated;
        // The last week or month of several ends as it does alone.
        const bool last = internal::joined_period(own, unit, 1).last + 1 == next;
        return last ? std::max(*listed->last_close, own_close) : *listed->last_close;
    }
    // Holidays can close whole weeks or months: the last one that trades ends the period.
    const auto before = [&](int64_t date) { return internal::joined_period(date - 1, unit, 1).first; };
    for (int64_t first = before(next); first > own; first = before(first)) {
        const int64_t open = opening_from(first, tz, session, unit);
        if (internal::session_period_key(open, tz, session, unit) == first)
            return chart_period_close_ms(open, tz, session, unit);
    }
    return own_close;
}

int64_t internal::row_end(int64_t stamp, const SessionPeriod& slot, const native_calendar::Timeframe& tf,
                          const std::string& tz, const std::string& session) {
    if (stamp == slot.open) return slot.close;
    if (tf.is_fixed()) {
        const int64_t length = native_calendar::fixed_bucket_ms(tf);
        return stamp <= std::numeric_limits<int64_t>::max() - length ? stamp + length : slot.close;
    }
    const auto unit = calendar_period_for(tf.literal());
    const bool several = unit >= CalendarPeriod::WEEK && tf.count() > 1;
    return std::max(slot.close, several ? joined_close_ms(stamp, tz, session, unit, tf.count(), true)
                                        : chart_period_close_ms(stamp, tz, session, unit));
}

// Whether a chart bar within a day has no period of `tf`, a day or several. Behind an
// early close the day is over and several days go on. Recorded on TradingView.
static bool outside_days(int64_t bar_ms, const std::string& tf, const std::string& chart_tf,
                         const std::string& tz, const std::string& session) {
    using Days = internal::TradingCalendarScope;
    return !tf_is_daily_or_higher(chart_tf)
        && !Days::holds_bar(bar_ms, internal::tf_to_clock_seconds(chart_tf), tz, session)
        && (tf_multiplier(tf) == 1 || !Days::behind_early_close(bar_ms, tz, session));
}

int64_t timeframe_time(int64_t bar_ms,
                  const std::string& tf_in,
                  const std::string& session,
                  const std::string& tz_in,
                  const std::string& chart_tf,
                  const std::string& sym_tz,
                  const std::string& sym_session) {
    if (asks_for_part(tf_in, session, chart_tf))
        return internal::TradingCalendarScope::part_open(
            bar_ms, timeframe_time(bar_ms, "1D", session, tz_in, chart_tf, sym_tz, sym_session), sym_tz, sym_session);
    const std::string& tf = call_timeframe(tf_in, chart_tf);

    // Composition with the syminfo session-tz default: the session window
    // is read in the explicit tz, else syminfo.timezone (sym_tz), else UTC;
    // a VALID session under a D/W/M tf is the session's own bar in that
    // zone, while no valid session takes the symbol's own D/W/M bar.
    const SessionTzTriple resolved = resolve_session_tz(session, tz_in, sym_tz, &sym_session);
    const std::string& sess = resolved.session;
    const std::string& session_tz = resolved.session_tz;
    const std::string& tf_tz = resolved.tf_tz;

    int64_t value = 0;
    if (session_question_time(bar_ms, tf, session, tz_in, resolved, chart_tf, false, value))
        return value;
    if (!sess.empty() && !passes_session_filter(sess, session_tz, bar_ms))
        return na<int64_t>();

    const CalendarPeriod cp = calendar_period_for(tf);
    if (symbol_clock_applies(sess, cp)) {
        // The bars of one day share its opening, on a chart of shorter bars also
        // that of its week and of its month. A chart of days asks for another
        // opening of a listed day, and no two of its bars share one.
        std::optional<int64_t>* kept = nullptr;
        if (tf_multiplier(tf) == 1 && (cp == CalendarPeriod::DAY ? !tf_is_daily_or_higher(chart_tf)
                                           : calendar_period_for(chart_tf) < CalendarPeriod::WEEK)) {
            auto* const day = internal::TradingCalendarScope::kept_day(bar_ms, sym_tz, sym_session);
            if (day && (cp == CalendarPeriod::DAY || day->longer))
                kept = &day->opens[static_cast<int>(cp) - static_cast<int>(CalendarPeriod::DAY)];
        }
        if (kept && *kept) return **kept;
        const auto keep = [&](int64_t open) {
            if (kept) *kept = open;
            return open;
        };
        if (cp == CalendarPeriod::DAY) {
            if (outside_days(bar_ms, tf, chart_tf, sym_tz, sym_session)) return na<int64_t>();
            if (const auto day = internal::TradingCalendarScope::input_day(bar_ms, sym_tz, sym_session);
                day && tf_multiplier(tf) == 1)
                return day->open;
            // The list of all trading days says when each of them opens, as it says when it
            // closes. The hours of a single date have their opening below. A daily chart that
            // the run joins from shorter bars asks for the opening that its own bar has.
            if (!tf_is_daily_or_higher(chart_tf)
                && !internal::TradingCalendarScope::corrected_day(bar_ms, sym_tz, sym_session))
                if (const auto day = internal::TradingCalendarScope::listed_bar(
                        internal::TradingCalendarScope::instant_in_day(bar_ms, sym_tz, sym_session),
                        tf, sym_tz, sym_session))
                    return keep(day->open);
        }
        const auto opening = [&]() -> int64_t {
            int64_t day_open = 0;
            int64_t day_close = 0;
            if (cp == CalendarPeriod::DAY
                && wall_clock_day_bar(bar_ms, sym_tz, sym_session, day_open, day_close)) {
                return keep(day_open);
            }
            if (const int count = joined_periods(tf, cp); count > 1)
                return joined_open_ms(bar_ms, sym_tz, sym_session, cp, count);
            const auto period = internal::TradingPeriod::around(bar_ms, sym_tz, sym_session, cp, 1);
            const int64_t open = period ? period->open : session_period_open_ms(bar_ms, sym_tz, sym_session, cp);
            return keep(first_session_open_ms(open, cp, sym_tz, sym_session, bar_ms));
        };
        using Edge = native_calendar::DayEdge;
        const bool by_week = tf_is_daily_or_higher(chart_tf)
            && (cp == CalendarPeriod::DAY || (cp == CalendarPeriod::WEEK && tf_multiplier(tf) == 1));
        return !by_week ? opening()
            : day_edge(cp == CalendarPeriod::DAY ? Edge::Opening : Edge::WeekOpening, bar_ms, sym_tz, sym_session,
                       opening);
    }
    if (sess.empty())
        if (const auto bar = internal::TradingCalendarScope::listed_bar(bar_ms, tf, sym_tz, sym_session))
            return bar->open;
    return compute_tf_open_ms(bar_ms, tf, tf_tz, sym_tz, sym_session);
}

internal::HeldHours internal::regular_hours_at(int64_t ms, const std::string& tz, const std::string& session) {
    // time("1", "regular")
    static const std::string minute = "1", regular = "regular", none;
    int64_t open = 0;
    Steady stretch;
    if (!session_question_time(ms, minute, regular, none, resolve_session_tz(regular, none, tz, &session),
                               minute, false, open, IntradaySession::Argument, &stretch))
        return {!is_na(timeframe_time(ms, minute, regular, none, minute, tz, session)), ms};
    return {!is_na(open), stretch.from <= ms && ms < stretch.until ? stretch.until : ms};
}

// The bar of a date that the hours leave out, such as a Saturday, shows that this date trades. So on a
// chart of days, where a week and a month end with their last trading day, it ends the week, the month or
// the `count` of them that it lies in, if it comes behind the last day that the hours name there. A stamp
// that is not the opening of its day, such as midnight, can stand for the next date that trades.
static std::optional<int64_t> left_out_end(int64_t bar_ms, const std::string& tz, const std::string& session,
                                           CalendarPeriod unit, int count) {
    constexpr auto day = CalendarPeriod::DAY;
    using Period = internal::TradingPeriod;
    const auto date = internal::session_trading_day_index(bar_ms, tz, session)
        + internal::session_trading_date_shift_days(session);
    if (Period::extra_day(date, tz, session) == Period::ExtraDay::none
        || session_period_open_ms(bar_ms, tz, session, day) != bar_ms
        || session_period_last_traded_close_ms(bar_ms, tz, session, unit) >= bar_ms) return std::nullopt;
    const auto own = internal::session_period_key(bar_ms, tz, session, unit);
    // With a later week or month among several these go on.
    if (internal::joined_period(own, unit, count).last != internal::joined_period(own, unit, 1).last)
        return std::nullopt;
    return session_period_close_ms(bar_ms, tz, session, day);
}

int64_t timeframe_time_close(int64_t bar_ms,
                        const std::string& tf_in,
                        const std::string& session,
                        const std::string& tz_in,
                        const std::string& chart_tf,
                        const std::string& sym_tz,
                        const std::string& sym_session) {
    if (asks_for_part(tf_in, session, chart_tf))
        return internal::TradingCalendarScope::part_close(
            bar_ms, timeframe_time_close(bar_ms, "1D", session, tz_in, chart_tf, sym_tz, sym_session),
            sym_tz, sym_session);
    const std::string& tf = call_timeframe(tf_in, chart_tf);

    const SessionTzTriple resolved = resolve_session_tz(session, tz_in, sym_tz, &sym_session);
    const std::string& sess = resolved.session;
    const std::string& session_tz = resolved.session_tz;
    const std::string& tf_tz = resolved.tf_tz;

    int64_t value = 0;
    if (session_question_time(bar_ms, tf, session, tz_in, resolved, chart_tf, true, value))
        return value;
    if (!sess.empty() && !passes_session_filter(sess, session_tz, bar_ms))
        return na<int64_t>();

    const CalendarPeriod cp = calendar_period_for(tf);
    if (symbol_clock_applies(sess, cp)) {
        // On a chart of shorter bars those of one day share its close and that of its week and of its
        // month, as they share the openings (timeframe_time).
        std::optional<int64_t>* kept = nullptr;
        if (tf_multiplier(tf) == 1 && !tf_is_daily_or_higher(chart_tf)) {
            auto* const day = internal::TradingCalendarScope::kept_day(bar_ms, sym_tz, sym_session);
            if (day && (cp == CalendarPeriod::DAY || day->longer))
                kept = &day->closes[static_cast<int>(cp) - static_cast<int>(CalendarPeriod::DAY)];
        }
        if (kept && *kept) return **kept;
        const auto keep = [&](int64_t close) {
            if (kept) *kept = close;
            return close;
        };
        if (cp == CalendarPeriod::DAY) {
            using Days = internal::TradingCalendarScope;
            if (outside_days(bar_ms, tf, chart_tf, sym_tz, sym_session)) return na<int64_t>();
            // Whether the bar is the print at a close matters to a list alone.
            if (Days::lists_days(sym_tz, sym_session))
                if (const auto end = Days::listed_close(Days::instant_in_day(bar_ms, sym_tz, sym_session),
                                                        tf, sym_tz, sym_session))
                    return keep(*end);
        }
        const int count = joined_periods(tf, cp);
        if (cp >= CalendarPeriod::WEEK && calendar_period_for(chart_tf) == CalendarPeriod::DAY
            && tf_multiplier(chart_tf) == 1)
            if (const auto end = left_out_end(bar_ms, sym_tz, sym_session, cp, count)) return *end;
        if (count > 1)
            return joined_close_ms(bar_ms, sym_tz, sym_session, cp, count, tf_is_daily_or_higher(chart_tf));
        // As recorded on TradingView, an intraday chart reads the session
        // day's close for a day. A week or month closes where the next
        // one opens, for example on Sunday at 17:00 ET for a session
        // that reopens then. On a daily-or-higher chart the period ends
        // at its last traded close, just like the chart bar. For the
        // same weekly session that is Friday at 17:00 ET.
        // A short last trading day, or a holiday in its place, changes only
        // what a daily-or-higher chart reads: there that day's actual end.
        if (tf_is_daily_or_higher(chart_tf)) {
            if (cp >= CalendarPeriod::WEEK) {
                // A stamp at midnight lies before the opening of its session. There the lists
                // would still answer for the period of the day before.
                const auto inside = labelled_session(bar_ms, sym_tz, sym_session).inside;
                if (const auto end = internal::TradingPeriod::dated_close(inside, sym_tz, sym_session, cp))
                    return *end;
            }
            return chart_period_close_ms(bar_ms, sym_tz, sym_session, cp);
        }
        int64_t day_open = 0;
        int64_t day_close = 0;
        if (cp == CalendarPeriod::DAY
            && wall_clock_day_bar(bar_ms, sym_tz, sym_session, day_open, day_close)) {
            return keep(day_close);
        }
        std::optional<int64_t> scheduled_end;
        if (cp >= CalendarPeriod::WEEK) {
            const auto period = internal::TradingPeriod::around(bar_ms, sym_tz, sym_session, cp, 1);
            if (period) {
                if (period->next_open)
                    return keep(first_session_open_ms(*period->next_open, cp, sym_tz, sym_session));
                // The listed days end inside this period. It closes where the hours open
                // the next one, as several weeks or months do.
                const auto next = arg_period_first_day(arg_period_key(period->first_date, cp) + 1, cp);
                const auto* calendar = native_calendar::kept_calendar(sym_session, sym_tz);
                if (!calendar || !calendar->dated()) return keep(opening_from(next, sym_tz, sym_session, cp));
                // Several entries: the last date they list in this period.
                if (const auto last = native_calendar::listed_before(*calendar, next))
                    bar_ms = wall_minute_ms(last->opens, sym_tz);
                // A holiday on that date counts for a later one, which can lie
                // in the next period. The recurring hours keep it in this one.
                if (internal::TradingCalendarScope::corrected_day(bar_ms, sym_tz, sym_session)) {
                    const internal::TradingCalendarScope recurring(nullptr, nullptr, nullptr);
                    scheduled_end = session_period_close_ms(bar_ms, sym_tz, sym_session, cp);
                }
            }
        }
        const int64_t close = scheduled_end ? *scheduled_end
            : session_period_close_ms(bar_ms, sym_tz, sym_session, cp);
        return keep(first_session_open_ms(close, cp, sym_tz, sym_session));
    }
    if (sess.empty()) {
        if (const auto end = shown_listed_close(bar_ms, tf, sym_tz, sym_session)) return *end;
        // What trades beside the hours of a single date ends as its chart bar does: counted from the
        // date's opening, and by the usual hours ahead of it.
        if (const auto end = internal::TradingCalendarScope::close_beside(bar_ms, tf, sym_tz, sym_session))
            return *end;
        if (internal::TradingCalendarScope::corrected_day(bar_ms, sym_tz, sym_session)) {
            const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
            return compute_tf_close_ms(bar_ms, tf, tf_tz, sym_tz, sym_session);
        }
    }
    return compute_tf_close_ms(bar_ms, tf, tf_tz, sym_tz, sym_session);
}

int64_t session_trading_day_open_ms(int64_t bar_ms,
                             const std::string& session,
                             const std::string& tz) {
    if (const auto day = internal::TradingCalendarScope::corrected_day(bar_ms, tz, session))
        return calendar_boundary_ms_from_seconds(day->date * kSecPerDay);
    if (const auto day = internal::TradingCalendarScope::input_day(bar_ms, tz, session))
        return calendar_boundary_ms_from_seconds(
            internal::session_trading_date(day->close, tz, session) * kSecPerDay);
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    const auto entry = entry_day(calendar, bar_ms);
    if (calendar && !entry && native_calendar::splits_overnight(*calendar)) {
        const auto ordinal = native_calendar::session_day_ordinal(
            *calendar, bar_ms, native_calendar::window_calendar_memo(*calendar));
        return ordinal ? calendar_boundary_ms_from_seconds(*ordinal * kSecPerDay) : na<int64_t>();
    }
    // The day of an all-day session begins at midnight of the exchange, as time("D") has it. Without
    // a session it is the UTC day; warn that the metadata is missing.
    const auto& hours = arg_cache(session, tz, bar_ms).parsed;
    if (!hours.windows.empty() && hours.windows.front().start == 0
        && hours.windows.front().length == 1440) {
        if (session.empty()) {
            std::fprintf(stderr,
                "[pineforge] WARNING: session_trading_day_open_ms called with empty session "
                "string — falling back to UTC calendar-day midnight.\n");
        }
        if (session.empty() || utc_zone(tz)) return utc_day_open_ms(bar_ms);
        return calendar_boundary_ms_from_seconds(recurring_date(bar_ms, tz, session) * kSecPerDay);
    }

    if (hours.windows.empty()) {
        // Tell the host that an unparseable session also selects UTC midnight.
        std::fprintf(stderr,
            "[pineforge] WARNING: session_trading_day_open_ms: cannot parse session '%s' "
            "— falling back to UTC calendar-day midnight.\n",
            session.c_str());
        return utc_day_open_ms(bar_ms);
    }

    // Stamp the trading date at 00:00 UTC. Check the session windows
    // for the bar's local date and the two adjacent dates. Prefer a match
    // on a listed weekday. An overnight window can span two dates:
    // "1500-0500,0845-1345" puts Monday's 15:00 bar and Tuesday's 03:00
    // bar on Tuesday. If no window holds the bar, start with its local date.
    // Advance an unlisted date to the next listed day. With several windows
    // and no explicit list, Monday through Friday are trading days, so
    // Friday night's session belongs to Monday. This ignores exchange holidays.
    const auto& days = hours.days;
    std::tm local{};
    decompose_ms_local(bar_ms, tz, local);
    const int64_t today = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    if (entry) {
        // Several entries name the trading dates themselves.
        auto date = entry->date;
        if (!passes_session_filter(session, tz, bar_ms))
            if (const auto next = native_calendar::listed_from(*calendar, today)) date = next->date;
        return calendar_boundary_ms_from_seconds(date * kSecPerDay);
    }
    // A date's weekday as the day list numbers it, 1 = Sunday (1970-01-01 was a Thursday).
    const auto weekday = [](int64_t d) { return static_cast<int>(((d + 4) % 7 + 7) % 7) + 1; };
    const auto listed = [&](int64_t d) { return days.empty() || days.count(weekday(d)) != 0; };
    // A window that holds the bar gives it a session day within a day of its
    // date, or as many days ahead as it names; a listed one wins over one off
    // the list.
    int64_t trading_day = today;
    bool held = false;
    for (int64_t candidate = today - 1; candidate <= today + hours.days_back; ++candidate) {
        if (local_time_in_session_days(hours, local, {weekday(candidate)})
            && (!held || listed(candidate))) {
            trading_day = candidate;
            held = true;
            if (listed(candidate))
                break;
        }
    }
    for (int step = 0; step < 7 && !listed(trading_day); ++step)
        ++trading_day;
    return calendar_boundary_ms_from_seconds(trading_day * kSecPerDay);
}

namespace {
thread_local const internal::TradingCalendarScope* trading_calendar = nullptr;

// Read listed days before the daily feed, the days covered by the feed,
// then listed days after it. Borrow both ranges without copying either.
struct TradingDays {
    const NativeDayPartition* partition;
    const internal::TradingSessions* listed;
    std::size_t prefix, suffix, index;
    std::size_t ended;  // 1 when the last stamp only ends the last day that the chart's bars show

    static std::optional<TradingDays> at(int64_t ms, const std::string& tz, const std::string& session,
                                        const NativeDayPartition* daily, const internal::TradingSessions* calendar) {
        // A session whose chart dates its legs already has a day partition.
        const bool charted = !daily && (calendar ? calendar->empty() : !trading_calendar);
        if (charted) daily = active_native_day_partition();
        if (daily && (daily->empty() || daily->tz != tz || daily->session != session)) daily = nullptr;
        TradingDays rows{daily, calendar, 0, 0, 0, 0};
        if (daily) {
            rows.ended = charted && daily->stamps.back() == daily->last_bound;
            if (calendar) {
                const auto left = std::lower_bound(calendar->begin(), calendar->end(), daily->stamps.front(),
                    [](const auto& day, int64_t t) { return day.first < t; });
                const auto right = std::upper_bound(calendar->begin(), calendar->end(), daily->last_bound,
                    [](int64_t t, const auto& day) { return t < day.second; });
                rows.prefix = static_cast<std::size_t>(left - calendar->begin());
                rows.suffix = static_cast<std::size_t>(right - calendar->begin());
            }
            const int served = native_day_partition_index(*daily, ms);
            if (served >= 0) {
                rows.index = rows.prefix + static_cast<std::size_t>(served);
                return rows;
            }
        }
        if (calendar) {
            const auto it = std::upper_bound(calendar->begin(), calendar->end(), ms,
                [](int64_t t, const auto& day) { return t < day.second; });
            if (it != calendar->end() && it->first <= ms) {
                const auto n = static_cast<std::size_t>(it - calendar->begin());
                if (daily && ms >= daily->last_bound) rows.index = rows.feed_end() + (n - rows.suffix);
                else rows.index = n;
                return rows;
            }
        }
        return std::nullopt;
    }

    std::size_t feed_end() const { return prefix + (partition ? partition->stamps.size() - ended : 0); }
    std::size_t size() const { return feed_end() + (listed ? listed->size() - suffix : 0); }
    bool in_feed(std::size_t n) const { return prefix <= n && n < feed_end(); }
    std::size_t listed_index(std::size_t n) const { return n < prefix ? n : suffix + (n - feed_end()); }
    std::size_t section_start(std::size_t n) const {
        return n < prefix ? 0 : in_feed(n) ? prefix : feed_end();
    }
    std::size_t section_end(std::size_t n) const {
        return n < prefix ? prefix : in_feed(n) ? feed_end() : size();
    }

    int64_t date_at(std::size_t n, const std::string& tz, const std::string& session) const {
        if (in_feed(n)) {
            return partition->trade_day[n - prefix]
                + internal::session_trading_date_shift_days(partition->session);
        }
        return internal::session_trading_date((*listed)[listed_index(n)].second, tz, session);
    }
    int64_t stamp_at(std::size_t n) const {
        if (in_feed(n)) return partition->stamps[n - prefix];
        const auto stamp = (*listed)[listed_index(n)].first;
        return partition && n >= feed_end() ? std::max(stamp, partition->last_bound) : stamp;
    }
    int64_t close_at(std::size_t n) const {
        if (in_feed(n)) return internal::partition_day_close_ms(*partition, n - prefix);
        const auto close = (*listed)[listed_index(n)].second;
        return n < prefix ? std::min(close, partition->stamps.front()) : close;
    }
    // The first listed day from `lo` to `hi`, both in one part of the list, that closes behind `ms`.
    std::size_t closes_behind(std::size_t lo, std::size_t hi, int64_t ms) const {
        const auto* const first = listed->begin() + listed_index(lo);
        const auto* const day = std::upper_bound(first, first + (hi - lo), ms,
            [](int64_t t, const auto& row) { return t < row.second; });
        return lo + static_cast<std::size_t>(day - first);
    }
};
}

internal::TradingCalendarScope::TradingCalendarScope(
        const NativeDayPartition* daily, const TradingSessions* days, const SymInfo* symbol,
        const EarlyOpenings* openings, const EarlyOpenings* keeper, AskPrint print_at, const void* run,
        AskInstant stands_for, AskRow row_before, bool of_days)
    : previous_(trading_calendar), daily_(daily), days_(days), symbol_(symbol), openings_(openings),
      keeper_(keeper ? keeper : openings), print_at_(print_at), run_(run), stands_for_(stands_for),
      row_before_(row_before), of_days_(of_days) {
    trading_calendar = this;
}

internal::TradingCalendarScope::~TradingCalendarScope() { trading_calendar = previous_; }

bool internal::TradingCalendarScope::matches(const std::string& tz, const std::string& session) const {
    // Most callers pass the symbol's own texts.
    const auto same = [](const std::string& a, const std::string& b) { return &a == &b || a == b; };
    return symbol_ && same(symbol_->timezone, tz) && same(symbol_->session, session);
}

// The lists of one owner are fixed for an engine call. Their place and length
// alone would not tell a list that was filled anew.
internal::KeptAnswers* internal::TradingCalendarScope::kept_answers() const {
    const auto generation = tz_util::ZoneRestoreScope::calendar_generation();
    const auto* hours = keeper_ ? keeper_->hours : nullptr;
    if (!generation || !hours || !symbol_ || hours->literal() != symbol_->session
        || hours->timezone() != symbol_->timezone) return nullptr;
    const auto& corrections = symbol_->session_corrections;
    const auto& holidays = symbol_->session_holidays;
    // An empty list of days is none: the answers stay for a question that comes without one.
    const auto* const days = days_ && !days_->empty() ? days_ : nullptr;
    const void* const lists[]{corrections.data(), holidays.data(), days ? days->begin() : nullptr};
    const std::size_t sizes[]{corrections.size(), holidays.size(), days ? days->size() : 0};
    auto& answers = keeper_->answers;
    if (answers.generation != generation || !std::equal(lists, lists + 3, answers.lists)
        || !std::equal(sizes, sizes + 3, answers.sizes)) {
        answers = KeptAnswers{};
        answers.generation = generation;
        std::copy(lists, lists + 3, answers.lists);
        std::copy(sizes, sizes + 3, answers.sizes);
    }
    return &answers;
}

const SymInfo* internal::TradingCalendarScope::symbol_in_force(
        const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    return clock && clock->matches(tz, session) ? clock->symbol_ : nullptr;
}

internal::TradingCalendarScope internal::TradingCalendarScope::scheduled(
        const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->matches(tz, session)) return {nullptr, nullptr, nullptr};
    return {nullptr, clock->days_, clock->symbol_};
}

namespace {
// The trading date the recurring hours give `ms`. Use the local date even
// before a regular open: a replacement may start earlier. A night leg
// belongs to its session's trading date.
int64_t recurring_date(int64_t ms, const std::string& tz, const std::string& session) {
    std::tm local{};
    decompose_ms_local(ms, tz, local);
    const int64_t date = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    const auto* regular = native_calendar::kept_calendar(session, tz);
    if (const auto entry = entry_day(regular, ms)) return std::max(date, entry->date);
    if (!regular || !native_calendar::extends_past_midnight(*regular)) return date;
    const internal::TradingCalendarScope recurring(nullptr, nullptr, nullptr);
    return native_calendar::session_day_ordinal(*regular, ms, native_calendar::window_calendar_memo(*regular))
        .value_or(date);
}

// The start of the recurring window that holds `ms` by the clock, also on a date that the days
// named with the hours leave out. Nothing outside of them all: such a bar opens no day. A bar of
// `width_ms` that opens in a break and reaches the window behind it trades there, and no window
// holds its opening. On hours within one date a day opens with the first window of its date, also
// where nothing trades in that one.
std::optional<int64_t> window_open(int64_t ms, const std::string& tz, const std::string& session,
                                   int64_t width_ms) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar) return std::nullopt;
    const internal::TradingCalendarScope recurring(nullptr, nullptr, nullptr);
    const bool one_date = native_calendar::within_one_date(*calendar);
    if (!one_date) width_ms = 0;
    const auto opening = [=](const std::optional<native_calendar::NativeSessionDay>& day) -> std::optional<int64_t> {
        if (!day) return std::nullopt;
        for (const auto& span : day->spans) {
            const auto first = day->spans.front().first;
            if (span.first <= ms && ms < span.second) return one_date ? first : span.first;
            if (first < ms && ms < span.first && span.first - ms < width_ms) return first;
        }
        return std::nullopt;
    };
    if (const auto open = opening(native_calendar::session_day_at(*calendar, ms))) return open;
    const auto any_day = native_calendar::hours_on_any_day(
        *calendar, native_calendar::window_calendar_memo(*calendar));
    return opening(native_calendar::session_day_at(any_day.calendar, ms, any_day.memo));
}

// The trading date of a day on the list of all trading days, as the recurring hours number it. A day
// that they leave out, such as a Saturday, has the date of its close.
int64_t listed_trading_date(const SessionDates::value_type& listed, const std::string& tz,
                            const std::string& session) {
    // Each bar of a day off asks for the same few days.
    struct Memo {
        bool used = false;
        int64_t close = 0, date = 0;
        std::string tz, session;
    };
    constexpr int kMemos = 4;
    thread_local Memo memos[kMemos];
    thread_local int next_memo = 0;
    for (const Memo& memo : memos)
        if (memo.used && memo.close == listed.second && memo.tz == tz && memo.session == session) return memo.date;
    // Whoever asks can hold a day of the calendar's own memo, so the hours are read without it.
    const auto last = listed.second - 1;
    auto date = internal::session_trading_date(listed.second, tz, session);
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (hours && native_calendar::in_session(*hours, last)) {
        const internal::TradingCalendarScope recurring(nullptr, nullptr, nullptr);
        date = native_calendar::session_day_ordinal(*hours, last).value_or(date);
    }
    memos[next_memo] = {true, listed.second, date, tz, session};
    next_memo = (next_memo + 1) % kMemos;
    return date;
}

// The session of `date` by the recurring hours. Hours listed by weekday can have
// no entry for it, and an empty text would read as open all day. The calendar is
// only borrowed: a caller that reads other texts in between asks for it again.
ArgDayBar recurring_day(int64_t date, const std::string& tz, const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar) return ArgDayBar{};
    const auto& day = calendar->on_day(date);
    if (!day.valid()) return ArgDayBar{};
    const int night = night_from(day);
    return symbol_day_bar(arg_cache(day.literal(), tz, 0), date, night);
}

// Whether a window of `date` holds `ms`.
bool date_holds(ArgCache& hours, int64_t date, int64_t ms) {
    const auto& windows = arg_day_windows(hours, date, false);
    return std::any_of(windows.begin(), windows.end(),
        [ms](const WallWindow& window) { return window.first <= ms && ms < window.second; });
}

// Where the last session of `date` that began by `ms` opened. A bar before the
// first opening belongs to the first. Only a comma between two windows starts
// another session.
std::optional<int64_t> session_start(const native_calendar::SessionCalendar& hours, int64_t date,
                                     int64_t ms, const std::string& tz) {
    std::optional<int64_t> opened, first;
    const auto& windows = hours.windows();
    const int night = night_from(hours);
    for (std::size_t i = 0; i < windows.size(); ++i) {
        const auto& w = windows[i];
        if (i && w.separator_before() != ',') continue;
        const auto day = date + opening_day(w.start_day_offset(), w.start_minutes(), night);
        const auto open = wall_minute_ms(day * 24 * 60 + w.start_minutes(), tz);
        first = std::min(open, first.value_or(open));
        if (open <= ms) opened = std::max(open, opened.value_or(open));
    }
    return opened ? opened : first;
}

// The windows with which dates after `day` begin before their usual hours do, until
// `found` answers true: those that a text names days before its date, and the evening
// before a date, where it opens earlier than usual. The recurring hours file such a
// piece under an earlier date.
template<class Found>
void each_named_window(int64_t day, const std::string& tz, const std::string& session,
                       const SessionCorrections& rows, const Found& found) {
    const auto number = [](int64_t date) {
        const auto civil = native_calendar::native_civil_date(date);
        return civil.year * 10000 + civil.month * 100 + civil.day;
    };
    const auto after = number(day), next = number(day + 1), last = number(day + ArgSession::kDaysBackLimit);
    for (const auto& [key, text] : rows) {
        // Without an F only the next date can begin while the usual hours still count `day`.
        if (key <= after || key > last || (key != next && text.find('F') == std::string::npos)) continue;
        // A caller can hold the recurring hours while this reads any number of texts.
        (void)native_calendar::kept_calendar(session, tz);
        const auto date = native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100);
        const auto* own = native_calendar::kept_calendar(native_calendar::hours_of_date(text, date), tz);
        if (!own) continue;
        const auto& active = own->on_day(date);
        const int night = night_from(active);
        auto& hours = arg_cache(active.literal(), tz, 0);
        if (hours.parsed.days_back > 1) {
            for (const auto& window : arg_day_windows(hours, date, false))
                if (found(date, window, false)) return;
            continue;
        }
        const auto opens = symbol_day_bar(hours, date, night);
        const auto usual = recurring_day(date, tz, session);
        if (key != next || !opens.traded || (usual.traded && usual.open_ms <= opens.open_ms)) continue;
        for (const ArgWindow& w : hours.parsed.windows) {
            if (!opening_day(w.day_offset, w.start, night)) continue;
            const int64_t start = (date - 1) * 24 * 60 + w.start;
            const WallWindow evening{wall_minute_ms(start, tz), wall_minute_ms(start + w.length, tz)};
            if (evening.first < evening.second && found(date, evening, true)) return;
        }
    }
}

// Where the usual hours put a night ahead of the day, they file a date that they leave out, such as a
// Saturday, under the next one that they name, and the evening in front of it with it. Hours of its own make
// it a date again, from their opening on. The one that `ms` lies on, filed under `day`, and its own hours.
struct LeftOutDate {
    int64_t date;
    ArgDayBar bar;
};
std::optional<LeftOutDate> left_out_date(int64_t ms, int64_t day, const std::string& tz,
                                         const std::string& session, const SessionCorrections& rows) {
    const auto* usual = night_ahead(tz, session);
    if (!usual) return std::nullopt;
    std::tm local{};
    decompose_ms_local(ms, tz, local);
    const auto date = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday)
        + (local.tm_hour * 60 + local.tm_min >= usual->origin_minutes());
    if (date >= day) return std::nullopt;
    const auto civil = native_calendar::native_civil_date(date);
    const auto key = civil.year * 10000 + civil.month * 100 + civil.day;
    const auto row = std::find_if(rows.begin(), rows.end(), [key](const auto& entry) { return entry.first == key; });
    const auto* own = row != rows.end()
        ? native_calendar::kept_calendar(native_calendar::hours_of_date(row->second, date), tz) : nullptr;
    if (!own) return std::nullopt;
    const auto& active = own->on_day(date);
    const auto bar = symbol_day_bar(arg_cache(active.literal(), tz, 0), date, night_from(active));
    if (!bar.traded) return std::nullopt;
    return LeftOutDate{date, bar};
}

// Where the trading day `day` opens, for which the usual hours have the night at `open`. A night opens on the
// trading date before its own, and that is a date with hours of its own if one lies in between, such as a
// Saturday in front of a Monday. The night at `open` is that date's then, or lies before it. Where `day` has
// hours of its own, they say when it opens.
int64_t open_behind_own_dates(int64_t open, int64_t day, const std::string& tz, const std::string& session,
                              const SymInfo& symbol) {
    const auto& rows = symbol.session_corrections;
    if (rows.empty() || listed_date(symbol, day) == ListedDate::Session) return open;
    const auto* usual = night_ahead(tz, session);
    if (!usual) return open;
    const int origin = usual->origin_minutes();
    for (auto date = day - 1; date > day - 7; --date) {
        const auto evening = wall_minute_ms(date * 1440 + origin, tz);
        if (evening <= open) break;
        if (left_out_date(evening - 1, day, tz, session, rows)) return evening;
    }
    return open;
}

// That date, or the one after `day` whose own hours name a piece that holds `ms`, and whether that
// piece is the evening before the date.
struct NamedDate {
    int64_t date;
    bool evening;
};
std::optional<NamedDate> named_date(int64_t ms, int64_t day, const std::string& tz,
                                    const std::string& session, const SessionCorrections& rows) {
    const auto own = left_out_date(ms, day, tz, session, rows);
    const bool left_out = own && own->bar.open_ms <= ms;
    if (left_out && ms < own->bar.close_ms) return NamedDate{own->date, true};
    std::optional<NamedDate> named;
    // Behind the close of such a date `day` itself can have opened already, by hours of its own.
    each_named_window(left_out ? day - 1 : day, tz, session, rows,
        [&](int64_t date, const WallWindow& window, bool evening) {
            if (window.first <= ms && ms < window.second) named = NamedDate{date, evening};
            return named.has_value();
        });
    if (!named && left_out) named = NamedDate{own->date, true};
    return named;
}

// The last date that a search for the next session has to look at. The usual hours
// repeat, so the week behind the last listed date shows whether they trade at all.
// Hours with several entries name their next date themselves.
int64_t last_to_search(int64_t from, const SymInfo& symbol) {
    std::int32_t key = 0;
    for (const auto& row : symbol.session_corrections) key = std::max(key, row.first);
    for (const auto holiday : symbol.session_holidays) key = std::max(key, holiday);
    const auto last = std::max(from, native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100));
    const auto* hours = native_calendar::kept_calendar(symbol.session, symbol.timezone);
    const auto next = hours && hours->dated() ? native_calendar::listed_from(*hours, last + 1) : std::nullopt;
    return next ? next->date : last + 7;
}

// A stretch with no correction for `ms`, or for `date` where it is given.
// A date alone says nothing about which instants belong to it.
const internal::KeptAnswers::Quiet* quiet_at(const internal::KeptAnswers& answers, int64_t ms,
                                             std::optional<int64_t> date = std::nullopt) {
    for (const auto& quiet : answers.quiet)
        if (date ? quiet.before < *date && *date < quiet.after : quiet.time.holds(ms)) return &quiet;
    return nullptr;
}

// Nothing is listed for `day`. Keep the stretch between the nearest dates that
// are listed, or a year each way.
void note_quiet(internal::KeptAnswers& answers, int64_t day, const SymInfo& symbol) {
    constexpr int64_t year = 366;
    if (quiet_at(answers, 0, day) || day < native_calendar::native_civil_days(1, 1, 1) + year
        || day >= native_calendar::native_civil_days(10000, 1, 1) - year) return;
    const auto &tz = symbol.timezone, &session = symbol.session;
    internal::KeptAnswers::Quiet quiet{{}, day - year, day + year};
    const auto listed = [&](std::int32_t key) {
        const auto date = native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100);
        if (date < day) quiet.before = std::max(quiet.before, date);
        if (date > day) quiet.after = std::min(quiet.after, date);
    };
    for (const auto& row : symbol.session_corrections) listed(row.first);
    for (const auto key : symbol.session_holidays) listed(key);

    // An instant has its local date or a later one. A clock that goes back over
    // midnight returns to the date before: begin a day later there.
    const auto midnight = [&](int64_t date) { return wall_minute_ms(date * 24 * 60, tz); };
    auto from = midnight(quiet.before + 1), until = midnight(quiet.after);
    if (const auto next = midnight(quiet.before + 2); next - from > kMsPerDay) from = next;
    // The hours never give a later instant an earlier date. Go back to where the
    // listed date begins, on the evening before it or before a weekend.
    const auto* hours = native_calendar::kept_calendar(session, tz);
    const bool several = hours && hours->dated();
    const auto begun = [&](int64_t at) {
        return recurring_date(at, tz, session) >= quiet.after
            || (several && native_calendar::opened_day(*hours, at).date >= quiet.after);
    };
    while (until > from && begun(until - 1)) until -= detail_clock::kMsPerHour;
    // Only with several entries can a window outside the default week lend an
    // instant tomorrow's date for a while. Three days also cover a clock change.
    if (several) until -= 3 * kMsPerDay;
    each_named_window(quiet.after - 1, tz, session, symbol.session_corrections,
        [&](int64_t, const WallWindow& window, bool) {
            until = std::min(until, window.first);
            return false;
        });
    quiet.time = {from, std::max(from, until)};
    answers.quiet[answers.next++ % std::size(answers.quiet)] = quiet;
}

// The first of these days whose trading date is not before `date`.
const SessionDates::value_type* first_early_opening(const SessionDates& days, int64_t date) {
    return std::lower_bound(days.begin(), days.end(), date,
        [](const auto& row, int64_t d) { return row.first < d; });
}

// The start of Sunday's evening before `date`, where the hours open on Friday's
// as well. Only the first date of a week has a weekend before it.
std::optional<int64_t> sunday_evening(int64_t date, const native_calendar::SessionCalendar& hours) {
    if (arg_period_key(date - 1, CalendarPeriod::WEEK) == arg_period_key(date, CalendarPeriod::WEEK)
        || !native_calendar::opens_both_evenings(hours)) return std::nullopt;
    return wall_minute_ms((date - 1) * 1440 + hours.origin_minutes(), hours.timezone());
}

bool began_on_sunday(const SessionDates::value_type& row, const native_calendar::SessionCalendar& hours) {
    const auto evening = sunday_evening(row.first, hours);
    return evening && *evening <= row.second;
}

// Whether `ms` is holiday trading. The first piece of it opens the day, a later
// one of the same day adds nothing. A row of a day or longer (`unit`) can be stamped
// ahead of the opening. On a day off that shows the trading behind it, too.
bool note_holiday(int64_t ms, const SymInfo& symbol, internal::EarlyOpenings& openings) {
    const auto& tz = symbol.timezone;
    const auto& session = symbol.session;
    const internal::TradingCalendarScope dates(nullptr, openings.days, &symbol);
    const auto filed = internal::TradingCalendarScope::corrected_day(ms, tz, session);
    if (!filed || !filed->carried) return false;
    auto open = window_open(ms, tz, session, openings.width_ms);
    if (!open && openings.unit != CalendarPeriod::NONE) {
        const auto usual = recurring_day(recurring_date(ms, tz, session), tz, session);
        if (usual.traded && ms < usual.open_ms) open = usual.open_ms;
    }
    if (!open) return false;
    auto& holidays = openings.holidays;
    if (holidays.empty() || holidays.back().first < filed->date) holidays.emplace_back(filed->date, *open);
    return true;
}

// The trading day behind the day off `date`, and the night that opens it (night_before_days_off).
// `days` is the list of all trading days, or null.
std::optional<SessionDates::value_type> opened_by_night(int64_t date, const SymInfo& symbol,
                                                        const SessionDates* days) {
    const auto& tz = symbol.timezone;
    const auto& session = symbol.session;
    const internal::TradingCalendarScope dates(nullptr, days, &symbol);
    const auto day = internal::TradingCalendarScope::corrected_day(date * kMsPerDay, tz, session, date);
    const auto night = day && day->carried ? night_before_days_off(day->date, tz, session, symbol) : std::nullopt;
    if (!night) return std::nullopt;
    return SessionDates::value_type{day->date, *night};
}

// The first row from that night on is stamped `row`. Where this carries only a date, the row can't
// show the night, and the hours tell it. A row of a week or a month (`unit`) can't show a night that
// lies inside it, either: the night opens on the trading date before, and the row holds both dates.
void note_night(const SessionDates::value_type& opened, int64_t row, const SymInfo& symbol,
                CalendarPeriod unit, SessionDates& holidays) {
    if (!holidays.empty() && holidays.back().first >= opened.first) return;
    const auto& tz = symbol.timezone;
    const auto inside = [&] {
        std::tm local{};
        decompose_ms_local(opened.second, tz, local);
        const auto before = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
        return arg_period_key(before, unit) == arg_period_key(opened.first, unit);
    };
    if ((unit >= CalendarPeriod::WEEK && inside())
        || (date_by_label(row, tz) && !opens_usual_day(row, tz, symbol.session)))
        holidays.emplace_back(opened.first, opened.second);
}

// The first evening beside a weekend that has bars is the one that trades. It
// gets a row only where it is not the evening of the weekend before.
void note_weekend(const native_calendar::WeekendNight& night, const native_calendar::SessionCalendar& hours,
                  internal::EarlyOpenings& openings) {
    if (night.date <= openings.last_weekend) return;
    openings.last_weekend = night.date;
    auto& rows = openings.weekends;
    if (rows.empty() || began_on_sunday(rows.back(), hours) != night.sunday)
        rows.emplace_back(night.date, night.open_ms);
}

// The date in whose day part a bar at `ms` lies, by the clock on any weekday. Behind a night in
// front of the day that is the day itself, else all of the hours. A window that goes on over
// midnight has no such part, and hours of several entries say themselves which dates trade.
std::optional<int64_t> day_part_date(int64_t ms, const SymInfo& symbol) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours) return std::nullopt;
    const auto* const night = night_ahead(tz, session);
    if (!night && !native_calendar::within_one_date(*hours)) return std::nullopt;
    std::tm local{};
    decompose_ms_local(ms, tz, local);
    const int minute = local.tm_hour * 60 + local.tm_min;
    if (night && (minute < native_calendar::first_day_part(*night)->start_minutes()
                  || minute >= night->origin_minutes())) return std::nullopt;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    if (!internal::TradingCalendarScope::holds_extra_date(ms, tz, session)) return std::nullopt;
    return days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
}

// Whether the hours leave `date` out and no list has it, so that only its bars can show that it
// trades. Hours that name no days leave a weekend out as well. Where a night stands in front of the
// day and the hours name their days, such a date goes on into the next one instead.
bool only_bars_show(int64_t date, const SymInfo& symbol) {
    if (listed_date(symbol, date) != ListedDate::None) return false;
    using Period = internal::TradingPeriod;
    const internal::TradingCalendarScope lists(nullptr, nullptr, &symbol);
    const auto kind = Period::extra_day(date, symbol.timezone, symbol.session);
    return kind == Period::ExtraDay::apart
        || (kind == Period::ExtraDay::goes_on && !night_ahead(symbol.timezone, symbol.session));
}

// From now on the date counts as if the run had listed it: with the usual hours, or as a day off.
void name_date(int64_t date, const SymInfo& symbol, internal::EarlyOpenings& openings, bool day_off = false) {
    const auto civil = native_calendar::native_civil_date(date);
    openings.bars_of.emplace_back(static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day),
                                  day_off ? std::string() : symbol.session.substr(0, symbol.session.find(':')));
    auto dated = std::make_shared<SymInfo>(symbol);
    if (day_off) dated->session_holidays.push_back(openings.bars_of.back().first);
    else dated->session_corrections.push_back(openings.bars_of.back());
    openings.dated = std::move(dated);  // last: `symbol` can be the one that gives way
}
} // namespace

const internal::TradingSessions* internal::TradingCalendarScope::days_in_force() {
    return trading_calendar ? trading_calendar->days_ : nullptr;
}

std::optional<internal::TradingCalendarScope::ListedDay> internal::TradingCalendarScope::listed_day(
        int64_t date, const std::string& tz, const std::string& session) {
    const auto* symbol = symbol_in_force(tz, session);
    if (!symbol) return std::nullopt;
    const auto* days = days_in_force();
    const bool own = listed_date(*symbol, date) == ListedDate::Session;
    if (!own && (!days || days->empty())) return std::nullopt;
    const auto usual = recurring_day(date, tz, session);
    if (own) {
        const auto filed = corrected_day(date * kMsPerDay, tz, session, date);
        if (!filed || filed->date != date) return std::nullopt;
        return ListedDay{filed->bounds, usual.traded ? usual.close_ms : filed->bounds.close};
    }
    if (!usual.traded) return std::nullopt;
    const auto row = std::upper_bound(days->begin(), days->end(), usual.open_ms,
        [](int64_t t, const auto& day) { return t < day.second; });
    if (row == days->end() || row->first >= usual.close_ms
        || session_trading_date(row->second, tz, session) != date) return std::nullopt;
    return ListedDay{{row->first, row->second}, usual.close_ms};
}

bool internal::TradingCalendarScope::behind_early_close(
        int64_t ms, const std::string& tz, const std::string& session, bool by_hours) {
    if (!by_hours && holds_chart_open(ms, tz, session)) return false;
    const auto filed = corrected_day(ms, tz, session);
    const auto day = listed_day(filed ? filed->date : recurring_date(ms, tz, session), tz, session);
    return day && day->bounds.close <= ms && ms < day->usual_close;
}

bool internal::TradingCalendarScope::corrects_days(const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    return clock && clock->symbol_
        && !(clock->symbol_->session_corrections.empty() && clock->symbol_->session_holidays.empty())
        && clock->matches(tz, session);
}

bool internal::TradingCalendarScope::lists_days(const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    return corrects_days(tz, session)
        || (clock && clock->days_ && !clock->days_->empty() && clock->matches(tz, session));
}

bool internal::TradingCalendarScope::run_lists_days(const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    const auto* openings = clock ? clock->openings_ : nullptr;
    if (!openings || !openings->dated || openings->dated.get() != clock->symbol_) return lists_days(tz, session);
    return clock->matches(tz, session)
        && (clock->symbol_->session_corrections.size() > openings->bars_of.size()
            || !clock->symbol_->session_holidays.empty() || (clock->days_ && !clock->days_->empty()));
}

int64_t internal::TradingCalendarScope::trading_date_of(
        const TradingSessions::value_type& listed, const std::string& tz, const std::string& session) {
    return listed_trading_date(listed, tz, session);
}

std::optional<internal::TradingCalendarScope::FiledDate> internal::TradingCalendarScope::filed_day(
        int64_t ms, int64_t date, const std::string& tz, const std::string& session) {
    // A holiday answers with the trading date that follows it.
    if (const auto own = corrected_day(ms, tz, session, date)) return FiledDate{own->date == date, own->bounds.close};
    const auto* clock = trading_calendar;
    if (!clock || !clock->days_ || !clock->matches(tz, session)) return std::nullopt;
    const auto& days = *clock->days_;
    const auto date_of = [&](const auto& day) { return session_trading_date(day.second, tz, session); };
    const auto* day = std::upper_bound(days.begin(), days.end(), wall_minute_ms(date * 1440, tz),
        [](int64_t t, const auto& row) { return t < row.second; });
    // Hours can count for a date that begins after their close.
    while (day != days.begin() && date_of(day[-1]) >= date) --day;
    if (day == days.end()) return std::nullopt;
    if (date_of(*day) == date) return FiledDate{true, day->second};
    if (day == days.begin()) return std::nullopt;
    // The list leaves out a date between two of its days.
    return FiledDate{false, day->second};
}

std::optional<int64_t> internal::TradingCalendarScope::passed_close(
        int64_t ms, const std::string& tz, const std::string& session) {
    if (const auto own = corrected_day(ms, tz, session))
        return own->carried || ms < own->bounds.close ? std::nullopt : std::optional<int64_t>(own->bounds.close);
    const auto* clock = trading_calendar;
    if (!clock || !clock->days_ || clock->days_->empty() || !clock->matches(tz, session)) return std::nullopt;
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::days_searched_for_test;
#endif
    // The bar lies on no listed day, and the one before it is of the bar's own date.
    const auto& days = *clock->days_;
    const auto next = std::upper_bound(days.begin(), days.end(), ms,
        [](int64_t t, const auto& day) { return t < day.second; });
    if (next == days.begin() || (next != days.end() && next->first <= ms)) return std::nullopt;
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (!hours || hours->all_day()) return std::nullopt;
    const auto close = next[-1].second;
    const auto date = session_trading_date(close, tz, session);
    if (recurring_date(ms, tz, session) != date) return std::nullopt;
    const auto usual = recurring_day(date, tz, session);
    return usual.traded && usual.close_ms == close ? std::nullopt : std::optional<int64_t>(close);
}

internal::KeptAnswers::Stretch internal::TradingCalendarScope::quiet_around(
        int64_t ms, const std::string& tz, const std::string& session) {
    if (!corrects_days(tz, session))
        return {std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max()};
    const auto* answers = trading_calendar->kept_answers();
    const auto* quiet = answers ? quiet_at(*answers, ms) : nullptr;
    return quiet ? quiet->time : KeptAnswers::Stretch{};
}

int64_t internal::TradingCalendarScope::unchanged_until(
        int64_t ms, const std::string& tz, const std::string& session) {
    auto until = std::numeric_limits<int64_t>::max();
    const auto* clock = trading_calendar;
    if (!clock || !clock->matches(tz, session)) return until;
    bool beside = false;  // a listed date or a traded holiday lies near
    if (corrects_days(tz, session)) {
        const auto* answers = clock->kept_answers();
        const auto* quiet = answers ? quiet_at(*answers, ms) : nullptr;
        if (quiet) until = quiet->time.until;
        else beside = true;
    }
    if (clock->openings_) {
        // An opening counts from its own instant on.
        const auto& holidays = clock->openings_->holidays;
        const auto next = first_early_opening(holidays, floor_div(ms, kMsPerDay) - 1);
        if (next != holidays.end()) {
            if (next->second > ms) until = std::min(until, next->second);
            else beside = true;
        }
    }
    if (!beside) return until;

    // Beside such a date an answer holds within one window of the usual hours,
    // one date of the exchange and one of UTC, and between the edges of the
    // windows that later dates name.
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (!hours || hours->dated()) return ms;
    auto& memo = native_calendar::window_calendar_memo(*hours);
    std::pair<int64_t, int64_t> window{};
    if (!native_calendar::in_session(*hours, ms, memo, &window) || window.second <= ms) return ms;
    if (!native_calendar::utc_calendar(*hours, memo))
        until = std::min(until, native_calendar::offset_until(*hours, ms));
    std::tm local{};
    decompose_ms_local(ms, tz, local);
    const int64_t second = local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec;
    const int64_t midnight = (floor_div(ms, 1000) - second + kSecPerDay) * 1000;
    until = std::min({until, window.second, midnight, (floor_div(ms, kMsPerDay) + 1) * kMsPerDay});
    const auto day = recurring_date(ms, tz, session);
    const auto& corrections = clock->symbol_->session_corrections;
    if (const auto own = left_out_date(ms, day, tz, session, corrections); own && own->bar.open_ms > ms)
        until = std::min(until, own->bar.open_ms);
    each_named_window(day, tz, session, corrections,
        [&](int64_t, const WallWindow& named, bool) {
            for (const auto edge : {named.first, named.second})
                if (edge > ms) until = std::min(until, edge);
            return false;
        });
    return until;
}

bool internal::TradingCalendarScope::counts_by(
        const TradingSessions& dates, const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    return !clock || !clock->matches(tz, session) || clock->days_ == &dates;
}

internal::CalendarMark internal::TradingCalendarScope::mark(const TradingSessions& dates) {
    const auto* clock = trading_calendar;
    const auto* symbol = clock ? clock->symbol_ : nullptr;
    const auto* openings = clock ? clock->openings_ : nullptr;
    // Without an entry they answer as if nobody had looked for any.
    if (openings && openings->holidays.empty() && openings->weekends.empty()) openings = nullptr;
    const auto* served = clock ? clock->daily_ : nullptr;
    const auto* chart = active_native_day_partition();
    return {tz_util::ZoneRestoreScope::calendar_generation(),
            {dates.begin(), symbol, openings, served, chart},
            {dates.size(), symbol ? symbol->session_corrections.size() : 0,
             symbol ? symbol->session_holidays.size() : 0, openings ? openings->holidays.size() : 0,
             openings ? openings->weekends.size() : 0, served ? served->stamps.size() : 0,
             chart ? chart->stamps.size() : 0,
             chart ? chart->late_opens.size() : 0}};
}

int64_t internal::TradingCalendarScope::settled_until(
        int64_t ms, const std::string& tz, const std::string& session, CalendarPeriod unit) {
    // Nothing is listed for a date in this time.
    const auto quiet = quiet_around(ms, tz, session);
    if (!quiet.holds(ms)) return ms;
    auto until = quiet.until;
    const auto* clock = trading_calendar;
    if (!clock || !clock->matches(tz, session)) return until;
    // A week or month is dated by the day on file that holds the instant.
    if (unit >= CalendarPeriod::WEEK) {
        if (clock->daily_ && !clock->daily_->empty()) {
            until = std::min(until, native_day_partition_until(*clock->daily_, ms));
        } else if (clock->days_) {
            const auto day = std::upper_bound(clock->days_->begin(), clock->days_->end(), ms,
                [](int64_t t, const auto& row) { return t < row.second; });
            if (day != clock->days_->end())
                until = std::min(until, day->first <= ms ? day->second : day->first);
        }
    }
    // Trading on a holiday opened the day that follows it.
    if (clock->openings_) {
        const auto& holidays = clock->openings_->holidays;
        const auto next = first_early_opening(holidays, floor_div(ms, kMsPerDay) - 1);
        if (next != holidays.end()) until = std::min(until, std::max(ms, next->second));
    }
    return until;
}

std::optional<internal::TradingCalendarScope::CorrectedDay>
internal::TradingCalendarScope::corrected_day(
        int64_t ms, const std::string& tz, const std::string& session,
        std::optional<int64_t> trading_date) {
    if (!corrects_days(tz, session)) return std::nullopt;
    auto* const answers = trading_calendar->kept_answers();
    if (answers && !trading_date && quiet_at(*answers, ms)) return std::nullopt;
    const auto* symbol = trading_calendar->symbol_;
    const auto& rows = symbol->session_corrections;
    const auto& holidays = symbol->session_holidays;
    const auto recurring = trading_date ? *trading_date : recurring_date(ms, tz, session);
    const auto named = trading_date || rows.empty() ? std::nullopt
        : named_date(ms, recurring, tz, session, rows);
    // The evening that opens a date before its usual hours do is that date's own.
    const auto day = named && named->evening ? named->date : recurring;
    const auto from = named ? named->date : day;
    // A later date can name a window of this day. Only use the day's own
    // answer once we know the search starts there.
    if (answers && from == day && quiet_at(*answers, ms, day)) return std::nullopt;

#ifndef NDEBUG
    // A walk over the lists costs as much as a lookup.
    ++tz_util::ZoneRestoreScope::calendar_lookups_for_test;
#endif
    // As far as the list of all trading days reaches, it says which date comes next behind a day
    // off: also a Saturday that the hours leave out, and no weekday that it lacks itself.
    const auto* const days = trading_calendar->days_;
    const auto listed_from = [&](int64_t date) -> const SessionDates::value_type* {
        if (!days || days->empty()) return nullptr;
        const auto date_of = [&](const auto& one) { return listed_trading_date(one, tz, session); };
        const auto* next = std::upper_bound(days->begin(), days->end(), wall_minute_ms(date * 1440, tz),
            [](int64_t t, const auto& one) { return t < one.second; });
        // Hours can count for a date that begins after their close.
        while (next != days->begin() && date_of(next[-1]) >= date) --next;
        while (next != days->end() && date_of(*next) < date) ++next;
        if (next == days->end() || (next == days->begin() && date_of(*next) > date)) return nullptr;
        return next;
    };
    // A day of its own can lie ahead of a day off, such as a Saturday that trades. That list
    // shows it, or else the exchange's daily bars, or else the chart's own bars.
    const auto shown_apart = [&] {
        if (const auto* const one = days ? dated_session(*days, ms) : nullptr)
            return listed_trading_date(*one, tz, session) < day;
        const auto* const served = days && !days->empty() ? nullptr : trading_calendar->daily_;
        const auto* const shown = served && !served->empty() ? served : TradingPeriod::charted_days(tz, session);
        const int held = shown ? native_day_partition_index(*shown, ms) : -1;
        if (held < 0) return false;
        // The day off can have a bar of the exchange itself.
        const auto date = shown->trade_day[static_cast<std::size_t>(held)] + session_trading_date_shift_days(session);
        // A later date with hours of its own is the one that the search below finds, and those hours end the day.
        if (date > day && listed_date(*symbol, date) == ListedDate::Session) return false;
        const auto kind = TradingPeriod::extra_day(date, tz, session);
        // With a night ahead of the day one that goes on into the next date has its own place among them, too.
        return date != day && (kind == TradingPeriod::ExtraDay::apart
                               || (kind == TradingPeriod::ExtraDay::goes_on && night_ahead(tz, session)));
    };
    // An explicit session takes precedence over a holiday on the same date.
    // Only its own mask applies, even on a normally excluded weekday.
    // With no session on any later date the recurring clock stays in force.
    auto last = from + 7;
    for (auto d = from; d <= last && d < native_calendar::native_civil_days(10000, 1, 1); ++d) {
        if (d == day + 1 && from == day && !trading_date && shown_apart()) return std::nullopt;
        // Most searches have ended by now.
        if (d == from + 7) last = last_to_search(from, *symbol);
        const auto date = native_calendar::native_civil_date(d);
        const auto key = date.year * 10000 + date.month * 100 + date.day;
        const auto row = std::find_if(rows.begin(), rows.end(),
            [key](const auto& entry) { return entry.first == key; });
        if (row == rows.end() && std::find(holidays.begin(), holidays.end(), key) != holidays.end())
            continue;
        // Every corrected date can have a text of its own. Enough of them end the
        // loan of the symbol's calendar, which a caller can hold: ask for it again.
        if (d != day) (void)native_calendar::kept_calendar(session, tz);

        // Unreadable text leaves the recurring clock in force. A readable
        // schedule with no window on this date advances to the next one.
        const auto& own = row == rows.end() ? symbol->session : native_calendar::hours_of_date(row->second, d);
        const auto* replacement = row == rows.end() ? nullptr : native_calendar::kept_calendar(own, tz);
        if (!replacement && d == day) {
            if (answers && row == rows.end()) note_quiet(*answers, day, *symbol);
            return std::nullopt;
        }
        // Hours of its own don't give a date the trading that the list has under a day ahead of it, such as a
        // Saturday.
        if (d == day && !named && !trading_date && days && dated_session(*days, ms) && shown_apart())
            return std::nullopt;
        const auto& text = replacement ? own : symbol->session;
        const auto* schedule = replacement ? replacement : native_calendar::kept_calendar(text, tz);
        if (!schedule) return std::nullopt;
        const auto& active = schedule->on_day(d);
        const auto weekday = ((d + 4) % 7 + 7) % 7 + 1;
        const bool usual = active.day_mask() && (replacement || (active.trading_days() & (1u << weekday)));
        if (const auto* const next = replacement ? nullptr : listed_from(d)) {
            if (const auto trades = listed_trading_date(*next, tz, session); trades != d) {
                last = std::max(last, trades);
                continue;
            }
            // Behind days off it opens with the night in front of them, and its own hours come later.
            if (!usual) {
                SessionPeriod bounds{next->first, next->second};
                const auto opens = session_start(active, d, bounds.open, tz);
                if (opens && *opens < bounds.close) bounds.open = std::max(bounds.open, *opens);
                return CorrectedDay{symbol->session, bounds, d, true, bounds.open, std::nullopt, std::nullopt};
            }
        }
        if (!usual) continue;
        // Only the date moves: holiday trading keeps its own time and the
        // recurring hours that hold it.
        const bool carried = d != day;
        auto session_open = replacement ? session_start(active, d, ms, tz) : std::nullopt;
        // Holiday trading before that opening is a session of its own.
        if (carried && session_open && *session_open > ms) session_open.reset();
        std::optional<SessionPeriod> bounds;
        std::optional<bool> held;
        if (schedule->dated()) {
            const auto listed = native_calendar::listed_from(*schedule, d);
            if (listed && listed->date == d)
                bounds = SessionPeriod{wall_minute_ms(listed->opens, tz), wall_minute_ms(listed->closes, tz)};
        }
        if (!bounds) {
            const int night = night_from(active);
            auto& hours = arg_cache(active.literal(), tz, ms);
            if (!hours.ok) continue;
            const auto bar = symbol_day_bar(hours, d, night);
            if (!bar.traded) continue;
            bounds = SessionPeriod{bar.open_ms, bar.close_ms};
            if (replacement && hours.parsed.days_back > 1) held = date_holds(hours, d, ms);
        }
        auto filed_at = bounds->open;
        if (carried && replacement)
            if (const auto usual = recurring_day(d, tz, session); usual.traded)
                filed_at = std::max(filed_at, usual.open_ms);
        const auto& holding = carried && !held.value_or(false) ? symbol->session : text;
        return CorrectedDay{holding, *bounds, d, carried, filed_at, held, session_open};
    }
    // No session from this date on. Keep the answer for this date alone, with
    // no stretch of time: a later date that is not listed finds a stretch of
    // its own. A minute walk can then cross a holiday with a single search.
    if (answers && from == day && day >= native_calendar::native_civil_days(1, 1, 1)
        && day < native_calendar::native_civil_days(10000, 1, 1))
        answers->quiet[answers->next++ % std::size(answers->quiet)] = {{}, day - 1, day + 1};
    return std::nullopt;
}

std::optional<SessionPeriod> internal::TradingCalendarScope::listed_bar(
        int64_t ms, const std::string& timeframe, const std::string& tz, const std::string& session,
        BarGrid* grid) {
    if (grid) *grid = {};
    const auto* clock = trading_calendar;
    if (!clock || !clock->matches(tz, session)) return std::nullopt;
    const auto* row = clock->days_ && !clock->days_->empty() ? dated_session(*clock->days_, ms) : nullptr;
    // Its own hours lead where a date has them, also over a day on the list.
    const auto filed = corrected_day(ms, tz, session);
    if (!row && !filed) return std::nullopt;
    const auto tf = native_calendar::parse_timeframe(timeframe);
    if (!tf || (tf->is_calendar() && tf->count() > 1)) return std::nullopt;
    if (tf->is_calendar() && tf->unit() != native_calendar::TimeframeUnit::Day)
        return row ? dated_period(*clock->days_, *row, ms, *tf, tz, session) : std::nullopt;
    const auto day = filed ? SessionDates::value_type{filed->bounds.open, filed->bounds.close} : *row;
    if (ms < day.first || ms >= day.second) return std::nullopt;
    if (tf->is_calendar()) return SessionPeriod{day.first, day.second};
    const auto bar = dated_period(SessionDates{}, day, ms, *tf, tz, filed ? filed->hours : session,
                                  filed ? nullptr : grid);
    if (grid) grid->until = std::min(grid->until, unchanged_until(ms, tz, session));
    // The hours of a single date hold no bar in their break. Trading there goes by the usual ones.
    if (filed && bar && bar->close <= ms) return std::nullopt;
    return bar;
}

bool internal::TradingCalendarScope::CorrectedDay::trades_at(int64_t ms, const std::string& tz) const {
    return held ? *held : passes_session_filter(hours, tz, ms);
}

std::optional<int64_t> internal::TradingCalendarScope::CorrectedDay::stops_before(
        int64_t until, int64_t ms, const std::string& tz) const {
    const bool usual = carried && !held.value_or(false);
    const auto* own = usual ? nullptr : native_calendar::kept_calendar(hours, tz);
    if (!own) return std::nullopt;
    const auto& active = own->on_day(date);
    std::optional<int64_t> stop;
    const int night = night_from(active);
    for (const ArgWindow& w : arg_cache(active.literal(), tz, 0).parsed.windows) {
        const int64_t start = (date + opening_day(w.day_offset, w.start, night)) * 24 * 60 + w.start;
        const WallWindow window{wall_minute_ms(start, tz), wall_minute_ms(start + w.length, tz)};
        if (window.first >= window.second) continue;
        const auto open = session_start(active, date, window.first, tz);
        if (ms < window.second && open && *open < until) stop = std::max(window.second, stop.value_or(window.second));
    }
    return stop && *stop < until ? stop : std::nullopt;
}

std::optional<int64_t> internal::TradingCalendarScope::early_open(
        int64_t ms, const std::string& tz, const std::string& session,
        const std::optional<CorrectedDay>& filed, int64_t width_ms) {
    // A date has the hours of its own with or without bars: they lead where
    // they name the earlier opening.
    const auto earliest = [&](int64_t open) { return filed ? std::min(open, filed->bounds.open) : open; };
    auto own = filed && filed->carried ? window_open(ms, tz, session, width_ms) : std::nullopt;
    if (own) own = earliest(*own);
    const auto* clock = trading_calendar;
    if (!clock || !clock->openings_ || !clock->matches(tz, session)) return own;
    const auto& holidays = clock->openings_->holidays;
    // Few days follow a traded holiday: ask for the date only near one.
    if (!filed) {
        const auto next = first_early_opening(holidays, floor_div(ms, kMsPerDay) - 1);
        if (next == holidays.end() || next->second > ms) return own;
    }
    const auto date = filed ? filed->date : recurring_date(ms, tz, session);
    const auto day = first_early_opening(holidays, date);
    if (day == holidays.end() || day->first != date) return own;
    const auto traded = earliest(day->second);
    return own ? std::min(*own, traded) : traded;
}

// The part of a trading day that trades at `ms`: where it opens, if another part of the day
// lies before it, and where it closes, if one lies behind it.
struct DayPart {
    std::optional<int64_t> open, close;
};

// `part` becomes the part itself. It stays empty where nothing trades.
static DayPart day_part(int64_t ms, const std::string& tz, const std::string& session,
                        std::optional<SessionPeriod>& part) {
    using Days = internal::TradingCalendarScope;
    const auto filed = Days::corrected_day(ms, tz, session);
    bool before = Days::early_open(ms, tz, session, filed).has_value();  // it began on a day off
    bool behind = false;
    const auto look_at = [&](const SessionPeriod& one) {
        if (one.open <= ms && ms < one.close) part = one;
        else (one.open < ms ? before : behind) = true;
    };
    if (filed && (!filed->carried || filed->held.value_or(false))) {
        // Hours of the date's own. Two parts of them can open at one time of different days.
        const auto* own = native_calendar::kept_calendar(filed->hours, tz);
        if (!own) return {};
        const auto& hours = own->on_day(filed->date);
        const int night = night_from(hours);
        std::optional<SessionPeriod> joined;
        for (const auto& w : hours.windows()) {
            const int opens = w.start_day_offset(), start = w.start_minutes();
            const int64_t first = (filed->date + opening_day(opens, start, night)) * 1440 + start;
            const auto length = session_grid_policy::window_minutes(start, w.extended_end_minutes(),
                                                                    opens, w.end_day_offset());
            const SessionPeriod window{wall_minute_ms(first, tz), wall_minute_ms(first + length, tz)};
            if (joined && w.separator_before() != ',') {
                joined->close = std::max(joined->close, window.close);
                continue;
            }
            if (joined) look_at(*joined);
            joined = window;
        }
        if (joined) look_at(*joined);
    } else if (const auto* hours = session_at(session, tz, ms)) {
        struct tm local {};
        decompose_ms_local(ms, tz, local);
        const int origin = hours->origin_minutes();
        const int64_t minute = days_from_civil(int64_t{local.tm_year} + 1900, local.tm_mon + 1, local.tm_mday) * 1440
            + local.tm_hour * 60 + local.tm_min;
        const int64_t first = floor_div(minute - origin, 1440) * 1440 + origin;
        const auto group = session_grid_policy::grid_at(*hours, static_cast<int>(minute - first), kMsPerDay);
        const auto closes = wall_minute_ms(first + group.extended, tz);
        look_at({wall_minute_ms(first + group.open, tz), closes});
        before = before || group.open > 0;
        // Beside a night a date can go on into the next one (TradingPeriod::ExtraDay), which one of the
        // exchange's daily bars holds as well.
        const auto goes_on = [&] {
            using Period = internal::TradingPeriod;
            const auto date = floor_div(minute - origin, 1440) + internal::session_trading_date_shift_days(session);
            return native_calendar::has_split_night(*hours)
                && Period::extra_day(date, tz, session) == Period::ExtraDay::goes_on
                && session_period_close_ms(ms, tz, session, CalendarPeriod::DAY) > closes;
        };
        // Behind the trading of a day off comes the date itself.
        behind = group.next < 1440 || filed.has_value() || goes_on();
    }
    if (!part) return {};
    return {before ? std::optional(part->open) : std::nullopt, behind ? std::optional(part->close) : std::nullopt};
}

// The bars of one part have the same answer. It is kept with the others of their day.
static DayPart kept_part(int64_t ms, const std::string& tz, const std::string& session) {
    auto* const day = internal::TradingCalendarScope::kept_day(ms, tz, session);
    if (day && day->parted.holds(ms)) return {day->part[0], day->part[1]};
    std::optional<SessionPeriod> trades;
    const auto part = day_part(ms, tz, session, trades);
    if (day && trades) {
        day->parted = {ms, std::min(trades->close, day->time.until)};
        day->part[0] = part.open;
        day->part[1] = part.close;
    }
    return part;
}

int64_t internal::TradingCalendarScope::part_open(
        int64_t ms, int64_t day, const std::string& tz, const std::string& session) {
    if (is_na(day)) return day;
    return std::max(day, kept_part(ms, tz, session).open.value_or(day));
}

int64_t internal::TradingCalendarScope::part_close(
        int64_t ms, int64_t day, const std::string& tz, const std::string& session) {
    if (is_na(day)) return day;
    if (const auto end = kept_part(ms, tz, session).close) return std::min(day, *end);
    return last_moment(day, tz, session);
}

bool internal::TradingCalendarScope::day_off(int64_t ms, const std::string& tz, const std::string& session) {
    // Trading on a day off counts for a day that opens later.
    const auto day = corrected_day(ms, tz, session);
    if (!day || ms >= day->bounds.open) return false;
    const auto* openings = trading_calendar->openings_;
    if (!openings) return true;
    const auto shown = first_early_opening(openings->holidays, day->date);
    return shown == openings->holidays.end() || shown->first != day->date || shown->second > ms;
}

bool internal::TradingCalendarScope::rests(int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const hours = corrects_days(tz, session) ? night_ahead(tz, session) : nullptr;
    if (!hours) return day_off(ms, tz, session);
    const auto* const openings = trading_calendar->openings_;
    if (openings && !openings->weekends.empty() && began_on_sunday(openings->weekends.back(), *hours))
        return day_off(ms, tz, session);
    const int opens = native_calendar::first_day_part(*hours)->start_minutes();
    const int evening = hours->origin_minutes(), weekdays = hours->trading_days();
    const auto day_part = [&](int64_t date) { return wall_minute_ms(date * 1440 + opens, tz); };
    // A date with hours of its own trades by them, such as a Saturday in front of a day off.
    const auto day = corrected_day(ms, tz, session);
    if (day && !day->carried) return day_off(ms, tz, session);
    // The usual hours count a night for the weekday behind it.
    const auto date = recurring_date(ms, tz, session);
    const auto& symbol = *trading_calendar->symbol_;
    // Monday's night opens on the evening of such a Saturday. Hours that name no days have one on Sunday's
    // evening as well, and then it is none.
    for (auto before = date - 1; ms < day_part(date) && before > date - 7
             && !(weekdays & (1 << (((before + 4) % 7 + 7) % 7 + 1))); --before) {
        const auto opened = wall_minute_ms(before * 1440 + evening, tz);
        if (!left_out_date(opened - 1, date, tz, session, symbol.session_corrections)) continue;
        if (ms >= day_part(before + 1)) return true;
        break;
    }
    const bool off = listed_date(symbol, date) == ListedDate::Holiday;
    if (ms >= day_part(date)) {
        if (!off) return day_off(ms, tz, session);
        // The bars of the night in front of a day off don't show that its day part trades.
        if (!day || !openings) return day.has_value();
        const auto shown = first_early_opening(openings->holidays, day->date);
        return shown == openings->holidays.end() || shown->first != day->date || shown->second > ms
            || shown->second < day_part(date);
    }
    std::optional<int64_t> night;
    if (!off)
        night = night_before_days_off(date, tz, session, symbol);
    else if (const auto opened = opened_by_night(date, symbol, trading_calendar->days_))
        night = opened->second;
    if (!night) return day_off(ms, tz, session);
    return ms < *night || ms >= day_part(recurring_date(*night, tz, session));
}

bool internal::TradingCalendarScope::night_behind_own_date(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const symbol = symbol_in_force(tz, session);
    const auto* const hours = symbol && !symbol->session_corrections.empty() ? night_ahead(tz, session) : nullptr;
    if (!hours) return false;
    const auto* const openings = trading_calendar->openings_;
    if (openings && !openings->weekends.empty() && began_on_sunday(openings->weekends.back(), *hours)) return false;
    std::tm local{};
    decompose_ms_local(ms, tz, local);
    const int minute = local.tm_hour * 60 + local.tm_min, night = hours->origin_minutes();
    if (minute >= native_calendar::first_day_part(*hours)->start_minutes() && minute < night) return false;
    // The date on whose evening this night opens. The usual hours know the evening of a date that they name.
    const auto date = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday) - (minute < night);
    if (hours->trading_days() & (1u << (((date + 4) % 7 + 7) % 7 + 1))) return false;
    if (!holds_extra_date(ms, tz, session, true)) return false;
    const auto usual = recurring_date(ms, tz, session);
    const auto evening = wall_minute_ms(date * 1440 + night, tz);
    if (!left_out_date(evening - 1, usual, tz, session, symbol->session_corrections)) return false;
    // Where the next date that trades has hours of its own, they say when it opens.
    const auto day = corrected_day(ms, tz, session);
    return listed_date(*symbol, day ? day->date : usual) != ListedDate::Session;
}

int64_t internal::TradingCalendarScope::past_closed(
        int64_t ms, int64_t stride, const std::string& tz, const std::string& session) {
    const auto next = ms + stride;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || hours->dated()) return next;
    if (corrects_days(tz, session)) {
        // The hours of a single date can name the days before it, also over a weekend, and days off carry
        // an opening back to them.
        constexpr int64_t ahead = 10, behind = 3;
        const auto* const days = trading_calendar->days_;
        if (days && !days->empty() && days->front().first - ahead * kMsPerDay <= ms
            && ms < days->back().second + behind * kMsPerDay) return next;
        const auto key = [&](int64_t away) {
            const auto date = native_calendar::native_civil_date(floor_div(ms, kMsPerDay) + away);
            return date.year * 10000 + date.month * 100 + date.day;
        };
        const auto from = key(-behind), until = key(ahead);
        const auto& own = trading_calendar->symbol_->session_corrections;
        if (std::any_of(own.begin(), own.end(),
                        [&](const auto& row) { return from <= row.first && row.first <= until; })) return next;
    }
    const auto any_day = native_calendar::hours_on_any_day(*hours, native_calendar::window_calendar_memo(*hours));
    const auto day = native_calendar::session_day_at(any_day.calendar, ms, any_day.memo);
    if (!day || !day->holds(ms)) return next;
    auto edge = stride > 0 ? day->next_origin_ms : day->origin_ms;
    bool inside = false;
    for (const auto& [opens, closes] : day->spans) {
        if (stride > 0 ? ms >= closes : ms < opens) continue;
        inside = opens <= ms && ms < closes;
        edge = stride > 0 ? (inside ? closes : opens) : (inside ? opens : closes);
        if (stride > 0) break;
    }
    // Holiday trading goes by the text of the hours, which can end a window ahead of its last minute.
    if (inside && corrected_day(ms, tz, session) && !session_trades_at(session, tz, ms)) return next;
    const auto step = std::llabs(stride);
    return ms + (stride > 0 ? (edge - ms + step - 1) / step : (ms - edge) / step + 1) * stride;
}

std::optional<int64_t> internal::TradingCalendarScope::filed_date(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto filed = corrected_day(ms, tz, session);
    if (filed) return filed->date;
    if (!early_open(ms, tz, session, filed)) return std::nullopt;
    return recurring_date(ms, tz, session);
}

int64_t internal::TradingCalendarScope::early_period_open(
        int64_t ms, int64_t first_date, int64_t open, const std::string& tz, const std::string& session) {
    if (!corrects_days(tz, session)) return open;
    if (const auto early = early_open(ms, tz, session, corrected_day(ms, tz, session)))
        open = std::min(open, *early);
    // Hours that name days before their date can open its first trading day.
    if (const auto day = corrected_day(ms, tz, session, first_date); day && day->held)
        open = std::min(open, day->bounds.open);
    const auto* openings = trading_calendar->openings_;
    if (!openings) return open;
    const auto first = first_early_opening(openings->holidays, first_date);
    return first == openings->holidays.end() ? open : std::min(open, first->second);
}

int64_t internal::TradingCalendarScope::first_traded_open(
        int64_t open, int64_t until, const std::string& tz, const std::string& session) {
    const auto day = corrected_day(open, tz, session);
    // Without another date that trades in the period its usual opening stays.
    if (!day || day->filed_at >= until) return open;
    const auto first = day->bounds.open;
    if (!day->carried) return first;
    // Trading on a day off can also lie in the period before.
    const auto traded = early_open(first, tz, session, corrected_day(first, tz, session));
    return std::max(open, traded.value_or(first));
}

int64_t internal::TradingCalendarScope::behind_own_dates(
        int64_t ms, int64_t open, const std::string& tz, const std::string& session,
        std::optional<int64_t> date) {
    const auto* symbol = symbol_in_force(tz, session);
    if (!symbol || symbol->session_corrections.empty()) return open;
    const auto behind = open_behind_own_dates(open, date ? *date : recurring_date(open, tz, session), tz, session,
                                              *symbol);
    return behind <= ms ? behind : open;
}

std::optional<int64_t> internal::TradingCalendarScope::night_over_days_off(
        int64_t open, const std::string& tz, const std::string& session) {
    const auto* symbol = symbol_in_force(tz, session);
    if (!symbol || symbol->session_holidays.empty() || !night_ahead(tz, session)) return std::nullopt;
    const NativeDayPartitionScope nominal(nullptr);
    if (!opens_usual_day(open, tz, session)) return std::nullopt;
    return night_before_days_off(recurring_date(open, tz, session), tz, session, *symbol);
}

bool internal::TradingCalendarScope::opens_over_weekends(
        const Bar* rows, const Bar* end, const std::string& tz, const std::string& session) {
    const auto* const hours = night_ahead(tz, session);
    if (!hours || rows == end) return false;
    const int weekdays = hours->trading_days(), evening = hours->origin_minutes();
    const int morning = native_calendar::first_day_part(*hours)->start_minutes();
    const auto named = [&](int64_t date) { return (weekdays & (1 << (((date + 4) % 7 + 7) % 7 + 1))) != 0; };
    const auto trades = [&](int64_t date) {  // in the night that opens on this evening
        const auto* const row = std::lower_bound(rows, end, wall_minute_ms(date * 1440 + evening, tz),
            [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
        return row != end && row->timestamp < wall_minute_ms((date + 1) * 1440 + morning, tz);
    };
    // The last weekend with a row in one of these two nights tells.
    const auto last = floor_div(end[-1].timestamp, kMsPerDay);
    for (auto date = last; date > last - 35; --date) {
        if (!named(date) || named(date - 1)) continue;
        auto before = date - 1;
        while (!named(before)) --before;
        if (trades(before)) return true;
        if (trades(date - 1)) return false;
    }
    return false;
}

int64_t internal::TradingCalendarScope::evening_open(
        int64_t ms, int64_t open, const std::string& tz, const std::string& session) {
    const auto behind = behind_own_dates(ms, open, tz, session);
    const auto* clock = trading_calendar;
    const bool own_clock = clock && clock->matches(tz, session);
    const auto* const days = own_clock && clock->daily_ ? clock->daily_ : active_native_day_partition();
    if (days && !days->empty() && days->tz == tz && days->session == session && behind < days->last_bound
        && days->last_bound <= ms) {
        // The last of these days can be a Saturday, and then that evening was its own.
        const int last = native_day_partition_index(*days, days->last_bound - 1);
        if (last >= 0 && days->stamps[static_cast<std::size_t>(last)] <= behind
            && TradingPeriod::extra_day(*days, static_cast<std::size_t>(last)) == TradingPeriod::ExtraDay::apart) {
            const auto next = recurring_day(recurring_date(behind, tz, session), tz, session).open_ms;
            if (next <= ms) return next;
        }
    }
    if (!own_clock || !clock->openings_ || clock->openings_->weekends.empty()) return behind;
    const auto& weekends = clock->openings_->weekends;
    const auto date = recurring_date(open, tz, session);
    const auto* hours = native_calendar::kept_calendar(session, tz);
    const auto evening = hours ? sunday_evening(date, *hours) : std::nullopt;
    if (!evening || ms < *evening) return behind;
    // The first weekend that the bars show also speaks for the ones before it.
    const auto later = first_early_opening(weekends, date + 1);
    const auto& shown = later == weekends.begin() ? *later : later[-1];
    return began_on_sunday(shown, *hours) ? *evening : behind;
}

bool internal::TradingCalendarScope::evening_shut(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->openings_ || clock->openings_->weekends.empty() || !clock->matches(tz, session))
        return false;
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (!hours) return false;
    const auto night = native_calendar::weekend_night(*hours, ms, native_calendar::window_calendar_memo(*hours));
    return night && night->sunday != began_on_sunday(clock->openings_->weekends.back(), *hours);
}

int64_t internal::TradingCalendarScope::trades_from(int64_t ms, CalendarPeriod unit, const SymInfo& symbol) {
    if (unit == CalendarPeriod::NONE || !date_by_label(ms, symbol.timezone)) return ms;
    const TradingCalendarScope dates(nullptr, nullptr, &symbol);
    return TradingPeriod::labelled(ms, unit, symbol.timezone, symbol.session);
}

std::optional<int64_t> internal::TradingCalendarScope::own_period(
        int64_t stamp, const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->openings_ || clock->openings_->own_periods.empty() || !clock->matches(tz, session))
        return std::nullopt;
    return clock->openings_->own_period(stamp);
}

void internal::TradingCalendarScope::note_own_period(
        int64_t ms, const SymInfo& symbol, EarlyOpenings& openings) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto unit = openings.unit;
    // A live run can name its newest row twice.
    if (unit < CalendarPeriod::WEEK || (openings.last_row && ms <= *openings.last_row)
        || !night_ahead(tz, session)) return;
    const TradingCalendarScope dates(nullptr, openings.days, &symbol);
    const auto first_date = [&](int64_t instant) {
        return joined_period(session_period_key(instant, tz, session, unit), unit, openings.count).first;
    };
    auto instant = TradingPeriod::labelled(ms, unit, tz, session);
    const auto by_hours = first_date(instant);
    if (openings.last_row && by_hours == openings.last_period) {
        do instant = session_period_close_ms(instant, tz, session, unit);
        while (first_date(instant) == by_hours);
        openings.own_periods.emplace_back(ms, instant);
    }
    openings.last_row = ms;
    openings.last_period = first_date(instant);
}

void internal::TradingCalendarScope::note_early_opening(
        int64_t ms, const SymInfo& symbol, EarlyOpenings& openings) {
    note_own_period(ms, symbol, openings);
    if (!symbol.session_holidays.empty()) {
        if (openings.unit != CalendarPeriod::NONE && night_ahead(symbol.timezone, symbol.session)) {
            // The days off since the row before. A row covers a month at most, and its stamp can lie
            // a few days ahead of it.
            const auto today = floor_div(ms, kMsPerDay);
            for (auto date = today - 35; date <= today; ++date) {
                if (listed_date(symbol, date) != ListedDate::Holiday) continue;
                const auto opened = opened_by_night(date, symbol, openings.days);
                if (opened && opened->second <= ms)
                    note_night(*opened, ms, symbol, openings.unit, openings.holidays);
            }
        }
        note_holiday(trades_from(ms, openings.unit, symbol), symbol, openings);
    }
    const auto* hours = openings.evenings
        ? native_calendar::kept_calendar(symbol.session, symbol.timezone) : nullptr;
    if (!hours) return;
    if (const auto night = native_calendar::weekend_night(*hours, ms, native_calendar::window_calendar_memo(*hours)))
        note_weekend(*night, *hours, openings);
}

void internal::TradingCalendarScope::name_shown_dates(
        const SymInfo& symbol, const Bar* bars, std::size_t n, EarlyOpenings& openings) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto* const end = bars + n;
    const auto has_bar = [&](int64_t date) {
        const auto* bar = std::lower_bound(bars, end, wall_minute_ms(date * 1440, tz),
            [](const Bar& one, int64_t ms) { return one.timestamp < ms; });
        const auto until = wall_minute_ms((date + 1) * 1440, tz);
        while (bar != end && bar->timestamp < until && day_part_date(bar->timestamp, symbol) != date) ++bar;
        // One on a day of the list of all trading days counts for that day.
        return bar != end && bar->timestamp < until
            && !(openings.days && dated_session(*openings.days, bar->timestamp));
    };
    std::vector<int64_t> shown;
    for (const auto key : symbol.session_holidays) {
        const auto off = native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100);
        if (!recurring_day(off, tz, session).traded || !has_bar(off)) continue;
        for (auto date = off + 1; date < off + 8; ++date) {
            // A later day off counts for the same date.
            if (listed_date(symbol, date) == ListedDate::Holiday) continue;
            const bool by_bars = only_bars_show(date, symbol);
            if (by_bars && !has_bar(date)) continue;
            if (by_bars) shown.push_back(date);
            break;
        }
    }
    std::sort(shown.begin(), shown.end());
    shown.erase(std::unique(shown.begin(), shown.end()), shown.end());
    for (const auto date : shown) name_date(date, openings.dated ? *openings.dated : symbol, openings);
}

bool internal::TradingCalendarScope::name_shown_date(
        int64_t ms, const SymInfo& symbol, EarlyOpenings& openings, bool as_day_off) {
    // The last day off that has traded has to count for a later date so far.
    const auto& traded = openings.holidays;
    if (traded.empty() || traded.back().first < floor_div(ms, kMsPerDay)) return false;
    const auto date = day_part_date(ms, symbol);
    if (!date || traded.back().first <= *date || !only_bars_show(*date, symbol)
        || (openings.days && dated_session(*openings.days, ms))) return false;
    if (!as_day_off) {
        auto days = std::move(openings.holidays).take_values();
        days.back().first = *date;
        openings.holidays = std::move(days);
    }
    name_date(*date, symbol, openings, as_day_off);
    return true;
}

void internal::TradingCalendarScope::find_early_openings(
        const SymInfo& symbol, const Bar* bars, std::size_t n, EarlyOpenings& openings) {
    const auto& tz = symbol.timezone;
    const auto* calendar = native_calendar::kept_calendar(symbol.session, tz);
    if (!calendar || !n) return;
    const auto* const end = bars + n;
    if (openings.unit >= CalendarPeriod::WEEK)
        for (const auto* bar = bars; bar != end; ++bar) note_own_period(bar->timestamp, symbol, openings);
    const auto from = [&](const Bar* first, int64_t at) {
        return std::lower_bound(first, end, at, [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
    };
    if (openings.evenings) {
        auto& memo = native_calendar::window_calendar_memo(*calendar);
        // Look at the weekend that ends the week of a bar, then go on with the
        // first bar of a later week.
        for (const auto* bar = bars; bar != end;) {
            std::tm local{};
            decompose_ms_local(bar->timestamp, tz, local);
            const auto date = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
            const auto monday = arg_period_first_day(arg_period_key(date, CalendarPeriod::WEEK) + 1,
                                                     CalendarPeriod::WEEK);
            for (const auto evening : {monday - 3, monday - 1}) {
                const auto opens = wall_minute_ms(evening * 1440 + calendar->origin_minutes(), tz);
                std::optional<native_calendar::WeekendNight> night;
                for (const auto* piece = from(bar, opens);
                     !night && piece != end && piece->timestamp < opens + kMsPerDay; ++piece)
                    night = native_calendar::weekend_night(*calendar, piece->timestamp, memo);
                if (!night) continue;
                note_weekend(*night, *calendar, openings);
                break;
            }
            bar = from(bar + 1, wall_minute_ms(monday * 1440, tz));
        }
    }
    const auto hours = [&](int64_t date) { return recurring_day(date, tz, symbol.session); };
    const bool nights = openings.unit != CalendarPeriod::NONE && night_ahead(tz, symbol.session);
    // Where the day part opens and the next night, in minutes, if a night stands in front of the day and
    // the rows are the only ones to say that a date which the hours leave out trades.
    std::optional<std::pair<int, int>> parts;
    if (openings.unit == CalendarPeriod::NONE && (!openings.days || openings.days->empty()))
        if (const auto* night = night_ahead(tz, symbol.session))
            parts.emplace(native_calendar::first_day_part(*night)->start_minutes(), night->origin_minutes());
    // Such a date, for example a Saturday, is a day of its own. A bar in its day part shows it. Where that
    // day is over, or nothing.
    const auto shown_until = [&](int64_t date) -> std::optional<int64_t> {
        const TradingCalendarScope dates(nullptr, nullptr, &symbol);
        if (!parts || TradingPeriod::extra_day(date, tz, symbol.session) != TradingPeriod::ExtraDay::apart)
            return std::nullopt;
        const auto until = wall_minute_ms(date * 1440 + parts->second, tz);
        for (const auto* bar = from(bars, wall_minute_ms(date * 1440 + parts->first, tz));
             bar != end && bar->timestamp < until; ++bar)
            if (holds_extra_date(bar->timestamp, tz, symbol.session)) return until;
        return std::nullopt;
    };
    // The hours that the run's list gives a date itself.
    const auto own_hours = [&](int64_t date) -> std::optional<SessionPeriod> {
        if (listed_date(symbol, date) != ListedDate::Session) return std::nullopt;
        const TradingCalendarScope dates(nullptr, nullptr, &symbol);
        const auto own = corrected_day(date * kMsPerDay, tz, symbol.session, date);
        return own && own->date == date ? std::optional(own->bounds) : std::nullopt;
    };
    // Whether the first date that trades behind the day off `date` is one that only its bars show. The
    // night in front of the day off opens that date then, and no later one.
    const auto shown_behind = [&](int64_t date) {
        for (auto day = date + 1; parts && day < date + 8; ++day) {
            if (own_hours(day)) return false;
            if (hours(day).traded && listed_date(symbol, day) != ListedDate::Holiday) return false;
            if (shown_until(day)) return true;
        }
        return false;
    };
    for (std::int32_t last = 0;;) {
        // The list keeps the order it was given in. Take its dates in order.
        std::int32_t key = 0;
        for (const auto listed : symbol.session_holidays)
            if (listed > last && (!key || listed < key)) key = listed;
        if (!key) return;
        last = key;
        const auto date = native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100);
        const auto holiday = hours(date);
        if (!holiday.traded || shown_behind(date)) continue;
        // The night before it can open ahead of a weekend, so look from the
        // close of the trading day before. A date with hours of its own is one, too, and so is a Saturday
        // that its bars show to trade.
        const auto listed = [&](int64_t day) { return listed_date(symbol, day) == ListedDate::Session; };
        auto before = date - 1;
        while (before > date - 7 && !hours(before).traded && !listed(before) && !shown_until(before)) --before;
        const auto since = hours(before);
        auto opens = since.traded ? since.close_ms : holiday.open_ms;
        if (!since.traded) {
            if (const auto own = own_hours(before)) opens = own->close;
            else if (const auto until = shown_until(before)) opens = *until;
        }
        // The stamp of a daily bar can lie up to a day before it trades.
        const auto* bar = from(bars, openings.unit == CalendarPeriod::NONE ? opens : opens - kMsPerDay);
        for (; bar != end && bar->timestamp < holiday.close_ms; ++bar) {
            const auto at = trades_from(bar->timestamp, openings.unit, symbol);
            if (at >= opens && note_holiday(at, symbol, openings)) break;
        }
        const auto opened = nights ? opened_by_night(date, symbol, openings.days) : std::nullopt;
        const auto* row = opened ? from(bars, opened->second) : end;
        if (row != end) note_night(*opened, row->timestamp, symbol, openings.unit, openings.holidays);
    }
}

bool internal::TradingCalendarScope::every_bar_counts() {
    return !trading_calendar || trading_calendar->every_bar_;
}

bool internal::TradingCalendarScope::holds_chart_open(
        int64_t ms, const std::string& tz, const std::string& session, bool every_date, bool off_list) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->matches(tz, session) || clock->every_bar_
        || clock->symbol_->session_kind == "extended")
        return true;
    auto* const answers = clock->kept_answers();
    if (answers && answers->window.holds(ms)) return true;
    const auto filed = corrected_day(ms, tz, session);
    // Holiday prints are a contributing piece of the following day. A piece
    // that this day's own hours name is in its session anyway.
    if (filed && (!filed->carried || filed->held.value_or(false)))
        return filed->trades_at(ms, tz) || closing_print(ms, tz, session);
    // The bars to come lie in the same window: keep it as far as nothing is listed.
    const auto keep = [&](int64_t from, int64_t until) {
        if (!answers || filed) return true;
        if (corrects_days(tz, session)) {
            const auto* quiet = quiet_at(*answers, ms);
            if (!quiet) return true;
            from = std::max(from, quiet->time.from);
            until = std::min(until, quiet->time.until);
        }
        answers->window = {from, until};
        return true;
    };
    if (clock->days_)
        if (const auto* day = dated_session(*clock->days_, ms)) return keep(day->first, day->second);
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    // The list gives all the hours of its dates, so a bar beside them is in no day, also on a date
    // that the usual hours leave out. A text that is open all day doesn't tell to which date an
    // evening behind the last one belongs.
    const auto by_list = [&]() -> std::optional<FiledDate> {
        if (filed || !clock->days_ || clock->days_->empty() || !calendar || calendar->all_day()) return std::nullopt;
        return filed_day(ms, recurring_date(ms, tz, session), tz, session);
    };
    std::pair<int64_t, int64_t> window{};
    if (!calendar
        || native_calendar::in_session(*calendar, ms, native_calendar::window_calendar_memo(*calendar), &window)) {
        const auto listed = by_list();
        return listed && listed->trades ? closing_print(ms, tz, session) : keep(window.first, window.second);
    }
    // Where the list leaves out a date that the hours, which name their days, don't have either, a bar alone
    // makes no day of it.
    const auto listed = by_list();
    if (listed && !listed->trades && !every_date && !off_list
        && TradingPeriod::untold_date(recurring_date(ms, tz, session), tz, session)) return false;
    // This is a bar's own opening, and a bar shows that its date trades. A listed
    // holiday moves a bar to the next trading date: that bar stays out. With a night
    // ahead of the day it comes in: the holiday isn't its own date there, but the one
    // for which it would have counted. A requested bar of the exchange itself has the
    // bar of any date.
    const bool on_its_date = filed ? (!clock->days_ || clock->days_->empty()) && night_ahead(tz, session)
                                   : !listed || !listed->trades;
    return ((every_date || on_its_date) && holds_extra_date(ms, tz, session, every_date))
        || closing_print(ms, tz, session);
}

// The usual hours with a memo of their own, for every date, also one that they leave out. With a night apart
// from the day such a date can go on into the next one, and several entries say themselves which dates trade.
static native_calendar::AnyDayHours usual_hours(const native_calendar::SessionCalendar& hours) {
    auto& memo = native_calendar::window_calendar_memo(hours);
    if (hours.dated() || native_calendar::splits_overnight(hours)) return {hours, memo};
    return native_calendar::hours_on_any_day(hours, memo);
}

std::optional<internal::TradingCalendarScope::UsualDay> internal::TradingCalendarScope::usual_day(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar) return std::nullopt;
    const auto hours = usual_hours(*calendar);
    const auto day = native_calendar::session_day_at(hours.calendar, ms, hours.memo);
    if (!day || day->spans.empty()) return std::nullopt;
    const auto close = day->spans.back().second;
    return UsualDay{day->origin_ms, close, day->next_origin_ms, native_calendar::in_session(
        *calendar, close - 1, native_calendar::window_calendar_memo(*calendar))};
}

std::optional<internal::TradingCalendarScope::UsualDay> internal::TradingCalendarScope::closing_day(
        int64_t ms, const std::string& tz, const std::string& session) {
    auto day = usual_day(ms, tz, session);
    if (!day || !lists_days(tz, session)) return day;
    if (const auto own = corrected_day(ms, tz, session)) {
        // Trading on a day off keeps the usual hours.
        if (!own->carried) day->close = own->bounds.close;
        return day;
    }
    const auto* days = days_in_force();
    const auto* listed = days ? dated_session(*days, ms) : nullptr;
    day->close = listed ? listed->second : passed_close(ms, tz, session).value_or(day->close);
    return day;
}

std::size_t internal::TradingCalendarScope::rows_up_to_listed_close(
        int64_t stamp, const Bar* rows, std::size_t count, const std::string& tz, const std::string& session,
        const SessionDates& listed) {
    if (listed.empty()) return count;
    const auto* day = dated_session(listed, stamp);
    if (!day) day = dated_session(listed, session_covered_instant_ms(stamp, tz, session));
    while (day && count && rows[count - 1].timestamp >= day->second) --count;
    return count;
}

int64_t internal::TradingCalendarScope::dating_instant(
        int64_t stamp, int64_t next, const Bar* rows, std::size_t count, const std::string& tz,
        const std::string& session, const SessionDates& listed) {
    // Beside a chart with early and late trading the official bars have its regular hours alone.
    const auto* const symbol = symbol_in_force(tz, session);
    const bool extended = symbol && symbol->session_kind == "extended";
    const bool told = extended && !symbol->regular_hours.empty();
    const auto& hours = told ? symbol->regular_hours : session;
    // Where the run isn't told them, a row of a later date can be an early or a late one, and that date
    // has no bar then. So the bar of a day has the date of its stamp. Over a night a bar can join dates, and
    // so can a day on the list of all trading days, which goes on up to its close.
    if (extended && !told && !session_trading_date_shift_days(session)) {
        std::optional<int64_t> close;
        if (const auto* const day = dated_session(listed, stamp)) close = day->second;
        else if (const auto own = usual_day(session_covered_instant_ms(stamp, tz, session), tz, session))
            close = own->close;
        while (close && count && rows[count - 1].timestamp >= *close) --count;
    }
    // Where the run is told them, a date that the usual hours name and that opens behind the day of the stamp has
    // a bar of its own or none. That day ends by the list of all trading days, by the run's own dates or by the
    // usual hours.
    const auto later_date = [&](int64_t at) -> std::optional<UsualDay> {
        if (!told || session_trading_date_shift_days(session)) return std::nullopt;
        const auto date = usual_day(at, tz, session);
        if (!date || !date->trades) return std::nullopt;
        std::optional<int64_t> close;
        if (const auto* const day = dated_session(listed, stamp)) close = day->second;
        else if (const auto dated = corrected_day(stamp, tz, session)) close = dated->bounds.close;
        else if (const auto own = usual_day(session_covered_instant_ms(stamp, tz, session), tz, session))
            close = own->close;
        return close && date->from >= *close ? date : std::nullopt;
    };
    std::optional<int64_t> behind;  // the last row of such a date in these hours
    // Around the clock nothing tells where a day of the file begins.
    const auto* const calendar = native_calendar::kept_calendar(hours, tz);
    const bool opens = calendar && !calendar->all_day();
    auto outside = stamp;
    while (count && rows[count - 1].timestamp >= stamp) {
        const auto at = rows[count - 1].timestamp;
        const auto day = usual_day(at, tz, hours);
        if (opens && day && stamp < day->from && at < next && next < day->close) {
            // They come ahead of the next bar's stamp, but in its session.
            while (count && rows[count - 1].timestamp >= day->from) --count;
            continue;
        }
        // One in the day part of a date that the hours leave out dates it, too, also behind the night of a
        // day off.
        if (!day || at < day->close || holds_extra_date(at, tz, hours)) {
            const auto date = later_date(at);
            if (!date) return at;
            if (!behind) behind = at;
            while (count && rows[count - 1].timestamp >= date->from) --count;
            continue;
        }
        outside = at;
        while (count && rows[count - 1].timestamp >= day->close) --count;
    }
    if (behind) return *behind;  // the day of the stamp has no row in these hours
    // A Saturday can trade at other times. Its last row dates its bar then, and a day later none does.
    if (outside != stamp && outside - stamp < kMsPerDay) return outside;
    // No row dates the night in front of days off, either. It counts for the date behind them, which the evening
    // right before that date tells, unless the file has another bar from there on.
    const auto day = corrected_day(stamp, tz, session);
    const bool night = day && day->carried && stamp < day->bounds.open && day->bounds.open < next
        && night_ahead(tz, session) && opens_usual_day(stamp, tz, session);
    return night ? day->bounds.open : stamp;
}

bool internal::TradingCalendarScope::closing_print(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->print_at_ || !clock->matches(tz, session)) return false;
    // Most bars lie in the hours, with the one before.
    const auto* answers = clock->kept_answers();
    if (answers && answers->window.holds(ms)) return false;
    const auto day = closing_day(ms, tz, session);
    return day && ms >= day->close && clock->print_at_(clock->run_, day->close, ms);
}

int64_t internal::TradingCalendarScope::instant_in_day(
        int64_t ms, const std::string& tz, const std::string& session) {
    return closing_print(ms, tz, session) ? closing_day(ms, tz, session)->close - 1 : ms;
}

int64_t internal::TradingCalendarScope::counted_at(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto covered = session_covered_instant_ms(ms, tz, session);
    return covered != ms && (closing_print(ms, tz, session) || holds_evening(ms, tz, session)) ? ms : covered;
}

int64_t internal::TradingCalendarScope::trades_from(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto covered = session_covered_instant_ms(ms, tz, session);
    return covered > ms && session_trades_at(session, tz, ms) ? ms : covered;
}

std::optional<int64_t> internal::TradingCalendarScope::evening_until(
        int64_t ms, const std::string& tz, const std::string& session, bool of_days) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->row_before_ || !clock->matches(tz, session) || clock->every_bar_
        || (!of_days && !clock->of_days_ && clock->symbol_->session_kind == "extended")) return std::nullopt;
    // Most bars lie in the hours, with the one before.
    auto* const answers = clock->kept_answers();
    if (answers && answers->evening.holds(ms)) return answers->evening.until;
    if (answers && (answers->window.holds(ms) || answers->late.holds(ms))) return std::nullopt;
    const auto day = usual_day(ms, tz, session);
    if (!day || ms < day->close) return std::nullopt;
    const auto before = clock->row_before_(clock->run_, day->close);
    const auto until = late_alone_until(before, ms, tz, session);
    if (answers && until) answers->evening = {day->close, *until};
    else if (answers && day->from <= before) answers->late = {day->close, day->until};
    return until;
}

bool internal::TradingCalendarScope::takes_bar(
        const TimeframeAggregator& request, int64_t ms, int64_t seconds, const std::string& tz,
        const std::string& session, bool every_date) {
    const bool longer = request.calendar_period() >= CalendarPeriod::WEEK;
    return holds_bar(ms, seconds, tz, session, every_date, longer) || opens_inside(ms, seconds, tz, session)
        || (!request.several_days() && holds_evening(ms, tz, session) && !request.lacks_date(ms));
}

// The opening of a listed date behind `ms`, less than `length` milliseconds away. Nothing if a listed day still
// lasts at `ms`, nor for a date with hours of its own, from which the chart counts its bars.
std::optional<int64_t> internal::TradingCalendarScope::opens_within(
        int64_t ms, int64_t length, const std::string& tz, const std::string& session) {
    const auto* const clock = trading_calendar;
    if (!clock || !clock->days_ || !clock->matches(tz, session) || clock->every_bar_
        || clock->symbol_->session_kind == "extended") return std::nullopt;
    const auto& days = *clock->days_;
    const auto next = std::upper_bound(days.begin(), days.end(), ms,
        [](int64_t at, const auto& day) { return at < day.first; });
    if (next == days.end() || next->first - ms >= length
        || (next != days.begin() && ms < next[-1].second)) return std::nullopt;
    const auto own = corrected_day(next->first, tz, session);
    if (own && !own->carried) return std::nullopt;
    return next->first;
}

std::optional<int64_t> internal::TradingCalendarScope::opens_inside(
        int64_t ms, int64_t seconds, const std::string& tz, const std::string& session) {
    const auto opens = opens_within(ms, seconds * 1000, tz, session);
    // The count of the chart's bars starts again with each day of the usual hours and behind a comma.
    constexpr int whole_day = static_cast<int>(kSecPerDay);
    if (opens && intraday_bucket_changes(ms, *opens, whole_day, tz, session)) return std::nullopt;
    return opens;
}

std::optional<int64_t> internal::TradingCalendarScope::opens_in_day(
        int64_t ms, const std::string& tz, const std::string& session) {
    // Most bars open with a listed day.
    const auto opens = opens_within(ms, std::numeric_limits<int64_t>::max(), tz, session);
    const auto* const listed = opens ? dated_session(*trading_calendar->days_, *opens) : nullptr;
    const auto* const hours = listed ? native_calendar::kept_calendar(session, tz) : nullptr;
    if (!hours) return std::nullopt;
    // The chart cuts its bars by this interval. Friday's night goes on to Monday there.
    static const auto one_day = native_calendar::parse_timeframe("1D");
    const auto bar = native_calendar::interval_containing(*hours, *one_day, ms,
                                                          native_calendar::window_calendar_memo(*hours));
    return bar && listed->second <= bar->next_period_open_ms ? opens : std::nullopt;
}

bool internal::TradingCalendarScope::opens_in_own_day(
        int64_t ms, int64_t seconds, const std::string& tz, const std::string& session) {
    const auto opens = opens_inside(ms, seconds, tz, session);
    const auto* const listed = opens ? dated_session(*trading_calendar->days_, *opens) : nullptr;
    const auto day = listed ? usual_day(ms, tz, session) : std::nullopt;
    return day && listed->second <= day->until;
}

bool internal::TradingCalendarScope::traded_early(int64_t row, const SymInfo& symbol) {
    return session_in_premarket(symbol.session, symbol.timezone, row, {}, symbol.extended_hours);
}

std::optional<int64_t> internal::TradingCalendarScope::late_alone_until(
        int64_t before, int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    const auto* const listed = days_in_force();
    if (!hours || hours->all_day() || !native_calendar::within_one_date(*hours) || (listed && !listed->empty())
        || !quiet_around(ms, tz, session).holds(ms)) return std::nullopt;
    const auto day = usual_day(ms, tz, session);
    if (!day || ms < day->close || (day->from <= before && before <= day->close)) return std::nullopt;
    // From midnight on it is early trading of the next date.
    std::tm closed{};
    decompose_ms_local(day->close - 1, tz, closed);
    const auto date = native_calendar::native_civil_days(closed.tm_year + 1900, closed.tm_mon + 1, closed.tm_mday);
    const auto midnight = wall_minute_ms((date + 1) * 1440, tz);
    return ms < midnight ? std::optional<int64_t>(midnight) : std::nullopt;
}

// Whether the first of these rows from the opening of `date` on, which is written as yyyymmdd, lies behind the
// close of its usual hours. They have to lie within one date.
static bool trades_in_evening_alone(std::int32_t date, const SymInfo& symbol, const Bar* rows, std::size_t count) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || hours->all_day() || !native_calendar::within_one_date(*hours)) return false;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const auto next = native_calendar::native_civil_days(date / 10000, date / 100 % 100, date % 100) + 1;
    const auto midnight = wall_minute_ms(next * 1440, tz);
    const auto day = internal::TradingCalendarScope::usual_day(midnight - 1, tz, session);
    if (!day) return false;
    const auto* const row = std::lower_bound(rows, rows + count, day->from,
        [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
    return row != rows + count && day->close <= row->timestamp && row->timestamp < midnight;
}

void internal::TradingCalendarScope::drop_traded_evenings(SymInfo& symbol, const Bar* rows, std::size_t count) {
    auto& off = symbol.session_holidays;
    if (!rows) return;
    off.erase(std::remove_if(off.begin(), off.end(), [&](std::int32_t date) {
        return trades_in_evening_alone(date, symbol, rows, count);
    }), off.end());
}

void internal::TradingCalendarScope::drop_days_on_file(
        SymInfo& symbol, const std::vector<Bar>& days, const Bar* rows, std::size_t count,
        const std::string& scratch_directory) {
    if (!rows) return;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const NativeDayPartitionScope no_days(nullptr);
    std::vector<int64_t> dates;  // of these bars, by the hours alone
    const auto read_dates = [&] {
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const auto opened = opened_rows(days, CalendarPeriod::DAY, tz, session, SessionDates{}, rows,
                                        static_cast<int>(count), scratch_directory);
        for (const Bar& bar : opened.empty() ? days : opened)
            dates.push_back(recurring_date(bar.timestamp, tz, session));
    };
    const auto has_own_bar = [&](std::int32_t key) {
        const auto date = native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100);
        const auto hours = recurring_day(date, tz, session);
        const auto* const row = std::lower_bound(rows, rows + count, hours.open_ms,
            [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
        if (!hours.traded || row == rows + count || row->timestamp >= hours.close_ms) return false;
        // The list counts what trades on it for the next date that trades.
        const TradingCalendarScope lists(nullptr, nullptr, &symbol);
        const auto next = corrected_day(row->timestamp, tz, session);
        if (!next || !next->carried) return false;
        if (dates.empty()) read_dates();
        const auto bar = std::lower_bound(dates.begin(), dates.end(), date);
        return bar != dates.end() && *bar == date && bar + 1 != dates.end() && bar[1] <= next->date;
    };
    auto off = symbol.session_holidays;
    off.erase(std::remove_if(off.begin(), off.end(), has_own_bar), off.end());
    symbol.session_holidays = std::move(off);
}

bool internal::TradingCalendarScope::in_traded_evening(int64_t before, int64_t ms, const SymInfo& symbol) {
    const auto& off = symbol.session_holidays;
    if (off.empty()) return false;
    std::tm local{};
    decompose_ms_local(ms, symbol.timezone, local);
    const std::int32_t date = (local.tm_year + 1900) * 10000 + (local.tm_mon + 1) * 100 + local.tm_mday;
    const Bar rows[]{{0, 0, 0, 0, 0, before}, {0, 0, 0, 0, 0, ms}};
    return std::find(off.begin(), off.end(), date) != off.end() && trades_in_evening_alone(date, symbol, rows, 2);
}

bool internal::TradingCalendarScope::opens_at_close(int64_t row, const SymInfo& symbol) {
    const auto day = closing_day(row, symbol.timezone, symbol.session);
    return day && row == day->close;
}

bool internal::TradingCalendarScope::trades_outside(int64_t row, const SymInfo& symbol) {
    const auto day = usual_day(row, symbol.timezone, symbol.session);
    if (!day || row <= day->close) return false;
    const auto own = corrected_day(row, symbol.timezone, symbol.session);
    return !own || own->carried || (row != own->bounds.close && !own->trades_at(row, symbol.timezone));
}

int64_t internal::TradingCalendarScope::first_outside(const Bar* rows, std::size_t count, const SymInfo& symbol) {
    auto* const answers = trading_calendar ? trading_calendar->kept_answers() : nullptr;
    KeptAnswers::Outside* kept = nullptr;  // a place for these rows
    if (answers)
        for (auto& one : answers->outside) {
            if (one.rows == rows) return one.first;
            if (!one.rows && !kept) kept = &one;
        }
    constexpr auto none = std::numeric_limits<int64_t>::max();
    const auto* const end = rows + count;
    const auto from = [&](const Bar* first, int64_t ms) {
        return std::lower_bound(first, end, ms, [](const Bar& bar, int64_t t) { return bar.timestamp < t; });
    };
    auto found = none;
    for (const auto* row = rows; row != end && found == none;) {
        const auto day = usual_day(row->timestamp, symbol.timezone, symbol.session);
        const auto* const next = day ? from(row + 1, day->until) : row + 1;
        // Nearly every day has no row there, and the last one of a day tells it.
        if (day && next[-1].timestamp > day->close) {
            row = std::find_if(from(row, day->close), next,
                               [&](const Bar& bar) { return trades_outside(bar.timestamp, symbol); });
            if (row != next) found = row->timestamp;
        }
        row = next;
    }
    if (kept) *kept = {rows, found};
    return found;
}

bool internal::TradingCalendarScope::has_print(
        int64_t ms, const Bar* rows, std::size_t count, const SymInfo& symbol, bool announced) {
    const auto* const end = rows + count;
    const auto from = [&](int64_t at) {
        return std::lower_bound(rows, end, at, [](const Bar& bar, int64_t t) { return bar.timestamp < t; });
    };
    const auto* const row = from(ms);
    if (row == end || row->timestamp != ms) return false;
    const auto day = usual_day(ms, symbol.timezone, symbol.session);
    if (!day || (!day->trades && (row == rows || row[-1].timestamp < day->from))) return false;
    if (row + 1 != end && row[1].timestamp < day->until && !traded_early(row[1].timestamp, symbol)) return false;
    if (announced) return true;
    if (first_outside(rows, count, symbol) < ms) return false;
    if (ms >= day->close) return true;
    const auto* const today = from(day->from);
    return today != rows && opens_at_close(today[-1].timestamp, symbol);
}

// Whether a row inside the hours by the clock shows that its date trades, also one that they leave out. It
// does but for hours of several entries, which say themselves which dates trade. With a night apart from the
// day that date begins on the evening before, and under a scope that keeps to the named days it doesn't trade.
bool internal::TradingCalendarScope::holds_on_any_date(const native_calendar::SessionCalendar& hours) {
    return !hours.dated() && !(trading_calendar && trading_calendar->named_days_ && hours.declared_days()
                               && native_calendar::splits_overnight(hours));
}

bool internal::TradingCalendarScope::holds_bar(
        int64_t ms, int64_t seconds, const std::string& tz, const std::string& session, bool every_date,
        bool off_list) {
    if (holds_chart_open(ms, tz, session, every_date, off_list)) return true;
    const bool opens_later = opens_inside(ms, seconds, tz, session).has_value();
    const auto filed = corrected_day(ms, tz, session);
    const auto* hours = native_calendar::kept_calendar(filed && !filed->carried ? filed->hours : session, tz);
    if (!hours) return false;
    auto& memo = native_calendar::window_calendar_memo(*hours);
    if (opens_later && native_calendar::in_session(*hours, ms, memo)) return true;
    // Hours in one piece have no break.
    if (!hours->dated() && hours->windows().size() < 2) return false;
    // Most hours hold a bar on any date (holds_extra_date).
    const auto day = [&] {
        if (!every_date && !holds_on_any_date(*hours))
            return native_calendar::session_day_at(*hours, ms, memo);
        const auto any_day = native_calendar::hours_on_any_day(*hours, memo);
        return native_calendar::session_day_at(any_day.calendar, ms, any_day.memo);
    }();
    if (!day) return false;
    const auto behind = std::find_if(day->spans.begin(), day->spans.end(),
                                     [&](const auto& part) { return part.first > ms; });
    return behind != day->spans.begin() && behind != day->spans.end()
        && behind->first - ms < seconds * 1000 && holds_chart_open(behind->first, tz, session, every_date, off_list);
}

bool internal::TradingCalendarScope::holds_extra_date(
        int64_t ms, const std::string& tz, const std::string& session, bool every_date) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar) return false;
    if (every_date || holds_on_any_date(*calendar)) {
        const auto any_day = native_calendar::hours_on_any_day(
            *calendar, native_calendar::window_calendar_memo(*calendar));
        return native_calendar::in_session(any_day.calendar, ms, any_day.memo);
    }
    return calendar->dated() && passes_session_filter(session, tz, ms);
}

int64_t internal::TradingCalendarScope::chart_open_until(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->matches(tz, session) || clock->every_bar_
        || clock->symbol_->session_kind == "extended")
        return std::numeric_limits<int64_t>::max();
    const auto* answers = clock->kept_answers();
    return answers && answers->window.holds(ms) ? answers->window.until : ms;
}

bool internal::TradingCalendarScope::within_one_day(int64_t a, int64_t b) const {
    if (daily_ || (days_ && !days_->empty()) || is_na(a) || is_na(b)) return false;
    auto* const answers = kept_answers();
    return answers && !corrected_day(a, symbol_->timezone, symbol_->session)
        && !corrected_day(b, symbol_->timezone, symbol_->session)
        && shares_session_day(a, b, symbol_->timezone, symbol_->session, answers->clock);
}

std::optional<SessionPeriod> internal::TradingCalendarScope::input_day(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->input_day_ || !clock->matches(tz, session))
        return std::nullopt;
    auto day = *clock->input_day_;
    if (ms < day.open || ms >= day.close) return std::nullopt;
    const auto corrected = corrected_day(ms, tz, session);
    if (corrected) day = corrected->bounds;
    day.open = early_open(ms, tz, session, corrected).value_or(day.open);
    return day;
}

std::optional<int64_t> internal::TradingCalendarScope::input_date(int64_t ms) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->symbol_) return std::nullopt;
    if (const auto day = corrected_day(ms, clock->symbol_->timezone, clock->symbol_->session))
        return day->date;
    if (!clock->input_day_) return std::nullopt;
    const auto day = input_day(ms, clock->symbol_->timezone, clock->symbol_->session);
    if (!day) return std::nullopt;
    return clock->held_trading_date(ms);
}

std::optional<int64_t> internal::TradingCalendarScope::held_trading_date(int64_t ms) const {
    if (!symbol_) return std::nullopt;
    if (const auto day = corrected_day(ms, symbol_->timezone, symbol_->session)) return day->date;
    const auto rows = TradingDays::at(ms, symbol_->timezone, symbol_->session, daily_, days_);
    if (!rows) return std::nullopt;
    return rows->date_at(rows->index, symbol_->timezone, symbol_->session);
}

std::optional<int64_t> internal::TradingCalendarScope::held_in_force(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->matches(tz, session)) return std::nullopt;
    return clock->held_trading_date(ms);
}

namespace {
// The days at hand of the last few symbols, one record for a thread.
struct KeptDays {
    struct Place {
        internal::CalendarMark mark;  // of generation 0: a free place
        const void* lists[2] = {};    // the symbol's corrections and holidays
        uint64_t used_at = 0;
        int64_t last = 0;             // the instant asked about last
        int left = 0;                 // how often its date can still be worked out
        bool every_bar = false;
        std::uint8_t lengths[2] = {};
        char texts[96] = {};          // the zone and the hours
        internal::KeptDay day;
    };
    Place places[8];
    uint64_t clock = 0;
};

KeptDays& kept_days() noexcept {
    thread_local KeptDays kept;
    return kept;
}

// Until when, from `ms` on, a bar has the trading date of `ms` and opens in the
// same day, week and month: `ms` itself where that is not known. Nothing for a
// bar outside the trading hours, which opens no day, for the print at the early close
// of a listed day, and for a bar that no other follows in its window: `step` is how
// far it lies behind the bar before it.
std::optional<int64_t> day_settled_until(int64_t ms, int64_t step, const std::string& tz, const std::string& session,
                                         const internal::TradingSessions& dates, bool every_bar,
                                         internal::FeedCalendar& hours) {
    auto end = std::numeric_limits<int64_t>::max();
    if (!every_bar) {
        std::pair<int64_t, int64_t> window{ms, ms};
        if (const auto* listed = dated_session(dates, ms)) {
            window = *listed;
        } else {
            const auto* calendar = native_calendar::kept_calendar(session, tz);
            if (!calendar || !native_calendar::in_session(*calendar, ms,
                                                          native_calendar::window_calendar_memo(*calendar), &window)
                || internal::TradingCalendarScope::passed_close(ms, tz, session)
                // The list of all trading days can open a date later than these hours do.
                || (!dates.empty() && !internal::TradingCalendarScope::holds_chart_open(ms, tz, session)))
                return std::nullopt;
        }
        end = window.second;
        if (ms < end && end - ms <= step) return std::nullopt;
    }
    int64_t until = ms;
    (void)internal::period_open_until(ms, tz, session, CalendarPeriod::DAY, hours, until);
    // A day on file gives the date of its week and its month.
    return std::min({end, until, internal::TradingCalendarScope::settled_until(ms, tz, session, CalendarPeriod::WEEK)});
}

// Until when, from `ms` on, a bar has the trading date of `ms`: `ms` itself where
// the chart's own days date the bars, and where a night counts for a later day. A
// day `on_file` has one date, and without one the exchange's clock counts the days.
int64_t date_settled_until(int64_t ms, bool on_file, const std::string& tz, const std::string& session) {
    const auto* charted = active_native_day_partition();
    if (charted && !charted->empty() && charted->tz == tz && charted->session == session) return ms;
    auto until = std::numeric_limits<int64_t>::max();
    if (!on_file) {
        const auto* hours = native_calendar::window_mask_calendar(session, tz, ms);
        if (hours && native_calendar::extends_past_midnight(*hours)) return ms;
        (void)internal::session_trading_day_index(ms, tz, session, until);
    }
    return std::min(until, internal::TradingCalendarScope::settled_until(ms, tz, session, CalendarPeriod::WEEK));
}
}  // namespace

internal::KeptDay* internal::TradingCalendarScope::kept_day(
        int64_t ms, const std::string& tz, const std::string& session, bool date_alone) {
    const auto* clock = trading_calendar;
    // An input with a day of its own answers by its bounds.
    if (!clock || clock->input_day_ || !clock->matches(tz, session)) return nullptr;
    static const TradingSessions none;
    const auto& dates = clock->days_ ? *clock->days_ : none;
    const auto now = mark(dates);
    if (!now.generation || tz.size() + session.size() > sizeof(KeptDays::Place::texts)) return nullptr;
    // Another symbol can take the place of this one in memory.
    const auto& symbol = *clock->symbol_;
    const void* const lists[]{symbol.session_corrections.data(), symbol.session_holidays.data()};
    const bool every_bar = clock->every_bar_ || symbol.session_kind == "extended";
    const auto holds = [&](const KeptDays::Place& place) {
        return place.mark == now && place.every_bar == every_bar && std::equal(lists, lists + 2, place.lists)
            && place.lengths[0] == tz.size() && place.lengths[1] == session.size()
            && std::memcmp(place.texts, tz.data(), tz.size()) == 0
            && std::memcmp(place.texts + tz.size(), session.data(), session.size()) == 0;
    };
    // A day has few windows. A caller that goes to and fro between them stops here.
    constexpr int windows = 4;
    auto& all = kept_days();
    KeptDays::Place* place = nullptr;
    auto* spare = all.places;
    for (auto& one : all.places) {
        if (holds(one)) {
            place = &one;
            break;
        }
        if (one.used_at < spare->used_at) spare = &one;
    }
    if (!place) {
        *spare = {};
        spare->mark = now;
        std::copy(lists, lists + 2, spare->lists);
        spare->last = ms;
        spare->left = windows;
        spare->every_bar = every_bar;
        spare->lengths[0] = static_cast<std::uint8_t>(tz.size());
        spare->lengths[1] = static_cast<std::uint8_t>(session.size());
        std::memcpy(spare->texts, tz.data(), tz.size());
        std::memcpy(spare->texts + tz.size(), session.data(), session.size());
        place = spare;
    }
    place->used_at = ++all.clock;
    auto& day = place->day;
    if (date_alone || day.time.holds(ms)) return &day;
    // The first bar of a date does not show whether others follow it.
    const auto before = std::exchange(place->last, ms);
    if (floor_div(before, kMsPerDay) != floor_div(ms, kMsPerDay)) place->left = windows;
    else if (before != ms && place->left) {
        FeedCalendar hours;
        const auto until = day_settled_until(ms, ms - before, tz, session, dates, every_bar, hours);
        if (!until) return nullptr;
        --place->left;
        day.time = {ms, *until};
        // One window of the hours lies in one trading day, and so in one week and one month. The time is
        // longer than a window only where every bar counts, and not on hours with a night over midnight.
        day.longer = !hours.split || hours.masked || !every_bar;
        for (auto& open : day.opens) open.reset();
        for (auto& close : day.closes) close.reset();
        day.parted = {};
        if (day.time.holds(ms)) return &day;
        place->left = 0;
    }
    return nullptr;
}

int64_t internal::TradingCalendarScope::date_in_force(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    if (clock && clock->stands_for_ && clock->matches(tz, session)) ms = clock->stands_for_(clock->run_, ms);
    auto* const day = kept_day(ms, tz, session, true);
    const auto before = day ? std::exchange(day->asked, ms) : ms;
    if (day && day->dated.holds(ms)) return day->date;
    // A bar no day on file holds counts its session day on the trading-date
    // count: the session's shift is one constant, so its own boundaries stay.
    const auto held = held_in_force(ms, tz, session);
    const auto date = held ? *held : session_day_index(ms, tz, session) + session_trading_date_shift_days(session);
    // On a chart of days or weeks no other bar has this date.
    if (day && before < ms && floor_div(ms, kMsPerDay) - floor_div(before, kMsPerDay) < 2 && ms - before < kMsPerDay) {
        day->dated = {ms, date_settled_until(ms, held.has_value(), tz, session)};
        day->date = date;
    }
    return date;
}

int64_t internal::TradingCalendarScope::trading_day_ms(int64_t ms) const {
    if (!symbol_) return na<int64_t>();
    const auto date = held_trading_date(ms);
    return date ? calendar_boundary_ms_from_seconds(*date * kSecPerDay)
                : session_trading_day_open_ms(ms, symbol_->session, symbol_->timezone);
}

bool internal::TradingPeriod::has_dates(const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    return clock && clock->matches(tz, session)
        && (clock->daily_ || (clock->days_ && !clock->days_->empty()));
}

const NativeDayPartition* internal::TradingPeriod::charted_days(
        const std::string& tz, const std::string& session) {
    const auto* days = has_dates(tz, session) ? nullptr : active_native_day_partition();
    return days && !days->empty() && days->tz == tz && days->session == session
        && days->stamps.back() == days->last_bound ? days : nullptr;
}

// Whether the hours in force on `date` name its weekday.
static bool names_date(const native_calendar::SessionCalendar& calendar, int64_t date, const std::string& session) {
    const auto& hours = calendar.on_day(date - internal::session_trading_date_shift_days(session));
    return (hours.trading_days() & (1u << (((date + 4) % 7 + 7) % 7 + 1))) != 0;
}

// The first date behind `date` that the hours name.
static int64_t next_named_date(const native_calendar::SessionCalendar& calendar, int64_t date,
                               const std::string& session) {
    auto next = date + 1;
    while (next < date + 7 && !names_date(calendar, next, session)) ++next;
    return next;
}

bool internal::TradingPeriod::untold_date(int64_t date, const std::string& tz, const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar || names_date(*calendar, date, session)
        || !calendar->on_day(date - session_trading_date_shift_days(session)).declared_days()) return false;
    const auto* symbol = TradingCalendarScope::symbol_in_force(tz, session);
    return !symbol || listed_date(*symbol, date) != ListedDate::Session;
}

internal::TradingPeriod::ExtraDay internal::TradingPeriod::extra_day(
        int64_t date, const std::string& tz, const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar || names_date(*calendar, date, session)) return ExtraDay::none;
    if (!untold_date(date, tz, session)) return ExtraDay::apart;
    const auto* symbol = TradingCalendarScope::symbol_in_force(tz, session);
    const bool off = symbol
        && listed_date(*symbol, next_named_date(*calendar, date, session)) == ListedDate::Holiday;
    return off ? ExtraDay::apart : ExtraDay::goes_on;
}

internal::TradingPeriod::ExtraDay internal::TradingPeriod::extra_day(
        const NativeDayPartition& days, std::size_t index) {
    return extra_day(days.trade_day[index] + session_trading_date_shift_days(days.session), days.tz, days.session);
}

int64_t internal::TradingPeriod::requested_day(const NativeDayPartition& days, std::size_t index) {
    const auto day = days.trade_day[index];
    if (extra_day(days, index) != ExtraDay::goes_on) return day;
    // Its night can be that of a day off in front of it, so its stamp doesn't tell the next date.
    const auto shift = session_trading_date_shift_days(days.session);
    return next_named_date(*native_calendar::kept_calendar(days.session, days.tz), day + shift, days.session) - shift;
}

std::size_t internal::TradingPeriod::first_requested_day(const NativeDayPartition& days, std::size_t index) {
    while (index > 0 && extra_day(days, index - 1) == ExtraDay::goes_on
           && requested_day(days, index - 1) == requested_day(days, index)) --index;
    return index;
}

bool internal::TradingPeriod::has_own_bar(int64_t ms, const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    const auto* days = clock && clock->matches(tz, session) ? clock->daily_ : nullptr;
    const int held = days && !days->empty() ? native_day_partition_index(*days, ms) : -1;
    const auto* hours = held >= 0 ? native_calendar::kept_calendar(session, tz) : nullptr;
    if (!hours) return false;
    // The bar's opening tells its date. Its last row doesn't: a Friday's bar goes on over the rows of a
    // Saturday that has none.
    const auto any_day = native_calendar::hours_on_any_day(*hours, native_calendar::window_calendar_memo(*hours));
    const auto date = native_calendar::session_day_ordinal(any_day.calendar, ms, any_day.memo);
    return date && date == native_calendar::session_day_ordinal(
        any_day.calendar, days->stamps[static_cast<std::size_t>(held)], any_day.memo);
}

bool internal::TradingPeriod::left_out(int64_t ms, const std::string& tz, const std::string& session,
                                       CalendarPeriod unit, int count, WeekCount weeks, std::optional<int64_t> own) {
    const auto* clock = trading_calendar;
    const auto* const days = clock ? clock->daily_ : nullptr;
    const auto* symbol = clock && (days || own) && clock->matches(tz, session) ? clock->symbol_ : nullptr;
    if (!symbol || symbol->session_kind != "extended") return false;
    // Nearly every bar lies on the date of the one before it.
    auto* const answers = days ? clock->kept_answers() : nullptr;
    if (answers && answers->filed.holds(ms)) return false;
    const int held = days ? native_day_partition_index(*days, ms) : -1;
    if (days && held < 0) return false;
    const int64_t opens = days ? days->stamps[static_cast<std::size_t>(held)] : *own;
    const int64_t filed = days ? days->trade_day[static_cast<std::size_t>(held)]
                               : session_trading_day_index(opens, tz, session);
    const auto date = session_trading_day_index(ms, tz, session);
    if (date <= filed) {
        // One window of the hours lies on one date.
        std::pair<int64_t, int64_t> window{ms, ms};
        const auto* hours = answers ? native_calendar::kept_calendar(session, tz) : nullptr;
        if (hours && native_calendar::in_session(*hours, ms, native_calendar::window_calendar_memo(*hours), &window))
            answers->filed = {std::max(window.first, opens),
                              std::min(window.second, native_day_partition_until(*days, ms))};
        return false;
    }
    const auto shift = session_trading_date_shift_days(session);
    // Over a night an official bar can join dates. Then only the regular hours tell a date without a bar.
    // Several days are made of the rows, not of official bars, and only these hours keep a row out of them.
    const bool of_rows = unit < CalendarPeriod::WEEK && count > 1;
    if ((shift || of_rows) && symbol->regular_hours.empty()) return false;
    // Trading on a day off counts for a later date. If the held bar is of an earlier one, that date has none.
    const auto day = TradingCalendarScope::corrected_day(ms, tz, session);
    if (day && (of_rows || !day->carried || day->date <= filed + shift)) return false;
    // A listed day can join dates, too. Its official bar opens behind the end of the listed day before.
    if (const auto* const listed = clock->days_ ? dated_session(*clock->days_, ms) : nullptr) {
        const auto from = listed == clock->days_->begin() ? listed->first : listed[-1].second;
        if (from <= opens) return false;
    }
    if (unit < CalendarPeriod::WEEK) return true;
    return joined_period(filed + shift, unit, count, weeks).first
        != joined_period(day ? day->date : date + shift, unit, count, weeks).first;
}

std::optional<int64_t> internal::TradingPeriod::on_file(int64_t open, const std::string& tz,
                                                        const std::string& session) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->matches(tz, session)) return std::nullopt;
    // For a date without a bar a daily feed answers with the day before it. A date that the
    // hours leave out can still be on file: then the opening is that day's own.
    const auto rows = TradingDays::at(open, tz, session, clock->daily_, clock->days_);
    if (!rows) return std::nullopt;
    const auto stamp = rows->stamp_at(rows->index);
    const bool held = stamp == open
        || rows->date_at(rows->index, tz, session) >= recurring_date(open, tz, session);
    return held ? std::optional<int64_t>(stamp) : std::nullopt;
}

std::optional<internal::TradingPeriod> internal::TradingPeriod::at(
        int64_t ms, const std::string& tz, const std::string& session,
        CalendarPeriod unit, int count) {
    return at(ms, tz, session, unit, count, nullptr);
}

std::optional<internal::TradingPeriod> internal::TradingPeriod::around(
        int64_t ms, const std::string& tz, const std::string& session,
        CalendarPeriod unit, int count) {
    const auto held = at(ms, tz, session, unit, count);
    const auto* clock = trading_calendar;
    if (unit < CalendarPeriod::WEEK || !clock || !clock->days_ || !clock->matches(tz, session)
        || (held && (clock->days_->empty() || TradingDays::at(ms, tz, session, clock->daily_, clock->days_))))
        return held;
    // No day on file holds the bar. The usual hours tell the period, the listed day behind or before the bar
    // the rest. On hours with a night apart from the day the calendar has an answer of its own: there only a
    // listed day before the bar knows more, as where the list ends inside a week that it opened later.
    const auto first = joined_period(session_period_key(ms, tz, session, unit), unit, count).first;
    const auto of_day = [&](int64_t open) {
        const auto listed = at(open, tz, session, unit, count);
        return listed && listed->first_date == first ? listed : std::nullopt;
    };
    const auto& days = *clock->days_;
    const auto next = std::upper_bound(days.begin(), days.end(), ms,
        [](int64_t t, const auto& day) { return t < day.first; });
    if (!held && next != days.end())
        if (const auto listed = of_day(next->first)) return listed;
    const auto before = next != days.begin() ? of_day((next - 1)->first) : std::nullopt;
    return before ? before : held;
}

bool internal::TradingPeriod::on_list(int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const days = TradingCalendarScope::symbol_in_force(tz, session)
        ? TradingCalendarScope::days_in_force() : nullptr;
    return !days || days->empty() || dated_session(*days, ms);
}

int64_t internal::TradingPeriod::shared_until(int64_t ms, const std::string& tz, const std::string& session,
                                              CalendarPeriod unit, int count) {
    if (unit < CalendarPeriod::WEEK || !on_list(ms, tz, session)) return ms;
    const auto quiet = TradingCalendarScope::quiet_around(ms, tz, session);
    const auto day = TradingCalendarScope::usual_day(ms, tz, session);
    if (!quiet.holds(ms) || !day || !day->trades) return ms;
    const auto until = [&](int64_t close) { return std::max(ms, std::min(quiet.until, close)); };
    const auto* clock = trading_calendar;
    const bool same_clock = clock && clock->matches(tz, session);
    if (const auto rows = TradingDays::at(ms, tz, session, same_clock ? clock->daily_ : nullptr,
                                          same_clock ? clock->days_ : nullptr)) {
        // The dates of one source are ordered. Go on in growing steps, then in shrinking ones.
        const auto end = rows->section_end(rows->index);
        const auto first_of = [&](std::size_t n) {
            return joined_period(rows->date_at(n, tz, session), unit, count).first;
        };
        const auto first = first_of(rows->index);
        auto last = rows->index;
        std::size_t step = 1;
        const auto holds = [&](std::size_t n) { return n < end && first_of(n) == first; };
        for (; holds(last + step); step *= 2) last += step;
        for (; step; step /= 2)
            if (holds(last + step)) last += step;
        return until(rows->close_at(last));
    }
    const auto date = recurring_date(ms, tz, session);
    for (auto last = joined_period(date, unit, count).last; last >= date; --last)
        if (const auto bar = recurring_day(last, tz, session); bar.traded) return until(bar.close_ms);
    return ms;
}

std::optional<internal::TradingPeriod> internal::TradingPeriod::at(
        int64_t ms, const std::string& tz, const std::string& session,
        CalendarPeriod unit, int count, const TradingSessions* dates, WeekCount weeks) {
    if (unit < CalendarPeriod::WEEK) return std::nullopt;
    // The first date of the period that holds `date`.
    const auto first_of = [&](int64_t date) { return joined_period(date, unit, count, weeks).first; };
    const auto lower = [](std::size_t lo, std::size_t hi, const auto& before) {
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if (before(mid)) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    };
    const auto* clock = trading_calendar;
    const bool same_clock = clock && clock->matches(tz, session);
    const auto opened = [&](int64_t first_date, int64_t open) {
        return TradingCalendarScope::early_period_open(ms, first_date, open, tz, session);
    };
    const auto rows = TradingDays::at(ms, tz, session, same_clock ? clock->daily_ : nullptr,
                                      same_clock ? clock->days_ : dates);
    // The chart's own bars show no end of the period in which they stop. That one
    // follows from the hours.
    const auto* charted = dates ? nullptr : charted_days(tz, session);
    std::optional<TradingPeriod> seen;
    int64_t shown_close = 0;  // of the last day that these bars show in it
    if (rows) {
        const auto group = [&](std::size_t n) { return first_of(rows->date_at(n, tz, session)); };
        const int64_t current = group(rows->index);
        // The first row from `lo` to `hi` that isn't `before` the date. On a list the closes nearly tell its place, and
        // turning one into a date asks the zone's clock. So there only the rows around that place are asked.
        const auto from_date = [&](std::size_t lo, std::size_t hi, int64_t date, const auto& before) {
            if (lo == hi || rows->in_feed(lo)) return lower(lo, hi, before);
            auto at = rows->closes_behind(lo, hi, date * kMsPerDay);
            while (at < hi && before(at)) ++at;
            while (at > lo && !before(at - 1)) --at;
            return at;
        };
        // Dates are ordered within each source. Join adjacent parts only
        // while their trading dates are in the same period.
        auto begin = rows->index;
        while (begin > 0 && group(begin - 1) == current) {
            const auto start = rows->section_start(begin - 1);
            begin = from_date(start, begin - 1, current, [&](std::size_t n) { return group(n) < current; });
            if (begin > start) break;
        }
        auto next = rows->index + 1;
        while (next < rows->size() && group(next) == current) {
            const auto end = rows->section_end(next);
            next = from_date(next + 1, end, joined_period(current, unit, count, weeks).last + 1,
                             [&](std::size_t n) { return group(n) == current; });
            if (next < end) break;
        }
        TradingPeriod result{current, rows->stamp_at(begin), std::nullopt, std::nullopt};
        if (begin == 0 && rows->in_feed(begin)) {
            const auto& p = *rows->partition;
            result.open = TradingCalendarScope::evening_open(
                ms, unit == CalendarPeriod::WEEK ? p.week_open[0] : p.month_open[0], tz, session);
            // The feed can begin after the period's first week or month.
            if (current < joined_period(rows->date_at(begin, tz, session), unit, 1).first)
                result.open = opening_from(current, tz, session, unit);
            // Its first date can be one without trading, as a Sunday. Then the next one that trades
            // opens it, with the feed's first day at the latest.
            result.open = std::min(p.stamps.front(), first_session_open_ms(result.open, unit, tz, session));
        }
        if (const auto early = opened(result.first_date, result.open); early != result.open) {
            // The evening ahead of a day off can open a day of these bars itself, such as a Saturday
            // that trades. It is of that day's period then.
            const int own = rows->partition ? native_day_partition_index(*rows->partition, early) : -1;
            const auto place = rows->prefix + static_cast<std::size_t>(std::max(own, 0));
            if (own < 0 || rows->stamp_at(place) != early || group(place) == current) result.open = early;
        }
        if (next < rows->size()) {
            result.last_close = rows->close_at(next - 1);
            result.next_open = rows->stamp_at(next);
        }
        if (result.next_open || !charted) return result;
        seen = result;
        shown_close = rows->close_at(next - 1);
    }

    // Parts before and behind a break can make one trading day over a night.
    // The calendar names that day, and the week or the month in which it counts.
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar || !(charted || native_calendar::splits_overnight(native_calendar::schedule_at(*calendar, ms))))
        return seen;
    // Other hours read in between can end the loan of the calendar: ask for it again.
    const auto period_of = [&](native_calendar::TimeframeUnit frame, int n, int64_t date) {
        const auto& hours = *native_calendar::kept_calendar(session, tz);
        return native_calendar::period_of_day(hours, frame, n, date, weeks,
                                              native_calendar::window_calendar_memo(hours));
    };
    // The usual hours open the period at `usual`, on the evening that `ms` knows to trade. Its first dates can
    // have hours of their own that begin ahead of it. All rows of the period have to see the same opening.
    const auto opened_by_hours = [&](int64_t first_date, int64_t usual) {
        auto open = opened(first_date, TradingCalendarScope::evening_open(ms, usual, tz, session));
        if (!TradingCalendarScope::corrects_days(tz, session)) return open;
        const auto trades = recurring_date(usual, tz, session);
        for (auto date = first_date; date <= trades; ++date) {
            const auto own = TradingCalendarScope::corrected_day(ms, tz, session, date);
            if (own && !own->carried) open = std::min(open, own->bounds.open);
        }
        return open;
    };
    auto period = period_of(unit == CalendarPeriod::WEEK ? native_calendar::TimeframeUnit::Week
                                                         : native_calendar::TimeframeUnit::Month, count,
        seen ? rows->date_at(rows->index, tz, session)
             : floor_div(session_trading_day_open_ms(ms, session, tz), kMsPerDay));
    if (!period) return seen;
    if (!charted) {
        period->open = opened_by_hours(period->first_date, period->open);
        if (period->next_open) period->next_open = TradingCalendarScope::behind_own_dates(
            std::numeric_limits<int64_t>::max(), *period->next_open, tz, session);
        return period;
    }

    // The period in which the chart's bars stop goes on after them.
    if (!seen && ms >= charted->last_bound) {
        const auto begun = at(charted->last_bound - 1, tz, session, unit, count, dates, weeks);
        if (begun && begun->first_date == period->first_date) return begun;
    }
    // No bar shows yet whether the first date of a period trades. The run's list can
    // name it as off: then the next date that trades opens the period.
    const auto first_open = [&](int64_t open) {
        const auto date = recurring_date(open, tz, session);
        const auto day = TradingCalendarScope::corrected_day(ms, tz, session, date);
        const auto moved = day && day->date != date
            ? period_of(native_calendar::TimeframeUnit::Day, 1, day->date) : std::nullopt;
        return moved ? moved->open : open;
    };
    period->open = seen ? seen->open : opened_by_hours(period->first_date, first_open(period->open));
    // The next one opens on the evening that the bars have shown to trade so far.
    period->next_open = TradingCalendarScope::evening_open(
        std::numeric_limits<int64_t>::max(), first_open(*period->next_open), tz, session);
    // They can also show a day of the period behind the last one that the hours name, as a Saturday.
    // Then the period lasts to the end of that day.
    if (seen && period->last_close && *period->last_close < shown_close) {
        period->last_close = shown_close;
        period->next_open = std::max(*period->next_open, charted->last_bound);
    }
    return period;
}

std::uint64_t detail::session_argument_bytes() noexcept {
    // The rows of the lists lie in a store; the list objects do not.
    constexpr auto days = ArgCache::kDays * (2 * sizeof(DayWindows) + sizeof(Occurrences));
    return growing_slots(ArgCache::kEntries) * sizeof(std::unique_ptr<ArgCache>)
        + ArgCache::kEntries * (sizeof(ArgCache) + days) + sizeof(KeptQuestions) + sizeof(KeptDays);
}

} // namespace pineforge
