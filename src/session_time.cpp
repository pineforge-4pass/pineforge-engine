#include <pineforge/session_time.hpp>
#include "bar_of_date.hpp"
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
#include "trading_day.hpp"
#include "trading_day_of_row.hpp"
#include "trading_on_date.hpp"
#include <algorithm>
#include <array>
#include <bitset>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <numeric>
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
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::clocks_read_for_test;
#endif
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

// The zone in which a script asks for a date or a clock. A question about the bar's own stamp is noted for the host
// (ClockQuestion). One in UTC about a midnight of UTC is not: such a stamp names a trading day, and that date is right.
const std::string& asked_zone(int64_t stamp, const std::string& tz, const char* function) {
    const auto& zone = tz_util::resolve_script_timezone(tz, function);
    auto& question = internal::tl_clock_question;
    if (stamp == question.stamp && (stamp % kMsPerDay != 0 || !utc_zone(zone))) question.asked = true;
    return zone;
}
}  // namespace

namespace internal {

thread_local ClockQuestion tl_clock_question;

}  // namespace internal

// Pine time/date extraction — value-identical to the codegen's former inline
// setenv+tzset lambda (pineforge-codegen tables.py TIME_FIELD_EXPRS) but
// churn-free. hour()/minute()/... route through these instead of open-coding it.
int local_hour(int64_t bar_ms, const std::string& tz) {
    return clock_fields(bar_ms, asked_zone(bar_ms, tz, "hour")).hour;
}
int local_minute(int64_t bar_ms, const std::string& tz) {
    return clock_fields(bar_ms, asked_zone(bar_ms, tz, "minute")).minute;
}
int local_second(int64_t bar_ms, const std::string& tz) {
    return clock_fields(bar_ms, asked_zone(bar_ms, tz, "second")).second;
}
int local_dayofmonth(int64_t bar_ms, const std::string& tz) {
    struct tm t;
    decompose_ms_local(bar_ms, asked_zone(bar_ms, tz, "dayofmonth"), t);
    return t.tm_mday;
}
int local_dayofweek(int64_t bar_ms, const std::string& tz) {
    return clock_fields(bar_ms, asked_zone(bar_ms, tz, "dayofweek")).weekday + 1;
}
int local_month(int64_t bar_ms, const std::string& tz) {
    struct tm t;
    decompose_ms_local(bar_ms, asked_zone(bar_ms, tz, "month"), t);
    return t.tm_mon + 1;
}
int local_year(int64_t bar_ms, const std::string& tz) {
    struct tm t;
    decompose_ms_local(bar_ms, asked_zone(bar_ms, tz, "year"), t);
    return t.tm_year + 1900;
}
int local_weekofyear(int64_t bar_ms, const std::string& tz) {
    struct tm t;
    decompose_ms_local(bar_ms, asked_zone(bar_ms, tz, "weekofyear"), t);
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
        // hours don't follow the dates that the run lists. The hours of one
        // entry don't say its date, which a day whose parts meet needs.
        const auto& hours = entry && entry->parts_meet ? session : cache.session;
        const internal::TradingCalendarScope text(nullptr, nullptr, nullptr);
        open_ms = session_intraday_bucket_open_ms(bar_ms, tf_ms / 1000, tz, hours);
        close_ms = session_intraday_bucket_end_ms(bar_ms, tf_ms / 1000, tz, hours);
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

namespace {
int64_t recurring_date(int64_t ms, const std::string& tz, const std::string& session);
ArgDayBar recurring_day(int64_t date, const std::string& tz, const std::string& session);
int64_t open_behind_own_dates(int64_t open, int64_t day, const std::string& tz, const std::string& session,
                              const SymInfo& symbol);
internal::TradingCalendarScope told_alone(const SymInfo& symbol, const internal::TradingSessions* days);

// A part written ahead of an earlier one lies on the date before, as the night of 1900-0745,0830-1320 does. Such a day
// has nothing early or late. But where no part crosses midnight, as in 1300-1600,0930-1200, both go by the clock, in
// whatever order the parts are written. This gives such a text with the parts of each entry in order, and nothing for
// any other text.
std::string parts_by_clock(const std::string& session) {
    std::string by_clock = session;
    for (std::size_t from = 0, to = 0; from < session.size(); from = to + 1) {
        to = std::min(session.find_first_of("|#/", from), session.size());
        if (session.find('-', from) >= to) continue;  // the date of an entry, or one without hours
        const auto end = std::min(session.find(':', from), to);
        std::vector<std::string> parts;
        for (auto at = from; at < end; at += 10) {
            const auto part = session.substr(at, 9);
            const bool within_a_date = part.size() == 9 && part[4] == '-'
                && part.find_first_not_of("0123456789-") == std::string::npos
                && (part.compare(0, 4, part, 5, 4) < 0 || part.compare(5, 4, "0000") == 0);
            if (!within_a_date || (at + 9 != end && session[at + 9] != ',' && session[at + 9] != 'U')) return {};
            parts.push_back(part);
        }
        std::sort(parts.begin(), parts.end());
        for (std::size_t i = 0; i < parts.size(); ++i) by_clock.replace(from + 10 * i, 9, parts[i]);
    }
    return by_clock == session ? std::string() : by_clock;
}

// A bar of a day or longer is a regular one, and only a date with a market has something beside it. A text of one
// window that names no days has one on every date.
std::optional<internal::TradingOnDate> beside_hours(const std::string& session, const std::string& tz, int64_t bar_ms,
                                                    const std::string& chart_tf, const std::string& extended_hours) {
    const std::string& zone = tz_util::resolve_script_timezone(tz, "time");
    if (tf_is_daily_or_higher(chart_tf)) return std::nullopt;
    const std::string& extended = extended_hours.empty() ? internal::usual_extended_hours : extended_hours;
    auto date = internal::trading_on_date(bar_ms, zone, session, extended);
    if (!date) {
        // Every bar asks, and mostly for the same text. So its order is worked out once.
        thread_local std::string asked, ordered;
        if (asked != session) {
            asked.clear();
            ordered = parts_by_clock(session);
            asked = session;
        }
        if (!ordered.empty()) date = internal::trading_on_date(bar_ms, zone, ordered, extended);
    }
    if (date && !date->trades && !session_in_market(session, zone, date->day.opens)) date.reset();
    return date;
}
} // namespace

bool session_in_premarket(const std::string& session,
                              const std::string& tz,
                              int64_t bar_ms,
                              const std::string& chart_tf,
                              const std::string& extended_hours) {
    const auto date = beside_hours(session, tz, bar_ms, chart_tf, extended_hours);
    return date && date->early(bar_ms);
}

bool session_in_postmarket(const std::string& session,
                               const std::string& tz,
                               int64_t bar_ms,
                               const std::string& chart_tf,
                               const std::string& extended_hours) {
    const auto date = beside_hours(session, tz, bar_ms, chart_tf, extended_hours);
    return date && date->late(bar_ms);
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
// A timezone beside an empty session is another call: there TradingView reads
// the symbol's usual hours in that zone, as if the call had written them. The
// seven-argument forms take their text from hours_beside_zone first, and only
// where that gives none does such a call come here with an empty session. The
// other forms don't know these hours and read the zone's own calendar.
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

// Hours in a call know neither the symbol's holidays nor its early closes. As recorded on TradingView for a share on a
// day that closes at 13:00: time_close("1D", "", syminfo.timezone) is 16:00 there. On a coin time_close("2W") and
// time_close("2M") with New York for the zone are midnight in New York.
std::optional<std::string> internal::hours_beside_zone(const std::string& session, const std::string& tz,
                                                       const std::string& symbol_hours) {
    if (!session.empty() || tz.empty() || symbol_hours.empty()) return std::nullopt;
    // With a night apart in front of the day Friday's evening can count for Monday. The symbol's hours say so, and a
    // text in a call can't. Nothing is recorded of them, so they stay on the symbol's clock.
    const auto* const whole = arg_calendar(symbol_hours, argument_utc());
    if (!whole || native_calendar::has_split_night(*whole)) return std::nullopt;
    // Hours that change from a date on have several parts, and each one names its own days.
    constexpr std::size_t date_length = 10;  // "#20251128/"
    std::string text;
    for (std::size_t from = 0;;) {
        const auto end = symbol_hours.find_first_of("#|", from);
        const auto part = symbol_hours.substr(from, end - from);
        text += part;
        // Several windows mean Monday to Friday in a call, too.
        const auto* const hours = arg_calendar(part, argument_utc());
        if (hours && !hours->declared_days() && hours->windows().size() == 1
            && hours->trading_days() == native_calendar::SessionCalendar::weekdays())
            text += ":23456";
        if (end == std::string::npos) return text;
        from = end + (symbol_hours[end] == '#' ? date_length : 1);
        text.append(symbol_hours, end, from - end);
    }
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
// 1500-0500,0845-1345. Null for others and for hours by date.
static const native_calendar::SessionCalendar* night_ahead(const std::string& tz, const std::string& session) {
    const auto* hours = native_calendar::kept_calendar(session, tz);
    return hours && !hours->dated() && native_calendar::splits_overnight(*hours)
        && native_calendar::first_day_part(*hours) ? hours : nullptr;
}

std::optional<int64_t> internal::night_opening(int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const hours = night_ahead(tz, session);
    if (!hours) return std::nullopt;
    const auto any_day = native_calendar::hours_on_any_day(*hours, native_calendar::window_calendar_memo(*hours));
    const auto day = native_calendar::session_day_at(any_day.calendar, ms, any_day.memo);
    if (!day || !day->in_session_at(ms)) return std::nullopt;
    const int day_opens = native_calendar::first_day_part(*hours)->start_minutes();
    return ms < wall_minute_ms(day->ordinal * 1440 + day_opens, tz) ? std::optional(day->origin_ms) : std::nullopt;
}

// The night in front of the days off that lie ahead of the trading day `date` on such hours: on the
// evening of the date before the first of them, also if only hours of its own let that date trade
// (open_behind_own_dates). It opens `date` if a row shows that it trades. Without one the usual hours
// do, on the evening right before `date`, though nobody trades then. Recorded on TradingView.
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

// In a file that stamps each day where the one before it closes a bar at the close of a day off is that of the date
// behind it, also of one that the hours leave out, such as a Saturday: the bar shows that it trades. The lists go on
// there with the next date that they know. This is where the session of that date opens: by the clock, whether or not
// the hours name the date. None if it is off, too, or beside a list of all trading days, which says what trades.
static std::optional<int64_t> opening_behind_day_off(int64_t close, const std::string& tz,
                                                     const std::string& session) {
    using Days = internal::TradingCalendarScope;
    const auto* const listed = Days::symbol_in_force(tz, session) ? Days::days_in_force() : nullptr;
    if (listed && !listed->empty()) return std::nullopt;
    const auto off = Days::corrected_day(close, tz, session);
    if (!off || !off->carried) return std::nullopt;
    const auto next = [&] {
        const Days usual(nullptr, nullptr, nullptr);
        return session_covered_instant_ms(close, tz, session);
    }();
    const auto own = Days::corrected_day(next, tz, session);
    if (own && own->carried) return std::nullopt;
    return own ? own->bounds.open : next;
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
    auto inside = session_covered_instant_ms(closing ? before : label, tz, session);
    const auto date = date_by_label(label, tz);
    // With a night apart from the day a Saturday goes on into the Monday.
    if (stamps == internal::RowStamps::close_before && !date && inside > label && !night_ahead(tz, session))
        inside = opening_behind_day_off(label, tz, session).value_or(inside);
    if (date && internal::session_period_key(inside, tz, session, day) < *date
        && session_period_open_ms(label, tz, session, day) != label)
        return {session_covered_instant_ms(session_period_close_ms(inside, tz, session, day), tz, session), false};
    return {inside, closing};
}

// The list of all trading days of this symbol, if one is in force.
static const SessionDates* listed_days(const std::string& tz, const std::string& session) {
    using Days = internal::TradingCalendarScope;
    return Days::symbol_in_force(tz, session) ? Days::days_in_force() : nullptr;
}

// Whether a day closes at this very time, also where the next one opens there.
static bool closes_day_at(int64_t ms, const std::string& tz, const std::string& session) {
    const auto last = ms - 1;
    return session_covered_instant_ms(last, tz, session) == last
        && session_period_close_ms(last, tz, session, CalendarPeriod::DAY) == ms;
}

// The trading day with the date on which `stamp` lies by the exchange's clock, whether or not the hours name that date.
// None where the stamp is the exchange's midnight, on a date that the run was told is off, and beside hours that never
// close or name each date themselves. The hours alone tell the day. The run's lists count a Saturday's night for the
// Tuesday where the Monday behind it is off, and the midnight ahead of a short day for that day before it has opened.
static std::optional<native_calendar::NativeSessionDay> day_of_its_date(int64_t stamp, const std::string& tz,
                                                                       const std::string& session) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || hours->all_day() || native_calendar::names_each_date(*hours)) return std::nullopt;
    const auto date = session_close_date(stamp + 1, tz);
    const auto midnight = wall_minute_ms(date * 1440, tz);
    const auto* const symbol = internal::TradingCalendarScope::symbol_in_force(tz, session);
    if (stamp == midnight || (symbol && listed_date(*symbol, date) == ListedDate::Holiday)) return std::nullopt;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const auto any_day = native_calendar::hours_on_any_day(*hours, native_calendar::window_calendar_memo(*hours));
    // A day that opens on the evening before has opened by midnight, any other one opens next.
    auto day = native_calendar::session_day_at(any_day.calendar, midnight, any_day.memo);
    if (day && day->ordinal < date)
        day = native_calendar::session_day_at(any_day.calendar, day->next_origin_ms, any_day.memo);
    return day && day->ordinal == date && !day->spans.empty() ? day : std::nullopt;
}

int64_t internal::close_behind_which(int64_t stamp, const std::string& tz, const std::string& session) {
    const auto day = date_by_label(stamp, tz) ? std::nullopt : day_of_its_date(stamp, tz, session);
    return day && stamp < day->next_origin_ms ? std::min(stamp, day->spans.back().second) : stamp;
}

std::optional<int64_t> internal::TradingPeriod::opening_of_ended(
        int64_t stamp, CalendarPeriod unit, const std::string& tz, const std::string& session,
        const SessionDates* listed, int count) {
    if (date_by_label(stamp, tz) && !closes_day_at(stamp, tz, session)) return std::nullopt;
    const auto last = close_behind_which(stamp, tz, session) - 1;
    const auto day = [&]() -> std::optional<int64_t> {
        if (const auto* const own = listed ? dated_session(*listed, last) : nullptr) return own->first;
        const auto by_hours = [&]() -> std::optional<int64_t> {
            const TradingCalendarScope usual(nullptr, nullptr, nullptr);
            if (session_covered_instant_ms(last, tz, session) != last) return std::nullopt;
            return session_period_open_ms(last, tz, session, CalendarPeriod::DAY);
        };
        const auto own = TradingCalendarScope::corrected_day(last, tz, session);
        // With a night apart from the day a Saturday that has hours of its own takes the evening on which the usual
        // hours open the Monday behind it. That one opens behind the Saturday then.
        if (!own || own->carried) {
            const auto opens = by_hours();
            return opens ? std::optional<int64_t>(TradingCalendarScope::behind_own_dates(
                last, *opens, tz, session, recurring_date(last, tz, session))) : opens;
        }
        // A file can have the usual close as its stamp also on a date that ends early.
        const bool ends = own->bounds.open <= last && (last < own->bounds.close || by_hours());
        return ends ? std::optional<int64_t>(own->bounds.open) : std::nullopt;
    }();
    if (!day || unit < CalendarPeriod::WEEK) return day;
    if (const auto own = listed ? at(*day, tz, session, unit, count, listed) : std::nullopt) return own->open;
    static const std::string week = "W", month = "M", minute = "1", none;
    const auto& single = unit == CalendarPeriod::WEEK ? week : month;
    return timeframe_time(*day, count > 1 ? std::to_string(count) + single : single, none, none, minute, tz, session);
}

int64_t internal::TradingPeriod::labelled(int64_t label, CalendarPeriod unit, const std::string& tz,
                                          const std::string& session, RowStamps stamps) {
    constexpr auto day = CalendarPeriod::DAY;
    if (stamps == RowStamps::last_close) {
        const auto closes = next_close(label, tz, session);
        return labelled(closes.value_or(label), unit, tz, session, closes ? RowStamps::own_close : RowStamps::plain);
    }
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
        // In a file that stamps each day where the one before it closes, the stamp stands for the session behind it.
        const bool ahead = stamps == RowStamps::close_before && !date;
        if (!ahead && at(label, tz, session, CalendarPeriod::WEEK) && !(date && on_file_for() < *date)) return label;
        const auto inside = labelled_session(label, tz, session, stamps).inside;
        // Between two sessions it stands for the next one also at a time of day of the hours, on a date that they
        // leave out, as a Sunday.
        if (ahead && unit < CalendarPeriod::WEEK && inside == label && !session_trades_at(session, tz, label)) {
            const auto opens = first_traded_day_stamp_ms(session_period_open_ms(label, tz, session, day), tz, session);
            if (opens > label) return opens;
        }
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

// The day of `date` on a list of all trading days, if it is there.
static const SessionDates::value_type* day_on_list(const SessionDates& days, int64_t date, const std::string& tz,
                                                   const std::string& session) {
    const auto* const day = std::upper_bound(days.begin(), days.end(), wall_minute_ms(date * 1440, tz),
        [](int64_t ms, const auto& listed) { return ms < listed.second; });
    return day != days.end() && internal::session_trading_date(day->second, tz, session) == date ? day : nullptr;
}

// The same on the one in force, if there is one.
static const SessionDates::value_type* day_on_list(int64_t date, const std::string& tz, const std::string& session) {
    const auto* const days = listed_days(tz, session);
    return days ? day_on_list(*days, date, tz, session) : nullptr;
}

// When the usual hours open again behind a pause of theirs that ends on the date of this instant. None at the close ahead
// of the pause, and where the run knows of trading at that very time.
static std::optional<int64_t> opening_behind_pause(int64_t ms, const std::string& tz, const std::string& session) {
    if (session_covered_instant_ms(ms, tz, session) == ms) return std::nullopt;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const auto opens = session_covered_instant_ms(ms, tz, session);
    const bool paused = ms < opens && session_covered_instant_ms(ms - 1, tz, session) == opens;
    return paused && session_close_date(opens + 1, tz) == session_close_date(ms + 1, tz) ? std::optional(opens)
                                                                                         : std::nullopt;
}

int64_t internal::TradingPeriod::row_instant(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                             const std::string& session, RowStamps stamps) {
    // A stamp that carries only a date can lie in the night that the hours put ahead of the day. By the list
    // the day can open behind it all the same, with its day part: then that night doesn't trade.
    if (const auto date = night_ahead(tz, session) ? date_by_label(stamp, tz) : std::nullopt) {
        const auto* const listed = day_on_list(*date, tz, session);
        if (listed && stamp < listed->first) return listed->first;
    }
    // So can a date with hours of its own.
    if (const auto date = stamps == RowStamps::plain && TradingCalendarScope::corrects_days(tz, session)
            ? date_by_label(stamp, tz) : std::nullopt) {
        const auto own = TradingCalendarScope::corrected_day(stamp, tz, session, *date);
        if (own && !own->carried && stamp < own->bounds.open) return own->bounds.open;
    }
    // An evening that opens at 17:00 today can have opened at 16:30 when the bar was made. That stamp lies in a pause of
    // the hours, and counts from where such an evening opens today.
    const auto opens = stamps == RowStamps::plain && !date_by_label(stamp, tz)
        ? opening_behind_pause(stamp, tz, session) : std::nullopt;
    const auto instant = labelled(opens.value_or(stamp), unit, tz, session, stamps);
    return stamps == RowStamps::own_close ? instant : std::max(stamp, instant);
}

int64_t internal::TradingPeriod::with_next_session(int64_t stamp, int64_t instant, const std::string& tz,
                                                   const std::string& session, const SessionDates* listed,
                                                   bool laid) {
    // At another time of day only a market that opens on the evening before its date has the next session so near.
    const bool evening = session_trading_date_shift_days(session) != 0;
    if (!only_a_date(stamp, tz) && !evening) return instant;
    const auto* const days = listed && !listed->empty() ? listed : listed_days(tz, session);
    // A date on the list trades itself.
    if (days && dated_session(*days, stamp)) return instant;
    const auto next = [&] {
        // The list can leave out the date for which the hours count the stamp, as that of a Monday off. Or it opens
        // this date later than they do: a Monday on Sunday's evening instead of Friday's. In front of the whole list
        // a date off isn't known. There it is that second case, or nothing trades by the usual hours either up to the
        // first listed session. The session goes on behind such a day. One that is stamped ahead of its opening and
        // holds all of it isn't short, nor is one that is stamped at the close of a listed day.
        if (evening && days) {
            const auto* const behind = std::upper_bound(days->begin(), days->end(), stamp,
                [](int64_t ms, const auto& day) { return ms < day.first; });
            const auto next_on_list = [&] {
                if (behind != days->begin()) return behind[-1].second < stamp;
                const auto first_date = session_trading_date(behind->second, tz, session);
                if (first_date == recurring_date(stamp, tz, session)) return true;
                const TradingCalendarScope usual(nullptr, nullptr, nullptr);
                const NativeDayPartitionScope by_hours(nullptr);
                return session_covered_instant_ms(stamp, tz, session) >= behind->first;
            };
            if (behind != days->end() && stamp + kMsPerDay < behind->second && next_on_list()) return behind->first;
        }
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const NativeDayPartitionScope by_hours(nullptr);
        return day_edge(native_calendar::DayEdge::NextSession, stamp, tz, session, [&] {
            const auto own = session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY);
            // The file can cut its days where the market opens. On the Sunday on which the clocks go forward the market
            // opens an hour ahead of the cut, and the stamp of that day is still an opening by the hours.
            const auto opens = own == stamp && !evening ? own : first_traded_day_stamp_ms(own, tz, session);
            return own < opens ? opens : stamp;
        });
    }();
    const auto reach = [&]() -> int64_t {
        if (!laid) return kMsPerDay - 1;
        // From one evening to the next it is an hour more where the clocks go back. With a night apart from the day the
        // hours open a Monday on Friday's evening, and there lie the days of all dates up to this Monday.
        const int64_t evening_to_evening = kMsPerDay + detail_clock::kMsPerHour;
        if (!night_ahead(tz, session)) return evening_to_evening;
        const auto date_ends = wall_minute_ms((recurring_date(stamp, tz, session) + 1) * 1440, tz);
        return std::max(evening_to_evening, date_ends - stamp);
    };
    if (next <= stamp || next - stamp > reach()) return instant;
    // The run can say that the date of the stamp trades itself.
    const auto told = TradingCalendarScope::corrected_day(stamp, tz, session);
    return told && !told->carried ? instant : std::max(instant, next);
}

// The date for which the trading at `ms` counts, where the hours alone give it `date`. An evening counts for the next
// date that trades, also for one behind days off.
static int64_t date_behind_evening(int64_t ms, int64_t date, const std::string& tz, const std::string& session) {
    if (ms >= wall_minute_ms(date * 1440, tz)) return date;
    const auto* const listed = listed_days(tz, session);
    if (const auto* const own = listed ? dated_session(*listed, ms) : nullptr)
        return internal::session_trading_date(own->second, tz, session);
    const auto told = internal::TradingCalendarScope::corrected_day(ms, tz, session);
    return told ? told->date : date;
}

int64_t internal::TradingPeriod::row_date(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                          const std::string& session, RowStamps stamps) {
    const bool plain = stamps == RowStamps::plain;
    const auto trades = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session) == ms; };
    // Midnight in UTC can be an opening, too, as at 19:00 in Chicago's summer.
    const auto named = plain ? date_by_label(stamp, tz) : std::nullopt;
    if (named && !(trades(stamp) && !trades(stamp - 1))) return *named;
    const auto instant = named ? stamp
        : row_instant(stamp, plain ? CalendarPeriod::DAY : unit, tz, session, stamps);
    const auto held = plain && instant - stamp >= kMsPerDay ? stamp : instant;
    // A bar at the last close in front of it opens behind its stamp. The week or the month that the hours have there
    // can be the one before it: the next day is off then, and nobody has told the run.
    const auto inside = stamps == RowStamps::last_close ? session_covered_instant_ms(held, tz, session) : held;
    return date_behind_evening(inside, named ? *named : recurring_date(inside, tz, session), tz, session);
}

int64_t internal::TradingPeriod::last_date(int64_t stamp, int64_t date, int64_t next, const SymInfo& symbol,
                                           RowStamps stamps, bool joins) {
    if (next - date < 2) return date;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    const bool night = night_ahead(tz, session) || (joins && session_trading_date_shift_days(session) != 0);
    const bool in_the_night = stamps == RowStamps::plain && night && !date_by_label(stamp, tz);
    if (!hours || !(in_the_night || stamps == RowStamps::last_close) || stamp >= wall_minute_ms(date * 1440, tz)
        || listed_date(symbol, date) != ListedDate::None) return date;
    for (auto day = next - 1; day > date; --day) {
        const auto weekday = ((day + 4) % 7 + 7) % 7 + 1;
        if ((hours->trading_days() & (1u << weekday)) && listed_date(symbol, day) != ListedDate::Holiday) return day;
    }
    return date;
}

int64_t internal::TradingPeriod::counting_instant(int64_t stamp, const std::string& tz, const std::string& session) {
    const auto instant = row_instant(stamp, CalendarPeriod::DAY, tz, session);
    if (instant != stamp) return instant;
    const bool closes = labelled_session(stamp, tz, session).closing;
    if (const auto* const days = TradingCalendarScope::days_in_force(); days && !days->empty()) {
        const auto next = std::upper_bound(days->begin(), days->end(), stamp,
            [](int64_t ms, const auto& day) { return ms < day.second; });
        // Between two days on the list a stamp stands for the later one where nothing trades by the usual hours, also
        // behind the close, as at 17:00 beside 1900-0745,0830-1320. So does one at the close of a date that the run
        // was told by itself to be off or to end early: no day closes there then.
        const auto between = [&] {
            const TradingCalendarScope usual(nullptr, nullptr, nullptr);
            return next != days->begin() && session_covered_instant_ms(stamp, tz, session) != stamp;
        };
        if (next != days->end() && stamp < next->first && (closes || between())) return next->first;
        // A file can stamp each day a date ahead of its close. One that closes early has its stamp inside the day in
        // front of it then, and a date later by the clock it closes itself.
        const auto a_date_later = [&] {
            const auto date = native_calendar::native_civil_days(local_year(stamp, tz), local_month(stamp, tz),
                                                                 local_dayofmonth(stamp, tz)) + 1;
            return wall_minute_ms(date * 1440 + local_hour(stamp, tz) * 60 + local_minute(stamp, tz), tz);
        };
        const bool inside = next != days->end() && next->first < stamp && next + 1 != days->end();
        if (inside && !closes && !only_a_date(stamp, tz) && a_date_later() == next[1].second)
            return next[1].first;
    }
    return closes ? session_covered_instant_ms(stamp, tz, session) : instant;
}

int64_t internal::TradingPeriod::behind_its_day(int64_t stamp, const std::string& tz, const std::string& session) {
    // At an opening no day ends. On a date with hours of its own the time before it has that date already.
    const auto before = stamp - 1;
    if (session_covered_instant_ms(before, tz, session) != before) return counting_instant(stamp, tz, session);
    return counting_instant(std::max(stamp, session_period_close_ms(before, tz, session, CalendarPeriod::DAY)),
                            tz, session);
}

std::optional<int64_t> internal::TradingPeriod::next_close(int64_t stamp, const std::string& tz,
                                                           const std::string& session, const SessionDates* listed) {
    constexpr auto day = CalendarPeriod::DAY;
    if (listed && listed->empty()) listed = nullptr;
    // Without a close between two days the next one opens at the stamp.
    const bool meets = closes_day_at(stamp, tz, session) && session_period_open_ms(stamp, tz, session, day) == stamp;
    const auto close = close_behind_which(stamp, tz, session);
    const auto closes = [&] {
        if (labelled_session(close, tz, session, RowStamps::own_close).closing) return true;
        // On a date that ends early by hours of its own, a stamp behind these stands for their close.
        const auto own = TradingCalendarScope::corrected_day(close - 1, tz, session);
        return own && !own->carried && own->bounds.close < close;
    };
    if (!opening_of_ended(stamp, day, tz, session, listed ? listed : listed_days(tz, session))
        || (!meets && !closes())) return std::nullopt;
    const SessionDates::value_type* first = nullptr;  // of a list that lies behind the stamp as a whole
    if (const auto* days = listed ? listed : TradingCalendarScope::days_in_force()) {
        const auto next = std::upper_bound(days->begin(), days->end(), stamp,
            [](int64_t ms, const auto& one) { return ms < one.second; });
        if (next != days->begin() && next != days->end()) return next->second;
        if (next != days->end()) first = next;
    }
    const auto opens = first_traded_day_stamp_ms(session_covered_instant_ms(stamp, tz, session), tz, session);
    // In front of the whole list the hours say which date comes next. The list can open this one later than they do, as
    // a Monday on Sunday's evening instead of Friday's.
    if (first && session_trading_date(first->second, tz, session) == recurring_date(opens, tz, session))
        return first->second;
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
    return open;
}

std::optional<int64_t> internal::TradingPeriod::close_of_date(int64_t stamp, const std::string& tz,
                                                              const std::string& session) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours) return std::nullopt;
    auto& memo = native_calendar::window_calendar_memo(*hours);
    const auto dates = native_calendar::names_each_date(*hours) ? native_calendar::AnyDayHours{*hours, memo}
                                                                : native_calendar::hours_on_any_day(*hours, memo);
    const auto date = date_by_label(stamp, tz);
    auto day = native_calendar::session_day_at(dates.calendar, date ? wall_minute_ms(*date * 1440, tz) : stamp,
                                               dates.memo);
    // A share's date opens behind its midnight. And between two sessions a stamp stands for the one that opens next.
    if (day && !day->spans.empty() && (date ? day->ordinal < *date : stamp > day->spans.back().second))
        day = native_calendar::session_day_at(dates.calendar, day->next_origin_ms, dates.memo);
    return day && !day->spans.empty() ? std::optional(day->spans.back().second) : std::nullopt;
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
    const bool ends = stamps == internal::RowStamps::own_close;
    auto date = ends && closes_day_at(stamp, tz, session) ? std::nullopt : date_by_label(stamp, tz);
    if (!date) {
        const auto inside = ends ? stamp - 1 : stamp;
        const auto* const day = ends_behind(inside);
        if (day != listed.end() && (day->first <= inside || (!ends && day != listed.begin()))) return day->first;
        // The hours say whose the stamp is in front of the list, and on a date that the list ends early. At the close
        // before it stands for the date behind it, also for a Saturday whose night is Monday's by the hours.
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const auto at = ends ? inside : session_covered_instant_ms(inside, tz, session);
        date = stamps != internal::RowStamps::close_before ? recurring_date(at, tz, session)
            : internal::session_trading_day_index(at, tz, session) + internal::session_trading_date_shift_days(session);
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
    if (stamps == RowStamps::last_close) {
        const auto closes = TradingPeriod::next_close(stamp, tz, session, listed);
        return dated_opening(closes.value_or(stamp), unit, tz, session, listed,
                             closes ? RowStamps::own_close : RowStamps::plain, counted);
    }
    if (counted && listed && !listed->empty() && unit == CalendarPeriod::DAY)
        if (const auto opens = opening_on_list(stamp, *listed, tz, session, stamps)) return *opens;
    const auto opened = stamps == RowStamps::own_close
        ? TradingPeriod::opening_of_ended(stamp, unit, tz, session, listed) : std::nullopt;
    return opened ? *opened : TradingPeriod::row_opening(stamp, unit, tz, session, stamps);
}

int64_t internal::joined_opening(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                 const std::string& session, const SessionDates* listed, RowStamps stamps,
                                 bool counted) {
    // A Saturday on the list keeps its own opening, by several entries as by one (labelled).
    if (listed && unit == CalendarPeriod::DAY && stamps == RowStamps::plain
        && opens_as_usual(stamp, tz, session, *listed)) return stamp;
    const auto opens = dated_opening(stamp, unit, tz, session, listed, stamps, counted);
    const auto date = listed && !listed->empty() ? date_by_label(stamp, tz) : std::nullopt;
    const auto first = date ? opening_on_list(stamp, *listed, tz, session, stamps) : std::nullopt;
    const auto* const day = first ? dated_session(*listed, *first) : nullptr;
    if (!day || (day->first <= opens && opens < day->second)) return opens;
    // The list has to name the date itself, or for a week or a month a later one in it. A day that lasts at the stamp
    // already is the row's own, too: it can hold the trading of a day off and open ahead of that one.
    const auto its = session_trading_date(day->second, tz, session);
    const bool named = its <= (unit < CalendarPeriod::WEEK ? *date : joined_period(*date, unit, 1).last);
    return named || day->first <= stamp ? day->first : opens;
}

// When the trading day closes that has the date on which `stamp` lies (day_of_its_date). The stamp itself where it
// doesn't lie ahead of that close, as in the evening that opens the next day.
static int64_t close_of_its_date(int64_t stamp, const std::string& tz, const std::string& session) {
    const auto day = day_of_its_date(stamp, tz, session);
    return day ? std::max(stamp, day->spans.back().second) : stamp;
}

// A row's stamp in a file of last closes, as the close of a day by the hours. One inside them is a close, too: that
// day has closed early, and nobody has told the run. Or the file stamps each day on the date in front of its own
// (stamped_a_day_ahead), and then the stamp stands for the close of that date. In a file of own closes one behind the
// close of its date stands for that close. Any other file keeps its stamps.
static int64_t last_day_close(int64_t stamp, const std::string& tz, const std::string& session,
                              internal::RowStamps stamps) {
    constexpr auto day = CalendarPeriod::DAY;
    if (stamps == internal::RowStamps::own_close) return internal::close_behind_which(stamp, tz, session);
    if (stamps != internal::RowStamps::last_close || session_period_open_ms(stamp, tz, session, day) == stamp)
        return stamp;
    const auto trades = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session) == ms; };
    const bool before = trades(stamp - 1), behind = trades(stamp);
    if (before && !behind) return stamp;
    const auto close = close_of_its_date(stamp, tz, session);
    return close == stamp && before ? session_period_close_ms(stamp, tz, session, day) : close;
}

int64_t internal::opening_to_join(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                  const std::string& session, const SessionDates* listed, RowStamps stamps,
                                  bool counted) {
    stamp = last_day_close(stamp, tz, session, stamps);
    const auto opens = joined_opening(stamp, unit, tz, session, listed, stamps, counted);
    const bool by_hours = !counted && stamps == RowStamps::plain && (!listed || listed->empty());
    const auto* const hours = by_hours && opens != stamp ? night_ahead(tz, session) : nullptr;
    if (!hours) return opens;
    // The same hours on any date open a named one here, such as a Monday.
    const auto any_day = native_calendar::hours_on_any_day(*hours, native_calendar::window_calendar_memo(*hours));
    const auto day = native_calendar::session_day_at(any_day.calendar, stamp, any_day.memo);
    const bool itself = day && day->origin_ms == stamp
        && TradingPeriod::extra_day(day->ordinal, tz, session) == TradingPeriod::ExtraDay::none;
    return itself ? stamp : opens;
}

constexpr std::size_t first_month = internal::month_of_days;

// Where the hours leave no close between two days, a file can cut its days inside the next session, as at 18:00 beside
// 1700-1700. Such a day begins with its stamp, for the day before goes on up to there. But the first one behind a
// weekend or a day off has all of its session.
static int64_t opening_of_cut(int64_t stamp, const std::string& tz, const std::string& session) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    const auto trades = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session) == ms; };
    if (!hours || !native_calendar::fills_the_day(*hours) || !trades(stamp)) return stamp;
    const auto opens = session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY);
    return opens < stamp && !trades(opens - 1) ? opens : stamp;
}

int64_t internal::opening_for_requests(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                       const std::string& session, const SessionDates* listed, RowStamps stamps,
                                       bool dates) {
    if (stamps == RowStamps::close_before) return stamp;
    // Rows that have their openings come here again, and the list can open a day behind the hours.
    const auto* const own = listed && stamps == RowStamps::last_close ? dated_session(*listed, stamp) : nullptr;
    if (!own || own->first != stamp) stamp = last_day_close(stamp, tz, session, stamps);
    const auto trades = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session) == ms; };
    if (dates) {
        const auto opens = opening_for_requests(stamp, unit, tz, session, listed, stamps);
        // Its date is the one that it carries, or that of the day which one of the hours' parts opens there.
        auto date = date_by_label(stamp, tz);
        if (!date && trades(stamp) && !trades(stamp - 1))
            date = session_trading_date(session_period_close_ms(stamp, tz, session, CalendarPeriod::DAY), tz, session);
        if (!date) return opens;
        const auto midnight = wall_minute_ms(*date * 1440, tz);
        const auto its = opening_for_requests(midnight, unit, tz, session, listed, stamps);
        return its < midnight ? std::min(opens, its) : opens;
    }
    if (stamps == RowStamps::plain) {
        // Nothing trades from the stamp of a day that counts with the next session up to that one either. But midnight
        // in UTC can lie in the late hours of the evening before its date. Then the next session is the day's own.
        const auto next = unit == CalendarPeriod::DAY
            ? TradingPeriod::with_next_session(stamp, stamp, tz, session, listed) : stamp;
        if (next != stamp && date_by_label(stamp, tz) != recurring_date(next, tz, session)) return stamp;
        if (!date_by_label(stamp, tz)) return opening_of_cut(stamp, tz, session);
        // Midnight in UTC can be an opening itself, as at 19:00 in Chicago's summer, and such a one stays, too.
        if (trades(stamp) && !trades(stamp - 1)) return stamp;
    }
    auto opens = joined_opening(stamp, unit, tz, session, listed, stamps, false);
    // A week or a month that ends at its stamp opens with the first of its days on the list. The scope in force can
    // have the symbol without the list. A row that the run joins goes by the hours then, and this one doesn't.
    if (listed && unit >= CalendarPeriod::WEEK && stamps == RowStamps::own_close
        && dated_session(*listed, stamp - 1)) {
        const TradingCalendarScope by_list(nullptr, nullptr, nullptr);
        opens = TradingPeriod::opening_of_ended(stamp, unit, tz, session, listed).value_or(opens);
    }
    // A day that stands on the list has all of its trading, also that of a day off ahead of it. But in a file of own
    // closes midnight can be the end of a day, and not the date of the next one.
    const bool ends = stamps == RowStamps::own_close && closes_day_at(stamp, tz, session);
    if (const auto date = listed && unit == CalendarPeriod::DAY && !ends ? date_by_label(stamp, tz) : std::nullopt)
        if (const auto* const day = day_on_list(*listed, *date, tz, session)) opens = day->first;
    // A week or a month begins with its first day. Where that is one that counts with the next session, the row keeps
    // its stamp as the day does. By the hours alone it could open ahead of the days off, in the week before.
    if (unit != CalendarPeriod::DAY && stamps == RowStamps::plain && opens < stamp
        && TradingPeriod::with_next_session(stamp, stamp, tz, session, listed) != stamp) return stamp;
    // Midnight in UTC can lie ahead of the opening, as at 18:00 in Chicago's winter. Hours with a night in front of the
    // day can count that time for a Monday that has opened on Friday, and then the list says where the bar opens.
    const auto* const day = stamps == RowStamps::plain && listed && night_ahead(tz, session)
        ? dated_session(*listed, opens) : nullptr;
    // It can also be the very close of the evening before, as at 20:00 in New York's summer. In winter it lies inside
    // that evening, and one file has days of both kinds. Each of them stands at its opening then.
    const bool ends_evening = stamps == RowStamps::plain && unit == CalendarPeriod::DAY
        && close_of_its_date(stamp - 1, tz, session) == stamp
        && stamp != wall_minute_ms(session_close_date(stamp + 1, tz) * 1440, tz);
    return day || stamps == RowStamps::last_close || opens < stamp || ends_evening
            || session_covered_instant_ms(stamp, tz, session) == stamp ? opens : stamp;
}

// Where a day opens that ends at `stamp`, if its usual evening is that of the day in front of it, which has `ended`. So
// it is on a Monday behind a Saturday that trades, with a night apart from the day: both would open on the Friday. The
// Monday opens on the next evening by the clock then. Without such a night a day keeps its stamp.
static int64_t next_evening(int64_t ended, int64_t stamp, const std::string& tz, const std::string& session) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || hours->dated() || !native_calendar::has_split_night(*hours)) return stamp;
    const auto any_day = native_calendar::hours_on_any_day(*hours, native_calendar::window_calendar_memo(*hours));
    const auto held = native_calendar::session_day_at(any_day.calendar, ended, any_day.memo);
    return held && held->next_origin_ms < stamp ? held->next_origin_ms : stamp;
}

// The rows with the stamps that `opening` gives them. Empty where every row has its own already. `ends` says whether
// they are days that end at their stamps, and `ahead` whether these can lie in front of the day before their own, as
// 8:00 on that date does. Then a row can open behind the stamp of the next one.
template <class Opening>
static std::vector<Bar> restamped(const Bar* rows, std::size_t count, const std::string& tz, const std::string& session,
                                  bool ends, const Opening& opening, bool ahead = false) {
    std::vector<Bar> dated;
    int64_t before = std::numeric_limits<int64_t>::min();
    for (std::size_t i = 0; i < count; ++i) {
        const auto stamp = rows[i].timestamp;
        int64_t opens = opening(stamp);
        if (ends && i > 0 && opens <= before) opens = next_evening(rows[i - 1].timestamp, stamp, tz, session);
        // The rows keep their order, also where two of them name one date.
        const bool passes_next = i + 1 < count && opens >= rows[i + 1].timestamp
            && !(ahead && opens < opening(rows[i + 1].timestamp));
        if ((i > 0 && opens <= before) || passes_next) opens = stamp;
        before = opens;
        if (opens == stamp) continue;
        if (dated.empty()) dated.assign(rows, rows + count);
        dated[i].timestamp = opens;
    }
    return dated;
}

std::vector<Bar> internal::dated_rows(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                      const std::string& tz, const std::string& session,
                                      const SessionDates* listed, RowStamps stamps, bool counted) {
    const bool of_days = unit == CalendarPeriod::DAY;
    return restamped(rows, count, tz, session, of_days && stamps == RowStamps::own_close, [&](int64_t stamp) {
        return opening_to_join(stamp, unit, tz, session, listed, stamps, counted);
    }, of_days && stamps == RowStamps::last_close);
}

bool internal::stamps_are_dates(const Bar* rows, std::size_t count, const std::string& tz,
                                const std::string& session) {
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto trades = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session) == ms; };
    bool dates = false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto stamp = rows[i].timestamp;
        if (!date_by_label(stamp, tz)) return false;
        dates = dates || !trades(stamp) || trades(stamp - 1);
    }
    return dates;
}

std::vector<Bar> internal::rows_for_requests(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                             const std::string& tz, const std::string& session,
                                             const SessionDates* listed, RowStamps stamps, bool dates) {
    const auto opening = [&](int64_t stamp) {
        return opening_for_requests(last_day_close(stamp, tz, session, stamps), unit, tz, session, listed, stamps,
                                    dates);
    };
    // Nearly every file stamps the openings. Each row of its first month tells that, with every seventh one of the
    // year behind it, for the clock can change in between.
    bool moves = false;
    for (std::size_t i = 0; i < std::min(count, 12 * first_month) && !moves; i += i < first_month ? 1 : 7)
        moves = opening(rows[i].timestamp) != rows[i].timestamp;
    const bool of_days = unit == CalendarPeriod::DAY;
    return moves ? restamped(rows, count, tz, session, of_days && stamps == RowStamps::own_close, opening,
                             of_days && stamps == RowStamps::last_close)
                 : std::vector<Bar>{};
}

std::vector<Bar> internal::opened_behind_last_closes(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                                     int several, const std::string& tz, const std::string& session,
                                                     const SessionDates* listed) {
    constexpr auto stamps = RowStamps::last_close;
    const auto close_at = [&](std::size_t row) { return last_day_close(rows[row].timestamp, tz, session, stamps); };
    const auto opening_of = [&](int64_t close) {
        return TradingPeriod::opening_of_ended(close, unit, tz, session, listed);
    };
    // With a night apart from the day the evening behind a Friday's close is Monday's, but the hours alone end it with
    // the Saturday. So the next day closes on the date of that evening, unless the lists name one that trades sooner.
    const auto next_close = [&](int64_t close) -> std::optional<int64_t> {
        const auto next = TradingPeriod::next_close(close, tz, session, listed);
        if (!next || !night_ahead(tz, session) || (listed && dated_session(*listed, *next - 1))
            || TradingCalendarScope::corrected_day(*next - 1, tz, session)) return next;
        const auto evening = session_covered_instant_ms(close, tz, session);
        const auto day = recurring_day(recurring_date(evening, tz, session), tz, session);
        return day.traded ? std::max(*next, day.close_ms) : *next;
    };
    const auto opening = [&](std::size_t row) {
        auto close = close_at(row);
        const auto by_hours = joined_opening(close, unit, tz, session, listed, stamps, false);
        const auto in_front = opening_of(close);
        const bool begins = !in_front || *in_front < by_hours;
        // Of a whole week off the first date can have a day all the same: by the hours that of the day behind the week,
        // which opens on the evening in front of it.
        const auto day_alone = [&] {
            if (!listed || listed->empty()) return false;
            const auto* const end = listed->end();
            const auto* const behind = std::upper_bound(listed->begin(), end, close,
                [](int64_t ms, const auto& day) { return ms < day.second; });
            return behind != end && behind + 1 != end && opening_of(behind[1].second).value_or(by_hours) > by_hours;
        };
        // Else the day that closes at the stamp lies in the same week. This one has had its bar, or the data begin
        // inside of it. A single week ends with the day that closes at the next stamp.
        if (several == 1 && row + 1 < count && (!begins || day_alone()))
            return std::max(by_hours, opening_of(close_at(row + 1)).value_or(by_hours));
        if (begins) return by_hours;
        while (row > 0) {
            const auto next = next_close(close);
            if (!next) break;
            close = *next;
            if (const auto opens = opening_of(close); opens && *opens > by_hours) return *opens;
        }
        return by_hours;
    };
    std::size_t row = 0;
    return restamped(rows, count, tz, session, false, [&](int64_t) { return opening(row++); });
}

std::vector<Bar> internal::several_for_requests(const Bar* rows, std::size_t count, CalendarPeriod unit, int several,
                                                const std::string& tz, const std::string& session,
                                                const SessionDates* listed) {
    // The stamp in front of a bar is the last close before it.
    constexpr auto before = RowStamps::last_close;
    const auto behind = [&](int64_t stamp) {
        return opening_for_requests(last_day_close(stamp, tz, session, before), CalendarPeriod::DAY, tz, session,
                                    listed, before);
    };
    std::vector<Bar> opened(rows, rows + count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto stamp = rows[i].timestamp;
        const auto opens = i > 0 ? behind(rows[i - 1].timestamp)
            : TradingPeriod::opening_of_ended(stamp, unit, tz, session, listed, several).value_or(stamp);
        // The rows keep their order.
        if (opens < stamp && (i == 0 || opens > opened[i - 1].timestamp)) opened[i].timestamp = opens;
    }
    return opened;
}

// Nothing trades on Friday's evening, so a day that is stamped at the close before it ends there.
static bool ends_the_week(int64_t stamp, const std::string& tz, const std::string& session) {
    const auto next = session_covered_instant_ms(stamp, tz, session);
    return next > stamp && session_trades_at(session, tz, stamp - 1)
        && first_traded_day_stamp_ms(next, tz, session) != next;
}

// Where the hours leave no close between two days, the next one opens at the stamp, too. There the weekend tells it: a
// file of own closes has a Friday's and none on a Sunday, and one of openings has none on a Friday. A Saturday's tells
// nothing, for a Saturday can trade without a word to the run. Where the lists in force name that Friday off, the day
// before it is the last one in front of the weekend. But a Saturday that they name opens there. The last bar of a file
// tells nothing, because its weekend is still to come.
static bool ends_on_fridays(const Bar* rows, std::size_t count, const std::string& tz, const std::string& session) {
    using Days = internal::TradingPeriod;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || hours->dated() || !native_calendar::fills_the_day(*hours)) return false;
    const bool names_days = hours->declared_days();
    const int opens = hours->origin_minutes();  // each day ends at this time, too, and is named by that date
    enum class Date { trades, off, weekend };
    const auto kind_of = [&](int64_t date) {
        const auto listed = internal::TradingCalendarScope::filed_day(0, date, tz, session);
        if (listed && listed->trades) return Date::trades;
        const bool by_hours = names_days ? Days::extra_day(date, tz, session) == Days::ExtraDay::none
                                         : ((date + 3) % 7 + 7) % 7 < 5;  // from Monday to Friday
        return !by_hours ? Date::weekend : listed ? Date::off : Date::trades;
    };
    bool friday = false;
    for (std::size_t i = 0; i < std::min(count, first_month); ++i) {
        const auto stamp = rows[i].timestamp;
        struct tm local {};
        decompose_ms_local(stamp, tz, local);
        if (date_by_label(stamp, tz) || local.tm_hour * 60 + local.tm_min != opens) continue;
        const auto date = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
        auto next = date + 1;
        while (kind_of(next) == Date::off) ++next;
        const bool in_front = kind_of(next) == Date::weekend;
        if (kind_of(date) != Date::weekend) friday = friday || (in_front && i + 1 < count);
        else if (!in_front) return false;
    }
    return friday;
}

// Whether the bars are stamped at closes with no trades right behind them. One day can open early, where the day before
// it closes, and its bar has such a stamp, too. Then more of the others are stamped where a day opens behind a break.
static bool ends_in_a_break(const Bar* rows, std::size_t count, CalendarPeriod unit, const std::string& tz,
                            const std::string& session) {
    const bool days = unit == CalendarPeriod::DAY;
    const auto how = days ? internal::RowStamps::plain : internal::RowStamps::own_close;
    int closes = 0, opens = 0;
    std::for_each(rows, rows + std::min(count, first_month), [&](const Bar& row) {
        const auto stamp = row.timestamp;
        if (date_by_label(stamp, tz)) return;
        const bool ends = labelled_session(stamp, tz, session, how).closing
            || (days && ends_the_week(stamp, tz, session));
        closes += ends;
        opens += !ends && opens_usual_day(stamp, tz, session) && !closes_day_at(stamp, tz, session);
    });
    return closes > 0 && closes >= opens;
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

// How many of the first rows of a daily file lie on the last date ahead of days off, such as a Friday, and how many on
// the last of these, such as a Sunday. A row counts if its stamp `tells` on which side of a close it lies.
struct BesideDaysOff {
    int fridays = 0, sundays = 0;
};
template <class Tells>
static BesideDaysOff beside_days_off(const Bar* rows, std::size_t count, const std::string& tz,
                                     const std::string& session, const Tells& tells) {
    using internal::TradingPeriod;
    const auto* const listed = listed_days(tz, session);
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const auto trades = [&](int64_t date) {
        const auto date_of = [&](const auto& day) {
            return internal::session_trading_date(day.second, tz, session);
        };
        const bool known = listed && !listed->empty() && date_of(listed->front()) <= date
            && date <= date_of(listed->back());
        return known ? day_on_list(*listed, date, tz, session) != nullptr
                     : TradingPeriod::extra_day(date, tz, session) == TradingPeriod::ExtraDay::none;
    };
    // A midnight comes at one time of the day, with an hour more or less where the clocks change. A day that closes
    // early has a time of its own among the closes of a file. One of these can be midnight in UTC, and then the row
    // beside it says nothing of that time, but both do together.
    const auto dated = [&](int64_t stamp) { return date_by_label(stamp, tz).has_value(); };
    const auto alone = [&](const Bar* row, bool behind_date) {
        const bool first = row == rows, last = row + 1 == rows + count;
        const auto at_other_time = [&](const Bar& beside) {
            return (row->timestamp - beside.timestamp) % kMsPerDay != 0;
        };
        return (!first && !behind_date && at_other_time(row[-1]))
            || (!last && at_other_time(row[1]) && !dated(row[1].timestamp))
            || (behind_date && !last && dated(row[1].timestamp));
    };
    // Whether a stamp is a date, and what it tells, follows from the time of the day alone while the exchange's clock
    // keeps its offset: the hours count here as they are on any day. Nearly every file has one such time, so what one
    // row says holds for those behind it.
    struct Kept {
        int64_t stamp = 0, until = 0;  // for the stamps from this one on that lie whole days behind it
        bool dated = false;
        std::optional<bool> tells;
    } kept;
    const auto ask = [&](int64_t stamp) {
        if (kept.stamp <= stamp && stamp < kept.until && (stamp - kept.stamp) % kMsPerDay == 0) return;
        kept.stamp = stamp;
        kept.dated = dated(stamp);
        // The day with the date of a stamp opens less than two days ahead of it, and the next one less than three
        // days behind. Where the offset isn't known, this lies ahead of the stamp and nothing is kept.
        kept.until = local_offset_until(stamp - 2 * kMsPerDay, tz) - 3 * kMsPerDay;
        kept.tells.reset();
    };
    BesideDaysOff found;
    std::size_t asked = 0;
    bool behind_date = false;  // whether the row in front is a date
    for (const Bar* row = rows; row != rows + std::min(count, 12 * first_month) && asked < first_month; ++row) {
        const auto stamp = row->timestamp;
        ask(stamp);
        const bool skipped = kept.dated || alone(row, behind_date);
        behind_date = kept.dated;
        if (skipped) continue;
        if (!kept.tells) kept.tells = tells(stamp);
        if (!*kept.tells) continue;
        ++asked;
        const auto date = session_close_date(stamp + 1, tz);
        const bool own = trades(date), next = trades(date + 1);
        found.fridays += own && !next;
        found.sundays += !own && next;
    }
    return found;
}

bool internal::stamped_a_day_ahead(const Bar* rows, std::size_t count, const std::string& tz,
                                   const std::string& session) {
    const auto found = beside_days_off(rows, count, tz, session, [&](int64_t stamp) {
        return close_of_its_date(stamp, tz, session) != stamp;
    });
    return found.sundays > 2 * found.fridays;
}

// On a day off none closes, but the next one can open on its evening. On the last day in front of it one closes, and
// none opens within a day. So it is wherever the stamp lies on that date, also inside its usual hours. Where a night
// comes ahead of the day, all other stamps look alike in both files, a Friday's, too. There the two ends can tell it: a
// file whose first bar lies right ahead of the first listed day begins with that day, and one whose last bar lies
// behind the opening of the last listed day ends with it.
internal::RowStamps internal::told_by_listed_days(const Bar* rows, std::size_t count, const std::string& tz,
                                                  const std::string& session) {
    const auto* const listed = listed_days(tz, session);
    if (!count || !listed || listed->empty()) return RowStamps::plain;
    const auto &first = listed->front(), &last = listed->back();
    const auto begins = rows[0].timestamp, ends = rows[count - 1].timestamp;
    int next = begins < first.first && first.first - begins < kMsPerDay;
    int own = last.first <= ends && ends - last.second < kMsPerDay;
    for (const Bar* row = rows; row != rows + count; ++row) {
        const auto stamp = row->timestamp;
        if (stamp < first.first || last.first <= stamp) continue;
        const auto* const behind = std::upper_bound(listed->begin(), listed->end(), stamp,
            [](int64_t ms, const auto& day) { return ms < day.first; });
        const auto closed = behind[-1].second;  // by the day that opened last, which can still last here
        const bool closes = stamp < closed || session_close_date(closed, tz) == session_close_date(stamp + 1, tz);
        const bool opens = behind->first - stamp < kMsPerDay;
        next += opens && !closes;
        own += closes && !opens;
    }
    return next > own ? RowStamps::last_close : own > next ? RowStamps::own_close : RowStamps::plain;
}

bool internal::stamped_behind_their_closes(const Bar* rows, std::size_t count, const std::string& tz,
                                           const std::string& session) {
    const auto found = beside_days_off(rows, count, tz, session, [&](int64_t stamp) {
        return close_behind_which(stamp, tz, session) != stamp;
    });
    // In the other half of the year such a midnight can lie in the evening that opens the next day, and there it can't
    // be told from an opening. All days of a file count alike, so that one keeps the date of its evenings.
    return found.fridays > 2 * found.sundays
        && std::none_of(rows, rows + std::min(count, 12 * first_month), [&](const Bar& row) {
            const auto day = day_of_its_date(row.timestamp, tz, session);
            return day && day->next_origin_ms <= row.timestamp;
        });
}

internal::FinerBars internal::finer_bars(const Bar* bars, std::size_t count, const std::string& timeframe,
                                         const std::string& tz, const std::string& session) {
    if (!bars || !count) return {};
    const auto frame = native_calendar::parse_timeframe(timeframe);
    const auto unit = calendar_period_for(timeframe);
    if (!frame || (unit != CalendarPeriod::NONE && frame->count() != 1)) return {};
    if (unit == CalendarPeriod::NONE) return {bars, count, tf_to_clock_seconds(timeframe) * int64_t{1000}};
    return unit == CalendarPeriod::DAY ? FinerBars{bars, count, 0, row_stamps(bars, count, unit, tz, session)}
                                       : FinerBars{};
}

bool internal::open_with_first_days(std::vector<Bar>& bars, const Bar* rows, std::size_t n_rows,
                                    const std::string& tz, const std::string& session) {
    bool moved = false;
    const auto date_of = [&](std::size_t row) {
        const auto at = rows[row].timestamp;
        return date_behind_evening(at, recurring_date(at, tz, session), tz, session);
    };
    const auto night_of = [&](std::size_t row) { return night_opening(rows[row].timestamp, tz, session); };
    visit_first_days(bars.data(), bars.size(), rows, n_rows, false, tz, session, date_of, night_of,
        [&](std::size_t bar, std::size_t row) {
            const auto first = rows[row].timestamp;
            auto before = row ? rows[row - 1].timestamp : std::numeric_limits<int64_t>::min();
            if (bar) before = std::max(before, bars[bar - 1].timestamp);
            if (first <= before) return;
            const auto opens = session_period_open_ms(first, tz, session, CalendarPeriod::DAY);
            bars[bar].timestamp = before < opens && first - opens < kMsPerDay ? opens : first;
            moved = true;
        });
    return moved;
}

static bool stamped_before(const Bar& bar, int64_t ms) { return bar.timestamp < ms; }

SessionDates internal::days_with_bars(const FinerBars& finer, const std::string& tz, const std::string& session) {
    constexpr auto day = CalendarPeriod::DAY;
    SessionDates days;
    if (!finer.ms) {
        if (finer.stamps == RowStamps::last_close)
            return days_behind_last_closes(finer.bars, finer.count, tz, session, {});
        for (const auto* bar = finer.bars; bar != finer.bars + finer.count; ++bar) {
            const auto inside = session_covered_instant_ms(
                TradingPeriod::row_instant(bar->timestamp, day, tz, session, finer.stamps), tz, session);
            const auto opens = session_period_open_ms(inside, tz, session, day);
            if (days.empty() || days.back().second <= opens)
                days.emplace_back(opens, session_period_close_ms(inside, tz, session, day));
        }
        return days;
    }
    const auto* const night = night_ahead(tz, session);
    const int day_opens = night ? native_calendar::first_day_part(*night)->start_minutes() : 0;
    const int night_opens = night ? night->origin_minutes() : 24 * 60;
    const auto in_day_part = [&](int64_t ms) {
        struct tm local {};
        decompose_ms_local(ms, tz, local);
        const int minute = local.tm_hour * 60 + local.tm_min;
        return day_opens <= minute && minute < night_opens;
    };
    const auto* const end = finer.bars + finer.count;
    for (const auto* bar = finer.bars; bar != end;) {
        const auto at = bar->timestamp;
        auto until = session_covered_instant_ms(at, tz, session);
        const bool trades = until == at;
        if (trades) until = session_period_close_ms(at, tz, session, day);
        bar = std::lower_bound(bar + 1, end, until, stamped_before);
        // Behind a day off the night of the next day trades in front of the day off already. By the hours it is the
        // night of that one, which has no day part then.
        if (trades && in_day_part(bar[-1].timestamp))
            days.emplace_back(session_period_open_ms(at, tz, session, day), until);
    }
    return days;
}

// The finer bar within the day that ends there, or null. A close can cut the last one.
static const Bar* finer_bar_until(const internal::FinerBars& finer, int64_t ms) {
    const auto* const last = finer.bars + finer.count;
    const auto* const bar = std::lower_bound(finer.bars, last, ms - finer.ms, stamped_before);
    return bar != last && bar->timestamp < ms ? bar : nullptr;
}

// The day on file that ends there, or null.
static const Bar* day_until(const internal::FinerBars& days, int64_t ms, const std::string& tz,
                            const std::string& session) {
    constexpr auto day = CalendarPeriod::DAY;
    const bool night = night_ahead(tz, session) != nullptr;
    const auto* const last = days.bars + days.count;
    const auto* bar = std::lower_bound(days.bars, last, ms - 4 * kMsPerDay, stamped_before);
    const Bar* found = nullptr;
    for (; bar != last && bar->timestamp <= ms; ++bar) {
        const auto inside = internal::TradingPeriod::row_instant(bar->timestamp, day, tz, session, days.stamps);
        if (session_period_close_ms(inside, tz, session, day) == ms) return bar;
        // With a night apart from the day a Monday can open on Friday's evening. By the clock that night ends with the
        // Saturday, and by its date with the Monday.
        if (night && recurring_day(recurring_date(inside, tz, session), tz, session).close_ms == ms) found = bar;
    }
    return found;
}

// What the prices of a bar say of its stamp, if they say something.
enum class Says { nothing, ends, goes_on, neither };
static Says says(const Bar& bar, const Bar* here, const Bar* later) {
    if (!here || !later || here->close == later->close) return Says::nothing;
    return bar.close == here->close ? Says::ends : bar.close == later->close ? Says::goes_on : Says::neither;
}

// The same by its opening price: it opens with the day, the week or the month that ends at its stamp, or with the first
// finer bar within the day behind that. `first_days`: whether that can be the close of its first day alone.
static Says opening_says(const Bar& bar, CalendarPeriod unit, const internal::FinerBars& finer, const std::string& tz,
                         const std::string& session, bool first_days = true) {
    const auto stamp = bar.timestamp;
    const auto opens = closes_day_at(stamp, tz, session)
        ? internal::TradingPeriod::opening_of_ended(stamp, unit, tz, session, nullptr) : std::nullopt;
    if (!opens) return Says::nothing;
    const auto* const last = finer.bars + finer.count;
    const auto from = [&](int64_t ms) { return std::lower_bound(finer.bars, last, ms, stamped_before); };
    const auto *const here = from(*opens), *const later = from(stamp);
    if (here == later || later == last || here->open == later->open) return Says::nothing;
    if (bar.open != here->open) return bar.open == later->open ? Says::goes_on : Says::nothing;
    // Where the hours leave no close between two days, a week can open with a holiday ahead of its stamp. Then it isn't
    // over with that day, and the rows go on in it.
    const auto period_of = [&](int64_t ms) { return internal::session_period_key(ms, tz, session, unit); };
    const bool holiday = !first_days && *opens == session_period_open_ms(stamp - 1, tz, session, CalendarPeriod::DAY)
        && period_of(stamp - 1) == period_of(later->timestamp);
    return holiday ? Says::nothing : Says::ends;
}

// Whether a longer bar closes with the day that has its stamp. Then both of them end there. Nothing without such a day,
// and where the bar opens at the price of that one: it can begin with it, or be this day alone.
static std::optional<bool> closes_with_its_day(const Bar& bar, const Bar* days, std::size_t count) {
    const Bar* const end = days + count;
    const Bar* const day = std::lower_bound(days, end, bar.timestamp, stamped_before);
    if (day == end || day->timestamp != bar.timestamp || day->open == bar.open) return std::nullopt;
    return day->close == bar.close;
}

bool internal::days_end_with(const Bar* longer, std::size_t count, const Bar* days, std::size_t n_days) {
    int asked = 0, closed = 0;
    for (const Bar* bar = longer; bar != longer + count; ++bar)
        if (const auto closes = closes_with_its_day(*bar, days, n_days)) ++asked, closed += *closes;
    return 2 * closed > asked;
}

// The first and the last one of the days on file that lie in the week or month of `day`, by their dates.
static std::pair<const Bar*, const Bar*> days_beside(const Bar* day, CalendarPeriod unit,
                                                     const internal::FinerBars& days, const std::string& tz,
                                                     const std::string& session) {
    const auto period_of = [&](const Bar& one) {
        const auto date = internal::TradingPeriod::row_date(one.timestamp, CalendarPeriod::DAY, tz, session,
                                                            days.stamps);
        return internal::joined_period(date, unit, 1).first;
    };
    const auto own = period_of(*day);
    const Bar *first = day, *last = day;
    while (first != days.bars && period_of(first[-1]) == own) --first;
    while (last + 1 != days.bars + days.count && period_of(last[1]) == own) ++last;
    return {first, last};
}

// Whether a longer bar opens with the first day behind its stamp and closes with the last one of that day's week or
// month, wherever the days' file stamps them. The day at the very stamp can be the one with which the bar opens, or lie
// in front of it. A bar that opens and closes with that one says nothing.
static bool goes_on_with_days(const Bar& bar, CalendarPeriod unit, const internal::FinerBars& days,
                              const std::string& tz, const std::string& session) {
    const Bar* const end = days.bars + days.count;
    const Bar* first = std::lower_bound(days.bars, end, bar.timestamp, stamped_before);
    if (first != end && first->timestamp == bar.timestamp && first->open != bar.open) ++first;
    if (first == end || first->open != bar.open) return false;
    const auto* const last = days_beside(first, unit, days, tz, session).second;
    return last->close == bar.close && (last != first || first->timestamp != bar.timestamp);
}

// What the days next to a longer bar's stamp say. A bar goes on there by two prices. Only the closing one tells that it
// ends with the last day in front of its stamp, and that day can close at the same price by chance. So the two lead.
// But where the days in front have both prices, too, nothing is told. Nor is it by a single price without such days.
static Says days_around_say(const Bar& bar, CalendarPeriod unit, const internal::FinerBars& days,
                            const std::string& tz, const std::string& session) {
    const Bar* const behind = std::lower_bound(days.bars, days.bars + days.count, bar.timestamp, stamped_before);
    const bool in_front = behind != days.bars;
    const bool ends = in_front && behind[-1].close == bar.close;
    if (goes_on_with_days(bar, unit, days, tz, session)) {
        const bool alike = in_front ? ends && days_beside(behind - 1, unit, days, tz, session).first->open == bar.open
                                    : bar.open == bar.close;
        return alike ? Says::nothing : Says::goes_on;
    }
    return ends && behind[-1].open != bar.open ? Says::ends : Says::nothing;
}

// The same by the opening price alone. Where the last day of a week or a month on file ends at the stamp, a longer bar
// opens with the next day, or it ends there and has opened with the first one. A week or a month of a single day tells
// no end: such a day can be one that opens behind its stamp.
static Says first_day_says(const Bar& bar, CalendarPeriod unit, const internal::FinerBars& days,
                           const std::string& tz, const std::string& session) {
    const auto* const last = closes_day_at(bar.timestamp, tz, session)
        ? day_until(days, bar.timestamp, tz, session) : nullptr;
    if (!last || last + 1 == days.bars + days.count) return Says::nothing;
    const auto ended = days_beside(last, unit, days, tz, session);
    if (ended.second != last || ended.first->open == last[1].open) return Says::nothing;
    return bar.open == last[1].open ? Says::goes_on
        : ended.first != last && bar.open == ended.first->open ? Says::ends : Says::nothing;
}

// Whether the bars of a file end at their stamps, if the first twenty of them that say something agree.
template <class Ask>
static std::optional<bool> all_end(const Bar* rows, std::size_t count, const internal::FinerBars& finer,
                                   const Ask& ask, int enough = 5) {
    constexpr int asked = 20;
    constexpr std::ptrdiff_t looked_at = 120;
    // The finer bars can begin later than the file. The last stamp in front of them can be that of their first day.
    const auto* row = std::lower_bound(rows, rows + count, finer.bars->timestamp, stamped_before);
    if (row != rows) --row;
    const auto* const end = row + std::min(looked_at, rows + count - row);
    int said = 0, ended = 0;
    for (; row != end && said < asked; ++row) {
        const auto answer = ask(*row);
        if (answer == Says::neither) {
            // The newest bar of a file can still be running, with the price of another finer bar.
            if (row + 1 == rows + count) break;
            return std::nullopt;
        }
        said += answer != Says::nothing;
        ended += answer == Says::ends;
    }
    if (said < enough || (ended != 0 && ended != said)) return std::nullopt;
    return ended == said;
}

std::optional<bool> internal::prices_end_at_stamps(const Bar* rows, std::size_t count, int64_t ms,
                                                   const FinerBars& finer) {
    if (!rows || !finer.bars || finer.ms <= 0 || finer.ms >= ms) return std::nullopt;
    return all_end(rows, count, finer, [&](const Bar& row) {
        return says(row, finer_bar_until(finer, row.timestamp), finer_bar_until(finer, row.timestamp + ms));
    });
}

std::optional<bool> internal::prices_end_at_stamps(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                                   const FinerBars& finer, const std::string& tz,
                                                   const std::string& session, int enough) {
    if (!rows || !finer.bars || unit == CalendarPeriod::NONE
        || stamped_at_the_close_before(rows, count, tz, session)) return std::nullopt;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto ending_at = [&](int64_t ms) {
        return finer.ms ? finer_bar_until(finer, ms) : day_until(finer, ms, tz, session);
    };
    const bool beside_days = !finer.ms && unit != CalendarPeriod::DAY;
    const auto at_next_close = [&](const Bar& row) {
        const auto stamp = row.timestamp;
        if (!closes_day_at(stamp, tz, session)) return Says::nothing;
        // A week that closes with the day at its own stamp ends there, whatever the stamps of the days say by
        // themselves: a few of them can look like openings.
        if (beside_days && closes_with_its_day(row, finer.bars, finer.count).value_or(false))
            return goes_on_with_days(row, unit, finer, tz, session) ? Says::goes_on : Says::ends;
        const auto* const here = ending_at(stamp);
        if (!here) return Says::nothing;
        // The days are read as ones that end at their stamps where these alone say so. In truth they can be stamped at
        // the close before them, as this file is, and then a week opens with the day that has its stamp. One of a
        // single day tells nothing.
        if (beside_days && row.open == here->open)
            return row.close == here->close ? Says::nothing : Says::goes_on;
        const auto next = first_traded_day_stamp_ms(session_covered_instant_ms(stamp, tz, session), tz, session);
        auto until = session_period_last_traded_close_ms(next, tz, session, unit);
        // Hours that name no days can open a Saturday, too, in the week or the month that has just ended.
        if (until <= stamp) until = session_period_last_traded_close_ms(
            session_period_close_ms(next, tz, session, unit), tz, session, unit);
        const auto* const later = ending_at(until);
        const auto at_close = says(row, here, later);
        if (later && at_close != Says::neither) return at_close;
        // That day can be off or close early without a word to the run, and behind a Friday beside a night it is a
        // Saturday. Then no finer bar ends there. Or the one of the next day that trades seems to, because the night in
        // front of a day off counts for that day. The next close is the file's next stamp, in either kind of file. It
        // isn't where the file leaves out a day that traded. So a bar with neither price there tells nothing new.
        const auto* const behind = &row + 1;
        const auto at_stamp = behind != rows + count ? says(row, here, ending_at(behind->timestamp)) : Says::nothing;
        return at_stamp == Says::ends || at_stamp == Says::goes_on ? at_stamp : at_close;
    };
    bool silent = true;  // the newest bar can still be running, and the price of another day says nothing there
    const auto told = all_end(rows, count, finer, [&](const Bar& row) {
        const auto answer = at_next_close(row);
        silent = silent && (answer == Says::nothing || (answer == Says::neither && &row + 1 == rows + count));
        return answer;
    }, enough);
    if (told || !silent || !beside_days) return told;
    // In a file of one week or two, or around days off, no day can end where the hours would have one. The days next to
    // the stamps still tell it.
    return all_end(rows, count, finer, [&](const Bar& row) {
        return closes_day_at(row.timestamp, tz, session) ? days_around_say(row, unit, finer, tz, session)
                                                         : Says::nothing;
    }, enough);
}

std::optional<bool> internal::chart_ends_at_stamps(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                                   const FinerBars& finer, const std::string& tz,
                                                   const std::string& session, int enough) {
    const auto by_closes = prices_end_at_stamps(rows, count, unit, finer, tz, session, enough);
    const bool of_days = unit == CalendarPeriod::DAY, beside_days = !finer.ms;
    if (by_closes || !rows || unit == CalendarPeriod::NONE || !finer.bars || (of_days && beside_days)
        || stamped_at_the_close_before(rows, count, tz, session)) return by_closes;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    return all_end(rows, count, finer, [&](const Bar& row) {
        if (beside_days) return first_day_says(row, unit, finer, tz, session);
        const auto stamp = row.timestamp;
        if (!of_days || finer.bars->timestamp <= stamp) return opening_says(row, unit, finer, tz, session, of_days);
        // The day that ends in front of the finer bars isn't among them, and the one behind it opens with the first.
        return closes_day_at(stamp, tz, session) && row.open == finer.bars->open ? Says::goes_on : Says::nothing;
    }, enough);
}

static bool closes_first_days(const Bar* bars, std::size_t count, CalendarPeriod unit, const std::string& tz,
                              const std::string& session, bool surely = false);

internal::RowStamps internal::row_stamps(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                         const std::string& tz, const std::string& session, const FinerBars& finer) {
    if (!rows || unit == CalendarPeriod::NONE) return RowStamps::plain;
    const bool fridays = ends_on_fridays(rows, count, tz, session);  // the one question that the lists answer, too
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    if (stamped_at_the_close_before(rows, count, tz, session)) return RowStamps::close_before;
    // A week or a month doesn't end with its first day. But a few of them can look as if they did, where a Friday was
    // off and the newest week isn't over.
    const bool longer = unit != CalendarPeriod::DAY;
    const bool ends = fridays || (ends_in_a_break(rows, count, unit, tz, session)
                                  && !(longer && closes_first_days(rows, count, unit, tz, session, true)));
    // A day that closes at such a stamp can be the bar's own one, or the last one before it. Of five days on file at
    // most four can tell it, because the last one has no finer bar behind it.
    const auto told = told_by_prices(chart_ends_at_stamps(rows, count, unit, finer, tz, session, count > 5 ? 5 : 1));
    if (told == RowStamps::own_close) return told;
    // No day opens at a Friday's close. Where the only week of a file goes on behind it, that is the last one before.
    // Where the hours leave no close between two days, a Saturday ends at that time, too. But nothing trades on it, so
    // its end is no close, and a week can have such a stamp ahead of the Sunday's evening with which it opens.
    const auto closes_alone = [&](const Bar& row) {
        const auto opens = [&](int64_t ms) { return first_traded_day_stamp_ms(ms, tz, session) == ms; };
        return closes_day_at(row.timestamp, tz, session) && !opens(row.timestamp)
            && opens(session_period_open_ms(row.timestamp - 1, tz, session, CalendarPeriod::DAY));
    };
    const bool before = told == RowStamps::last_close
        && (ends || (longer && std::any_of(rows, rows + std::min(count, first_month), closes_alone)));
    return before ? told : ends ? RowStamps::own_close : RowStamps::plain;
}

// Whether a day closes at `stamp` by the dates in force that have hours of their own, or by the list of all trading
// days.
static bool closes_told_day(int64_t stamp, const std::string& tz, const std::string& session,
                            const SessionDates* listed) {
    const auto own = internal::TradingCalendarScope::corrected_day(stamp - 1, tz, session);
    const auto* const on_list = listed ? dated_session(*listed, stamp - 1) : nullptr;
    return own && !own->carried ? own->bounds.close == stamp : on_list && on_list->second == stamp;
}

internal::RowStamps internal::joined_row_stamps(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                                const std::string& tz, const std::string& session,
                                                const SessionDates* listed, const FinerBars& finer) {
    constexpr auto day = CalendarPeriod::DAY;
    const auto stamps = row_stamps(rows, count, unit, tz, session, finer);
    if (!rows || unit != day || stamps != RowStamps::plain) return stamps;
    const NativeDayPartitionScope by_hours(nullptr);
    bool ends = false;
    for (const Bar* row = rows; row != rows + std::min(count, first_month); ++row) {
        const auto stamp = row->timestamp;
        if (date_by_label(stamp, tz)) return stamps;
        const bool closes = closes_told_day(stamp, tz, session, listed);
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        if (closes && session_period_open_ms(stamp, tz, session, day) != stamp)
            // At the usual close the stamp can be the one in front of the next day as well.
            ends = ends || session_period_close_ms(stamp - 1, tz, session, day) != stamp;
        else if (session_covered_instant_ms(stamp, tz, session) == stamp)
            return stamps;
    }
    return ends ? RowStamps::own_close : stamps;
}

bool internal::closes_say_nothing(const Bar* rows, std::size_t count, const std::string& tz,
                                  const std::string& session, const SessionDates* listed) {
    const NativeDayPartitionScope by_hours(nullptr);
    return rows && count > 0 && std::all_of(rows, rows + std::min(count, first_month), [&](const Bar& row) {
        const auto stamp = row.timestamp;
        if (date_by_label(stamp, tz)) return false;
        const bool early = closes_told_day(stamp, tz, session, listed);
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        return labelled_session(stamp, tz, session, RowStamps::own_close).closing
            || (early && session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY) != stamp);
    });
}

std::optional<internal::EndedRow> internal::stamped_at_their_ends(
        const Bar* rows, std::size_t count, int64_t length_ms, const std::string& tz, const std::string& session) {
    using Days = TradingCalendarScope;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!rows || length_ms <= 0 || !hours || native_calendar::never_closes(*hours)) return std::nullopt;
    const auto trading_day = [&](int64_t ms) {
        auto day = Days::closing_day(ms, tz, session);
        if (day && (!day->trades || Days::day_off(day->from, tz, session))) day.reset();
        return day;
    };
    const auto first_from = [&](int64_t ms) {
        return static_cast<std::size_t>(std::lower_bound(rows, rows + count, ms,
            [](const Bar& row, int64_t at) { return row.timestamp < at; }) - rows);
    };
    std::optional<EndedRow> shown;
    std::size_t days = 0, closed = 0, behind = 0;
    for (std::size_t at = 0; at < count;) {
        // Such a row belongs to the day that trades right before its stamp.
        const auto stamp = rows[at].timestamp;
        const auto day = trading_day(stamp - 1);
        if (!day || day->close < stamp) {
            if (const auto opened = trading_day(stamp); opened && opened->from == stamp) return std::nullopt;
            const auto usual = Days::usual_day(stamp - 1, tz, session);
            at = std::max(at + 1, usual ? first_from(usual->until) : 0);
            continue;
        }
        // Days without a close between them are one.
        auto opens = day->from, closes = day->close;
        for (int round = 0;; ++round) {
            if (round == 7) return std::nullopt;
            const auto before = trading_day(opens - 1), after = trading_day(closes);
            const bool earlier = before && before->close >= opens, later = after && after->from == closes;
            if (!earlier && !later) break;
            if (earlier) opens = before->from;
            if (later) closes = after->close;
        }
        const auto next = first_from(closes + 1);
        const bool from_opening = stamp - opens <= length_ms, to_close = rows[next - 1].timestamp == closes;
        // The file can begin and end in the middle of a day. Such a day says nothing.
        const bool whole = (at > 0 || from_opening) && (next < count || to_close);
        at = next;
        if (!whole) continue;
        ++days;
        closed += to_close;
        behind += from_opening;
        if (from_opening && !shown) shown = EndedRow{stamp, opens};
    }
    return closed * 10 >= days * 9 && behind * 2 > days ? shown : std::nullopt;
}

internal::RowStamps internal::told_by_shorter_rows(const std::vector<Bar>& bars, CalendarPeriod unit,
                                                   const FinerBars& finer, const std::string& tz,
                                                   const std::string& session) {
    // A file has few weeks or months beside a short run, and of five or fewer one is enough, as for a chart's own bars.
    const int enough = unit == CalendarPeriod::DAY || bars.size() > 5 ? 5 : 1;
    const auto told = told_by_prices(
        prices_end_at_stamps(bars.data(), bars.size(), unit, finer, tz, session, enough));
    // Days show it as well, if each stands where it opens.
    const bool of_days = finer.bars && unit > CalendarPeriod::DAY && finer.stamps == RowStamps::plain;
    if (told == RowStamps::own_close || bars.empty() || (!finer.ms && !of_days)) return told;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const bool first_days = unit == CalendarPeriod::DAY
        || closes_first_days(bars.data(), bars.size(), unit, tz, session);
    const auto ends = all_end(bars.data(), bars.size(), finer, [&](const Bar& bar) {
        return opening_says(bar, unit, finer, tz, session, first_days);
    }, enough);
    return ends ? told_by_prices(ends) : told;
}

// Round the clock: whether most of the longer bars have the day that ends at their stamp in front of them, or for their
// own last one. Where both days open at one price, the bar says nothing.
static bool days_end_at_stamps(const Bar* rows, std::size_t count, const internal::LongerBars& longer) {
    const Bar* const end = rows + count;
    int asked = 0, ended = 0;
    for (const Bar* bar = longer.bars; bar != longer.bars + longer.count; ++bar) {
        const Bar* const row = std::lower_bound(rows, end, bar->timestamp, stamped_before);
        if (row == end || row + 1 == end || row->timestamp != bar->timestamp) continue;
        const bool opens = row->open == bar->open, next_opens = row[1].open == bar->open;
        if (opens && next_opens) continue;
        ++asked;
        ended += !opens && (next_opens || row->close == bar->close);
    }
    return 2 * ended > asked;
}

internal::RowStamps internal::told_by_longer_bars(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                                  const LongerBars& longer, const std::string& tz,
                                                  const std::string& session) {
    if (const auto* const hours = native_calendar::kept_calendar(session, tz); hours && hours->all_day())
        return days_end_at_stamps(rows, count, longer) ? RowStamps::own_close : RowStamps::plain;
    // Without a break between two days the close of a week's first day is the opening of its second one, too.
    const bool first_days = longer.stamps == RowStamps::plain
        && closes_first_days(longer.bars, longer.count, longer.unit, tz, session);
    const auto longer_stamps = first_days ? RowStamps::own_close : longer.stamps;
    int before = 0;
    // A month can open with a Saturday that trades without a word to the run, and by the hours it opens on the Monday.
    // One that is stamped between two sessions ahead of its first day has the row that ends next behind this stamp. One
    // stamped at its own close has every row of its dates.
    const auto ask = [&, at = std::size_t{0}](const Bar& bar, RowStamps stamps) mutable {
        auto date = TradingPeriod::row_date(bar.timestamp, longer.unit, tz, session, stamps);
        if (stamps == RowStamps::own_close && longer.unit >= CalendarPeriod::WEEK)
            date = joined_period(date, longer.unit, 1).first;
        const bool ahead = stamps == RowStamps::close_before || stamps == RowStamps::last_close
            || (stamps == RowStamps::plain && !date_by_label(bar.timestamp, tz)
                && session_covered_instant_ms(bar.timestamp, tz, session) != bar.timestamp);
        const auto in_front = [&](int64_t stamp) {
            return ahead ? stamp <= bar.timestamp
                         : TradingPeriod::row_date(stamp, unit, tz, session, RowStamps::own_close) < date;
        };
        while (at < count && in_front(rows[at].timestamp)) ++at;
        if (at > 0 && at < count) before += (rows[at - 1].open == bar.open) - (rows[at].open == bar.open);
    };
    auto by_stamp = ask, by_opening = ask;
    const auto period_opens_at = [&](int64_t ms) {
        const auto key = [&](int64_t at) { return session_period_key(at, tz, session, longer.unit); };
        return session_covered_instant_ms(ms, tz, session) == ms && first_traded_day_stamp_ms(ms, tz, session) == ms
            && key(ms - 1) != key(ms);
    };
    for (const Bar* bar = longer.bars; bar != longer.bars + longer.count; ++bar) {
        by_stamp(*bar, longer_stamps);
        if (longer_stamps == RowStamps::own_close && period_opens_at(bar->timestamp))
            by_opening(*bar, RowStamps::plain);
    }
    return before > 0 ? RowStamps::last_close : before < 0 ? RowStamps::own_close : RowStamps::plain;
}

// What trades between two stamps of a file lies in the bar that ends with the second of them or, if each bar begins
// behind its stamp, in the one with the first. So a row between them has its high and its low inside those of this
// bar, and one that holds both stamps has them around it.
// `surely` gets whether nearly all rows agree if they say that the bars end at their stamps. Read the other way a bar
// can come late, but never early.
static internal::RowStamps told_by_ranges(const std::vector<Bar>& file, const Bar* rows, std::size_t count,
                                          bool* surely) {
    const auto inside = [](const Bar& part, const Bar& whole) {
        return whole.low <= part.low && part.high <= whole.high;
    };
    int ends = 0, begins = 0, neither = 0;  // how often only the one bar fits, only the other one, and none
    std::size_t row = 0;                    // the last one that has opened by the first stamp
    for (std::size_t i = 1; i < file.size(); ++i) {
        const Bar &first = file[i - 1], &second = file[i];
        const auto ask = [&](bool with_second, bool with_first) {
            ends += with_second && !with_first;
            begins += with_first && !with_second;
            neither += !with_second && !with_first;
        };
        while (row + 1 < count && rows[row + 1].timestamp <= first.timestamp) ++row;
        // The last row can still go on.
        if (row + 1 < count && rows[row].timestamp <= first.timestamp && second.timestamp <= rows[row + 1].timestamp)
            ask(inside(second, rows[row]), inside(first, rows[row]));
        for (auto at = row; at + 1 < count && rows[at + 1].timestamp <= second.timestamp; ++at)
            if (rows[at].timestamp >= first.timestamp) ask(inside(rows[at], second), inside(rows[at], first));
    }
    if (surely) *surely = ends <= begins || ends > 4 * begins + neither;
    return ends > begins ? internal::RowStamps::own_close
        : begins > ends ? internal::RowStamps::last_close : internal::RowStamps::plain;
}

// The same by the places of the opening and of the close between the low and the high, beside shorter rows. A seller
// can have taken the dividends off. Then no price of the older bars is one of the rows, and a row can lie inside the
// wrong one of the two bars. But no factor and no distance moves these places. So the rows that open between two
// stamps, taken together, have them where their own bar has them, but for a dividend inside it. All bars together say
// which of the two that is: it lies less than half as far away as the other one. Else they say nothing
// (RowStamps::plain), as in a market that only rises, where all bars have one shape.
static internal::RowStamps told_by_places(const std::vector<Bar>& file, const Bar* rows, std::size_t count) {
    const auto moves = [](const Bar& bar) { return bar.high > bar.low; };
    const auto apart = [](const Bar& one, const Bar& other) {
        const auto place = [](double price, const Bar& bar) { return (price - bar.low) / (bar.high - bar.low); };
        return std::abs(place(one.open, one) - place(other.open, other))
            + std::abs(place(one.close, one) - place(other.close, other));
    };
    double to_second = 0, to_first = 0;  // how far from the bar with the second stamp, and from that with the first
    const Bar* const end = rows + count;
    const Bar* row = rows;
    for (std::size_t i = 1; i < file.size(); ++i) {
        const Bar &first = file[i - 1], &second = file[i];
        row = std::lower_bound(row, end, first.timestamp, stamped_before);
        const Bar* const behind = std::lower_bound(row, end, second.timestamp, stamped_before);
        if (behind == end) break;  // the last row can still go on
        if (row == behind) continue;
        Bar between = *row;
        for (const Bar* one = row; one != behind; ++one) {
            between.high = std::max(between.high, one->high);
            between.low = std::min(between.low, one->low);
        }
        between.close = behind[-1].close;
        if (!moves(between) || !moves(first) || !moves(second)) continue;
        to_second += apart(between, second);
        to_first += apart(between, first);
    }
    return 2 * to_second < to_first ? internal::RowStamps::own_close
        : 2 * to_first < to_second ? internal::RowStamps::last_close : internal::RowStamps::plain;
}

internal::RowStamps internal::told_by_rows(const std::vector<Bar>& file, CalendarPeriod unit, const LongerBars& rows,
                                           const FinerBars& finer, const std::string& tz,
                                           const std::string& session, bool* surely) {
    if (surely) *surely = true;
    const auto told = rows.unit < CalendarPeriod::WEEK ? told_by_shorter_rows(file, unit, finer, tz, session)
        : told_by_longer_bars(file.data(), file.size(), unit, rows, tz, session);
    // Weeks or months at the close of their first day open with it, and the prices above tell that. A row lasts from
    // its stamp up to the next one, also from a close in front of it, unless it ends at its stamp.
    if (told != RowStamps::plain || unit < CalendarPeriod::WEEK || rows.unit == CalendarPeriod::NONE
        || rows.stamps == RowStamps::own_close
        || closes_first_days(file.data(), file.size(), unit, tz, session)) return told;
    const auto by_ranges = told_by_ranges(file, rows.bars, rows.count, surely);
    if (surely && rows.unit < unit)
        if (const auto by_places = told_by_places(file, rows.bars, rows.count); by_places != RowStamps::plain)
            *surely = by_places == by_ranges;
    return by_ranges;
}

internal::FinerBars internal::days_beside_longer_rows(const std::vector<Bar>& days, const LongerBars& rows,
                                                      const std::string& tz, const std::string& session) {
    return {days.data(), days.size(), 0,
            told_by_longer_bars(days.data(), days.size(), CalendarPeriod::DAY, rows, tz, session)};
}

// The last day in a file of last closes has no stamp behind it. The next date by the hours, which closes at `by_hours`,
// can be off without a word to the run. A week or a month that opens at the price of this day, behind one that closes
// with the day before, begins with it and has its date. Gives the close of that date.
static int64_t close_of_last_day(const Bar* rows, std::size_t count, int64_t by_hours,
                                 const internal::LongerBars& longer, const std::string& tz,
                                 const std::string& session) {
    using internal::RowStamps, internal::TradingPeriod;
    if (count < 2 || !longer.count) return by_hours;
    const bool first_days = longer.stamps == RowStamps::plain
        && closes_first_days(longer.bars, longer.count, longer.unit, tz, session);
    const auto closes = [&](const Bar& bar) {
        auto date = TradingPeriod::row_date(bar.timestamp, longer.unit, tz, session,
                                            first_days ? RowStamps::own_close : longer.stamps);
        // A bar at its own close has the stamp of its last day.
        if (longer.stamps == RowStamps::own_close) date = internal::joined_period(date, longer.unit, 1).first;
        return TradingPeriod::close_of_date(wall_minute_ms(date * 1440, tz), tz, session).value_or(by_hours);
    };
    const Bar* const end = longer.bars + longer.count;
    const Bar* its = end;  // the first one that begins behind that date
    while (its != longer.bars && closes(its[-1]) > by_hours) --its;
    return its != longer.bars && its != end && its->open == rows[count - 1].open
            && its[-1].close == rows[count - 2].close ? closes(*its) : by_hours;
}

SessionDates internal::days_behind_last_closes(const Bar* rows, std::size_t count, const std::string& tz,
                                               const std::string& session, const LongerBars& longer) {
    SessionDates days;
    // By the lists a day off that trades all the same, as its row shows, would open with the next one, behind this close.
    const auto opening = [&](int64_t close) {
        const auto by_lists = session_period_open_ms(close - 1, tz, session, CalendarPeriod::DAY);
        if (by_lists < close) return by_lists;
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        return session_period_open_ms(close - 1, tz, session, CalendarPeriod::DAY);
    };
    const auto add = [&](int64_t close) {
        if (days.empty() || days.back().second < close) days.emplace_back(opening(close), close);
    };
    for (const Bar* row = rows; row != rows + count; ++row)
        add(last_day_close(row->timestamp, tz, session, RowStamps::last_close));
    if (const auto behind = days.empty() ? std::nullopt
                                         : TradingPeriod::next_close(days.back().second, tz, session, nullptr))
        add(close_of_last_day(rows, count, *behind, longer, tz, session));
    return days;
}

std::vector<Bar> internal::opened_rows(const std::vector<Bar>& bars, CalendarPeriod unit, const std::string& tz,
                                       const std::string& session, const SessionDates& days, const Bar* rows, int n,
                                       const std::string& scratch_directory, RowStamps how,
                                       const std::vector<Bar>* daily) {
    constexpr auto day = CalendarPeriod::DAY;
    std::vector<Bar> opened;
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (!hours || (hours->all_day() && how != RowStamps::own_close)) return opened;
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
        } else if (const auto stamps = two_leg_trading_day_stamps(tz, session, rows, n, scratch_directory, true);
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
    // A Monday can have hours of its own that open on its Saturday. If the first of the month is the Sunday in between, a
    // month that is stamped there at the usual opening lies in a pause of that Monday, and begins with it.
    const auto* const symbol = unit == day ? nullptr : TradingCalendarScope::symbol_in_force(tz, session);
    const auto opening_of_monday = [&](int64_t stamp) -> std::optional<int64_t> {
        if (!symbol) return std::nullopt;
        const auto told = told_alone(*symbol, nullptr);
        const auto its = trading_day_at(stamp, tz, session);
        const bool inside = its && its->by == TradingDay::By::own_hours && its->opens < stamp && stamp < its->closes;
        return inside ? std::optional<int64_t>(its->opens) : std::nullopt;
    };
    const auto place = [&](int64_t stamp) -> Place {
        // Nearly every stamp is one, and then nothing else has to be known. But a list can leave out
        // the date that opens there, and what trades on a day off opens with each part of the hours.
        if (days.empty() && !TradingCalendarScope::corrected_day(stamp, tz, session)
            && session_period_open_ms(stamp, tz, session, day) == stamp) {
            const auto monday = opening_of_monday(stamp);
            return {monday.value_or(stamp), false, !monday};
        }
        if (!shown) show_days();
        if (const auto date = date_by_label(stamp, tz)) {
            if (const auto open = shown_from(*date)) return {*open, false};
            const auto opening_for = [&](CalendarPeriod its) {
                return session_period_open_ms(TradingPeriod::labelled(stamp, its, tz, session), tz, session, day);
            };
            const auto dated = opening_for(unit);
            // A month can begin with such a date as well as a day. The weeks of the year begin with a Monday, so one
            // that carries the Sunday before it doesn't.
            const auto begins = [&](int64_t on) { return joined_period(on, unit, 1).first; };
            const auto first = unit > day ? opening_for(day) : dated;
            // Only a row says so. A day off in front of the data has none, and the bar opens with the day behind it.
            const auto* const row = std::lower_bound(rows, end, first, opens_before);
            if (row != end && row->timestamp < dated && begins(*date) == begins(recurring_date(dated, tz, session))
                && that_trades(first) == first) return {first, false};
            return {that_trades(dated), false};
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
    // The session of an instant by the clock, on any date, also on one that the hours leave out.
    const auto by_clock = [&](int64_t ms) -> std::optional<native_calendar::NativeSessionDay> {
        const auto* const usual_hours = native_calendar::kept_calendar(session, tz);
        if (!usual_hours || native_calendar::names_each_date(*usual_hours)) return std::nullopt;
        const auto any_day = native_calendar::hours_on_any_day(
            *usual_hours, native_calendar::window_calendar_memo(*usual_hours));
        const TradingCalendarScope usual_days(nullptr, nullptr, nullptr);
        auto held = native_calendar::session_day_at(any_day.calendar, ms, any_day.memo);
        return held && !held->spans.empty() ? held : std::nullopt;
    };
    // A file can also stamp its bars on the evening before their dates while that evening still trades, as at
    // 18:00 beside 0400-2000. By itself such a stamp looks like one behind the first rows of the evening's own
    // date, as 09:30 is. The other bars at that time of day tell the two apart. The one for a Monday lies on a
    // Sunday then, a date that the hours leave out and on which nothing trades. With stamps on their own dates one
    // lies on a Friday, and the hours leave out the date behind it. The lists don't count here: a day off leaves a
    // gap in either file. Where neither is there, as in a file of a few days, one of another date tells it that lies
    // behind the hours, where nothing trades: it is the next day's. Else the stamp keeps its own date. The time
    // behind the hours belongs to them up to the next opening. Hours that open in the evening have that evening for the
    // next date already, and a stamp there stands for it: one of a Saturday for the few hours of a Sunday.
    const auto held_by_clock = [&](int64_t stamp) -> std::optional<native_calendar::NativeSessionDay> {
        auto held = date_by_label(stamp, tz) ? std::nullopt : by_clock(stamp);
        const bool on_its_date = held && stamp >= wall_minute_ms(held->ordinal * 1440, tz);
        return on_its_date && held->origin_ms < stamp ? held : std::nullopt;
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
                // But a month can begin on a Sunday. A stamp on its own first date lies there as well as one on the
                // evening before its first Monday, so it says nothing about the others.
                if (!own && unit != day && joined_period(its->ordinal, unit, 1).first == its->ordinal) continue;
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
    // The trading day of a row: a night counts for the day part that comes behind it, trading on a day off that the
    // run was told for the next date that trades, and a date that the hours leave out for itself. If the rows end with
    // a night, the hours give it its date.
    struct RowDay {
        int64_t date, opens, until;
        int64_t own;  // the date on which it trades, by the clock
    };
    const auto day_of_row = [&](int64_t ms) -> std::optional<RowDay> {
        if (night_ahead(tz, session)) {
            if (!shown) show_days();
            const int held = native_day_partition_index(*shown, ms);
            if (held < 0) {
                const auto night = known && ms >= shown->last_bound ? night_opening(ms, tz, session) : std::nullopt;
                const auto its = night ? TradingCalendarScope::usual_day(ms, tz, session) : std::nullopt;
                if (!its) return std::nullopt;
                const auto told = TradingCalendarScope::corrected_day(ms, tz, session);
                const auto date = told ? told->date : recurring_date(ms, tz, session);
                return RowDay{date, *night, its->until, date};
            }
            const auto at = static_cast<std::size_t>(held);
            const auto date = shown->trade_day[at] + session_trading_date_shift_days(session);
            return RowDay{date, shown->stamps[at], native_day_partition_until(*shown, ms), date};
        }
        const auto held = by_clock(ms);
        if (!held) return std::nullopt;
        const auto told = TradingCalendarScope::corrected_day(ms, tz, session);
        return RowDay{told ? told->date : held->ordinal, told && !told->carried ? told->bounds.open : held->origin_ms,
                      held->next_origin_ms, held->ordinal};
    };
    // A day that is stamped at its close opens behind the bar before it, which has `ended` at its own stamp. Mostly
    // the usual hours open it with the first row there. But the night in front of a day off, trading on one, and a
    // date that the hours leave out lie ahead of that opening. Such rows are of this day, if they have its date, and
    // the bar before is over by then. A day off counts for the next date that trades, and the file's bar shows one that
    // the lists don't know, such as a Saturday. `opens` is the usual opening, none on a date without one.
    const auto opening_behind = [&](int64_t ended, int64_t stamp, std::optional<int64_t> opens) {
        const auto before = day_of_row(ended - 1);
        const auto from = before ? std::max(ended, before->until) : ended;
        const auto* const row = std::lower_bound(rows, end, from, opens_before);
        if (row == end || row->timestamp >= stamp
            || (opens && from <= *opens && *opens <= row->timestamp)) return opens;
        const auto first = day_of_row(row->timestamp), its = day_of_row(stamp - 1);
        return first && its && first->own <= its->date && its->date <= first->date
            ? std::optional<int64_t>(std::max(from, first->opens)) : opens;
    };
    // A week or a month that is stamped at a close opens with the first of its days. The usual hours don't have it where
    // the night in front of that day trades ahead of a day off that nobody told, or where it is a date that they leave
    // out, such as a Saturday. The rows show it then. A day that is over at the stamp of the bar before is that bar's.
    const auto opening_by_days = [&](std::optional<int64_t> ended, int64_t stamp, std::optional<int64_t> opens) {
        const auto its = by_clock(stamp - 1);  // the day that ends there
        if (!its) return opens;
        const auto period = [&](int64_t date) { return joined_period(date, unit, 1).first; };
        const auto from = [&](int64_t ms) { return std::lower_bound(rows, end, ms, opens_before); };
        auto first = its->origin_ms, date = its->ordinal;
        for (const auto* row = from(first); row != rows; row = from(first)) {
            const auto last = row[-1].timestamp;
            const auto before = ended && last < *ended ? std::nullopt : day_of_row(last);
            if (!before || before->opens >= first) break;
            // One that goes on into the next date counts with that one, if it trades.
            if (TradingPeriod::goes_into(before->date, tz, session) != date) date = before->date;
            if (period(date) != period(its->ordinal)) break;
            first = before->opens;
        }
        // The bar before can hold the night in front of a day off itself and end with it. This one opens behind it.
        if (ended) first = std::max(first, *ended);
        if (!opens) return std::optional<int64_t>(first);
        // Without a row between the two the usual opening stands, unless the exchange's own days leave its date out.
        const auto* const row = from(std::min(first, *opens));
        const bool traded = row != end && row->timestamp < std::max(first, *opens);
        const bool left_out = daily && !daily->empty() && *opens < first && daily->front().timestamp < *opens
            && first <= daily->back().timestamp && !opens_between(daily, *opens - 1, first - 1);
        return traded || left_out ? std::optional<int64_t>(first) : opens;
    };
    // A date can trade behind its hours alone, as in the evening of a holiday, and the rows show it.
    const auto trades_in_evening = [&](int64_t stamp) {
        const auto* const row = std::lower_bound(rows, end, stamp, opens_before);
        const auto before = row == rows ? std::numeric_limits<int64_t>::min() : row[-1].timestamp;
        const auto until = row == end ? std::nullopt
                                      : TradingCalendarScope::late_alone_until(before, stamp, tz, session);
        return until && row->timestamp < *until;
    };
    // A bar that is stamped where it opens has its stamp there then. But a file can stamp its bars on the evenings
    // before their dates. Another one has the same time of day then, on an evening like any other, and the stamp
    // in this one is the next day's as well.
    const auto opens_in_evening = [&](int64_t stamp) {
        if (how != RowStamps::plain || !trades_in_evening(stamp)) return false;
        const auto at = minutes(stamp);
        return std::none_of(bars.begin(), bars.end(), [&](const Bar& bar) {
            const auto other = minutes(bar.timestamp);
            return (other[0] == at[0] || other[1] == at[1]) && !trades_in_evening(bar.timestamp)
                && session_covered_instant_ms(bar.timestamp, tz, session) != bar.timestamp;
        });
    };
    // `ended`: the stamp of the bar before, none for the first one.
    const auto opening = [&](int64_t stamp, std::optional<int64_t> ended) {
        // Some files stamp each bar where it ends. It opens with the day, the week or the month that ends there then.
        if (how == RowStamps::own_close) {
            auto own = TradingPeriod::opening_of_ended(stamp, unit, tz, session, days.empty() ? nullptr : &days);
            if (days.empty() && unit != day) own = opening_by_days(ended, stamp, own);
            else if (days.empty() && ended) own = opening_behind(*ended, stamp, own);
            if (own) return *own;
        }
        const auto at = place(stamp);
        // Without a close between two days a Saturday opens at a Friday's close, and the bar can be Monday's.
        if (at.usual) return how == RowStamps::last_close ? that_trades(stamp) : stamp;
        if (const auto evening = evening_before(stamp, at.opens)) {
            // Such a date has the date of the stamp, and its bar would be stamped a day earlier.
            const auto behind = days.empty() ? std::nullopt : shown_from(evening->ordinal + 1);
            if (behind) return *behind;
            // Hours of its own can go on behind the usual close.
            const auto own = TradingCalendarScope::corrected_day(stamp, tz, session, evening->ordinal);
            const auto close = evening->spans.back().second;
            return place(own && !own->carried ? std::max(close, own->bounds.close) : close).opens;
        }
        if (!at.late) return at.opens > stamp && opens_in_evening(stamp) ? stamp : at.opens;
        // A Sunday's short day counts with the next session, so it doesn't open on the evening before its stamp.
        if (unit == day && how == RowStamps::plain
            && TradingPeriod::with_next_session(stamp, stamp, tz, session) != stamp) return stamp;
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
    // Hours of a night and a day can leave out a date that trades, and nobody has told the run of it
    // (TradingPeriod::untold_date). Where the file has no bar for it, the next one's bar opens with it. So does a
    // week or a month into whose first date it leads by the rows (TradingPeriod::goes_into), if the stamp carries
    // only that date. Any other stamp says itself where the exchange's own opens, and a daily bar that opens with
    // that first date shows that the one before has its own.
    const bool joins_dates = days.empty() && native_calendar::has_split_night(*hours);
    const auto with_dates_before = [&](int64_t opens, int64_t stamp) {
        if (!shown) show_days();
        std::size_t first = 0, last = known;
        while (first < last) {
            const auto middle = first + (last - first) / 2;
            if (shown->stamps[middle] < opens) first = middle + 1;
            else last = middle;
        }
        const auto date_of = [&](std::size_t at) {
            return shown->trade_day[at] + session_trading_date_shift_days(session);
        };
        // Behind the last rows no date shows that the next one is off. Then it counts if this week or month holds it,
        // by the date of the stamp. That can be a Sunday in front of the week.
        const auto own = first < known ? std::optional<int64_t>(date_of(first)) : std::nullopt;
        const auto holds = [&](int64_t date) {
            const auto from = date_by_label(stamp, tz);
            const auto begins = [&](int64_t on) { return joined_period(on, unit, 1).first; };
            return from && (date >= *from || begins(date) == begins(*from));
        };
        const auto joined = [&](int64_t date) {
            if (unit == day) return TradingPeriod::untold_date(date, tz, session);
            const auto into = TradingPeriod::goes_into(date, tz, session);
            return into && (own ? own == into : holds(*into));
        };
        while (first > 0 && shown->stamps[first - 1] > before && joined(date_of(first - 1))
               && !opens_between(daily, shown->stamps[first - 1], opens)) --first;
        return first < known ? std::min(opens, shown->stamps[first]) : opens;
    };
    // Where the hours leave no close between two days, as 1700-1700 does, a daily bar can be stamped inside its
    // session. It lasts from there to the same time on the next day at most. So a Friday's bar of 18:00 holds no
    // row of a session that opens later, as that of 17:00 on the Sunday, and the bar behind it opens with that one.
    // But that session can be of another date, which has no bar of its own, as a Monday joined with a Friday off.
    // Then the bar before goes on over it. The list of all trading days can say more: that such a session is of the
    // stamp's own day, as a Monday off joined with Tuesday, or that it is of none and the next one opens the bar.
    const auto behind_the_bar_before = [&](int64_t earlier, int64_t stamp) {
        const auto own_day = TradingCalendarScope::usual_day(stamp, tz, session);
        if (!own_day || own_day->from >= stamp) return stamp;
        struct tm local {};
        decompose_ms_local(earlier, tz, local);
        const auto date = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
        const auto ends = wall_minute_ms((date + 1) * 1440 + local.tm_hour * 60 + local.tm_min, tz);
        const auto date_of = [&](int64_t ms) { return session_period_key(ms, tz, session, day); };
        const auto* const listed = dated_session(days, stamp);
        const auto* row = std::lower_bound(rows, end, ends, opens_before);
        while (row != end && row->timestamp < stamp) {
            const auto its = TradingCalendarScope::usual_day(row->timestamp, tz, session);
            if (!its) break;
            if (its->from > ends) {
                const auto* const held = listed ? dated_session(days, row->timestamp) : nullptr;
                if ((held && held == listed) || date_of(row->timestamp) == date_of(stamp))
                    return std::min(its->from, row->timestamp);
                if (!listed || held) return stamp;
            }
            row = std::max(row + 1, std::lower_bound(row, end, its->until, opens_before));
        }
        return stamp;
    };
    // The first bar on file has none before it. It opens as it would behind one of the trading date before.
    const auto stamp_before = [&](int64_t stamp) {
        const auto own_day = TradingCalendarScope::usual_day(stamp, tz, session);
        auto day_before = own_day;
        for (int steps = 0; day_before && (day_before->from == own_day->from || !day_before->trades); ++steps)
            day_before = steps < 8 ? TradingCalendarScope::usual_day(day_before->from - 1, tz, session) : std::nullopt;
        return day_before ? std::optional(day_before->from + (stamp - own_day->from)) : std::nullopt;
    };
    // An entry for a date, or the list, can join a day off that trades with the trading date behind it, and the file
    // can have a bar for each of the two. What trades from their one opening up to the stamp of the later bar is the
    // earlier one's then. A stamp between the two sessions stands for the one that opens next.
    const auto behind_day_off = [&](int64_t opens, int64_t stamp) -> std::optional<int64_t> {
        if (unit != day || how == RowStamps::own_close) return std::nullopt;
        const auto* const listed = dated_session(days, opens);
        const auto entry = days.empty() ? TradingCalendarScope::corrected_day(opens, tz, session) : std::nullopt;
        const bool told = listed ? stamp < listed->second
                                 : entry && entry->bounds.open <= opens && stamp < entry->bounds.close;
        const auto* const row = std::lower_bound(rows, end, opens, opens_before);
        if (!told || row == end || row->timestamp >= stamp) return std::nullopt;
        const TradingCalendarScope usual_days(nullptr, nullptr, nullptr);
        const auto its = session_period_open_ms(session_covered_instant_ms(stamp, tz, session), tz, session, day);
        return its > stamp ? std::optional<int64_t>(its) : std::nullopt;
    };
    auto own = bars.empty() ? before : opening(bars.front().timestamp, std::nullopt);
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto stamp = bars[i].timestamp;
        const bool last = i + 1 == bars.size();
        const auto next = last ? std::numeric_limits<int64_t>::max() : opening(bars[i + 1].timestamp, stamp);
        auto opens = own;
        const auto apart = next > opens ? std::nullopt : behind_day_off(opens, bars[i + 1].timestamp);
        own = apart.value_or(next);
        // Where two bars name one session, as one of a day off and the next one do, it is the later
        // one's, unless the earlier one is stamped inside it. And they keep their order.
        if ((!apart && next <= opens && stamp < next) || (i > 0 && opens <= before)
            || (!last && opens >= bars[i + 1].timestamp)) opens = stamp;
        else if (joins_dates && (unit == day || date_by_label(stamp, tz))) opens = with_dates_before(opens, stamp);
        if (!closes && unit == day && opens == stamp) {
            const auto earlier = i > 0 ? std::optional(bars[i - 1].timestamp) : stamp_before(stamp);
            if (earlier) opens = behind_the_bar_before(*earlier, stamp);
        }
        before = opens;
        if (opens == stamp) continue;
        if (opened.empty()) opened = bars;
        opened[i].timestamp = opens;
    }
    return opened;
}

// The minutes up to `ms` by the clock at the exchange, from the midnight on with which its dates are counted.
static int64_t minutes_by_clock(int64_t ms, const std::string& tz) {
    struct tm local {};
    decompose_ms_local(ms, tz, local);
    return days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday) * 1440 + local.tm_hour * 60
        + local.tm_min;
}

int64_t internal::minutes_behind_midnight(int64_t stamp, int64_t opens, const std::string& tz,
                                          const std::string& session) {
    return minutes_by_clock(stamp, tz) - recurring_date(opens, tz, session) * 1440;
}

std::vector<int64_t> internal::dates_of_stamps(const std::vector<Bar>& bars, int64_t apart, const std::string& tz) {
    constexpr int64_t day = 1440, clocks = 120;
    std::vector<int64_t> midnights;
    midnights.reserve(bars.size());
    for (const Bar& bar : bars) {
        const auto minute = minutes_by_clock(bar.timestamp, tz) - apart;
        const auto midnight = floor_div(minute + day / 2, day) * day;
        const auto stamp = wall_minute_ms(midnight, tz);
        if (std::abs(minute - midnight) > clocks || (!midnights.empty() && stamp <= midnights.back())) return {};
        midnights.push_back(stamp);
    }
    return midnights;
}

std::optional<std::size_t> internal::months_from_last_days(const std::vector<Bar>& bars, const std::vector<Bar>& opened,
                                                           const std::string& tz, const std::string& session) {
    constexpr auto day = CalendarPeriod::DAY;
    const NativeDayPartitionScope by_hours(nullptr);
    const auto month_of = [&](int64_t ms) { return session_period_key(ms, tz, session, CalendarPeriod::MONTH); };
    const auto first_of = [](int64_t date) { return joined_period(date, CalendarPeriod::MONTH, 1).first; };
    std::optional<std::size_t> first;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto date = date_by_label(bars[i].timestamp, tz);
        if (!date) continue;
        const auto its = session_covered_instant_ms(opened[i].timestamp, tz, session);
        const auto opens = session_period_open_ms(its, tz, session, day);
        const auto next = session_covered_instant_ms(session_period_close_ms(its, tz, session, day), tz, session);
        const auto month = month_of(opens);
        // Beside days on file a date without a bar counts with the day before it. So does a Sunday that is the first of
        // a month, and it ends none.
        if (session_period_key(opens, tz, session, day) != *date || first_of(month) != first_of(*date)
            || month == month_of(next)) continue;
        if (first) return first;
        first = i;
    }
    return std::nullopt;
}

bool internal::dated_ahead_of_their_period(const LongerBars& rows, const std::vector<Bar>& days, const std::string& tz,
                                           const std::string& session) {
    constexpr auto day = CalendarPeriod::DAY;
    const NativeDayPartitionScope by_hours(nullptr);
    const bool months = rows.unit == CalendarPeriod::MONTH;
    const auto first_of = [&](int64_t date) { return joined_period(date, rows.unit, 1).first; };
    std::size_t asked = 0, ended = 0;
    for (const Bar* row = rows.bars; row != rows.bars + rows.count; ++row) {
        const auto date = date_by_label(row->timestamp, tz);
        if (!date) continue;
        const auto taken = TradingPeriod::row_instant(row->timestamp, rows.unit, tz, session, rows.stamps);
        const auto opens = session_period_open_ms(taken, tz, session, day);
        if (first_of(session_period_key(opens, tz, session, day)) <= first_of(*date)) continue;
        const auto behind = std::lower_bound(days.begin(), days.end(), row->timestamp, stamped_before);
        if (!months && behind == days.begin()) continue;
        ++asked;
        ended += months || behind[-1].close == row->close;
    }
    return ended > 1 && 2 * ended > asked;
}

bool internal::stamp_names_date(int64_t stamp, int64_t opens, bool ended, const std::string& tz,
                                const std::string& session) {
    if (ended) return true;
    if (stamp == opens) return false;
    if (TradingPeriod::only_a_date(stamp, tz)) return true;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    return hours && !native_calendar::fills_the_day(*hours) && session_trades_at(session, tz, stamp);
}

// The usual day of a daily bar. Its stamp can lie in the session ahead of it, and its opening in that of a holiday
// which it holds as well. So of these two days the later one is its own. A bar that has `ended` at its stamp is of the
// day ahead of that.
static std::optional<internal::TradingCalendarScope::UsualDay> day_of_bar_on_file(
        int64_t stamp, int64_t opens, bool ended, const std::string& tz, const std::string& session) {
    using Days = internal::TradingCalendarScope;
    const auto close = internal::TradingPeriod::close_of_date(ended ? stamp - 1 : stamp, tz, session);
    const auto stamped = close ? Days::usual_day(*close - 1, tz, session) : std::nullopt;
    const auto opened = ended && opens == stamp ? std::nullopt : Days::usual_day(opens, tz, session);
    return stamped && (!opened || opened->from < stamped->from) ? stamped : opened;
}

// Two dates in a row open at most so far apart, where the clocks go back between them.
constexpr int64_t longest_day_ms = kMsPerDay + detail_clock::kMsPerHour;

// Whether the prices of these rows lie between the low and the high of the bar.
static bool holds_prices(const Bar& bar, const Bar* row, const Bar* end) {
    return std::all_of(row, end, [&](const Bar& one) { return bar.low <= one.low && one.high <= bar.high; });
}

// Whether a bar that opens with the first of two sessions holds nothing of the second one. Their rows begin at `first`
// and at `second`. It has the high and the low of the first one then. The exchange can have a close and a volume of its
// own, so they only have to be nearer to those of the first one than to those of both. All of this has to be so: a bar
// that opens with a holiday's session nearly always holds the next one, too, and one with other prices tells nothing.
static bool holds_first_session_alone(const Bar& bar, const Bar* first, const Bar* second, const Bar* end) {
    const auto with = [](Bar sum, const Bar* row, const Bar* until) {
        for (; row != until; ++row) {
            sum.high = std::max(sum.high, row->high);
            sum.low = std::min(sum.low, row->low);
            sum.close = row->close;
            sum.volume += row->volume;
        }
        return sum;
    };
    const Bar one = with(*first, first + 1, second), both = with(one, second, end);
    const auto nearer = [](double its, double of_one, double of_both) {
        return of_one == of_both || std::abs(its - of_one) < std::abs(its - of_both);
    };
    const bool alike = one.high == both.high && one.low == both.low && one.close == both.close
        && one.volume == both.volume;
    return !alike && bar.high == one.high && bar.low == one.low && nearer(bar.close, one.close, both.close)
        && nearer(bar.volume, one.volume, both.volume);
}

// The usual day at `ms`, up to the end of its date. The hours have a day of its own for a Monday's night on Friday's
// evening, but its date is over with the day part behind the weekend, if the rows have one. So it is with the night in
// front of a day off: it counts for the next date by day, and a chart of days has one bar for both.
static std::optional<internal::TradingCalendarScope::UsualDay> day_with_its_night(
        int64_t ms, const Bar* rows, const Bar* end, const std::string& tz, const std::string& session) {
    using Days = internal::TradingCalendarScope;
    auto day = Days::usual_day(ms, tz, session);
    if (!day || !native_calendar::has_split_night(*native_calendar::kept_calendar(session, tz))) return day;
    const auto opens = [&](int64_t at) { return session_period_open_ms(at, tz, session, CalendarPeriod::DAY); };
    const auto* const row = std::lower_bound(rows, end, day->until, stamped_before);
    // Whether the last row of this day and the one behind it are of one date.
    const auto goes_on = [&] {
        if (row == rows || row[-1].timestamp < ms) return false;
        const auto days = internal::two_leg_trading_day_stamps(tz, session, row - 1, 2, {}, true);
        return days.size() > 1 && days.front() <= row[-1].timestamp && row->timestamp < days[1];
    };
    if (row == end || (opens(row->timestamp) != opens(ms) && !goes_on())) return day;
    if (const auto part = Days::usual_day(row->timestamp, tz, session)) {
        day->close = part->close;
        day->until = part->until;
    }
    return day;
}

// Whether the entry of hours that holds at `ms` opens ahead of its date: on the evening before, or as a Monday on its
// Saturday.
static bool opens_ahead(int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    return hours && native_calendar::extends_past_midnight(native_calendar::schedule_at(*hours, ms));
}

internal::SessionsWithoutBar internal::sessions_without_bar(
        const std::vector<Bar>& bars, const std::vector<Bar>& opened, bool ended, const std::string& tz,
        const std::string& session, const Bar* rows, int n, bool whole_dates) {
    SessionsWithoutBar found;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || !rows || n <= 0) return found;
    const bool night = !whole_dates && native_calendar::has_split_night(*hours);
    const NativeDayPartitionScope usual(nullptr);
    const auto* const end = rows + n;
    const auto row_from = [&](int64_t ms) { return std::lower_bound(rows, end, ms, stamped_before); };
    const auto dated_by_stamp = [&](std::size_t i) {
        return stamp_names_date(bars[i].timestamp, opened[i].timestamp, ended, tz, session);
    };
    for (std::size_t i = 1; i < bars.size(); ++i) {
        const Bar& bar = bars[i];
        const auto opens = opened[i].timestamp;
        // Nearly every bar has that of the date before in front of it.
        if (opens - opened[i - 1].timestamp <= longest_day_ms) continue;
        const auto before = day_of_bar_on_file(bars[i - 1].timestamp, opened[i - 1].timestamp, ended, tz, session);
        if (!before) continue;
        // The midnight of another place can also be the very time at which the usual hours open the date. Then the
        // prices alone tell the holiday: the bar doesn't open with the row at its stamp, and holds all in front of it.
        const bool dated = dated_by_stamp(i - 1) && dated_by_stamp(i);
        const auto *const own = row_from(opens), *const second = row_from(before->until);
        const bool opens_later = !dated && (own == end || own->open == bar.open);
        const auto known = found.alone.size();
        const auto* row = second;
        while (row < own) {
            const auto day = TradingCalendarScope::usual_day(row->timestamp, tz, session);
            if (!day) break;
            if (whole_dates && opens_ahead(day->close - 1, tz, session)) {
                row = row_from(day->until);
                continue;
            }
            const auto opening = std::max(before->until, day->from);
            // A date that the run was told to have hours of its own is a trading date by itself. What trades on one
            // that it was told to be off counts for the next date anyway.
            const auto told = TradingCalendarScope::corrected_day(row->timestamp, tz, session);
            const bool off = told && told->carried;
            if (!opens_later && row->open == bar.open && (!told || off) && (dated || holds_prices(bar, row, own))) {
                found.joined.push_back({i, opening, opens});
                break;
            }
            if (opens < day->until) break;  // the bar opens inside its own session
            // With a night apart from the day two of these sessions can be one date, as a Monday's are.
            if (day->trades && !off && !night) found.alone.push_back(opening);
            row = row_from(day->until);
        }
        // Between two openings the bar before can hold a later date itself, as one does that opens with a holiday.
        if (dated || found.alone.size() == known) continue;
        const auto* const first = row_from(opened[i - 1].timestamp);
        if (first >= second || !holds_first_session_alone(bars[i - 1], first, second, std::min(row, own)))
            found.alone.resize(known);
    }
    // The day part behind such a night shows for which date the night counts. Only the one with which the rows end has
    // none yet. By the hours it is of the next weekday. But a file that goes on without a bar for that date says that
    // it was off, and then the next bar opens with this night, at whatever price.
    if (night) {
        const auto last = end[-1].timestamp;
        const auto opens = night_opening(last, tz, session);
        const auto next = static_cast<std::size_t>(std::partition_point(opened.begin(), opened.end(),
            [last](const Bar& bar) { return bar.timestamp <= last; }) - opened.begin());
        const bool known = !found.joined.empty() && found.joined.back().bar == next;
        const auto before = !opens || !next || next == bars.size() || known ? std::nullopt
            : day_of_bar_on_file(bars[next - 1].timestamp, opened[next - 1].timestamp, ended, tz, session);
        // The file can also lack days that the rows have.
        if (before && before->until <= *opens && row_from(before->until)->timestamp >= *opens)
            found.joined.push_back({next, *opens, opened[next].timestamp});
    }
    // The stamp of the last bar can say where it opens, and nothing how far it goes. If it holds the next session as
    // well, it closes with that one and not with its own.
    if (bars.empty() || ended || opened.back().timestamp != bars.back().timestamp
        || (whole_dates && opens_ahead(bars.back().timestamp, tz, session))
        || TradingCalendarScope::corrected_day(bars.back().timestamp, tz, session)) return found;
    const Bar& last = bars.back();
    const auto day = day_with_its_night(last.timestamp, rows, end, tz, session);
    const auto* const second = day ? row_from(day->until) : end;
    if (second == end || second == rows || second[-1].timestamp < last.timestamp) return found;
    const auto next = day_with_its_night(second->timestamp, rows, end, tz, session);
    const auto* const behind = next ? row_from(next->until) : second;
    if (behind != second && last.close == behind[-1].close && last.close != second[-1].close
        && holds_prices(last, second, behind))
        found.joined.push_back({bars.size() - 1, last.timestamp, std::max(day->until, next->from)});
    return found;
}

std::vector<std::pair<int64_t, int64_t>> internal::bars_behind_days_off(
        const std::vector<Bar>& bars, const std::vector<Bar>& opened, const std::string& tz,
        const std::string& session, const Bar* rows, int n) {
    std::vector<std::pair<int64_t, int64_t>> found;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || !rows || n <= 0 || native_calendar::has_split_night(*hours)
        || !TradingCalendarScope::corrects_days(tz, session)) return found;
    const NativeDayPartitionScope usual(nullptr);
    const auto* const end = rows + n;
    const auto off = [&](int64_t ms) {
        const auto told = TradingCalendarScope::corrected_day(ms, tz, session);
        return told && told->carried;
    };
    // Where the hours leave no close between two days, such a bar lies at its own session already (opened_rows).
    const bool meet = native_calendar::fills_the_day(*hours);
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto at = opened[i].timestamp;
        const auto opens = meet ? session_period_open_ms(at, tz, session, CalendarPeriod::DAY) : at;
        if (!off(opens)) continue;
        // Several days off can lie in front of the bar, and it can open with the last one of them.
        const auto* const first = std::lower_bound(rows, end, opens, stamped_before);
        const auto* row = first;
        while (row != end && row->open != bars[i].open) {
            const auto day = off(row->timestamp) ? TradingCalendarScope::usual_day(row->timestamp, tz, session)
                                                 : std::nullopt;
            row = day ? std::lower_bound(row, end, day->until, stamped_before) : end;
        }
        const auto own = row == first || row == end ? std::nullopt
            : TradingCalendarScope::usual_day(row->timestamp, tz, session);
        if (own) found.emplace_back(opens, own->from);
    }
    return found;
}

// Whether a bar that opens with the first of two sessions holds the second one as well. Their rows begin at `first` and
// at `second`.
static bool holds_second_session(const Bar& bar, const Bar* first, const Bar* second, const Bar* end) {
    // No price of another source is one of the rows'. But all of them lie beside those of its own rows by about one
    // distance. So it holds the rows for which its four distances differ least.
    if (bar.open != first->open && bar.close != second[-1].close && bar.close != end[-1].close) {
        Bar rows = *first;
        const auto differ = [&](const Bar* row, const Bar* until) {
            for (; row != until; ++row) {
                rows.high = std::max(rows.high, row->high);
                rows.low = std::min(rows.low, row->low);
                rows.close = row->close;
            }
            const auto apart = std::minmax({bar.open - rows.open, bar.high - rows.high, bar.low - rows.low,
                                            bar.close - rows.close});
            return apart.second - apart.first;
        };
        const double alone = differ(first, second);
        return differ(second, end) < alone;
    }
    if (!holds_prices(bar, second, end)) return false;
    const double one = second[-1].close, both = end[-1].close;
    if (one != both && (bar.close == one || bar.close == both)) return bar.close == both;
    // The exchange can have closes of its own. Then a price tells it that only the second session reaches, or else
    // the volume, by which of the two sums is nearer.
    double low = first->low, high = first->high, volume = 0, later = 0;
    for (; first != second; ++first) {
        low = std::min(low, first->low);
        high = std::max(high, first->high);
        volume += first->volume;
    }
    if (bar.low < low || high < bar.high) return true;
    for (; second != end; ++second) later += second->volume;
    return 2 * (bar.volume - volume) > later;
}

internal::DatesWithoutBar internal::dates_without_bar(const std::vector<Bar>& file, const FinerBars& read,
                                                      const std::string& tz, const std::string& session,
                                                      const std::string& scratch_directory) {
    constexpr auto unit = CalendarPeriod::DAY;
    DatesWithoutBar found;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || !read.bars || !read.count || read.ms <= 0 || file.size() < 2) return found;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto *const rows = read.bars, *const end = rows + read.count;
    const auto row_from = [&](int64_t ms) { return std::lower_bound(rows, end, ms, stamped_before); };
    // Only the bars beside the rows tell anything, and those of five weeks around them, for a clock cuts for weeks. So
    // no others are asked of a much longer file. They are a copy, and the plan of a run's memory counts the file twice.
    const auto bar_at = [&](int64_t ms) {
        return static_cast<std::size_t>(std::lower_bound(file.begin(), file.end(), ms, stamped_before) - file.begin());
    };
    constexpr std::size_t weeks = 25;
    const auto from = std::max(bar_at(rows->timestamp), weeks) - weeks;
    const auto until = std::min(bar_at(end[-1].timestamp) + weeks, file.size());
    const bool longer = 2 * (until - from) <= file.size();
    const std::vector<Bar> part(file.data() + from, file.data() + (longer ? until : from));
    const auto& days = longer ? part : file;
    struct Date {
        int64_t date;
        const Bar *first, *until;  // what trades on it by the hours
        bool by_day;               // whether that is more than a night
        bool between;              // whether a date trades between this night and its day, as a Saturday
        bool traded() const { return first != until; }
    };
    const auto rows_on = [&](int64_t date) -> Date {
        const auto day = trading_day_of(date, tz, session);
        if (!day) return {date, end, end, false, false};
        const auto& parts = day->parts;
        const auto from = wall_minute_ms(date * 1440, tz), next = wall_minute_ms((date + 1) * 1440, tz);
        // The hours can write one night as two parts, up to midnight and from there on.
        const auto ends_a_date = [&](const auto& one) { return one.to == from || one.to == next; };
        const bool cut = parts.size() > 1
            && std::any_of(parts.begin(), parts.end(), [&](const auto& one) { return one.from == from; })
            && std::any_of(parts.begin(), parts.end(), ends_a_date);
        const auto of_night = [&](const auto& one) {
            return one.from < from || (cut && (one.from == from || one.to == next));
        };
        const auto trades = [&](const auto& one) { return row_from(one.from) < row_from(one.to); };
        const auto* const part = std::find_if_not(parts.begin(), parts.end(), of_night);
        const bool night = part != parts.begin() && part != parts.end();
        const auto *const first = row_from(day->opens), *const until = row_from(day->closes);
        return {date, first, until,
                part == parts.end() ? first != until
                                    : std::any_of(part, parts.end(), [&](const auto& one) {
                                          return !of_night(one) && trades(one);
                                      }),
                night && row_from(part[-1].to) < row_from(part->from)};
    };
    // The date of each bar. If its stamp doesn't name that (`named`) but the opening, it is the first one that the bar
    // can hold: one that opens with a day off has the date of this one here.
    std::vector<int64_t> dates(days.size());
    std::vector<bool> named(days.size());
    // That of the day that has opened last by then. But a date can trade that the hours leave out, such as a Saturday:
    // behind the Friday or, where the night of a Monday is Friday's evening, between this one and its own evening.
    const auto date_at = [&](int64_t ms) {
        const auto day = trading_day_at(ms, tz, session);
        if (!day) return floor_div(ms, kMsPerDay);
        if (ms < day->closes) {
            const auto minutes = minutes_by_clock(ms, tz), date = floor_div(minutes, 1440);
            const bool other = date < day->date && minutes % 1440 < minutes_by_clock(day->opens, tz) % 1440
                && !day->trades_at(ms) && !named_by_hours(date, tz, session);
            return other ? date : day->date;
        }
        if (named_by_hours(day->date + 1, tz, session)) return day->date;
        const auto* const row = row_from(ms);
        const auto next = row == end ? std::nullopt : trading_day_at(row->timestamp, tz, session);
        const bool other = (next && next->date == day->date) || (row != rows && day->closes <= row[-1].timestamp);
        return other ? day->date + 1 : day->date;
    };
    // The dates that the hours name between a bar and the next one. A bar with a date that they leave out, as a
    // Saturday, has the rows up to its evening, also where they open the Monday on the Friday's: the evening of a date
    // that trades is the night of the next one.
    const auto dates_behind = [&](std::size_t bar) {
        std::vector<Date> behind;
        for (auto date = dates[bar] + 1; date < dates[bar + 1]; ++date)
            if (named_by_hours(date, tz, session)) behind.push_back(rows_on(date));
        const auto next = behind.empty() || named_by_hours(dates[bar], tz, session)
            ? std::nullopt : trading_day_of(behind.front().date, tz, session);
        if (!next) return behind;
        const auto evening = minutes_by_clock(next->opens, tz) % 1440;
        const auto* const over = row_from(wall_minute_ms(dates[bar] * 1440 + evening, tz));
        for (Date& its : behind) its.first = std::max(its.first, std::min(over, its.until));
        return behind;
    };

    // Nearly every file has a bar for each date with rows, and beside these its bare stamps show that.
    const auto bar_from = [&](int64_t ms) {
        return static_cast<std::size_t>(std::lower_bound(days.begin(), days.end(), ms, stamped_before) - days.begin());
    };
    const auto first = std::max<std::size_t>(bar_from(rows->timestamp), 1) - 1;
    const auto last = std::min(bar_from(end[-1].timestamp) + 1, days.size() - 1);
    for (auto i = first; i <= last; ++i) {
        const auto label = date_by_label(days[i].timestamp, tz);
        dates[i] = label ? *label : date_at(days[i].timestamp);
    }
    bool any = false;
    for (auto i = first; i < last && !any; ++i) {
        const auto behind = dates_behind(i);
        any = std::any_of(behind.begin(), behind.end(), [](const Date& one) { return one.traded(); });
    }
    if (!any) return found;

    const auto how = told_by_shorter_rows(days, unit, read, tz, session);
    const bool ended = how == RowStamps::own_close;
    const bool dated = how == RowStamps::plain && stamps_are_dates(days.data(), days.size(), tz, session);
    // One that dates each day by the evening on which it opens has no bar for any Friday, and its dates aren't those of
    // the trading days.
    if (dated && passes_over_dates_without_opening(days, tz, session)) return found;
    // Whether a bar is stamped where the hours open a day, or close it.
    const auto at_edge = [&](const Bar& bar, bool close) {
        const auto day = trading_day_at(bar.timestamp - close, tz, session);
        return day && (close ? day->closes : day->opens) == bar.timestamp;
    };
    // Where the bars stand at closes and no price tells whether they end there, they can be those of the next dates.
    if (how == RowStamps::plain && !dated) {
        const auto closes = std::count_if(days.begin(), days.end(), [&](const Bar& bar) { return at_edge(bar, true); });
        if (2 * closes > static_cast<std::ptrdiff_t>(days.size())) return found;
    }
    {
        // A file from another source shows a cut by the rows that are nearest to its bars, and the run reads it by
        // these. A stamp between two sessions stands for the one that opens next, and any other one can be a cut. The
        // copy goes before the next one is made, for the plan of a run's memory counts the file twice.
        std::optional<FileCut> cut;
        auto asked = priced_as_rows(days, unit, read, tz, session, cut).value_or(std::vector<Bar>{});
        if (cut == FileCut::at_stamps) return found;
        if (asked.empty()) asked = days;
        for (Bar& bar : asked)
            if (!ended) bar.timestamp = session_covered_instant_ms(bar.timestamp, tz, session);
        // But a clock cuts day after day, for weeks at least, until the clocks change. So fewer bars than a week has
        // tell of none if they stand inside a date and the others beside them where the days open, or close. Such are
        // those of a Saturday that trades and of the Monday behind it, which opens on this one's evening.
        constexpr std::ptrdiff_t week = 5;
        for (auto bar = asked.begin(); bar != asked.end();) {
            const auto until = std::find_if(bar, asked.end(), [&](const Bar& one) { return at_edge(one, ended); });
            const bool alone = until - bar < week && until - bar < asked.end() - asked.begin();
            bar = alone ? asked.erase(bar, until) : until;
            if (bar != asked.end()) ++bar;
        }
        int64_t inner_stamp = 0;
        if (file_cut(asked, unit, rows, read.count, tz, session, SessionDates{}, inner_stamp) != FileCut::none)
            return found;
    }
    const auto opened = dated ? std::vector<Bar>{}
        : opened_rows(days, unit, tz, session, SessionDates{}, rows, static_cast<int>(read.count), scratch_directory,
                      how);
    for (std::size_t i = 0; i < days.size(); ++i) {
        const auto stamp = days[i].timestamp, opens = opened.empty() ? stamp : opened[i].timestamp;
        named[i] = dated || stamp_names_date(stamp, opens, ended, tz, session);
        const auto label = named[i] && !ended ? date_by_label(stamp, tz) : std::nullopt;
        dates[i] = label ? *label : date_at(ended ? stamp - 1 : opens);
    }

    const auto number = [](int64_t date) {
        const auto civil = native_calendar::native_civil_date(date);
        return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
    };
    for (std::size_t i = 0; i + 1 < days.size(); ++i) {
        const auto own = rows_on(dates[i]);
        const auto behind = dates[i + 1] - dates[i] > 1 ? dates_behind(i) : std::vector<Date>{};
        const auto trades_by_day = [](const Date& one) { return one.by_day; };
        auto its = std::find_if(behind.begin(), behind.end(), trades_by_day);
        // No date trades by night alone: such a night is that of the next one that trades by day, and so is the bar
        // that opens with it. But where a Saturday has traded by day behind it, it is the Saturday's.
        const bool saturday = own.between && !own.by_day && own.until != end && !named[i];
        const bool night = own.traded() && !own.by_day && !saturday && its != behind.end();
        if ((saturday || night) && named_by_hours(own.date, tz, session)) found.untold.push_back(number(own.date));
        for (const Date& one : behind)
            if (one.traded() && !(night && one.date == its->date)) found.untold.push_back(number(one.date));
        // A bar that is stamped where its own date opens can hold the next one as well.
        const Date bar = night ? *its : own;
        if (night) its = std::find_if(its + 1, behind.end(), trades_by_day);
        if (its != behind.end() && bar.by_day && !named[i] && named_by_hours(bar.date, tz, session))
            found.in_front[number(its->date)] = number(bar.date);
    }
    // Two bars can say it of one date: that of a Saturday, and the one whose night is the evening behind it.
    std::sort(found.untold.begin(), found.untold.end());
    found.untold.erase(std::unique(found.untold.begin(), found.untold.end()), found.untold.end());
    return found;
}

std::shared_ptr<const SessionDates> internal::ends_of_joined_days(
        const std::vector<Bar>& bars, const std::vector<Bar>& opened, bool ended, const FinerBars& rows,
        const std::string& tz, const std::string& session, std::optional<int64_t> last_date) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    // Only where a date can open ahead of itself: on the evening before, or by one of several entries.
    if (!hours || !rows.bars || rows.ms <= 0
        || (session_trading_date_shift_days(session) <= 0 && !native_calendar::names_each_date(*hours))) return nullptr;
    const bool several = hours->dated();
    const NativeDayPartitionScope usual(nullptr);
    const auto* const end = rows.bars + rows.count;
    const auto row_from = [&](int64_t ms) { return std::lower_bound(rows.bars, end, ms, stamped_before); };
    const auto day_at = [&](int64_t ms) { return day_with_its_night(ms, rows.bars, end, tz, session); };
    SessionDates::Values ends;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto opens = opened[i].timestamp;
        const auto next = i + 1 < bars.size() ? std::optional(opened[i + 1].timestamp) : std::nullopt;
        if (next && *next - opens <= longest_day_ms) continue;
        const auto first = day_at(opens);
        // Trading on a day off that the run was told has no chart bar of its own. By several entries a night can be
        // that of a later date than the bar which opens with it. So only a session within its own date is asked there.
        if (!first || TradingCalendarScope::corrected_day(opens, tz, session)
            || (several && opens_ahead(first->close - 1, tz, session))) continue;
        const auto own = !next && last_date ? day_at(*last_date)
            : day_of_bar_on_file(bars[i].timestamp, opens, ended, tz, session);
        const bool later = own && first->until < own->until;
        // Any other bar is stamped where it opens. The file can lack the date behind that session, too, so there the
        // prices tell whether the bar holds both.
        const auto* const begins = row_from(opens);
        const auto* const second = row_from(first->until);
        if (!later && (!next || begins == second || second == end || second->timestamp >= *next)) continue;
        const auto its = later ? own : day_at(second->timestamp);
        if (!its) continue;
        const auto* const until = row_from(next ? std::min(its->until, *next) : its->until);
        if (!later && !holds_second_session(bars[i], begins, second, until)) continue;
        const bool traded = until != rows.bars && until[-1].timestamp >= its->from;
        ends.emplace_back(opens, traded ? std::min(until[-1].timestamp + rows.ms, its->close) : its->close);
    }
    return ends.empty() ? nullptr : std::make_shared<const SessionDates>(std::move(ends));
}

std::shared_ptr<const internal::DaysOnFile> internal::days_on_file(
        const Bar* bars, std::size_t count, const Bar* opened, RowStamps how, FileCut cut, const FinerBars& rows,
        const std::string& tz, const std::string& session, const std::string& directory) {
    const bool next_date = cut == FileCut::next_date;
    if (!count || (cut != FileCut::none && !next_date) || !native_calendar::kept_calendar(session, tz)) return nullptr;
    auto file = std::make_shared<DaysOnFile>();
    file->how = how;
    file->dates = how == RowStamps::plain && (next_date || stamps_are_dates(bars, count, tz, session));
    auto stamps = std::make_shared<PeriodStamps>();
    stamps->reserve(count, directory);
    for (std::size_t i = 0; i < count; ++i) {
        const auto stamp = bars[i].timestamp, opens = std::max(stamp, opened[i].timestamp);
        const auto named = file->dates && !next_date ? date_by_label(stamp, tz) : std::nullopt;
        stamps->push_back(named ? *named : file->dates ? recurring_date(opens, tz, session)
                              : how == RowStamps::plain ? opens : last_day_close(stamp, tz, session, how));
    }
    if (!stamps->ordered()) return nullptr;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    const auto named = [hours](int64_t date) {
        const auto& entry = hours->on_day(date);
        return entry.valid() && (entry.trading_days() & (1u << (((date + 4) % 7 + 7) % 7 + 1))) != 0;
    };
    const auto far_apart = [](int64_t date, int64_t next) { return next - date > 10; };
    file->all_named = file->dates && hours && hours->dated() && std::all_of(stamps->begin(), stamps->end(), named)
        && std::adjacent_find(stamps->begin(), stamps->end(), far_apart) == stamps->end();
    stamps->discard_pages();
    file->stamps = std::move(stamps);
    if (rows.ms <= 0 || !rows.count) return file;
    file->rows_from = rows.bars->timestamp;
    if (file->dates || how != RowStamps::plain) return file;

    // Here no stamp speaks of a date behind the one on which a bar opens, so the prices do, if rows trade on it by day.
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto* const end = rows.bars + rows.count;
    const auto row_from = [&](int64_t ms) { return std::lower_bound(rows.bars, end, ms, stamped_before); };
    const auto inside = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session); };
    for (std::size_t i = 0; i + 1 < count; ++i) {
        const auto opens = (*file->stamps)[i], next = inside((*file->stamps)[i + 1]);
        // Nearly every bar has that of the next date behind it.
        if (next - opens <= longest_day_ms) continue;
        const Bar &front = bars[i], &behind = bars[i + 1];
        const auto *const first = row_from(opens), *const own_rows = row_from(next);
        const bool opens_later = own_rows == end || own_rows->open == behind.open;
        const auto own_date = recurring_date(inside(opens), tz, session);
        auto date = own_date;
        const Bar* second = first;  // where the rows of that date begin
        bool with_next = false, lost = false;
        auto day = TradingCalendarScope::usual_day(inside(opens), tz, session);
        for (const auto* row = day ? row_from(day->until) : own_rows; row < own_rows; row = row_from(day->until)) {
            day = TradingCalendarScope::usual_day(row->timestamp, tz, session);
            if (!day || next < day->until) break;  // the next bar opens in this session
            const auto its = recurring_date(row->timestamp, tz, session);
            if (its == own_date) continue;  // a night apart and its day are one date
            if (its != date) {
                date = its;
                second = row;
            }
            const auto* const until = row_from(day->until);
            if (session_close_date(until[-1].timestamp + 1, tz) < its) continue;  // it trades in the evening alone
            with_next = with_next
                || (!opens_later && second->open == behind.open && holds_prices(behind, second, own_rows));
            lost = !with_next && (lost || (first < second && !holds_second_session(front, first, second, until)));
            if (with_next || lost) file->not_in_front.emplace_back(its, with_next);
        }
    }
    return file;
}

// Whether a file of weeks or months stamps each bar at the close of its first day. Then most of the first twenty are
// stamped at a close and have the next day in the same week or month. One stamped at its own end hasn't, nor has one
// stamped at the close in front of it. Without a break between two days a Monday opens at the time of Sunday's close,
// and nothing trades on the Sunday. A week whose Monday is off opens at the close of that day there. Such a bar among
// others says nothing of the file. With such a break neither does a stamp inside a session: the midnight of a place in
// the west can lie at the close in winter and an hour ahead of it in summer. The others tell it then. Such a midnight
// can also lie behind the close, and it stands for that one. `surely`: at least two of the bars have to show it, and
// each at the close of the very day with which the hours open its week or month.
static bool closes_first_days(const Bar* bars, std::size_t count, CalendarPeriod unit, const std::string& tz,
                              const std::string& session, bool surely) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    const bool breaks = hours && !hours->all_day() && !native_calendar::fills_the_day(*hours);
    const auto trades = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session) == ms; };
    int asked = 0, inside = 0;
    for (const Bar* bar = bars; bar != bars + std::min<std::size_t>(count, 20); ++bar) {
        const auto stamp = internal::close_behind_which(bar->timestamp, tz, session);
        const bool closes = closes_day_at(stamp, tz, session);
        asked += closes || !breaks || !trades(stamp - 1) || !trades(stamp);
        if (!closes) continue;
        const auto ended = session_period_open_ms(stamp - 1, tz, session, CalendarPeriod::DAY);
        if (first_traded_day_stamp_ms(ended, tz, session) != ended) continue;
        const auto next = first_traded_day_stamp_ms(session_covered_instant_ms(stamp, tz, session), tz, session);
        const auto opens = session_period_open_ms(stamp - 1, tz, session, unit);
        if (surely && first_traded_day_stamp_ms(opens, tz, session) != ended) continue;
        inside += internal::session_period_key(stamp - 1, tz, session, unit)
            == internal::session_period_key(next, tz, session, unit);
    }
    return 2 * inside > asked && (!surely || inside > 1);
}

namespace {
// Bars of a file beside the rows that they would be made of.
struct MadeOfRows {
    int asked = 0, by_volume = 0, by_prices = 0;

    // Without `volumes` or `closes` other rows would give the same volume or the same close.
    bool ask(const Bar& bar, const Bar* first, const Bar* behind, bool volumes, bool closes) {
        ++asked;
        if (bar.open != first->open) return false;
        Bar made = *first;
        for (const auto* row = first + 1; row != behind; ++row) {
            made.high = std::max(made.high, row->high);
            made.low = std::min(made.low, row->low);
            made.close = row->close;
            made.volume += row->volume;
        }
        // A sum of fractions can differ in its last digits.
        const bool volume = volumes && made.volume > 0
            && std::abs(bar.volume - made.volume) <= 1e-9 * made.volume;
        const bool prices = closes && bar.high == made.high && bar.low == made.low && bar.close == made.close;
        by_volume += volume;
        by_prices += !volume && prices;
        return volume || prices;
    }
    int alike() const { return by_volume + by_prices; }
    // One bar proves nothing by its prices alone, nor where all bars have the same volume.
    bool most(bool volumes_differ) const {
        return 2 * alike() > asked && ((volumes_differ && by_volume > 0) || alike() >= 3);
    }
};

// The same by the opening, the high and the low alone. A file can have no volumes, or one for every bar, and closes of
// the exchange's own, as from an auction. Such a close can lie above or below all the rows.
struct RangeOfRows {
    int asked = 0, held = 0;

    static std::pair<double, double> of(const Bar* row, const Bar* behind) {
        std::pair<double, double> range{row->high, row->low};
        for (++row; row < behind; ++row) {
            range.first = std::max(range.first, row->high);
            range.second = std::min(range.second, row->low);
        }
        return range;
    }
    static bool fits(const Bar& bar, const Bar* first, const Bar* behind) {
        if (first == behind || bar.open != first->open) return false;
        const auto [high, low] = of(first, behind);
        return bar.high == std::max(high, bar.close) && bar.low == std::min(low, bar.close);
    }
    void ask(const Bar& bar, const Bar* first, const Bar* behind) {
        ++asked;
        held += fits(bar, first, behind);
    }
    bool most() const { return held > 1 && 2 * held > asked; }
};

// Whether the volumes of a file can tell which rows a bar holds: not where it has none, or one for every bar.
bool volumes_differ(const std::vector<Bar>& bars) {
    const auto first = std::find_if(bars.begin(), bars.end(), [](const Bar& bar) { return bar.volume > 0; });
    return std::any_of(first, bars.end(), [&](const Bar& bar) {
        return bar.volume > 0 && bar.volume != first->volume;
    });
}
}  // namespace

internal::FileCut internal::file_cut(const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* rows,
                                     std::size_t count, const std::string& tz, const std::string& session,
                                     const SessionDates& days, int64_t& inner_stamp) {
    constexpr auto day = CalendarPeriod::DAY;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!rows || !count || unit == CalendarPeriod::NONE || !hours) return FileCut::none;
    const int opening = hours->dated() ? -1 : hours->origin_minutes();
    const auto* const symbol = TradingCalendarScope::symbol_in_force(tz, session);
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto minute_of = [&](int64_t ms) {
        struct tm local {};
        decompose_ms_local(ms, tz, local);
        return local.tm_hour * 60 + local.tm_min;
    };
    // A bar can open inside a date of the usual hours and still be a whole day of the market: Monday's on the evening
    // behind a Saturday that trades, or that of a date with an opening of its own. A file that is cut elsewhere has
    // one time of the day for all its days, which is none of the hours' openings and stands in none of the run's lists.
    const auto alike = [&](std::size_t one, std::size_t other) {
        const auto a = bars[one].timestamp, b = bars[other].timestamp;
        return (a - b) % kMsPerDay == 0 || minute_of(a) == minute_of(b);
    };
    const auto has_neighbour = [&](std::size_t i) {
        return (i > 0 && alike(i, i - 1)) || (i + 1 < bars.size() && alike(i, i + 1));
    };
    const auto cut_there = [&](std::size_t i) {
        const auto stamp = bars[i].timestamp;
        if (minute_of(stamp) == opening) return false;
        if (!symbol) return true;
        const TradingCalendarScope lists(nullptr, nullptr, symbol);
        const auto own = TradingCalendarScope::corrected_day(stamp, tz, session);
        return !own || own->bounds.open != stamp;
    };
    const auto* const end = rows + count;
    const auto opens_before = [](const Bar& row, int64_t ms) { return row.timestamp < ms; };
    // The next bar is near, so look for its first row in doubled steps.
    const auto row_from = [&](const Bar* row, int64_t ms) {
        for (std::ptrdiff_t step = 256; step < end - row; step *= 2) {
            if (row[step].timestamp >= ms) return std::lower_bound(row, row + step, ms, opens_before);
            row += step;
        }
        return std::lower_bound(row, end, ms, opens_before);
    };
    const auto next_period = [&](const Bar* row) {
        const auto own = session_period_key(row->timestamp, tz, session, unit);
        return std::partition_point(row, end, [&](const Bar& later) {
            return session_period_key(later.timestamp, tz, session, unit) <= own;
        });
    };
    // The first year of the file beside the rows shows such stamps in winter and in summer. A few of them tell it.
    constexpr std::size_t year = 366;
    constexpr int enough = 20;
    const auto first = static_cast<std::size_t>(
        std::lower_bound(bars.begin(), bars.end(), rows->timestamp, opens_before) - bars.begin());
    const auto until = std::min(bars.size(), first + year);
    const bool by_volumes = volumes_differ(bars);
    MadeOfRows from_stamp, up_to_stamp, date_behind;
    RangeOfRows range;
    // The rows from the bar before up to the stamp tell where that one ended. A date can have some without a volume,
    // and all of them at the last price of the day before.
    const auto ask_up_to = [&](std::size_t i, const Bar* at, int64_t opens, bool both) {
        const auto* const before = std::lower_bound(rows, at, bars[i - 1].timestamp, opens_before);
        if (before == at) return;
        const auto* const own = std::lower_bound(before, at, opens, opens_before);
        const bool volumes = std::any_of(own, at, [](const Bar& bar) { return bar.volume > 0; });
        const bool closes = own == before || own[-1].close != at[-1].close;
        from_stamp.ask(bars[i - 1], before, at, volumes, closes);
        if (both) up_to_stamp.ask(bars[i], before, at, volumes, closes);
        // Only a high or a low that nothing ahead of this date has reached tells that the bar has rows of it.
        if (own != before && RangeOfRows::of(before, own) != RangeOfRows::of(before, at))
            range.ask(bars[i - 1], before, at);
    };
    // Where no bar has the volume or the prices of its rows, the range is asked for as often.
    const auto asks_on = [&] {
        return (date_behind.asked < enough && from_stamp.asked < enough)
            || (range.asked < enough && !from_stamp.alike() && !date_behind.alike() && !up_to_stamp.alike());
    };
    struct Lone {
        std::size_t bar;
        const Bar* at;
        int64_t opens;
    };
    std::vector<Lone> lone;  // the bars of days that are stamped inside a date at no time of their neighbours
    const auto* row = rows;
    for (auto i = first; i < until && asks_on(); ++i) {
        // Nearly every file stamps its bars where the hours open.
        const auto stamp = bars[i].timestamp;
        if (session_period_open_ms(stamp, tz, session, day) == stamp) continue;
        row = row_from(row, stamp);
        const auto* const at = row;
        if (at == end) break;
        const auto* const listed = dated_session(days, at->timestamp);
        auto opens = listed ? listed->first : session_period_open_ms(at->timestamp, tz, session, day);
        // A week or a month holds the dates before this one, too, and one of them can have the row ahead of the stamp.
        if (unit != day && opens < stamp && at != rows && at[-1].timestamp < opens)
            opens = session_period_open_ms(at->timestamp, tz, session, unit);
        if (at == rows || at[-1].timestamp < opens || !cut_there(i)) continue;
        if (unit == day && !has_neighbour(i)) {
            if (i > first && lone.size() < enough) lone.push_back({i, at, opens});
            continue;
        }
        if (!from_stamp.asked && !date_behind.asked) inner_stamp = stamp;
        // The data can end inside the date, week or month behind. Then the bar on file can hold more.
        if (const auto* const next = next_period(at); next != end) {
            const auto* const behind = next_period(next);
            if (!date_behind.ask(bars[i], next, behind, true, true) && behind == end) --date_behind.asked;
        }
        if (i > first) ask_up_to(i, at, opens, true);  // the bar before the first one began ahead of the rows
    }
    // In a short file days off and missing rows can lie between all the bars that are stamped at the cut. Then two of
    // them anywhere show its time of the day, and the bars in front of them have just the rows up to there. The early
    // closes of a file that stamps its bars at their ends have one time, too, but no bar before them has these rows.
    if (!from_stamp.asked && !date_behind.asked) {
        std::optional<int64_t> cut;
        for (const Lone& one : lone) {
            const bool twice = std::any_of(lone.begin(), lone.end(), [&](const Lone& other) {
                return other.bar != one.bar && alike(one.bar, other.bar);
            });
            if (!twice) continue;
            if (!cut) cut = bars[one.bar].timestamp;
            ask_up_to(one.bar, one.at, one.opens, false);
        }
        if (from_stamp.most(by_volumes) || range.most()) inner_stamp = *cut;
    }
    if (from_stamp.most(by_volumes)) return FileCut::at_stamps;
    if (date_behind.most(by_volumes)) return FileCut::next_date;
    if (up_to_stamp.most(by_volumes)) return FileCut::at_ends;
    return range.most() ? FileCut::at_stamps : FileCut::none;
}

// Where a file that has cut a bar at `cut` cuts the one behind `stamp`, which is no earlier.
static int64_t next_cut(int64_t stamp, int64_t cut, CalendarPeriod unit) {
    if (unit != CalendarPeriod::MONTH) {
        const auto length = (unit == CalendarPeriod::WEEK ? 7 : 1) * kMsPerDay;
        return stamp + length - (stamp - cut) % length;
    }
    // A month begins at that place's midnight, up to 14 hours ahead of that of UTC or 12 behind it.
    const auto month_of = [](int64_t ms) { return internal::month_period(floor_div(ms, kMsPerDay), 1); };
    const auto ahead = cut - month_of(cut + 14 * detail_clock::kMsPerHour).first * kMsPerDay;
    return (month_of(stamp - ahead).last + 1) * kMsPerDay + ahead;
}

std::optional<std::vector<Bar>> internal::priced_as_rows(
        const std::vector<Bar>& bars, CalendarPeriod unit, const FinerBars& rows, const std::string& tz,
        const std::string& session, std::optional<FileCut>& cut) {
    constexpr auto day = CalendarPeriod::DAY;
    if (unit == CalendarPeriod::NONE || !rows.bars || !rows.count || rows.ms <= 0
        || !native_calendar::kept_calendar(session, tz)) return {};
    // A week or a month has few bars, and one long shape in a trend. So it goes by the days on file.
    if (unit == day) cut = FileCut::none;
    else if (cut && *cut != FileCut::at_stamps) return {};
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto* const end = rows.bars + rows.count;
    const auto from = [&](int64_t ms) { return std::lower_bound(rows.bars, end, ms, stamped_before); };
    const auto first_of = [&](const Bar& row) {
        return from(session_period_open_ms(row.timestamp, tz, session, unit));
    };
    // The first row behind the day, the week or the month of this one. It is near, so look for it in doubled steps.
    const auto behind = [&](const Bar* row) {
        const auto key = [&](const Bar& one) { return session_period_key(one.timestamp, tz, session, unit); };
        const auto own = key(*row);
        std::ptrdiff_t step = 64;
        for (; step < end - row && key(row[step]) <= own; step *= 2) row += step;
        return std::partition_point(row, row + std::min<std::ptrdiff_t>(step, end - row),
                                    [&](const Bar& one) { return key(one) <= own; });
    };
    enum Way : std::size_t { whole, cut_there, rest, next_one, one_before, ended_there, ways };
    struct Reading {
        const Bar *first, *behind;
        Way way;
    };
    // The rows that a bar can hold, or only those from its stamp up to the next one. The rows have one at its stamp or
    // behind it.
    const auto readings = [&](std::size_t i, bool all) {
        const auto stamp = bars[i].timestamp, over = next_cut(stamp, stamp, unit);
        const auto next = i + 1 < bars.size() ? bars[i + 1].timestamp : over;
        const auto* const at = from(stamp);
        // A file can leave the short day behind this one out.
        std::array<Reading, 7> found{{{at, from(next), cut_there}, {at, from(std::min(next, over)), cut_there}}};
        if (!all) return found;
        const auto *const first = first_of(*at), *const later = behind(at);
        found[2] = {first, later, whole};
        found[3] = {at, later, rest};
        found[4] = {later, later == end ? end : behind(later), next_one};
        found[5] = {first == rows.bars ? first : first_of(first[-1]), first, one_before};
        found[6] = {i > 0 ? from(bars[i - 1].timestamp) : at, at, ended_there};
        return found;
    };
    // Nearly every file stamps its bars where the hours open, or at a midnight at which nothing trades. One that is cut
    // elsewhere can do so for half a year, until the clocks change. So a few of its days are enough to find the others.
    const auto plain = [&](int64_t stamp) {
        return session_period_open_ms(stamp, tz, session, day) == stamp
            || (minutes_by_clock(stamp, tz) % 1440 == 0 && session_covered_instant_ms(stamp, tz, session) != stamp);
    };
    constexpr std::size_t year = 366;
    const auto beside = static_cast<std::size_t>(
        std::lower_bound(bars.begin(), bars.end(), rows.bars->timestamp, stamped_before) - bars.begin());
    const auto until = std::min(bars.size(), beside + year);
    const std::size_t step = unit == day ? 5 : 1;
    auto begin = beside;
    while (begin < until && plain(bars[begin].timestamp)) begin += step;
    const auto joined = [](const Reading& one) {
        Bar made = *one.first;
        for (const auto* row = one.first + 1; row < one.behind; ++row) {
            made.high = std::max(made.high, row->high);
            made.low = std::min(made.low, row->low);
            made.volume += row->volume;
        }
        made.close = one.behind[-1].close;
        return made;
    };
    // The file can have fewer decimals than the rows. So its prices are compared as it rounds them.
    double scale = 1;
    for (auto i = begin; i < std::min(until, begin + 10); ++i)
        for (const double price : {bars[i].open, bars[i].high, bars[i].low, bars[i].close})
            while (scale < 1e9 && std::abs(price * scale - std::round(price * scale)) > 1e-5) scale *= 10;
    const auto same = [scale](double one, double other) {
        return one == other || std::round(one * scale) == std::round(other * scale);
    };
    // Whether a bar is made of some rows of a date, as of the regular hours of a share, but for a close of its own.
    const auto made_of_some = [&same](const Bar& bar, const Reading& date, bool own_close) {
        for (const auto* first = date.first; first < date.behind; ++first) {
            if (!same(first->open, bar.open)) continue;
            auto high = bar.close, low = bar.close;
            for (const auto* row = first; row < date.behind; ++row) {
                high = std::max(high, row->high);
                low = std::min(low, row->low);
                const bool at_high = same(high, bar.high), at_low = same(low, bar.low);
                if (at_high && at_low && (own_close || same(row->close, bar.close))) return true;
                if ((high > bar.high && !at_high) || (low < bar.low && !at_low)) break;
            }
        }
        return false;
    };
    const std::vector<Bar> as_it_is;
    const bool by_volumes = volumes_differ(bars);
    // The bars, those made of some rows, also of some of their own date, and those that open with one of these.
    int asked = 0, made = 0, dates = 0, opens = 0;
    for (auto i = begin; i < until && asked < 10 && from(bars[i].timestamp) != end; ++i) {
        ++asked;
        const Bar& bar = bars[i];
        bool its_opening = false, its_rows = false, its_date = false;
        const auto all = readings(i, true);
        for (const Reading& one : all) {
            if (one.first >= one.behind || !same(one.first->open, bar.open)) continue;
            its_opening = true;
            const auto own = joined(one);
            // Volumes that fit once say themselves which rows the bars hold. The rows up to the next stamp come first.
            if (by_volumes && own.volume > 0 && std::abs(bar.volume - own.volume) <= 1e-9 * own.volume) {
                if (one.way == whole || one.way == rest) return as_it_is;
                return {};
            }
            if (!same(own.high, bar.high) || !same(own.low, bar.low) || !same(own.close, bar.close)) continue;
            its_date = its_date || (!its_rows && (one.way == whole || one.way == rest));
            its_rows = true;
        }
        for (const Reading& one : all) {
            const bool date = one.way == whole || one.way == next_one || one.way == one_before;
            if (its_rows || !date || !made_of_some(bar, one, !its_opening)) continue;
            its_date = one.way == whole;
            its_rows = true;
        }
        opens += its_opening;
        made += its_rows;
        dates += its_date;
    }
    // Then the prices of the rows have told it. The run reads whole dates, or some rows of them, right as they are.
    if (asked > 0 && 2 * dates >= asked) return as_it_is;
    if (2 * made >= asked) return {};
    // A file of the same source has the openings, the highs and the lows of its rows, but for its own closes. So there
    // these have to fit, and a bar for which no rows do speaks against them all.
    const bool same_source = 2 * opens >= asked;
    // Adjusted prices lie beside those of the rows by one distance or by one factor, and always on one side. So the
    // shape of a bar counts and not its height: how far its four distances, or its four ratios, lie from their middle.
    const auto apart_from = [](const Bar& bar, const Bar& rows_of) {
        const auto spread = [](std::array<double, 4> off) {
            std::sort(off.begin(), off.end());
            return off[3] + off[2] - off[1] - off[0];
        };
        const auto distance = spread({bar.open - rows_of.open, bar.high - rows_of.high, bar.low - rows_of.low,
                                      bar.close - rows_of.close});
        if (!(bar.low > 0) || !(rows_of.low > 0)) return distance;
        return std::min(distance, rows_of.close * spread({bar.open / rows_of.open, bar.high / rows_of.high,
                                                          bar.low / rows_of.low, bar.close / rows_of.close}));
    };

    struct Nearest {
        Bar prices{};
        std::array<bool, ways> way{};  // each of those with these prices
        bool any = false, clear = false;
    };
    const auto nearest = [&](std::size_t i) {
        Nearest found;
        bool others = false;  // whether some rows have other prices. Else nothing is told.
        auto apart = std::numeric_limits<double>::infinity(), other = apart;
        for (const Reading& one : readings(i, true)) {
            if (one.first >= one.behind) continue;
            if (same_source && !RangeOfRows::fits(bars[i], one.first, one.behind)) {
                others = true;
                continue;
            }
            const auto its_rows = joined(one);
            const Bar& best = found.prices;
            if (found.any && its_rows.open == best.open && its_rows.high == best.high && its_rows.low == best.low
                && its_rows.close == best.close) {
                found.way[one.way] = true;
                continue;
            }
            others = others || found.any;
            const auto its = apart_from(bars[i], its_rows);
            if (its < apart) {
                other = std::exchange(apart, its);
                found = {its_rows, {}, true, false};
                found.way[one.way] = true;
            } else {
                other = std::min(other, its);
            }
        }
        // A shape that is off by more than the bar is high is none.
        found.clear = others && 2 * apart < other && apart <= bars[i].high - bars[i].low;
        return found;
    };
    // One file has one way for all its bars. Those that lie clearly nearest to some rows tell it. Of the days three in
    // four have to agree, and at least five. Weeks and months alone on file have to agree all. Of these it takes five,
    // or three with the prices of their rows. Bars that aren't clear say nothing for or against a way. Of two ways with
    // as many votes the first one counts: where the cut lies in a pause between two days, the rows up to the next stamp
    // and those up to the end of the date are the same ones. And where a day on file has the first rows of the next one
    // behind it, as a Friday those of a Sunday's evening, some files have them in this bar and others in none.
    std::array<int, ways> votes{};
    int speak = 0, with_evening = 0, without = 0;
    asked = 0;
    const bool by_days = unit != day && cut;
    for (auto i = begin; !by_days && i < until && asked < (same_source ? 20 : 60)
         && from(bars[i].timestamp) != end; ++i) {
        if (plain(bars[i].timestamp)) continue;
        ++asked;
        const auto one = nearest(i);
        if (!one.clear && (one.any || !same_source)) continue;
        ++speak;
        for (std::size_t way = 0; way < ways; ++way) votes[way] += one.way[way];
        if (same_source && speak - votes[cut_there] > (unit == day ? 5 : 0)) return {};
        const auto both = readings(i, false);
        if (both[1].first >= both[1].behind || both[0].behind == both[1].behind) continue;
        const auto with = apart_from(bars[i], joined(both[0])), alone = apart_from(bars[i], joined(both[1]));
        with_evening += 2 * with < alone;
        without += 2 * alone < with;
    }
    auto its = static_cast<Way>(std::max_element(votes.begin(), votes.end()) - votes.begin());
    if (by_days) {
        its = cut_there;
    } else {
        const int least = unit != day && same_source ? 3 : 5;
        if (votes[its] < least || (unit == day ? 4 * votes[its] < 3 * speak : votes[its] < speak)) return {};
        if (unit == day)
            cut = its == cut_there ? FileCut::at_stamps
                : votes[cut_there] == votes[its] ? FileCut::untold : FileCut::none;
    }
    // Where the openings are those of the rows, they tell every way but this one by themselves.
    bool right = its == rest || (same_source && its != cut_there);
    // Nor does a whole date need more than a midnight of the exchange or of UTC for its stamp.
    if (its == whole && !right) {
        right = true;
        for (auto i = begin; right && i < until; i += step) right = TradingPeriod::only_a_date(bars[i].timestamp, tz);
    }
    if (right) {
        // Where the prices hardly move, the rows up to the next stamp can have the same ones. Then nothing tells it.
        if (votes[cut_there] == votes[its]) return {};
        return as_it_is;
    }
    auto priced = bars;
    for (auto i = beside; i < bars.size() && from(bars[i].timestamp) != end; ++i) {
        // A whole date can hold the rows of a holiday, too, and the data can end inside the last bar. So these take
        // prices only if they are clear. Else they stay as they are.
        if (its != cut_there || i + 1 == bars.size() || from(bars[i + 1].timestamp) == end) {
            const auto one = nearest(i);
            if (one.clear && one.way[its]) take_prices(priced[i], one.prices);
            continue;
        }
        // From stamp to stamp a bar holds all rows, but for that evening.
        const auto both = readings(i, false);
        if (both[0].first >= both[0].behind) continue;
        const auto all = joined(both[0]);
        const auto its_own = both[1].first < both[1].behind ? joined(both[1]) : all;
        const auto with = apart_from(bars[i], all), alone = apart_from(bars[i], its_own);
        const bool evening = with_evening > without ? 2 * alone >= with : 2 * with < alone;
        take_prices(priced[i], evening ? all : its_own);
    }
    return priced;
}

const Bar* internal::open_behind_file(std::vector<int64_t>& openings, int64_t ends, const Bar* rows,
                                      std::size_t count) {
    openings.erase(openings.begin(), std::lower_bound(openings.begin(), openings.end(), ends));
    const auto* const row = std::lower_bound(rows, rows + count, ends, stamped_before);
    if (row == rows + count || (!openings.empty() && openings.front() <= row->timestamp)) return nullptr;
    openings.insert(openings.begin(), row->timestamp);
    return row;
}

// Whether the session at `ms` trades. Hours that name no days have one on the dates of a weekend as well.
static bool trades_by_hours(int64_t ms, const std::string& tz, const std::string& session) {
    const auto opens = session_period_open_ms(ms, tz, session, CalendarPeriod::DAY);
    return first_traded_day_stamp_ms(opens, tz, session) == opens;
}

// The last moment from `from` up to `until` at which the hours trade, or `until` if they go on there. None if they
// trade nothing in between.
static std::optional<int64_t> last_traded_until(int64_t from, int64_t until, const std::string& tz,
                                                const std::string& session) {
    std::optional<int64_t> last;
    while (from < until) {
        const auto at = session_covered_instant_ms(from, tz, session);
        if (at < from || at >= until) break;
        const auto close = session_period_close_ms(at, tz, session, CalendarPeriod::DAY);
        const bool trades = trades_by_hours(at, tz, session);
        if (trades && close >= until) return until;
        if (trades && close > at) last = close;
        from = close > at ? close : at + kMsPerDay;  // a date without hours closes where it opens
    }
    return last;
}

std::shared_ptr<const SessionDates> internal::periods_on_file(
        const std::vector<Bar>& bars, CalendarPeriod unit, const FinerBars& rows, std::vector<int64_t>& behind,
        const SessionDates& listed, const SymInfo& symbol) {
    constexpr auto day = CalendarPeriod::DAY;
    const auto &tz = symbol.timezone, &session = symbol.session;
    if (bars.empty() || !rows.bars || rows.ms <= 0) return nullptr;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    // The last moment ahead of `until` at which the hours trade, or `until` if they go on there. No row lies behind it.
    const auto trades_until = [&](int64_t opens, int64_t until) {
        const auto last = last_traded_until(opens, until, tz, session);
        if (last == until) return until;
        // The last row can lie on a date that the hours leave out, such as a Saturday of which nobody has told the run.
        // Then the bar goes on up to the close of that session, for the file can have more of it than the rows.
        const auto shown = rows.count ? rows.bars[rows.count - 1].timestamp : opens - 1;
        if (shown < last.value_or(opens)) return last.value_or(until);
        const auto its = TradingCalendarScope::usual_day(shown, tz, session);
        return its && shown < its->close ? std::min(its->close, until) : until;
    };
    SessionDates::Values periods;
    periods.reserve(bars.size() + 1);
    const auto* const end = rows.bars + rows.count;
    const auto* row = rows.bars;
    // A row is over with the market, also ahead of its full width: at 15:35 if that is the close and it opens at 15:20.
    const auto end_of_row = [&](int64_t opens) {
        const TradingCalendarScope dates(nullptr, &listed, &symbol);
        const auto until = opens + rows.ms;
        const auto its = trading_day_at(opens, tz, session);
        for (auto part = its ? its->parts.size() : 0; part-- > 0;)
            if (its->parts[part].from < until && opens < its->parts[part].to) return std::min(until, its->parts[part].to);
        return until;
    };
    // A file is cut between a stamp and the row ahead of it. The newest stamp of those that are nearest to that row is
    // the cut. Any other one can be that of a later first row, as where a day opens late.
    auto cut = bars.back().timestamp, nearest = std::numeric_limits<int64_t>::max();
    const auto add = [&](int64_t opens, int64_t until) {
        row = std::lower_bound(row, end, until, stamped_before);
        if (row == end) {
            until = trades_until(opens, until);
        } else if (row != rows.bars && row[-1].timestamp >= opens) {
            const auto apart = std::max<int64_t>(until - row[-1].timestamp - rows.ms, 0);
            if (apart <= nearest) {
                nearest = apart;
                cut = until;
            }
            until = std::min(until, end_of_row(row[-1].timestamp));
        }
        periods.emplace_back(opens, until);
    };
    const auto from = [&](int64_t ms) { return std::lower_bound(rows.bars, end, ms, stamped_before); };
    const auto made = [](const Bar& bar, const Bar* first, const Bar* behind, bool volumes, bool prices) {
        return first != behind && MadeOfRows{}.ask(bar, first, behind, volumes, prices);
    };
    // Beside a close of the exchange's own a bar shows its rows by the high and the low, if no volume can tell them.
    const auto fits = [by_volumes = volumes_differ(bars)](const Bar& bar, const Bar* first, const Bar* behind) {
        return !by_volumes && RangeOfRows::fits(bar, first, behind);
    };
    // A file can have no day for what trades ahead of a stamp in the same session, as where it leaves out the short day
    // of a Sunday. Then this trading is of the day with that stamp. The day before is over a day behind its own one:
    // nothing trades from there up to this session, and it has the volume, or the high, the low and the close, of its
    // rows up to there. A day that has the later rows itself lasts to the next stamp, as one of 25 hours where a clock
    // changes. There a close of the exchange's own can be the high of the day and hide those rows. So only behind a
    // date that the file lacks the high and the low are enough without the close. The list of all trading days, or an
    // entry for that date, can open it sooner than the usual hours do.
    const auto told_opening = [&](int64_t stamp) -> std::optional<int64_t> {
        if (const auto* const own = dated_session(listed, stamp)) return own->first;
        const TradingCalendarScope lists(nullptr, nullptr, &symbol);
        const auto own = TradingCalendarScope::corrected_day(stamp, tz, session);
        return own && !own->carried ? std::optional<int64_t>(own->bounds.open) : std::nullopt;
    };
    const auto opening = [&](std::size_t i) {
        const Bar& before = bars[i - 1];
        const auto stamp = bars[i].timestamp, over = before.timestamp + kMsPerDay;
        if (stamp <= over || session_covered_instant_ms(stamp, tz, session) != stamp) return stamp;
        auto opens = session_period_open_ms(stamp, tz, session, day);
        if (const auto told = told_opening(stamp); told && over <= *told) opens = std::min(opens, *told);
        if (unit != day) {
            // So is a week or a month in front of such a Sunday. The next one opens with the row at its stamp then. If
            // it can have opened with the Sunday's, the file leaves nothing out, and this one lasts up to that stamp.
            const auto *const first = from(before.timestamp), *const sunday = from(opens), *const there = from(stamp);
            const bool closed = sunday != end && first < sunday && sunday->timestamp < stamp
                && opens - sunday[-1].timestamp > kMsPerDay;
            const bool left_out = closed && there != end && bars[i].open == there->open && bars[i].open != sunday->open;
            return left_out && made(before, first, sunday, true, true) && !made(before, first, there, true, true)
                ? opens : stamp;
        }
        const auto *const first = from(before.timestamp), *const later = from(over);
        const bool closed = over <= opens && (later == end || (opens <= later->timestamp && later->timestamp < stamp));
        const bool lacks_date = stamp - before.timestamp > longest_day_ms;
        const bool ends_there = closed && (made(before, first, later, true, true)
            || (lacks_date && fits(before, first, later) && !made(before, first, from(stamp), false, true)));
        return ends_there ? opens : stamp;
    };
    auto opens = bars.front().timestamp;
    for (std::size_t i = 1; i < bars.size(); ++i) {
        const auto next = opening(i);
        add(opens, next);
        if (cut == next) cut = bars[i].timestamp;
        opens = next;
    }
    const auto last = bars.back().timestamp;
    auto last_until = next_cut(last, cut, unit);
    // A file can have one and the same volume for every bar. The bar before the last one shows it.
    const auto volumes = [&] {
        const auto* const before = bars.size() > 1 ? &bars[bars.size() - 2] : nullptr;
        return before && made(*before, from(before->timestamp), from(periods.back().second), true, false);
    };
    // A last close above or below all rows can be the price of a later one that the data don't have. It is the
    // exchange's own only if the bar before the last one shows that the file has such closes.
    const auto last_fits = [&](const Bar* until) {
        const auto* const before = bars.size() > 1 ? &bars[bars.size() - 2] : nullptr;
        if (!before) return false;
        const auto *const first = from(before->timestamp), *const behind_it = from(periods.back().second);
        return fits(*before, first, behind_it) && !made(*before, first, behind_it, false, true)
            && fits(bars.back(), from(last), until);
    };
    // That place or the exchange can have changed its clock since `cut`, or rows are missing in front of the last bars.
    // Then the last bar begins with a cut itself, and the hour of the older one comes too early. The bar ends there
    // only if the rows up to it have its volume, or its high, its low and its close, as where it is stamped at a first
    // price that has come later than the cut. Nor does it end there if the rows up to the later hour have these, too.
    if (const auto later = next_cut(last, last, unit); last_until < later) {
        const auto *const first = from(last), *const sooner = from(last_until), *const behind_it = from(later);
        const auto holds = [&](const Bar* until) { return made(bars.back(), first, until, volumes(), true); };
        const bool more = sooner != behind_it;
        const bool ends_there = !(more && holds(behind_it))
            && (holds(sooner) || (last_fits(sooner) && !(more && fits(bars.back(), first, behind_it))));
        if (!ends_there) last_until = later;
    }
    // The next cut can lie in the first session behind the last one of this week or month, as on a Monday at noon. If
    // the data end ahead of it and the bar is made of the rows up to there, the bar is over with that last session. It
    // can be stamped on the last date of the week or month before, and three days later it is on a date of its own.
    if (unit != day) {
        const auto own = session_covered_instant_ms(last + 3 * kMsPerDay, tz, session);
        const auto closes = session_period_last_traded_close_ms(own, tz, session, unit);
        if (closes < last_until && from(closes) == end
            && (made(bars.back(), from(last), end, volumes(), true) || last_fits(end)))
            last_until = closes;
    }
    // A day can be longer than from one cut to the next, as that of a Monday which opens on its Saturday. The last one
    // on file lasts up to its close as well, if the file hasn't cut the one like it that came before.
    const auto long_day = [&](int64_t stamp) -> std::optional<int64_t> {
        const auto closes = session_period_close_ms(stamp, tz, session, day);
        return closes - stamp > longest_day_ms && session_period_open_ms(stamp, tz, session, day) == stamp
            ? std::optional<int64_t>(closes) : std::nullopt;
    };
    if (const auto closes = unit == day ? long_day(last) : std::nullopt) {
        auto next = bars.size() - 1;
        while (next > 0 && !long_day(bars[next - 1].timestamp)) --next;
        if (!next || *long_day(bars[next - 1].timestamp) <= bars[next].timestamp)
            last_until = std::max(last_until, *closes);
    }
    add(opens, last_until);
    if (const auto* const rest = open_behind_file(behind, periods.back().second, rows.bars, rows.count))
        add(rest->timestamp, behind.size() > 1 ? behind[1]
                                               : session_period_close_ms(rest->timestamp, tz, session, unit));
    return std::make_shared<const SessionDates>(std::move(periods));
}

// Where the first session of a week or a month opens by the hours, if the stamp lies inside that session.
static std::optional<int64_t> cut_session(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                          const std::string& session) {
    const auto opens = session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY);
    const bool cuts = opens < stamp && session_covered_instant_ms(stamp, tz, session) == stamp
        && session_period_open_ms(stamp, tz, session, unit) == opens;
    return cuts ? std::optional<int64_t>(opens) : std::nullopt;
}

// Where the session opens for which the usual hours count a day with this stamp.
static int64_t counted_session(int64_t stamp, const std::string& tz, const std::string& session) {
    const auto opens = session_period_open_ms(session_covered_instant_ms(stamp, tz, session), tz, session,
                                              CalendarPeriod::DAY);
    return first_traded_day_stamp_ms(opens, tz, session);
}

// The session around a stamp, if by the usual hours it is the last one of its week or its month.
static std::optional<internal::LateDay> last_session_around(int64_t stamp, CalendarPeriod unit, const std::string& tz,
                                                            const std::string& session) {
    const auto opens = counted_session(stamp, tz, session);
    if (stamp <= opens || session_covered_instant_ms(stamp, tz, session) != stamp) return std::nullopt;
    const auto closes = session_period_close_ms(stamp, tz, session, CalendarPeriod::DAY);
    const auto period = [&](int64_t ms) { return internal::session_period_key(ms, tz, session, unit); };
    return period(counted_session(closes, tz, session)) == period(opens)
        ? std::nullopt : std::optional(internal::LateDay{opens, closes, stamp});
}

std::optional<internal::LateDay> internal::bar_behind_next_stamp(
        const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* days, std::size_t count, bool by_stamps,
        const std::string& tz, const std::string& session) {
    if (unit < CalendarPeriod::WEEK || !days || !count || !native_calendar::kept_calendar(session, tz))
        return std::nullopt;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto* const end = days + count;
    const auto in_data = std::upper_bound(bars.begin(), bars.end(), days->timestamp,
                                          [](int64_t ms, const Bar& bar) { return ms < bar.timestamp; });
    std::optional<LateDay> found;
    int asked = 0, behind = 0;
    // First those that don't have the prices of the rows. Nearly no file has one, and the calendar isn't asked then.
    for (const bool agrees : {false, true}) {
        int left = 100;  // a file is alike all the time
        for (auto bar = in_data; bar != bars.end() && left > 0; ++bar) {
            const auto* const row = std::lower_bound(days, end, bar->timestamp, stamped_before);
            if (row == end) break;
            if (bar == bars.begin() || row->timestamp != bar->timestamp || row[-1].timestamp < bar[-1].timestamp
                || (!by_stamps && date_by_label(bar->timestamp, tz))) continue;
            --left;
            const auto closes_apart = std::abs(bar[-1].close - row[-1].close);
            const auto opens_apart = std::abs(bar->open - row->open);
            if ((closes_apart == 0 || opens_apart == 0) != agrees) continue;
            const auto late = last_session_around(bar->timestamp, unit, tz, session);
            if (!late) continue;
            ++asked;
            // The bars of another source have prices of their own, and each lies near those of its days. Two bars that
            // meet inside a day lie nearer to each other.
            if (agrees || closes_apart + opens_apart <= std::abs(bar->open - bar[-1].close)) continue;
            ++behind;
            if (!found) found = late;
        }
        if (!found) return std::nullopt;
    }
    return 2 * behind > asked ? found : std::nullopt;
}

bool internal::closes_behind_days(const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* days,
                                  std::size_t count, const std::string& tz, const std::string& session,
                                  bool* own_prices) {
    if (unit < CalendarPeriod::WEEK || !days || !count) return false;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto* const end = days + count;
    const bool nights = night_ahead(tz, session) != nullptr;
    struct Cut {
        const Bar *before, *row;  // the bar in front of a stamp, and the day that the stamp cuts
        bool in_pause;            // whether the stamp lies between a night and the day behind it
        bool next_date;           // whether this night has begun on the evening right ahead of the stamp
    };
    std::vector<Cut> cuts;
    // How far the highs and the lows of the file lie from those of the days. Only a day that no stamp cuts tells it:
    // whether the bar has the price of another one is the very question.
    double off = 0;
    int known = 0, same = 0;
    for (std::size_t i = 1; i < bars.size(); ++i) {
        const Bar& before = bars[i - 1];
        const auto stamp = bars[i].timestamp;
        if (stamp <= days->timestamp || end[-1].timestamp + kMsPerDay < stamp) continue;
        const auto opens = cut_session(stamp, unit, tz, session);
        const auto* const row = opens ? std::lower_bound(days, end, *opens, stamped_before) : end;
        if (row == end || row == days || row->timestamp >= stamp || row[-1].timestamp < before.timestamp) continue;
        const bool in_pause = nights
            && !(session_trades_at(session, tz, stamp - 1) && session_trades_at(session, tz, stamp));
        cuts.push_back({&before, row, in_pause, stamp - *opens < kMsPerDay});
        const auto* const whole = std::lower_bound(days, row, before.timestamp, stamped_before);
        if (whole == days) continue;  // the data begin inside the bar
        const auto [high, low] = RangeOfRows::of(whole, row);
        if (high >= std::max(whole[-1].high, row->high)) {
            off += std::abs(before.high - high);
            same += before.high == high;
            ++known;
        }
        if (low <= std::min(whole[-1].low, row->low)) {
            off += std::abs(before.low - low);
            same += before.low == low;
            ++known;
        }
    }
    if (own_prices) *own_prices = 2 * same > known;
    // Days that are cut elsewhere themselves show it by a Sunday's short one, in one session with the Monday behind it.
    const auto in_one_session = [&](const Bar& one, const Bar& next) {
        const auto opening_of = [&](const Bar& row) {
            return session_period_open_ms(session_covered_instant_ms(row.timestamp, tz, session), tz, session,
                                          CalendarPeriod::DAY);
        };
        return opening_of(one) == opening_of(next);
    };
    const auto* const month = days + std::min<std::size_t>(count, 30);
    bool holds_days = off > 0 && std::adjacent_find(days, month, in_one_session) == month;
    // A file can be made of such days and count the short one with the day behind it. Then the week or month before
    // closes with the last whole day, and the next one opens with the short one.
    if (off > 0 && !holds_days) {
        int with_the_next = 0;
        for (const Cut& cut : cuts) {
            const auto* const row = cut.row;
            if (row + 1 == end || !in_one_session(*row, row[1])) continue;
            const auto apart = [&](const Bar& last, const Bar& first) {
                return std::abs(cut.before->close - last.close) + std::abs(cut.before[1].open - first.open);
            };
            with_the_next += apart(row[-1], *row) < apart(*row, row[1]) ? 1 : -1;
        }
        holds_days = with_the_next > 0;
    }
    const double away = holds_days ? 2 * off / known : 0;
    // Over the pause between a night and its day, and mostly over a weekend with it, the two prices can lie far from
    // each other. So how far they do says nothing there once the file shows that a stamp divides a day: one of the two
    // bars has its high and not its low, and the other one its low and not its high. In a file of whole days each day
    // lies in one bar, also with openings and closes of the exchange's own. The bar in front can end with this day
    // itself, as with a Saturday that trades. But it can't if the night has begun on the evening right ahead of the
    // stamp. Then it is enough that the next bar lacks a price which the one in front has.
    const auto divided = [&](const Cut& cut) {
        const Bar &before = *cut.before, &next = cut.before[1], &day = *cut.row;
        const bool high = day.high <= before.high + away, next_high = day.high <= next.high + away;
        const bool low = before.low - away <= day.low, next_low = next.low - away <= day.low;
        const bool lacks = (high && !next_high) || (low && !next_low);
        return cut.in_pause && lacks && (cut.next_date || (high != low && next_high != next_low));
    };
    const bool divides = known > 0 && (off == 0 || holds_days) && std::any_of(cuts.begin(), cuts.end(), divided);
    int with_a_day = 0, behind = 0;
    for (const Cut& cut : cuts) {
        const auto* const row = cut.row;
        const auto close = cut.before->close, open = cut.before[1].open,
                   step = divides && cut.in_pause ? away : std::max(std::abs(open - close), away);
        const auto near = [&](double price, double of_day) {
            return price == of_day || std::abs(price - of_day) < step;
        };
        // A Saturday that trades and a Sunday's short day can lie between the last day of the one and the first whole
        // one of the other.
        const bool dated = std::any_of(row - std::min<std::ptrdiff_t>(3, row - days), row + 1,
            [&](const Bar& day) { return near(close, day.close) || near(open, day.open); });
        const auto inside = [&](double price) { return row->low <= price && price <= row->high; };
        ++(!dated && inside(close) && inside(open) ? behind : with_a_day);
    }
    return behind > with_a_day && (away == 0 || behind > 2);
}

// The same where the exchange has closes of its own, as from an auction. Only the opening prices are left there. A
// stamp at midnight can just write a date, and then the bar opens with the first row of the session around it. Where
// the file is cut there, it opens with the row at the stamp. Gives the first of these stamps, or none. One bar can have
// that price by chance. And whole weeks and months open so, too, where the file leaves out the few hours of a Sunday.
// So one of the bars has to begin without days off in front of it.
static std::optional<int64_t> opens_at_midnights(const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* rows,
                                                 const Bar* end, const std::string& tz, const std::string& session) {
    const auto period_of = [&](int64_t ms) {
        return internal::session_period_key(session_covered_instant_ms(ms, tz, session), tz, session, unit);
    };
    std::optional<int64_t> cut;
    int there = 0, elsewhere = 0;
    bool goes_on = false;  // whether one of them begins a day after the one before
    for (std::size_t i = 1; i < bars.size(); ++i) {
        const auto stamp = bars[i].timestamp;
        if (!date_by_label(stamp, tz) || session_covered_instant_ms(stamp, tz, session) != stamp) continue;
        const auto opens = session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY);
        const auto* const first = std::lower_bound(rows, end, opens, stamped_before);
        const auto* const at = std::lower_bound(first, end, stamp, stamped_before);
        // The session has rows on both sides of the stamp, and the row in front of it is of another week or month.
        if (first == rows || first == at || at == end || first[-1].timestamp < bars[i - 1].timestamp
            || period_of(first[-1].timestamp) == period_of(stamp)) continue;
        const bool opens_here = bars[i].open == at->open && bars[i].open != first->open;
        // If the bar before closes with that row, the file can also have left out the rows in between.
        if (opens_here && bars[i - 1].close == first[-1].close) continue;
        if (opens_here && !cut) cut = stamp;
        goes_on = goes_on || (opens_here && opens - first[-1].timestamp < kMsPerDay);
        ++(opens_here ? there : elsewhere);
    }
    return goes_on && there > 1 && there > elsewhere ? cut : std::nullopt;
}

bool internal::meet_at_stamps(const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* rows, std::size_t count,
                              const std::string& tz, const std::string& session, int64_t* inner_stamp) {
    if (unit < CalendarPeriod::WEEK || !rows || !count) return false;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto* const end = rows + count;
    int at_stamps = 0, others = 0;
    int64_t cut = 0;  // the first stamp at which two bars meet inside a session
    for (std::size_t i = 1; i < bars.size(); ++i) {
        // Only a stamp among the rows has some of them on both sides.
        const auto stamp = bars[i].timestamp;
        if (stamp <= rows->timestamp || end[-1].timestamp < stamp) continue;
        const auto opens = cut_session(stamp, unit, tz, session);
        const auto* const there = std::lower_bound(rows, end, stamp, stamped_before);
        // A stamp inside a later session can just be the date on whose evening the bar opens. Neither price is there
        // then, and the file isn't cut at its stamps.
        others += !opens && session_covered_instant_ms(stamp, tz, session) == stamp
            && session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY) < stamp
            && bars[i - 1].close != there[-1].close && bars[i].open != there->open;
        // Where Monday opens on Friday's evening, a whole bar can be stamped at the same time on Sunday's.
        if (!opens || (stamp - *opens) % kMsPerDay == 0) continue;
        const auto* const first = std::lower_bound(rows, end, *opens, stamped_before);
        // The session has rows on both sides of the stamp, and the bar before has some of its own.
        if (first == rows || first == there || there == end || first[-1].timestamp < bars[i - 1].timestamp) continue;
        const auto between = [&](const Bar* row) {
            return bars[i - 1].close == row[-1].close && bars[i].open == row->open;
        };
        // A file can leave out the short day of a Sunday. Neither bar has its rows then, and they tell nothing.
        if (first->timestamp - first[-1].timestamp > kMsPerDay && bars[i - 1].close == first[-1].close
            && bars[i].open == there->open && !between(first) && !between(there)) continue;
        // Where both places have the same prices, nothing is told.
        const bool meet = between(there) && !between(first);
        if (meet && !at_stamps) cut = bars[i].timestamp;
        ++(meet ? at_stamps : others);
    }
    // A bar that is stamped where a day opens is whole. But a file that is cut at one time by UTC can have some of its
    // stamps there, too, when the clocks have changed.
    for (std::size_t i = 0; i < bars.size() && at_stamps > others; ++i) {
        const auto stamp = bars[i].timestamp;
        others += (stamp - cut) % kMsPerDay != 0
            && session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY) == stamp;
    }
    if (at_stamps <= others) {
        const auto midnight = at_stamps ? std::nullopt : opens_at_midnights(bars, unit, rows, end, tz, session);
        if (!midnight) return false;
        cut = *midnight;
    }
    if (inner_stamp && !*inner_stamp) *inner_stamp = cut;
    return true;
}

std::shared_ptr<const SessionDates> internal::periods_beside_days(
        const std::vector<Bar>& bars, CalendarPeriod unit, const Bar* days, std::size_t count, bool ended,
        bool own_prices, const std::string& tz, const std::string& session) {
    const NativeDayPartitionScope by_hours(nullptr);
    const auto* const end = days + count;
    const auto close_of = [&](int64_t stamp) {
        return session_period_close_ms(ended ? stamp - 1 : session_covered_instant_ms(stamp, tz, session), tz, session,
                                       CalendarPeriod::DAY);
    };
    // Whether a stamp cuts this day by the hours.
    const auto cuts = [&](int64_t stamp, const Bar& day) {
        const auto opens = cut_session(stamp, unit, tz, session);
        return opens && *opens <= day.timestamp;
    };
    // The first day of a bar. By the hours its stamp can cut a day behind the night of that one. But behind days off
    // the day can lack its night, and the stamp cuts nothing then: the bar opens at the price of this day, and the one
    // before closes at that of the day in front.
    const bool nights = night_ahead(tz, session) != nullptr;
    const auto first_day = [&](std::size_t i) {
        const auto* const row = std::lower_bound(days, end, bars[i].timestamp, stamped_before);
        const bool whole = nights && i > 0 && row - days > 1 && bars[i].open == row[-1].open
            && bars[i - 1].close == row[-2].close && cuts(bars[i].timestamp, row[-1]);
        return whole ? row - 1 : row;
    };
    const auto over = [&](std::size_t i, int64_t opens) {
        const bool last = i + 1 == bars.size();
        const auto until = last ? next_cut(bars[i].timestamp, bars[i].timestamp, unit) : bars[i + 1].timestamp;
        const auto* const row = last ? std::lower_bound(days, end, until, stamped_before) : first_day(i + 1);
        auto close = until;
        if (row == end) {
            if (!cut_session(until, unit, tz, session))
                // The stamp can lie in the last session of the month before. The bar's middle lies in its own one.
                close = session_period_last_traded_close_ms(
                    session_covered_instant_ms(opens + (until - opens) / 2, tz, session), tz, session, unit);
        } else if (row != days && row[-1].timestamp >= opens) {
            close = close_of(row[-1].timestamp);
            // The night in front of a day off that nobody told is part of the next day that the rows have. A bar with
            // its prices is over with that one, and the next bar opens behind it.
            if (nights && own_prices && !last && bars[i].close != row[-1].close && bars[i + 1].open != row->open
                && !cuts(until, row[-1])) return close_of(row->timestamp);
        }
        return std::min(until, close);
    };
    SessionDates::Values periods;
    periods.reserve(bars.size() + 1);
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto* const first = first_day(i);
        auto opens = first == end ? bars[i].timestamp : std::min(bars[i].timestamp, first->timestamp);
        if (i > 0) opens = std::max(opens, periods.back().second);
        periods.emplace_back(opens, over(i, opens));
    }
    const auto ends = periods.back().second;
    const auto* const rest = std::lower_bound(days, end, ends, stamped_before);
    if (rest != end && session_period_open_ms(rest->timestamp, tz, session, unit) < ends) {
        const auto opens = rest->timestamp;
        periods.emplace_back(opens, session_period_close_ms(opens, tz, session, unit));
    }
    return std::make_shared<const SessionDates>(std::move(periods));
}

int64_t internal::bar_counts_from(const std::vector<Bar>& bars, std::size_t at, CalendarPeriod unit,
                                  const std::string& tz, const std::string& session, const std::vector<Bar>* file) {
    const auto stamp = bars[at].timestamp;
    if (unit < CalendarPeriod::WEEK) return stamp;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    // The session that holds an instant, or else the next one.
    const auto trades_at = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session); };
    const auto period_of = [&](int64_t ms) { return session_period_key(ms, tz, session, unit); };
    const auto on_a_last_date = [&](int64_t opens) { return period_of(opens) != period_of(opens + 3 * kMsPerDay); };
    const auto opens = trades_at(stamp);
    const auto own = file ? (*file)[at].timestamp : stamp;
    const bool inside = own > opens && trades_at(own) == own
        && session_period_open_ms(own, tz, session, CalendarPeriod::DAY) < own;
    if (inside && period_of(own) > period_of(opens)) return own;
    // Nearly no bar is, and then nothing else has to be known.
    if (bars.size() < 2 || !on_a_last_date(opens)) return stamp;
    const auto beside = trades_at(bars[at ? at - 1 : 1].timestamp);
    const bool together = period_of(beside) == period_of(opens);
    const bool cut = at ? together || on_a_last_date(beside) : !together && on_a_last_date(beside);
    if (!cut) return stamp;
    return trades_at(session_period_close_ms(opens, tz, session, unit));
}

int64_t internal::last_on_file(const std::vector<Bar>& bars, std::size_t at, int64_t seconds, const FinerBars& rows,
                               const std::string& tz, const std::string& session) {
    const auto opens = bars[at].timestamp;
    if (seconds <= 0 || seconds >= kSecPerDay) return opens;
    auto until = opens + seconds * 1000;
    if (at + 1 < bars.size()) until = std::min(until, bars[at + 1].timestamp);
    const auto* const end = rows.bars + (rows.ms < kMsPerDay ? rows.count : 0);
    const auto row_from = [&](int64_t ms) { return std::lower_bound(rows.bars, end, ms, stamped_before); };
    const auto in_hours = [&](int64_t ms) {
        const auto day = trading_day_at(ms, tz, session);
        return day && std::any_of(day->parts.begin(), day->parts.end(),
                                  [ms](const auto& its) { return its.from <= ms && ms < its.to; });
    };
    const auto* const behind = row_from(until);
    const auto day = trading_day_at(until - 1, tz, session);
    for (auto part = day ? day->parts.size() : 0; part-- > 0;) {
        const auto& its = day->parts[part];
        if (its.from >= until || its.to <= opens) continue;
        // A single row behind the close can be its print. With another one next to it trading goes on there.
        const auto* const next = its.to < until ? row_from(its.to) : behind;
        if (behind - next > 1
            || (next != behind && behind != end && behind->timestamp == until && !in_hours(until))) break;
        until = std::min(until, its.to);
        if (next == rows.bars || next == end || next[-1].timestamp < opens) return until - 1;
        const auto later = trading_day_at(next->timestamp, tz, session);
        return later && later->opens > next[-1].timestamp ? next[-1].timestamp : until - 1;
    }
    return behind == rows.bars ? opens : std::max(opens, behind[-1].timestamp);
}

bool internal::goes_on_behind(const std::vector<Bar>& bars, int64_t stamp, int64_t seconds, int64_t ms,
                              const FinerBars& rows, const std::string& tz, const std::string& session) {
    // Nearly every bar is over by its length alone, or opens just then.
    if (seconds <= 0 || seconds >= kSecPerDay || ms - stamp >= seconds * 1000) return false;
    const auto its = std::lower_bound(bars.begin(), bars.end(), stamp, stamped_before);
    if (its == bars.end() || its->timestamp != stamp) return false;
    return ms <= stamp
        || last_on_file(bars, static_cast<std::size_t>(its - bars.begin()), seconds, rows, tz, session) >= ms;
}

static bool names_date(const native_calendar::SessionCalendar& calendar, int64_t date, const std::string& session);

std::vector<int64_t> internal::count_by_first_rows(const SessionDates& days, const FinerBars& rows,
                                                   const std::string& tz, const std::string& session) {
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto* const end = rows.bars + rows.count;
    const auto cuts_session = [&](const SessionDates::value_type& day) {
        return session_covered_instant_ms(day.first, tz, session) == day.first
            && trades_by_hours(day.first, tz, session);
    };
    // Whether that is the session of the stamp's own date. A stamp on a Sunday can lie between the night and the day
    // part of Monday's session, and this day part comes behind it in every file.
    const auto cuts_own_date = [&](const SessionDates::value_type& day) {
        const auto close = session_period_close_ms(day.first, tz, session, CalendarPeriod::DAY);
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        return cuts_session(day) && (!hours || names_date(*hours, session_trading_date(close, tz, session), session));
    };
    // The first row of such a day, if that comes behind the session which the stamp cuts.
    const auto behind_session = [&](const SessionDates::value_type& day) -> const Bar* {
        const auto* const row = std::lower_bound(rows.bars, end, day.first, stamped_before);
        const bool behind = row != end && row->timestamp < day.second
            && row->timestamp >= session_period_close_ms(day.first, tz, session, CalendarPeriod::DAY);
        return behind ? row : nullptr;
    };
    std::vector<int64_t> counted;
    for (std::size_t i = 0; i < days.size(); ++i) {
        const auto* const row = cuts_session(days[i]) ? behind_session(days[i]) : nullptr;
        if (!row) continue;
        // The data can begin inside the first day. Then the next one that cuts the session of its own date tells
        // whether it has rows of that one.
        if (row == rows.bars) {
            const auto* const next = std::find_if(days.begin() + i + 1, days.end(), cuts_own_date);
            if (next == days.end() || !behind_session(*next)) continue;
        }
        if (counted.empty()) {
            counted.reserve(days.size());
            for (const auto& day : days) counted.push_back(day.first);
        }
        counted[i] = row->timestamp;
    }
    return counted;
}

std::shared_ptr<const SessionDates> internal::joined_on_file(
        const SessionDates& bars, CalendarPeriod of, CalendarPeriod unit, int count, WeekCount weeks,
        std::optional<int64_t> behind, std::optional<int64_t> first_day, const std::vector<int64_t>& first_rows,
        const SymInfo& symbol, const SessionDates* late) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const bool of_days = of == CalendarPeriod::DAY;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    // The session that holds an instant, or else the next one.
    const auto trades_at = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session); };
    // A day off and a date with hours of its own say themselves for which date they trade. But where a single week or
    // month on file closes with trading on a day off, that day counts for its own date.
    const bool told = of_days && (!symbol.session_holidays.empty() || !symbol.session_corrections.empty());
    const auto told_date = [&](int64_t ms) -> std::optional<int64_t> {
        if (!told) return std::nullopt;
        const auto holds = [ms](const auto& one) { return one.first < ms && ms < one.second; };
        if (late && std::any_of(late->begin(), late->end(), holds)) return std::nullopt;
        const TradingCalendarScope lists(nullptr, nullptr, &symbol);
        const auto day = TradingCalendarScope::corrected_day(ms, tz, session);
        return day ? std::optional<int64_t>(day->date) : std::nullopt;
    };
    // With a night apart from the day the calendar tells the date: what lies between Friday's day and Monday's is all
    // Monday's, also on a Sunday.
    const auto single = [&](int64_t ms) {
        const auto date = told_date(ms);
        return date ? *date : session_period_key(trades_at(ms), tz, session, unit);
    };
    const auto together = [&](int64_t date) { return joined_period(date, unit, count, weeks).first; };
    const auto first_date = [&](int64_t ms) { return together(single(ms)); };
    // A whole week or month can be stamped on the last date of the one before by the exchange's clock, as at the
    // midnight of a place ahead of it. Three days later it is on a date of its own.
    const auto its_date = [&](int64_t stamp) { return of_days ? stamp : stamp + 3 * kMsPerDay; };
    // On file such a bar counts for the week or month that has more of its time: the one of its stamp or the next. The
    // first bar can be the last days of a month alone, and it can end some hours inside the next one.
    // The stamp of a day can lie on a date that the hours leave out, as at midnight of a Sunday. If the next session
    // opens ahead of its last price, it has the first hours of that one and counts with it.
    const auto counted = [&](const SessionDates::value_type& bar) {
        if (!of_days) {
            const auto next = session_period_close_ms(trades_at(bar.first), tz, session, of);
            return next - bar.first < bar.second - next ? next : bar.first;
        }
        const auto own = session_period_open_ms(bar.first, tz, session, CalendarPeriod::DAY);
        const auto next = first_traded_day_stamp_ms(own, tz, session);
        return own < next && bar.first < next && next < bar.second ? next : bar.first;
    };
    SessionDates::Values joined;
    int64_t before = 0;
    for (std::size_t at = 0; at < bars.size(); ++at) {
        const auto& bar = bars[at];
        const bool by_row = !first_rows.empty() && first_rows[at] != bar.first;
        auto date = single(by_row ? first_rows[at] : counted(bar));
        // The first bar can also be the last day of a month alone, with more hours in the next one than in its own. But
        // the next bar on file is that month, and no two of them are the same.
        if (!of_days && joined.empty() && bars.size() > 1) date = std::min(date, single(counted(bars[1])) - 1);
        const auto now = together(date);
        if (joined.empty() || now != before) joined.push_back(bar);
        else joined.back().second = bar.second;
        before = now;
    }
    if (joined.empty()) return nullptr;
    if (auto& first = joined.front(); first_day && first.first < *first_day && *first_day < first.second)
        first.first = *first_day;
    // The rows behind the file can be its last bar here (periods_on_file).
    if (behind && (*behind == bars.back().first || first_date(its_date(*behind)) == before)) {
        joined.pop_back();
    } else if (auto& ends = joined.back().second; first_date(its_date(ends)) == before) {
        for (auto from = ends; first_date(from) == before;) {
            const auto at = trades_at(from), close = session_period_close_ms(at, tz, session, CalendarPeriod::DAY);
            if (at < from) break;
            if (close > at && trades_by_hours(at, tz, session)) ends = close;
            from = close > at ? close : at + kMsPerDay;  // a date without hours closes where it opens
        }
    }
    return std::make_shared<const SessionDates>(std::move(joined));
}

// An instant inside the month with this stamp. Three days behind it no month is still the one before.
static int64_t inside_month(int64_t stamp, const std::string& tz, const std::string& session) {
    return session_covered_instant_ms(stamp + 3 * kMsPerDay, tz, session);
}

// Whether a month is stamped less than a day ahead of its first session, on a date of the month before, which is no
// midnight of the first by the clock of any place. So it has the stamp of the day in which it opens, and all of its own
// sessions.
static bool stamped_ahead_of_month(int64_t stamp, const std::string& tz, const std::string& session) {
    constexpr auto month = CalendarPeriod::MONTH;
    const auto its = inside_month(stamp, tz, session), opens = session_period_open_ms(its, tz, session, month);
    const auto own = internal::month_period(internal::session_period_key(its, tz, session, month), 1);
    return floor_div(stamp + 14 * detail_clock::kMsPerHour, kMsPerDay) < own.first && stamp <= opens
        && opens - stamp < kMsPerDay;
}

// A bar begins with the first row from its stamp on. That can be a Sunday's, while by the hours the first date of a
// month that begins with a weekend is the Monday behind it.
static int64_t begins_among_days(const Bar& bar, const Bar& opened, const Bar* days, const Bar* end) {
    const auto* const row = std::lower_bound(days, end, bar.timestamp, stamped_before);
    return row == days || row == end ? opened.timestamp : std::min(row->timestamp, opened.timestamp);
}

internal::CutWithDays internal::cut_with_days(const std::vector<Bar>& bars, const std::vector<Bar>& opened,
                                              CalendarPeriod unit, const Bar* days, std::size_t count,
                                              const std::string& tz, const std::string& session) {
    CutWithDays cut;
    if (unit < CalendarPeriod::WEEK || !days || !count) return cut;
    const auto* const end = days + count;
    const auto* const in_force = listed_days(tz, session);
    const auto* const listed = in_force && !in_force->empty() ? in_force : nullptr;
    const auto trades = [&](int64_t ms) { return session_covered_instant_ms(ms, tz, session) == ms; };
    // The day on the list for which it counts a row, or the end of the list. The data can begin earlier than the list
    // and go on behind it. The rows there have the dates of the hours.
    const auto day_on_it = [&](int64_t ms) {
        return ms < listed->begin()->first ? listed->end()
            : std::upper_bound(listed->begin(), listed->end(), ms,
                               [](int64_t at, const auto& one) { return at < one.second; });
    };
    const auto first_date_of = [&](int64_t close) {
        return joined_period(session_trading_date(close, tz, session), unit, 1).first;
    };
    const auto first_date = [&](int64_t ms) {
        if (const auto* const day = listed ? day_on_it(ms) : nullptr; day && day != listed->end())
            return first_date_of(day->second);
        return joined_period(session_period_key(session_covered_instant_ms(ms, tz, session), tz, session, unit), unit,
                             1).first;
    };
    // Whether the list has one more day in the week or month of this row. A row that is stamped ahead of its own day
    // counts for the day before, and then no row counts for the last one.
    const auto goes_on = [&](int64_t ms) {
        const auto* const day = listed ? day_on_it(ms) : nullptr;
        return day && day != listed->end() && day + 1 != listed->end()
            && first_date_of(day->second) == first_date_of(day[1].second);
    };
    // Where the list or the hours open the week or month of this moment. The list can begin inside it.
    const auto opening_of = [&](int64_t ms) {
        const auto* const day = !listed ? nullptr : std::lower_bound(listed->begin(), listed->end(), first_date(ms),
            [&](const auto& one, int64_t date) { return first_date_of(one.second) < date; });
        if (day && day != listed->begin() && day != listed->end()) return day->first;
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const NativeDayPartitionScope by_hours(nullptr);
        return session_period_open_ms(session_covered_instant_ms(ms, tz, session), tz, session, unit);
    };
    int stamps = 0, asked = 0, with_days = 0, ahead = 0;
    for (std::size_t at = 0; at < bars.size(); ++at) {
        const auto stamp = bars[at].timestamp;
        cut.begins.push_back(begins_among_days(bars[at], opened[at], days, end));
        const auto* const row = std::lower_bound(days, end, stamp, stamped_before);
        if (at == 0 || row == days || row == end || row->timestamp != stamp) continue;
        const bool by_list = listed && day_on_it(stamp) != listed->end();
        stamps += by_list;
        const bool alike = row[-1].close == bars[at - 1].close && row->open == bars[at].open;
        const auto its = first_date(stamp);
        if (first_date(row[-1].timestamp) != its) {
            ahead += alike && goes_on(row[-1].timestamp);
            continue;
        }
        // Without the list the hours can count two rows for one day where nobody has told the run of trading on a
        // Saturday or of a day off. But those are stamped where they open, and all stamps of a cut have one time of the
        // day at which nothing opens. And hours that name no days have a session on a Sunday, too, in which nothing
        // trades.
        const auto whole_days = [&](int64_t from) { return (stamp - from) % kMsPerDay == 0; };
        const bool cuts = trades(stamp) && trades(stamp - 1) && trades_by_hours(stamp, tz, session)
            && whole_days(row[-1].timestamp)
            && !whole_days(session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY));
        if (!by_list && !cuts) continue;
        ++asked;
        if (alike) {
            ++with_days;
            cut.in_last_session = cut.in_last_session || (cuts
                && first_date(session_period_close_ms(stamp, tz, session, CalendarPeriod::DAY)) != its);
            continue;
        }
        // In that place's summer the cut can lie an hour earlier, and the day with this stamp still has the last price
        // of the bar before. Then this bar begins behind that, where the list or the hours open its week or month, and
        // with the next day at the latest. Three days behind its stamp it is on a date of its own.
        auto opens = opening_of(stamp + 3 * kMsPerDay);
        if (row + 1 != end) opens = std::min(opens, row[1].timestamp);
        if (stamp < opens && (at + 1 == bars.size() || opens < bars[at + 1].timestamp)) cut.begins.back() = opens;
    }
    return 4 * with_days > asked || 2 * ahead > stamps ? cut : CutWithDays{};
}

std::shared_ptr<const SessionDates> internal::periods_among_days(
        const std::vector<Bar>& bars, const std::vector<Bar>& opened, CalendarPeriod unit, const Bar* days,
        std::size_t count, const std::string& tz, const std::string& session,
        const std::vector<int64_t>& first_days) {
    const bool with_days = !first_days.empty();
    // Only a market that opens on the evening before its date has days that count with the next session.
    if (!with_days && !session_trading_date_shift_days(session)) return nullptr;
    const auto* const end = days + count;
    // The next week or month begins where the short day ends then, inside the session with which that one opened: 24
    // hours behind its stamp, or an hour beside that where the clocks change. A day that is stamped at the close ahead
    // of its session is no short one. It ends with all of that session, and a month can end or begin there, too. A
    // week that is stamped at midnight begins a few hours behind that close.
    const bool end_there = std::any_of(days, end, [&](const Bar& day) {
        const auto opens = TradingPeriod::with_next_session(day.timestamp, day.timestamp, tz, session);
        if (opens == day.timestamp) return false;
        const auto next = std::lower_bound(bars.begin(), bars.end(), opens + 1, stamped_before);
        return next != bars.end()
            && std::abs(next->timestamp - day.timestamp - kMsPerDay) <= detail_clock::kMsPerHour
            && next->timestamp < session_period_close_ms(opens, tz, session, CalendarPeriod::DAY);
    });
    // A month that is cut at the midnight of another place can begin with a row inside the last session of the month
    // before. By the date of its stamp it would be that month. Three days later no month is still the one before.
    const auto month_at = [&](int64_t ms) {
        return session_period_key(session_covered_instant_ms(ms, tz, session), tz, session, CalendarPeriod::MONTH);
    };
    const auto begins_inside = [&](std::size_t at) {
        const auto stamp = bars[at].timestamp;
        const auto* const row = std::lower_bound(days, end, stamp, stamped_before);
        return row != end && row->timestamp == stamp && opened[at].timestamp == stamp
            && month_at(stamp) != month_at(stamp + 3 * kMsPerDay);
    };
    bool inside = false;
    for (std::size_t at = 1; unit == CalendarPeriod::MONTH && at < bars.size() && !inside; ++at)
        inside = begins_inside(at);
    if (!with_days && !end_there && !inside) return nullptr;
    // With which session the last bar begins. A month can have a short day in front of it.
    const auto last = bars.back().timestamp;
    const auto first_session = TradingPeriod::with_next_session(last, last, tz, session);
    const auto* const listed = listed_days(tz, session);
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    SessionDates::Values periods;
    periods.reserve(bars.size());
    const auto add = [&](int64_t opens, int64_t until) {
        const auto* const behind = std::lower_bound(days, end, until, stamped_before);
        const bool has_rows = behind != days && behind[-1].timestamp >= opens;
        const auto newest = has_rows ? behind[-1].timestamp : opens;
        // Its last row tells its end, if another row shows that this is the last one.
        if (behind != end && has_rows) until = std::min(until, newest + kMsPerDay);
        // The list of all trading days says when nothing more trades up to there. Behind its last close there can still
        // be a short day, which has a row of its own. Without the list the hours say it, and also in front of its first
        // day and behind its last one: a week or a month goes on behind a list that ends inside it.
        const auto* const next = !listed || listed->empty() ? nullptr
            : std::lower_bound(listed->begin(), listed->end(), until,
                               [](const auto& day, int64_t ms) { return day.first < ms; });
        if (next && (!with_days || (next != listed->begin() && next != listed->end()))) {
            if (next != listed->begin() && next[-1].second > newest) until = std::min(until, next[-1].second);
        } else if (with_days) {
            until = last_traded_until(newest, until, tz, session).value_or(until);
        }
        periods.emplace_back(opens, until);
    };
    const auto begins = [&](std::size_t i) {
        return with_days ? first_days[i] : begins_among_days(bars[i], opened[i], days, end);
    };
    // Where the bar in front of this one ends. One that begins behind its stamp leaves it the session at that stamp.
    const auto over = [&](std::size_t i) {
        const auto stamp = bars[i].timestamp, opens = begins(i);
        if (!with_days || opens <= stamp) return opens;
        return std::min(opens, session_period_close_ms(session_covered_instant_ms(stamp, tz, session), tz, session,
                                                       CalendarPeriod::DAY));
    };
    for (std::size_t i = 1; i < bars.size(); ++i) add(begins(i - 1), over(i));
    const auto last_end = [&] {
        if (with_days) {
            // The last bar can be stamped some days ahead of its week or its month, as in front of days off. Three days
            // later it is in its own one, and it doesn't end ahead of the day in which that one closes. If it begins
            // behind its stamp, the next stamp has such a day, too. And a month that is stamped ahead of its first
            // session ends with such a stamp.
            const auto its = session_covered_instant_ms(last + 3 * kMsPerDay, tz, session);
            // If the data end with the last session of this week or month and the bar is made of them, it is over there
            // and doesn't wait for its cut (periods_on_file).
            const auto over_by_hours = session_period_last_traded_close_ms(its, tz, session, unit);
            if (const auto& newest = end[-1]; newest.close == bars.back().close && newest.timestamp < over_by_hours
                && over_by_hours <= newest.timestamp + kMsPerDay) return over_by_hours;
            const auto next = session_period_close_ms(its, tz, session, unit);  // where the next one opens
            const auto stamped = next - (next - last) % kMsPerDay;
            const auto closes = last < begins(bars.size() - 1)
                ? session_period_last_traded_close_ms(its, tz, session, unit) : stamped;
            const bool ahead = unit == CalendarPeriod::MONTH && stamped_ahead_of_month(last, tz, session);
            const auto cut = std::max(ahead ? stamped : next_cut(last, last, unit), closes);
            // The next bar can begin inside the first session of its own week or month, and its first row can have the
            // opening of that one. With a night apart from the day the last row of this bar can lie behind that.
            const auto around = cut_session(cut, unit, tz, session);
            return around && cut - kMsPerDay < *around ? *around : cut;
        }
        // The date of a short day doesn't tell in which month it lies, but the session behind it does. That month goes
        // on up to its last date by the hours.
        if (unit == CalendarPeriod::MONTH && first_session != last)
            return session_period_close_ms(first_session, tz, session, unit);
        // One that is stamped ahead of its first session isn't cut there. It goes on up to its own last close.
        if (unit == CalendarPeriod::MONTH && stamped_ahead_of_month(last, tz, session))
            return session_period_last_traded_close_ms(inside_month(last, tz, session), tz, session, unit);
        // The row that such a cut begins has the opening of the session around it.
        const auto cut = next_cut(last, last, unit);
        const bool trades = session_covered_instant_ms(cut, tz, session) == cut;
        return trades ? session_period_open_ms(cut, tz, session, CalendarPeriod::DAY) : cut;
    };
    add(begins(bars.size() - 1), last_end());
    return std::make_shared<const SessionDates>(std::move(periods));
}

std::shared_ptr<const SessionDates> internal::late_ends(
        const std::vector<Bar>& bars, const std::vector<Bar>& opened, CalendarPeriod unit, bool ended,
        const FinerBars& rows, const std::string& tz, const std::string& session, const std::string& regular) {
    using Days = TradingCalendarScope;
    if (!rows.bars || !rows.count) return nullptr;
    const bool of_days = rows.ms <= 0;
    const auto* const end = rows.bars + rows.count;
    const auto from = [&](int64_t ms) { return std::lower_bound(rows.bars, end, ms, stamped_before); };
    // The row of a day can have a stamp that carries its date alone. It trades where the usual hours open that date.
    const auto instant = [&](const Bar& row) {
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        return !of_days ? row.timestamp
                        : TradingPeriod::row_instant(row.timestamp, CalendarPeriod::DAY, tz, session, rows.stamps);
    };
    const auto period = [&](const Bar& row) { return session_period_key(instant(row), tz, session, unit); };
    // The first row of the day in front of `behind`, by the usual hours.
    const auto first_of_day = [&](const Bar* first, const Bar* behind) {
        if (of_days) return behind - 1;
        const auto day = Days::usual_day(behind[-1].timestamp, tz, session);
        return day ? std::max(first, from(day->from)) : first;
    };
    // Whether a bar closes at the last price of these rows, all of one date, or at that of the regular hours.
    const auto closes_with = [&](const Bar& bar, const Bar* first, const Bar* behind) {
        if (behind[-1].close == bar.close) return true;
        const auto day = of_days || regular.empty() ? std::nullopt
                                                    : Days::usual_day(behind[-1].timestamp, tz, regular);
        const auto* const late = day ? std::min(from(day->close), behind) : first;
        return late > first && late[-1].close == bar.close;
    };
    // The next bar's stamp can lie inside its first day, as at midnight. That day has opened on the evening before.
    const auto opens_by = [&](int64_t stamp) {
        const auto day = Days::usual_day(stamp, tz, session);
        return day && day->from < stamp && stamp < day->close ? day->from : stamp;
    };
    // The lowest and the highest price of these rows.
    const auto reach = [](const Bar* first, const Bar* behind) {
        std::pair<double, double> both{first->low, first->high};
        for (; first != behind; ++first)
            both = {std::min(both.first, first->low), std::max(both.second, first->high)};
        return both;
    };
    SessionDates::Values ends;
    for (std::size_t k = 0; k + 1 < bars.size(); ++k) {
        const Bar& bar = bars[k];
        const auto* const first = from(opened[k].timestamp);
        const auto* behind = from(ended ? bar.timestamp : opens_by(bars[k + 1].timestamp));
        const Bar* held = behind;  // up to where the bar can hold the rows
        std::optional<int64_t> until;
        // Rows ahead of the bar's opening can count for it, too, such as trading on a day off. They begin it then.
        const auto begun = [&] {
            return first != rows.bars && (ends.empty() || ends.back().second <= first[-1].timestamp)
                && period(first[-1]) == period(*first);
        };
        // A bar can end at its stamp with the night in front of days off, whether the run was told of them or not.
        if (ended && !of_days && behind > first && night_opening(behind[-1].timestamp, tz, session)) {
            const auto day = Days::usual_day(behind[-1].timestamp, tz, session);
            if (day && (behind == end || behind->timestamp >= day->close)) {
                if (!begun()) ends.emplace_back(opened[k].timestamp, bar.timestamp);
                continue;
            }
        }
        while (behind > first) {
            // The lists count such trading for a later date.
            const auto last = instant(behind[-1]);
            const auto told = Days::corrected_day(last, tz, session);
            const auto day = told && told->date > recurring_date(last, tz, session)
                ? Days::usual_day(last, tz, session) : std::nullopt;
            if (!day) break;
            const auto* const begins = first_of_day(first, behind);
            if (!until && closes_with(bar, begins, behind)) {
                held = behind;
                until = of_days ? day->close
                    : last < day->close ? std::min(last + rows.ms, day->close) : last + rows.ms;
            }
            behind = begins;
        }
        if (!until) continue;
        if (behind > first && closes_with(bar, first_of_day(first, behind), behind)) {
            // Both dates closed at this price. A bar without the later one lacks the prices that only this one reaches.
            // If it reaches none, nothing tells the two apart, and the bar waits for the later one.
            const auto [low, high] = reach(first, behind);
            const auto with_it = reach(first, held);
            if ((with_it.first < low || high < with_it.second) && low <= bar.low && bar.high <= high) continue;
        }
        if (!begun()) ends.emplace_back(opened[k].timestamp, *until);
    }
    return ends.empty() ? nullptr : std::make_shared<const SessionDates>(std::move(ends));
}

std::shared_ptr<const SessionDates> internal::last_month_by_utc(
        const std::vector<Bar>& bars, const std::vector<Bar>& opened, const FinerBars& rows, double step,
        const std::string& tz, const std::string& session) {
    if (bars.empty() || !rows.bars || rows.ms <= 0 || !(step > 0)) return nullptr;
    const auto time_of_day = [](int64_t ms) { return (ms % kMsPerDay + kMsPerDay) % kMsPerDay; };
    const Bar& last = bars.back();
    const auto stamp = last.timestamp, clock = time_of_day(stamp);
    const bool opens = opened.back().timestamp == stamp && session_covered_instant_ms(stamp, tz, session) == stamp
        && session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY) == stamp;
    if (!opens || std::any_of(bars.begin(), bars.end(),
                              [&](const Bar& bar) { return time_of_day(bar.timestamp) != clock; })) return nullptr;
    const auto close = session_period_last_traded_close_ms(stamp, tz, session, CalendarPeriod::MONTH);
    const auto next = first_traded_day_stamp_ms(session_covered_instant_ms(close, tz, session), tz, session);
    // The clocks have changed by an hour at most, and the cut comes behind this opening then.
    const auto cut = next + time_of_day(clock - next);
    if (cut == next || cut - next > detail_clock::kMsPerHour) return nullptr;
    // The last row that a bar has ahead of this instant.
    const auto last_row = [&](const Bar& bar, int64_t until) -> const Bar* {
        const auto* const behind = std::lower_bound(rows.bars, rows.bars + rows.count, until, stamped_before);
        return behind == rows.bars || behind[-1].timestamp < bar.timestamp ? nullptr : behind - 1;
    };
    // How many price steps two closes lie apart.
    const auto apart = [&](const Bar& one, const Bar& other) {
        return std::round(std::abs(one.close - other.close) / step);
    };
    // A month can close beside its last row: with another seller by a step, and at a settlement price by far more. As
    // far as the months in front do, this one can, too. If the two rows lie nearer together, they don't tell the cut.
    double beside = 1;
    for (std::size_t i = 0; i + 1 < bars.size(); ++i)
        if (const auto* const row = last_row(bars[i], bars[i + 1].timestamp))
            beside = std::max(beside, apart(bars[i], *row));
    const auto *const by_hours = last_row(last, next), *const by_utc = last_row(last, cut);
    if (!by_hours || apart(*by_hours, *by_utc) <= 2 * beside || apart(last, *by_utc) > beside) return nullptr;
    SessionDates::Values ends;
    ends.emplace_back(stamp, cut);
    return std::make_shared<const SessionDates>(std::move(ends));
}

std::shared_ptr<const SessionDates> internal::periods_over_listed(
        const std::vector<Bar>& bars, const native_calendar::Timeframe& tf, const FinerBars& rows,
        const SessionDates& listed, const std::string& tz, const std::string& session) {
    if (listed.empty() || !rows.bars || rows.ms <= 0) return nullptr;
    // The last row of a day can be shorter than the others.
    const auto end_of = [&](const Bar& row) {
        const auto* const day = dated_session(listed, row.timestamp);
        return day ? std::min(row.timestamp + rows.ms, day->second) : row.timestamp + rows.ms;
    };
    // When the day, the week or the month around `ms` is over. The list can stop inside a week or a month.
    const auto listed_end = [&](int64_t ms) {
        if (const auto period = dated_period(listed, ms, tf, tz, session)) return period->close;
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const NativeDayPartitionScope by_hours(nullptr);
        return session_period_close_ms(ms, tz, session, calendar_period_for(tf.literal()));
    };
    const auto with = [](Bar made, const Bar& row) {
        made.high = std::max(made.high, row.high);
        made.low = std::min(made.low, row.low);
        made.close = row.close;
        made.volume += row.volume;
        return made;
    };
    // Whether a bar has the volume of such rows. A sum of fractions can differ in its last digits.
    const auto volume = [](const Bar& bar, const Bar& made) {
        return bar.volume > 0 && std::abs(bar.volume - made.volume) <= 1e-9 * bar.volume;
    };
    // Whether it has their high and their low. An exchange can close a bar at a price of its own, as that of a closing
    // auction, and no row has it. It can be the highest or the lowest one.
    const auto prices = [](const Bar& bar, const Bar& made) {
        return bar.high == std::max(made.high, bar.close) && bar.low == std::min(made.low, bar.close);
    };
    // Whether a day on the list lies between two days of the usual hours, as an evening alone does. A Saturday that
    // trades doesn't: hours within one date hold for every date.
    const auto between_days = [&](const SessionDates::value_type& day) {
        const auto usual = TradingCalendarScope::usual_day(day.first, tz, session);
        return usual && usual->close <= day.first && day.second <= usual->until;
    };
    // A day off that the list leaves out can trade all the same, as in a short session that the exchange counts for the
    // day behind it. By the hours it is a day of its own.
    const auto day_left_out = [&](int64_t ms) -> std::optional<SessionPeriod> {
        if (tf.unit() != native_calendar::TimeframeUnit::Day || tf.count() != 1) return std::nullopt;
        const auto day = TradingCalendarScope::usual_day(ms, tz, session);
        if (!day || day->close <= ms) return std::nullopt;
        const auto* const next = std::upper_bound(listed.begin(), listed.end(), day->from,
            [](int64_t from, const auto& one) { return from < one.second; });
        const bool named = next != listed.end() && next->first < day->close;  // with other hours
        return named ? std::nullopt : std::optional(SessionPeriod{day->from, day->close});
    };
    // Whether the file has a bar for the last evening alone in front of the bar at `i`, and one for the day behind it.
    const auto parts_evenings = [&](std::size_t i) {
        while (i-- > 0) {
            const auto* const day = dated_session(listed, bars[i].timestamp);
            if (day && between_days(*day)) return day + 1 != listed.end() && bars[i + 1].timestamp <= day[1].first;
        }
        return false;
    };
    SessionDates::Values periods;
    const auto* const end = rows.bars + rows.count;
    const auto* row = rows.bars;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const Bar& bar = bars[i];
        const bool newest = i + 1 == bars.size();
        const auto next = newest ? std::numeric_limits<int64_t>::max() : bars[i + 1].timestamp;
        row = std::lower_bound(row, end, bar.timestamp, stamped_before);
        const auto* const behind = std::lower_bound(row, end, next, stamped_before);
        if (row == behind || bar.open != row->open) continue;
        const bool data_end = behind == end;
        const auto on_list = dated_period(listed, row->timestamp, tf, tz, session);
        const auto own = on_list ? on_list : day_left_out(row->timestamp);
        if (!own || (data_end ? end_of(behind[-1]) : behind[-1].timestamp) < own->close) continue;  // nearly every bar
        // The next day on the list, and the first row of a later one.
        const auto* const follows = std::lower_bound(listed.begin(), listed.end(), own->close,
            [](const auto& one, int64_t ms) { return one.first < ms; });
        const auto* later = behind;
        for (const auto* day = follows;
             later == behind && day != listed.end() && day->first <= behind[-1].timestamp; ++day) {
            const auto* const first = std::lower_bound(row, behind, day->first, stamped_before);
            if (first->timestamp < day->second) later = first;
        }
        // The data can end with its own day, and the bar on file can go on into the next one.
        if (later == behind && (behind[-1].timestamp >= own->close || follows == listed.end()
                                || follows->first >= next)) continue;
        // The end of the next day that isn't an evening alone again, or of its week or month.
        const auto* const usual = std::find_if_not(follows, listed.end(), between_days);
        // Whether it begins with such an evening, or with a day off that the list leaves out.
        const bool evening = usual != listed.end()
            && (!on_list || between_days(*dated_session(listed, row->timestamp)));
        const auto next_end = listed_end(usual != listed.end() ? usual->first : follows->first);
        // A bar is over with the row that completes its volume, its high and its low. That is the last one in front of
        // the next bar on file, or the last one of a day where the file has no bar for the days behind it. The newest
        // bar on file can have the rows so far, up to any one.
        Bar made = *row;                // the rows up to `last`
        Bar alone = made, both = made;  // those in front of the later day, and those that the bar can have with it
        const Bar *last = row, *reached = nullptr;
        const auto whole = [&] {
            if (!volume(bar, made) || !prices(bar, made)) return false;
            if (newest || last + 1 == behind) return true;
            if (!on_list && last->timestamp < own->close) return last[1].timestamp >= own->close;
            const auto* const day = dated_session(listed, last->timestamp);
            return day && last[1].timestamp >= day->second;
        };
        while (!whole() && ++last != behind) {
            if (last == later) alone = made;
            made = with(made, *last);
            if (newest && last->timestamp >= next_end) continue;
            both = made;
            if (!reached && last >= later && prices(bar, made)) reached = last;
        }
        if (later == behind) alone = made;
        int64_t until = 0;
        if (last != behind) {
            if (last < later) continue;  // the file has no bar for the later day
            until = newest ? listed_end(last->timestamp) : end_of(*last);  // the newest one can still go on
        } else {
            // Its volume doesn't tell it where the file has other ones, or where the data end ahead of the bar. Then
            // one that begins with an evening alone, or with such a day off, waits in doubt, for its price can be one
            // from behind that. It is the evening's own with all of its prices, or if the later rows have gone beyond
            // the bar's, or in a file that has given the evening before a bar of its own.
            const bool fits = prices(bar, alone), fits_both = prices(bar, both);
            const bool same = bar.high == alone.high && bar.low == alone.low && bar.close == alone.close;
            const bool waits = evening && !same && (!fits || fits_both) && !parts_evenings(i);
            if (!data_end) {
                // In any other bar the later rows alone reach its high or its low, or have its close.
                if (!waits && (!fits_both || (fits && (bar.close != made.close || bar.close == alone.close)))) continue;
                until = end_of(behind[-1]);
            } else {
                // Any other bar goes on if it has more than the rows of its own day: a larger volume, where the bar
                // before has that of its rows, or a price that no row has reached yet, where the file goes on and has
                // no bar for the later day. In the newest bar on file such a price tells nothing: a file that is a day
                // old has its last whole bar there, and that can have come from another source.
                const auto* const from = i > 0
                    ? std::lower_bound(rows.bars, row, bars[i - 1].timestamp, stamped_before) : row;
                const bool larger = bar.volume > alone.volume * (1 + 1e-9) && from != row
                    && volume(bars[i - 1], std::accumulate(from + 1, row, *from, with));
                const bool left_out = !newest && (later != behind || follows->second <= next);
                const bool further = left_out && !fits && made.high <= bar.high && bar.low <= made.low;
                if (!waits && !larger && !further && (!reached || fits)) continue;
                const bool has_all = !newest || (larger && made.volume <= bar.volume * (1 + 1e-9));
                until = has_all && later != behind ? std::max(next_end, listed_end(behind[-1].timestamp)) : next_end;
            }
        }
        // By the list the week or the month before can go on up to there. The file has ended it already.
        if (i > 0 && row != rows.bars && row[-1].timestamp >= bars[i - 1].timestamp
            && (periods.empty() || periods.back().first < bars[i - 1].timestamp)) {
            const auto before = dated_period(listed, row[-1].timestamp, tf, tz, session);
            if (before && bar.timestamp < before->close)
                periods.emplace_back(bars[i - 1].timestamp, std::min(end_of(row[-1]), bar.timestamp));
        }
        periods.emplace_back(bar.timestamp, std::min(until, next));
    }
    return periods.empty() ? nullptr : std::make_shared<const SessionDates>(std::move(periods));
}

std::shared_ptr<const SessionDates> internal::periods_in_joined_days(
        const std::vector<Bar>& bars, const FinerBars& rows, const SessionDates& listed, const SymInfo& symbol) {
    if (!rows.bars || rows.ms <= 0) return nullptr;
    const auto &tz = symbol.timezone, &session = symbol.session;
    std::vector<SessionPeriod> joined;  // the days of more than one session
    const auto note = [&](int64_t opens, int64_t closes) {
        if (closes - opens > longest_day_ms) joined.push_back({opens, closes});
    };
    for (const auto& day : listed) note(day.first, day.second);
    if (listed.empty()) {
        const TradingCalendarScope entries(nullptr, nullptr, &symbol);
        for (const auto& entry : symbol.session_corrections) {
            const auto date = native_calendar::native_civil_days(entry.first / 10000, entry.first / 100 % 100,
                                                                 entry.first % 100);
            const auto own = TradingCalendarScope::corrected_day(wall_minute_ms(date * 1440, tz), tz, session, date);
            if (own) note(own->bounds.open, own->bounds.close);
        }
        std::sort(joined.begin(), joined.end(),
                  [](const SessionPeriod& one, const SessionPeriod& next) { return one.open < next.open; });
    }
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto opens_day = [&](const Bar& bar) {
        const auto day = TradingCalendarScope::usual_day(bar.timestamp, tz, session);
        return day && day->trades && day->from == bar.timestamp;
    };
    const auto* const end = rows.bars + rows.count;
    SessionDates::Values periods;
    for (const auto& whole : joined) {
        const auto first = std::lower_bound(bars.begin(), bars.end(), whole.open, stamped_before);
        const auto behind = std::lower_bound(first, bars.end(), whole.close, stamped_before);
        if (behind - first < 2 || !std::all_of(first, behind, opens_day)) continue;
        for (auto bar = first; bar != behind; ++bar) {
            auto until = bar + 1 != behind ? bar[1].timestamp : whole.close;
            const auto* const row = std::lower_bound(rows.bars, end, until, stamped_before);
            if (row != rows.bars && row != end && row[-1].timestamp >= bar->timestamp)
                until = std::min(until, row[-1].timestamp + rows.ms);
            if (periods.empty() || periods.back().second <= bar->timestamp) periods.emplace_back(bar->timestamp, until);
        }
    }
    return periods.empty() ? nullptr : std::make_shared<const SessionDates>(std::move(periods));
}

std::shared_ptr<const SessionDates> internal::joined_over_listed(
        const SessionDates& days, const native_calendar::Timeframe& tf, const SessionDates& listed,
        const std::string& tz, const std::string& session) {
    SessionDates::Values joined;
    for (const auto& day : days) {
        const auto period = dated_period(listed, day.first, tf, tz, session);
        if (!period || day.second <= period->close) continue;
        joined.emplace_back(joined.empty() ? period->open : std::max(period->open, joined.back().second), day.second);
    }
    return joined.empty() ? nullptr : std::make_shared<const SessionDates>(std::move(joined));
}

int64_t internal::last_of_day(const std::vector<Bar>& days, std::size_t at, int64_t stamp, int64_t opens,
                              std::optional<int64_t> ends, const Bar* rows, std::size_t count, const std::string& tz,
                              const std::string& session) {
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const Bar& day = days[at];
    const auto* const end = rows + count;
    const auto from = [&](int64_t ms) { return std::lower_bound(rows, end, ms, stamped_before); };
    const auto made = [](const Bar& bar, const Bar* first, const Bar* behind, bool volumes, bool prices) {
        return first != behind && MadeOfRows{}.ask(bar, first, behind, volumes, prices);
    };
    auto until = ends ? *ends : session_period_close_ms(session_covered_instant_ms(opens, tz, session), tz, session,
                                                        CalendarPeriod::DAY);
    const auto goes_on = [&](int64_t next) {
        const auto* const behind = from(until);
        return behind != from(next) && !made(day, from(opens), behind, true, true);
    };
    if (!ends && at + 1 < days.size() && (days[at + 1].timestamp <= until || goes_on(days[at + 1].timestamp)))
        until = days[at + 1].timestamp;
    const auto *const first = from(std::min(stamp, day.timestamp)), *const behind = from(until);
    if (behind != end)
        return !ends && behind != rows && behind[-1].timestamp >= opens ? behind[-1].timestamp : until - 1;
    // A file can have one and the same volume for every bar. The day before shows it.
    const bool volumes = first != end && at
        && made(days[at - 1], from(days[at - 1].timestamp), from(day.timestamp), true, false);
    // Beside a close of the exchange's own its high and its low do, if no volume can.
    const bool holds = made(day, first, end, volumes, true)
        || (RangeOfRows::fits(day, first, end) && !volumes_differ(days));
    return holds ? end[-1].timestamp : until - 1;
}

std::vector<Bar> internal::stamped_as_rows(const std::vector<Bar>& bars, CalendarPeriod unit, const std::string& tz,
                                           const std::string& session, const SessionDates& days, const Bar* rows,
                                           int n, const std::string& scratch_directory, bool rows_end,
                                           bool& by_prices, std::vector<std::pair<int64_t, int64_t>>& with_next_row,
                                           const Bar* came) {
    constexpr auto day = CalendarPeriod::DAY;
    by_prices = false;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (bars.empty() || rows == nullptr || n <= 0 || !hours) return {};
    const bool all_day = hours->all_day();
    const auto* const end = rows + n;
    const NativeDayPartitionScope usual(nullptr);
    const bool first_days = rows_end && unit >= CalendarPeriod::WEEK
        && closes_first_days(bars.data(), bars.size(), unit, tz, session);
    // A Monday's night can lie on Friday's evening. The opening of that day tells the date for the rest of it, too.
    const auto date_of = [&](int64_t instant) {
        return session_period_key(session_period_open_ms(instant, tz, session, day), tz, session, day);
    };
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
    const auto has_stamps_of_rows = [&] {
        const bool as_rows = std::all_of(first, behind, [&](const Bar& bar) {
            return std::lower_bound(rows, end, bar.timestamp, opens_before)->timestamp == bar.timestamp;
        });
        return as_rows && (first == bars.begin() || of_bar(*std::prev(first)) < of_row(*rows))
            && (behind == bars.end() || of_bar(*behind) > of_row(end[-1]));
    };
    // Where the day opens that ends at a stamp, if one does. Round the clock such a stamp carries a date, too.
    const auto ended = [&](int64_t stamp) {
        const auto opens = TradingPeriod::opening_of_ended(stamp, day, tz, session, days.empty() ? nullptr : &days);
        return opens || !all_day ? opens : std::optional(session_period_open_ms(stamp - 1, tz, session, day));
    };
    // A file can date its bars by the clock of another place and stamp each at the midnight there of the date on which
    // its first session opens. In the middle of a week that midnight lies inside the last session of the month before,
    // and where Monday's session opens on Friday's evening, inside the last one of the week before. The bar opens with
    // the next row then, at its price. Behind days off that can be the evening of any day of the week before, also
    // where nobody told the run of them.
    // Where no price tells it, the dates do. Three days behind the stamp the date is the bar's own, and the bar opens
    // with the first row of that week or month, or behind the rows with the next session. The usual hours date the
    // stamp for that: by the lists a day off in the middle of a week can count for the next one, also where it trades.
    // But the rows go by the lists. Behind a Friday off Monday's one opens on Thursday's evening.
    // A place far to the east begins the date still ahead of the last session of the month before, as Sydney does at
    // 8:00 in New York. No session lies around such a stamp. The next row is the last one of the old month then, and it
    // can have the bar's price by chance. So the dates alone find the row there, all of them by the usual hours.
    // One of the rows ahead of the stamp can have the bar's price. So it is with a week that opens behind days off, on
    // a Thursday, and is stamped at the midnight of that date. And days can be cut at the other place's midnight, with
    // a row of the very stamp, or be dated alike. There the bar moves only to a row at its price. The list of all
    // trading days tells these openings itself.
    const auto session_of = [&](int64_t ms) {
        return session_period_open_ms(session_covered_instant_ms(ms, tz, session), tz, session, day);
    };
    const auto period_of = [&](int64_t ms) { return session_period_key(session_of(ms), tz, session, unit); };
    const auto next_session = [&](int64_t ms) {
        const auto its = session_covered_instant_ms(ms, tz, session);
        return session_covered_instant_ms(session_period_close_ms(its, tz, session, day), tz, session);
    };
    const auto by_hours = [](const auto& asked, int64_t ms) {
        const TradingCalendarScope hours_alone(nullptr, nullptr, nullptr);
        return asked(ms);
    };
    // `dated_there`: another bar of the file is dated so.
    const auto opens_behind = [&](const Bar& bar, bool dated_there) -> std::optional<int64_t> {
        const auto stamp = bar.timestamp, later = stamp + 3 * kMsPerDay;
        const auto at_its_price = [&](const Bar& row) { return row.open == bar.open; };
        const auto* const from = std::lower_bound(rows, end, stamp, opens_before);
        const bool has_row = from != end && from->timestamp == stamp, priced = from != end && at_its_price(*from);
        // So it is in nearly every file, and the calendar isn't asked.
        if (has_row && priced) return std::nullopt;
        const auto own = by_hours(period_of, later);
        const bool ahead = by_hours(period_of, stamp) != own;
        const bool inside = by_hours(session_of, stamp) < stamp;  // a session lies around the stamp
        // The days of the week or month that goes on at the stamp, at most.
        const auto* const front = !inside ? from
            : from - std::min<std::ptrdiff_t>(from - rows, unit == CalendarPeriod::WEEK ? 6 : 27);
        if (inside && priced)
            return ahead || (dated_there && std::none_of(front, from, at_its_price)) ? std::optional(from->timestamp)
                                                                                     : std::nullopt;
        if (!ahead) return std::nullopt;
        const auto its_own = [&](const Bar& row) {
            return (inside ? period_of(row.timestamp) : by_hours(period_of, row.timestamp)) == own;
        };
        const auto* const row = std::find_if(from, end, [&](const Bar& one) {
            return later <= one.timestamp || its_own(one);
        });
        if (row == end) return by_hours(next_session, stamp);
        if (!at_its_price(*row) && (has_row || std::any_of(front, row, at_its_price))) return std::nullopt;
        return its_own(*row) ? std::optional(row->timestamp) : std::nullopt;
    };
    std::vector<std::optional<int64_t>> next_rows;  // of all bars, each with such an opening or none
    if (unit >= CalendarPeriod::WEEK && days.empty() && !all_day && !first_days) {
        for (const Bar& bar : bars) next_rows.push_back(opens_behind(bar, false));
        if (std::any_of(next_rows.begin(), next_rows.end(), [](const auto& row) { return row.has_value(); }))
            for (std::size_t i = 0; i < bars.size(); ++i)
                if (!next_rows[i]) next_rows[i] = opens_behind(bars[i], true);
    }
    // A month can carry a date that the hours leave out, such as a Saturday, and open with it if there is a row. The
    // weeks of the year begin with a Monday, so one that carries the Sunday before it doesn't.
    const auto first_row = [&](int64_t stamp, int64_t opens) {
        const auto date = unit > day && days.empty() ? date_by_label(stamp, tz) : std::nullopt;
        const auto begins = [&](int64_t on) { return joined_period(on, unit, 1).first; };
        if (!date || begins(*date) != begins(recurring_date(opens, tz, session))) return opens;
        const auto* const row = std::lower_bound(rows, end, wall_minute_ms(*date * 1440, tz), opens_before);
        return row != end ? std::min(opens, row->timestamp) : opens;
    };
    // The bars with the stamps of the rows of their dates. `bars_by_end`, `rows_by_end`: they are read as ones that
    // are stamped where they end, whatever the stamps alone say.
    const auto laid = [&](bool bars_by_end, bool rows_by_end) {
        auto stamped = opened_rows(bars, unit, tz, session, days, nullptr, 0, scratch_directory);
        if (stamped.empty()) stamped = bars;
        std::vector<int64_t> dates, shown;  // of these bars, and of the rows
        for (std::size_t i = 0; i < stamped.size(); ++i) {
            auto& stamp = stamped[i].timestamp;
            if (bars_by_end) stamp = ended(bars[i].timestamp).value_or(stamp);
            else if (!rows_by_end && !next_rows.empty()) stamp = next_rows[i].value_or(stamp);
            if (!bars_by_end && !rows_by_end) stamp = first_row(bars[i].timestamp, stamp);
            // The first of two bars that name one session keeps its stamp, also where that lies ahead of it.
            dates.push_back(date_of(session_covered_instant_ms(stamp, tz, session)));
            // Beside such rows a bar that has none ends at its stamp as well.
            if (rows_by_end) stamp = session_period_close_ms(stamp, tz, session, day);
        }
        for (const auto* row = rows; row != end; ++row) {
            const auto opens = rows_by_end ? ended(row->timestamp) : std::nullopt;
            shown.push_back(opens ? date_of(*opens) : of_row(*row));
        }
        // Two bars or two rows can name one date. Hours that open a Monday on Friday's evening do that where a Saturday
        // trades then. As many bars as rows go in order. A row that has more of them to choose from belongs to the one
        // with the nearest stamp in the file. With more rows than bars nothing tells which row is whose.
        const auto behind_date = [](const std::vector<int64_t>& all, std::size_t at) {
            const auto date = all[at];
            while (at < all.size() && all[at] == date) ++at;
            return at;
        };
        std::size_t row = 0;
        for (std::size_t i = 0; i < stamped.size();) {
            const auto until = behind_date(dates, i);
            while (row < shown.size() && shown[row] < dates[i]) ++row;
            const bool held = row < shown.size() && shown[row] == dates[i];
            const auto last = held ? behind_date(shown, row) : row;
            for (; held && last - row <= until - i && i < until; ++i) {
                auto& stamp = stamped[i].timestamp;
                // The next one isn't the row's either if it opens behind the row's own date, as Monday's can on the
                // evening of a Saturday. At midnight in UTC that Saturday's row lies nearer to it than to its own bar.
                const auto apart = [&](std::size_t at) { return std::abs(bars[at].timestamp - rows[row].timestamp); };
                const auto its_own = [&] {
                    const auto close = TradingPeriod::close_of_date(rows[row].timestamp, tz, session);
                    return apart(i) <= apart(i + 1) || (close && bars[i + 1].timestamp >= *close);
                };
                if (row < last && (last - row == until - i || its_own())) stamp = rows[row++].timestamp;
                else if (row == last && stamp <= stamped[i - 1].timestamp) stamp = bars[i].timestamp;
            }
            i = until;
        }
        return stamped;
    };
    const auto ordered = [](const std::vector<Bar>& all) {
        return std::adjacent_find(all.begin(), all.end(),
            [](const Bar& bar, const Bar& next) { return bar.timestamp >= next.timestamp; }) == all.end();
    };
    // Of the first twenty bars: how many more open at the price of the row from which on they show than at another.
    const auto agreeing = [&](const std::vector<Bar>& all) {
        int asked = 0, same = 0;
        for (std::size_t i = 0; i < all.size() && asked < 20; ++i) {
            const auto* const row = std::lower_bound(rows, end, all[i].timestamp, opens_before);
            if (row == end || (i + 1 < all.size() && all[i + 1].timestamp <= row->timestamp)
                || (row == rows && row->timestamp != all[i].timestamp)) continue;
            ++asked;
            same += row->open == all[i].open;
        }
        return 2 * same - asked;
    };
    const bool as_filed = all_day || (has_stamps_of_rows()
        && std::none_of(next_rows.begin(), next_rows.end(), [](const auto& row) { return row.has_value(); }));
    auto stamped = first_days ? laid(true, false) : as_filed ? bars : laid(false, false);
    // Most bars can have the stamps with which the rows came. Then the file is cut as these are, and each bar opens
    // with the row of its stamp. One without such a row opens with the next one, as a month that begins on a Saturday
    // does with a Sunday's short day: also where the hours would leave that row out, or the lists take in the one ahead
    // of it. Where the rows end at their stamps, a week at the same close opens with another row. And a bar can begin
    // inside the row of its stamp, as a month of whole sessions does beside days that are cut an hour ahead of a close.
    // Then neither its first price nor the last one of the bar before is that of the rows there, and the hours count it
    // for a later one. Or it opens ahead of its stamp, as a week of whole sessions does that is stamped with its first
    // date: with the short day in front, in which the session of this stamp opens. Then both of these prices are those
    // around that day.
    const auto as_they_came = [&]() -> std::vector<Bar> {
        auto filed = stamped;
        std::size_t asked = 0, same = 0;
        for (std::size_t i = 0; i < filed.size(); ++i) {
            const auto* const row = std::lower_bound(came, came + n, bars[i].timestamp, opens_before);
            if (row == came + n || (i + 1 < bars.size() && bars[i + 1].timestamp <= row->timestamp)) continue;
            const auto* const its = rows + (row - came);
            const auto opens = filed[i].timestamp;
            const bool its_own = row->timestamp == bars[i].timestamp;
            // A stamp can lie inside the row in front of it, as a week's opening does behind the midnight of its first
            // day. The bar has that row by its date, and the next one opens at the same price only by chance.
            const bool within_row = row != came
                && bars[i].timestamp - row[-1].timestamp < kMsPerDay - detail_clock::kMsPerHour;
            const bool elsewhere = !within_row
                && (its->timestamp < opens || (row != came && opens <= its[-1].timestamp));
            // The first row can lie inside a bar that has begun at another price.
            const bool priced = row == came || row->open == bars[i].open;
            const bool inside = !priced && i > 0 && its->timestamp < opens && row[-1].close != bars[i - 1].close;
            const auto with_short_day = [&] {
                if (priced || i == 0 || row - came < 2 || row[-1].open != bars[i].open
                    || row[-2].close != bars[i - 1].close) return false;
                const auto its_day = row[-1].timestamp, session_opens = session_period_open_ms(
                    bars[i].timestamp, tz, session, day);
                return its_day < session_opens
                    && TradingPeriod::with_next_session(its_day, its_day, tz, session) == session_opens;
            };
            if (its_own && with_short_day()) filed[i].timestamp = its[-1].timestamp;
            else if (its_own ? !inside && (next_rows.empty() || !next_rows[i]) : elsewhere && priced)
                filed[i].timestamp = its->timestamp;
            ++asked;
            same += its_own;
        }
        return 2 * same > asked && ordered(filed) && agreeing(filed) > 0 ? filed : std::vector<Bar>{};
    };
    if (came && !rows_end && !all_day)
        if (auto filed = as_they_came(); !filed.empty()) stamped = std::move(filed);
    // One of the two files can stamp its days where they end and the other one where they open, and no stamp tells it,
    // as round the clock. Then the bars lie a row too early or too late. But a bar opens at the price of its first
    // day. So where most of them disagree with their rows and agree with those that another reading of the stamps gives
    // them, they are the bars of these.
    // A date that nobody has told the run, as a Saturday that trades or a day off, can still keep a bar and its row
    // apart. Between two bars that have their rows it is the bar of the first row that opens at its price. Where the
    // stamps have been read right (`by_stamp`), a bar with the stamp of a row has this one, whatever the prices say.
    const auto find_rows = [&](std::vector<Bar>& all, bool by_stamp) {
        std::vector<const Bar*> until(all.size() + 1, end);  // its own row, or that of the next bar that has one
        for (std::size_t i = all.size(); i-- > 0;) {
            const auto* const row = std::lower_bound(rows, until[i + 1], all[i].timestamp, opens_before);
            const bool own = row != until[i + 1] && row->timestamp == all[i].timestamp
                && (by_stamp || row->open == all[i].open);
            until[i] = own ? row : until[i + 1];
        }
        bool found = false;
        const auto* from = rows;
        for (std::size_t i = 0; i < all.size(); ++i) {
            const auto* row = until[i];
            if (row == until[i + 1]) {
                const auto* const near = by_stamp ? row
                    : std::lower_bound(from, row, all[i].timestamp + 4 * kMsPerDay, opens_before);
                row = std::find_if(from, near, [&](const Bar& one) { return one.open == all[i].open; });
                if (row == near) continue;
                found = true;
            }
            all[i].timestamp = row->timestamp;
            from = row + 1;
        }
        return found;
    };
    const auto fits = [&](std::vector<Bar>& all) {
        if (agreeing(all) <= 0) return false;
        find_rows(all, false);
        return ordered(all);
    };
    if (agreeing(stamped) < 0) {
        // A week or a month at the close of its first day opens with that day. Beside rows that end at their stamps the
        // file's own stamps tell it (first_days). The prices don't there: rows at the closes in front of them look the
        // same, and then the row at the price of a week has a date of the week before.
        std::vector<Bar> other;
        if (unit == day || !rows_end) other = laid(true, false);
        if (!fits(other)) other = laid(false, true);
        by_prices = fits(other);
        // In the middle of a week a bar can begin inside a row, as a month of whole sessions does beside days that
        // are cut at another place's midnight. The other reading takes it for the bar of that row then, and the one
        // before is over a day early. No price tells such a bar from one that is stamped at the close of its first day,
        // but the file does: one of its stamps lies on a Sunday's evening. By the clock a day ends there, too, but none
        // that trades. So these stamps are openings, and a bar without the price of its row stays with its own date.
        const auto ends_no_day = [&](int64_t stamp) {
            const auto opens = session_period_open_ms(stamp - 1, tz, session, day);
            return closes_day_at(stamp, tz, session) && first_traded_day_stamp_ms(opens, tz, session) != opens;
        };
        const bool openings = by_prices && unit != day && std::any_of(bars.begin(), bars.end(),
            [&](const Bar& bar) { return by_hours(ends_no_day, bar.timestamp); });
        for (std::size_t i = 0; openings && i < other.size(); ++i) {
            const auto* const row = std::lower_bound(rows, end, other[i].timestamp, opens_before);
            if (row != end && row->timestamp < bars[i].timestamp && row->open != bars[i].open)
                other[i].timestamp = stamped[i].timestamp;
        }
        if (by_prices) stamped = std::move(other);
    } else if (unit == day && days.empty()
               && (night_ahead(tz, session) || session_trading_date_shift_days(session) != 0)) {
        // Behind days off that nobody told, the first day can open on the evening ahead of them. A stamp there has the
        // date of the first day off by the hours. If the other file has the day's own date, neither finds the other.
        auto all = stamped;
        by_prices = find_rows(all, true) && ordered(all);
        if (by_prices) stamped = std::move(all);
    }
    const bool moved = !std::equal(stamped.begin(), stamped.end(), bars.begin(),
        [](const Bar& bar, const Bar& filed) { return bar.timestamp == filed.timestamp; });
    if (!moved || !ordered(stamped)) return {};
    // A bar with the next row still shows its own stamp. But that one doesn't date the last bar: it is a session early.
    for (std::size_t i = 0; !by_prices && i < next_rows.size(); ++i)
        if (next_rows[i] == stamped[i].timestamp) with_next_row.emplace_back(stamped[i].timestamp, bars[i].timestamp);
    by_prices = by_prices || (!with_next_row.empty() && with_next_row.back().second == bars.back().timestamp);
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
        int64_t width;
        const SymInfo& symbol;
        bool announced;
    };
    const Given given{rows, count, seconds * 1000, symbol, closing_prints};
    EarlyOpenings openings;
    openings.hours = &hours;
    openings.width_ms = seconds * 1000;
    openings.evenings = native_calendar::opens_both_evenings(hours);
    Days::find_early_openings(symbol, rows, count, openings);
    const Days::AskPrint print = [](const void* all, int64_t close, int64_t at) {
        const auto& of = *static_cast<const Given*>(all);
        return at == close && Days::has_print(close, of.rows, of.count, of.width, of.symbol, of.announced);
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
    // hours of its own and where the hours name each date themselves. A date that trades behind its hours
    // alone keeps that, or the chart would have no bar of it.
    RowStretches kept;
    const auto answer = [&](int64_t ms) -> Answer {
        const auto any_day = native_calendar::hours_on_any_day(hours, memo);
        const auto day = native_calendar::names_each_date(hours)
            ? native_calendar::session_day_at(hours, ms, memo)
            : native_calendar::session_day_at(any_day.calendar, ms, any_day.memo);
        if (day)
            for (const auto& [opens, closes] : day->spans)
                if (opens <= ms && ms < closes) return {true, closes};
        if (Days::holds_bar(ms, seconds, tz, session) || Days::opens_in_own_day(ms, seconds, tz, session))
            return {true, Days::chart_open_until(ms, tz, session)};
        if (native_calendar::names_each_date(hours))
            return {native_calendar::in_session_by_clock(hours, ms, memo), ms};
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

std::vector<Bar> internal::bars_from_their_nights(const Bar* rows, const Bar* opened, std::size_t count,
                                                  CalendarPeriod unit, const std::string& tz,
                                                  const std::string& session, RowStamps stamps) {
    std::vector<Bar> cuts;
    if (unit == CalendarPeriod::NONE || !night_ahead(tz, session)) return cuts;
    // The hours alone say when a bar closes. The days off are those that the file leaves out.
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    for (std::size_t i = 1; i < count; ++i) {
        const auto before = opened[i - 1].timestamp, opens = opened[i].timestamp;
        // Two days in a row open a day apart, an hour more or less where the clocks change.
        if (unit == CalendarPeriod::DAY && opens - before < kMsPerDay * 3 / 2) continue;
        // The stamp of the bar before tells its date. Its opening can lie in front of days off. In a file of last
        // closes the bar's own stamp says where the one before it ends, also where it lies inside that one.
        const auto stamp = rows[i - 1].timestamp;
        const auto closes = stamps == RowStamps::last_close ? last_day_close(rows[i].timestamp, tz, session, stamps)
            : stamps == RowStamps::own_close ? session_period_close_ms(stamp - 1, tz, session, CalendarPeriod::DAY)
            : chart_period_close_ms(dated_opening(stamp, unit, tz, session, nullptr, stamps, false),
                                    tz, session, unit);
        const auto night = session_covered_instant_ms(closes, tz, session);
        if (night <= before || night >= opens) continue;
        if (cuts.empty()) cuts.assign(opened, opened + count);
        cuts[i].timestamp = night;
    }
    return cuts;
}

bool internal::rows_end_with_short_days(const Bar* rows, std::size_t count, CalendarPeriod unit,
                                        const std::vector<Bar>& days, const std::string& tz,
                                        const std::string& session) {
    constexpr int enough = 40;  // among so many months there are always some that end on a Sunday
    const NativeDayPartitionScope by_hours(nullptr);
    const auto period_of = [&](int64_t date) { return joined_period(date, unit, 1).first; };
    int asked = 0, ended = 0;
    for (const Bar* row = rows; row != rows + count && asked < enough; ++row) {
        // A row that is stamped at midnight opens with its trading, behind the stamp of the short day.
        const auto next = std::lower_bound(days.begin(), days.end(), row->timestamp, stamped_before);
        if (next == days.begin() || next == days.end()) continue;
        ++asked;
        const Bar& day = next[-1];
        const auto stamp = day.timestamp, opens = TradingPeriod::with_next_session(stamp, stamp, tz, session);
        if (opens == stamp) continue;
        // The run counts a short day for that session, in another week or month than the file does by its date. Behind
        // the midnight of a share's Monday its own session opens next.
        const auto date = TradingPeriod::row_date(stamp, CalendarPeriod::DAY, tz, session);
        if (period_of(date) == period_of(session_period_key(opens, tz, session, CalendarPeriod::DAY))) continue;
        ended += (row->open == next->open) - (row->open == day.open);
    }
    return ended > 0;
}

bool internal::hold_dates_of_stamps(const std::vector<Bar>& bars, const FinerBars& rows, const std::string& tz,
                                    const std::string& session) {
    constexpr auto day = CalendarPeriod::DAY;
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto *const end = rows.bars + rows.count, *row = rows.bars;
    auto nearest = std::numeric_limits<int64_t>::max();
    bool most = false;
    for (const Bar& bar : bars) {
        const auto stamp = bar.timestamp;
        row = std::lower_bound(row, end, stamp, stamped_before);
        if (row == end) break;
        const auto apart = row == rows.bars ? nearest : stamp - row[-1].timestamp;
        if (apart >= nearest) continue;
        const auto opens = session_period_open_ms(stamp, tz, session, day);
        if (opens >= stamp) continue;
        nearest = apart;
        most = stamp - opens < session_period_close_ms(stamp, tz, session, day) - stamp;
    }
    return most;
}

std::shared_ptr<const SessionDates> internal::days_cut_by_file(
        const SessionDates& listed, const std::vector<Bar>& bars, CalendarPeriod unit, const FinerBars& rows,
        const std::string& tz, const std::string& session) {
    if (listed.empty() || bars.empty() || !rows.bars || rows.ms <= 0) return nullptr;
    // Hours with a break lay each bar on the opening of its day (opened_rows), also where the list joins two days.
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || !native_calendar::fills_the_day(*hours)) return nullptr;
    // Whether the date at `i` follows the one before without a close by the hours. The list can end that one early
    // or open this one late all the same: the file doesn't.
    const auto follows = [&](std::size_t i) {
        return listed[i - 1].second == listed[i].first
            || session_close_date(listed[i].second, tz) == session_close_date(listed[i - 1].second, tz) + 1;
    };
    // A file cuts its days at one time of the day. A bar alone at another time, as at an early close, cuts none.
    const auto minute_of = [&](int64_t ms) {
        struct tm local {};
        decompose_ms_local(ms, tz, local);
        return local.tm_hour * 60 + local.tm_min;
    };
    const auto at_one_time = [&](const Bar& one, const Bar& other) {
        return (other.timestamp - one.timestamp) % kMsPerDay == 0
            || minute_of(other.timestamp) == minute_of(one.timestamp);
    };
    const auto at_its_time = [&](const Bar* bar) {
        return (bar != bars.data() && at_one_time(*bar, bar[-1]))
            || (bar + 1 != bars.data() + bars.size() && at_one_time(*bar, bar[1]));
    };
    // The last moment up to `ms` that lies whole days ahead of the stamp of that bar or behind it.
    const auto at_time_of = [](const Bar& bar, int64_t ms) {
        return bar.timestamp + floor_div(ms - bar.timestamp, kMsPerDay) * kMsPerDay;
    };
    // Where the file cuts the day that ends at `closes`, if it does so at the time of another bar. Where the clocks
    // have changed in between nothing tells whether it goes by them.
    const auto cut_like = [&](const Bar& other, int64_t closes) {
        const auto cut = at_time_of(other, closes - 1);
        return minute_of(cut) == minute_of(other.timestamp) ? std::optional<int64_t>(cut) : std::nullopt;
    };
    // The first of these bars from `ms` on, if it opens ahead of `until`.
    const auto first_from = [](const Bar* bar, std::size_t count, int64_t ms, int64_t until) -> const Bar* {
        const auto* const end = bar + count;
        bar = std::lower_bound(bar, end, ms, stamped_before);
        return bar != end && bar->timestamp < until ? bar : nullptr;
    };
    SessionDates::Values days;
    std::optional<int64_t> before;  // where the file cuts the day before, if that one has a bar
    // The last bar whose stamp shows where the file cuts its days, and whether that is `inside` them, behind other rows
    // of its day and no mere date. The data can begin with days that are stamped later. In front of the first bar that
    // shows it that one tells the time.
    const Bar* known = nullptr;
    bool inside = false, sought = false;
    const auto first_known = [&](std::size_t i) -> const Bar* {
        for (; i < listed.size(); ++i) {
            const auto* const bar = first_from(bars.data(), bars.size(), listed[i].first, listed[i].second);
            if (bar && at_its_time(bar) && !date_by_label(bar->timestamp, tz)
                && first_from(rows.bars, rows.count, listed[i].first, bar->timestamp)) return bar;
        }
        return nullptr;
    };
    int asked = 0, whole = 0;  // the bars whose first price tells where they open, and those that hold their day
    for (std::size_t i = 0; i < listed.size(); ++i) {
        const auto opens = listed[i].first, closes = listed[i].second;
        const auto* bar = first_from(bars.data(), bars.size(), opens, closes);
        if (bar && bar->timestamp > opens && !known && !sought) {
            sought = true;
            known = first_known(i);
            inside = known != nullptr;
        }
        // A file can stamp each day with its first row. Where nothing trades from the cut up to there, the day before
        // still ends with the cut, also if two such rows have one time or lie at midnight by chance. A file whose
        // stamps are such midnights cuts none.
        const auto usual = bar && known && !date_by_label(known->timestamp, tz)
            ? at_time_of(*known, bar->timestamp) : opens;
        const bool late = usual > opens && usual < bar->timestamp
            && !first_from(rows.bars, rows.count, usual, bar->timestamp);
        // One between two days that are stamped later has no neighbour with its time.
        const bool shows = bar && !late && (at_its_time(bar) || (known && at_one_time(*known, *bar)));
        // Where the clocks have changed between the known cut and this one, that time is an hour off. The file stamps
        // no day ahead of its cut, so the day before goes on up to this stamp at most.
        const bool moved = bar && !late && !shows && !before && inside
            && first_from(rows.bars, rows.count, opens, bar->timestamp)
            && (bar->timestamp - usual >= kMsPerDay - detail_clock::kMsPerHour
                || !first_from(rows.bars, rows.count, usual + detail_clock::kMsPerHour, bar->timestamp));
        const auto cut = late ? usual : shows || moved ? bar->timestamp : before ? *before + kMsPerDay : opens;
        if (!shows) bar = nullptr;
        // A day that trades in its last rows alone has the stamp of the first of these, and that isn't the cut. One at
        // the opening is, or behind other rows of its day, and the days with another stamp are cut at that time, too.
        if (bar && (bar->timestamp == opens || first_from(rows.bars, rows.count, opens, bar->timestamp))) {
            known = bar;
            inside = bar->timestamp > opens && !date_by_label(bar->timestamp, tz);
        }
        before = std::nullopt;
        if (unit == CalendarPeriod::DAY && (late || moved))
            before = cut;
        else if (bar && unit == CalendarPeriod::DAY && known)
            before = at_one_time(*known, *bar) ? std::optional<int64_t>(bar->timestamp) : cut_like(*known, closes);
        // A stamp at midnight carries only a date, but for a first row that lies there by chance.
        if (i == 0 || cut <= opens || cut >= closes || !follows(i) || (!moved && date_by_label(cut, tz))) continue;
        const auto* const first = first_from(rows.bars, rows.count, opens, cut);
        if (!first) continue;
        if (const auto* const at = bar ? first_from(rows.bars, rows.count, cut, closes) : nullptr;
            at && at->open != first->open) {
            ++asked;
            whole += bar->open == first->open;
        }
        if (days.empty()) days.assign(listed.begin(), listed.end());
        days[i - 1].second = days[i].first = cut;
    }
    // The midnight of another place can stamp whole days as well. Then most bars open at the price of the first row of
    // their day, and not at that of the row at their stamp.
    if (days.empty() || 2 * whole > asked) return nullptr;
    return std::make_shared<const SessionDates>(std::move(days));
}

int64_t internal::end_on_file(const SessionDates* cut, int64_t close) {
    const auto* const day = cut ? dated_session(*cut, close - 1) : nullptr;
    return day ? std::max(close, day->second) : close;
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
    // The evening on which the usual hours open the period can be that of a date in front of it, as Friday's is where a
    // Saturday with hours of its own trades. Then the period opens with the first day that counts for it.
    if (day && !day->carried) {
        const auto first_of = [&](int64_t date) { return internal::joined_period(date, unit, 1).first; };
        const auto first = first_of(recurring_date(scheduled, tz, session));
        if (first_of(day->date) < first)
            if (const auto its = internal::trading_day_behind(first - 1, tz, session)) return its->opens;
    }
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
        int64_t inside = labelled_session(bar_ms, tz, session).inside;
        auto single = internal::TradingPeriod::around(inside, tz, session, unit, 1);
        // They can show its first dates as days off, too, such as a Monday. A day on file lasts until the next one
        // opens, so the label lies in the week or month before then, behind its last close. It stands for the next
        // one, as in read_chart_close_ms.
        if (single && single->last_close && single->next_open && *single->last_close <= inside) {
            inside = *single->next_open;
            single = internal::TradingPeriod::around(inside, tz, session, unit, 1);
        }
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
    if (const auto hours = internal::hours_beside_zone(session, tz_in, sym_session))
        return timeframe_time(bar_ms, tf_in, *hours, tz_in, chart_tf, sym_tz, sym_session);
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
        if (!tf_is_daily_or_higher(chart_tf))
            if (const auto at = internal::TradingCalendarScope::within_ended_day(bar_ms, sym_tz, sym_session);
                at != bar_ms) {
                bar_ms = at;
                kept = nullptr;
            }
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
// that is not the opening of its day can stand for the next date that trades. But one that carries only a
// date, such as midnight, names the bar's own beside hours within one date.
static std::optional<int64_t> left_out_end(int64_t bar_ms, const std::string& tz, const std::string& session,
                                           CalendarPeriod unit, int count) {
    constexpr auto day = CalendarPeriod::DAY;
    using Period = internal::TradingPeriod;
    if (const auto* const hours = native_calendar::kept_calendar(session, tz);
        hours && native_calendar::within_one_date(*hours) && date_by_label(bar_ms, tz))
        bar_ms = labelled_session(bar_ms, tz, session).inside;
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
    if (const auto hours = internal::hours_beside_zone(session, tz_in, sym_session))
        return timeframe_time_close(bar_ms, tf_in, *hours, tz_in, chart_tf, sym_tz, sym_session);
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
        if (!tf_is_daily_or_higher(chart_tf))
            if (const auto at = internal::TradingCalendarScope::within_ended_day(bar_ms, sym_tz, sym_session);
                at != bar_ms) {
                bar_ms = at;
                kept = nullptr;
            }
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
        if (cp >= CalendarPeriod::WEEK && calendar_period_for(chart_tf) == CalendarPeriod::DAY)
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
                const auto [inside, closing] = labelled_session(bar_ms, sym_tz, sym_session);
                if (const auto end = internal::TradingPeriod::dated_close(inside, sym_tz, sym_session, cp)) {
                    if (closing || *end > bar_ms) return *end;
                    // That period was over ahead of the stamp, as with a Friday off in front of a Saturday's
                    // evening. So the bar is of the next one, as it is where nobody has told a day off.
                    const auto next = first_traded_day_stamp_ms(inside, sym_tz, sym_session);
                    const auto its = internal::TradingPeriod::dated_close(next, sym_tz, sym_session, cp);
                    return its ? *its : chart_period_close_ms(next, sym_tz, sym_session, cp);
                }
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

// The last answers for dates of which the run is told something, and for the time close to them (corrected_day). Every
// bar there asks many times. An answer holds for the date that was asked for, or else through `time`. It is good for
// its owner and its symbol alone, whose texts it borrows, and as long as that owner keeps its other answers
// (kept_answers).
struct ToldDay {
    const internal::KeptAnswers* owner = nullptr;
    const SymInfo* symbol = nullptr;
    std::optional<int64_t> asked;
    internal::KeptAnswers::Stretch time;
    const std::string* hours = nullptr;  // null where nothing is told
    SessionPeriod bounds{};
    int64_t date = 0, filed_at = 0;
    bool carried = false;
    std::optional<int64_t> session_open;
    // The days that others show, by which the answer for a day off that trades goes, too.
    const NativeDayPartition* shown = nullptr;
    std::size_t rows = 0;  // of them
};
// Where a night opens in front of which a date with hours of its own can lie (behind_own_dates).
struct ToldNight {
    const internal::KeptAnswers* owner = nullptr;
    const SymInfo* symbol = nullptr;
    std::optional<int64_t> asked;
    int64_t usual = 0, opens = 0;
};
struct ToldDays {
    ToldDay days[16]{};
    ToldNight nights[4]{};
    unsigned next = 0, next_night = 0;
};
thread_local ToldDays told_days;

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
        AskInstant stands_for, AskRow row_before, bool of_days, const NativeDayPartition* weeks,
        const RowsOfRun* rows, DaysMeet* days_meet)
    : previous_(trading_calendar), daily_(daily), weeks_(daily && weeks ? weeks : daily), days_(days),
      symbol_(symbol), openings_(openings), keeper_(keeper ? keeper : openings), print_at_(print_at), run_(run),
      stands_for_(stands_for), row_before_(row_before), rows_(rows), of_days_(of_days), days_meet_(days_meet) {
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
        for (auto& one : told_days.days)
            if (one.owner == &answers) one = ToldDay{};
        for (auto& one : told_days.nights)
            if (one.owner == &answers) one = ToldNight{};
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
    const bool one_date = native_calendar::each_within_one_date(*calendar);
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

// Where the trading day `day` opens, for which the usual hours have the first window at `open`. A date with hours of
// its own in front of it, such as a Saturday, has taken what trades there by then. So a night opens on the evening of
// that date, and a Monday that trades on its weekend opens on the Sunday. A day off in between that trades all the
// same opens `day` on that evening, too. Where `day` has hours of its own, they say when it opens.
int64_t open_behind_own_dates(int64_t open, int64_t day, const std::string& tz, const std::string& session,
                              const SymInfo& symbol) {
    if (symbol.session_corrections.empty() || listed_date(symbol, day) == ListedDate::Session) return open;
    const auto* const calendar = native_calendar::kept_calendar(session, tz);
    const auto* const hours = calendar ? &calendar->on_day(day) : nullptr;
    if (!hours || !native_calendar::splits_overnight(*hours) || !native_calendar::first_day_part(*hours)) return open;
    const int evening = hours->origin_minutes();
    const auto told = told_alone(symbol, nullptr);
    const auto front = internal::trading_day_before(day, tz, session);
    if (!front || front->by != internal::TradingDay::By::own_hours) return open;
    const auto behind = std::max({open, front->closes, wall_minute_ms(front->date * 1440 + evening, tz)});
    // What trades on a day off is a part of `day`, and nobody has told when that was.
    for (auto date = front->date + 1; date < day; ++date)
        if (recurring_day(date, tz, session).traded) return behind;
    const auto its = internal::trading_day_of(day, tz, session);
    return its ? std::max(behind, its->opens) : behind;
}

// What the user has told of the dates, and nothing that a row or a file shows.
internal::TradingCalendarScope told_alone(const SymInfo& symbol, const internal::TradingSessions* days) {
    static const internal::RowsOfRun no_rows;
    return {nullptr, days, &symbol, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, false, nullptr, &no_rows};
}

// The date for which an instant counts by the clock, where the hours in force put a night in front of the day.
std::optional<int64_t> evening_date(int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar) return std::nullopt;
    const auto& hours = native_calendar::schedule_at(*calendar, ms);
    if (!native_calendar::splits_overnight(hours) || !native_calendar::first_day_part(hours)) return std::nullopt;
    std::tm local{};
    decompose_ms_local(ms, tz, local);
    return days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday)
        + (local.tm_hour * 60 + local.tm_min >= hours.origin_minutes());
}

// The text of the hours that a date has of its own, or null.
const std::string* hours_of_its_own(const SymInfo& symbol, int64_t date) {
    const auto civil = native_calendar::native_civil_date(date);
    const auto key = civil.year * 10000 + civil.month * 100 + civil.day;
    const auto& rows = symbol.session_corrections;
    const auto row = std::find_if(rows.begin(), rows.end(), [key](const auto& entry) { return entry.first == key; });
    return row != rows.end() ? &native_calendar::hours_of_date(row->second, date) : nullptr;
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
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (const auto next = midnight(quiet.before + 2); next - from > kMsPerDay) {
        from = next;
    } else if (hours && !hours->dated()) {
        // Where the hours open in the evening, that of the listed date is the next one's already.
        const auto evening = wall_minute_ms(quiet.before * 24 * 60 + hours->origin_minutes(), tz);
        if (evening < from && recurring_date(evening - 1, tz, session) == quiet.before
            && recurring_date(evening, tz, session) > quiet.before) from = evening;
    }
    // The hours never give a later instant an earlier date. Go back to where the
    // listed date begins, on the evening before it or before a weekend.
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
    // Whoever keeps the answers of these days can ask beside another list of all trading days: then they stay with it.
    const auto& kept = openings.answers;
    const auto* const list = openings.days && !openings.days->empty() ? openings.days->begin() : nullptr;
    const internal::TradingCalendarScope dates(nullptr, openings.days, &symbol, nullptr,
                                               !kept.generation || kept.lists[2] == list ? &openings : nullptr);
    const auto filed = internal::TradingCalendarScope::corrected_day(ms, tz, session);
    if (!filed || !filed->carried) return false;
    // Hours of its own can hold this trading. They say themselves when the date opens, and the usual ones don't.
    const bool by_its_own = filed->held.value_or(false);
    auto open = by_its_own ? std::optional(filed->bounds.open) : window_open(ms, tz, session, openings.width_ms);
    if (!open && openings.unit != CalendarPeriod::NONE) {
        const auto usual = recurring_day(recurring_date(ms, tz, session), tz, session);
        if (usual.traded && ms < usual.open_ms) open = usual.open_ms;
    }
    if (!open) return false;
    auto& holidays = openings.holidays;
    if (holidays.empty() || holidays.back().first < filed->date) holidays.emplace_back(filed->date, *open);
    return true;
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
// day, such a date goes on into the next one instead. `days` is the list of all trading days, or null.
bool only_bars_show(int64_t date, const SymInfo& symbol, const internal::TradingSessions* days) {
    if (listed_date(symbol, date) != ListedDate::None) return false;
    using Period = internal::TradingPeriod;
    const internal::TradingCalendarScope lists(nullptr, days, &symbol);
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

const internal::EarlyOpenings* internal::TradingCalendarScope::openings_in_force() {
    return trading_calendar ? trading_calendar->openings_ : nullptr;
}

bool internal::TradingCalendarScope::in_force() { return trading_calendar != nullptr; }

const internal::RowsOfRun* internal::TradingCalendarScope::rows_in_force() {
    return trading_calendar ? trading_calendar->rows_ : nullptr;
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
    if (by_hours ? closing_print(ms, tz, session) : holds_chart_open(ms, tz, session)) return false;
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
    if (!clock || !clock->symbol_) return false;
    // Each step of a request asks, and most runs have no dates at all.
    const bool any = !clock->symbol_->session_corrections.empty() || !clock->symbol_->session_holidays.empty()
        || (clock->days_ && !clock->days_->empty());
    return any && clock->matches(tz, session);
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
            {2 * dates.size() + (dates.rows_ahead() ? 1 : 0), symbol ? symbol->session_corrections.size() : 0,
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
        if (clock->weeks_ && !clock->weeks_->empty()) {
            until = std::min(until, native_day_partition_until(*clock->weeks_, ms));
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
    if (answers && quiet_at(*answers, ms, trading_date)) return std::nullopt;
    const auto& symbol = *trading_calendar->symbol_;
    const auto* const days = trading_calendar->days_;
    // The days that others show: the exchange's daily bars, or else the chart's own. Only a day off goes by them, too.
    // They are those of the scope in force here. The one below (told_alone) has none, and an answer that is kept by
    // these would never be found again.
    const auto* const served = days && !days->empty() ? nullptr : trading_calendar->daily_;
    const auto* const shown_days = served && !served->empty() ? served : TradingPeriod::charted_days(tz, session);
    const auto answers_it = [&](const ToldDay& one) {
        if (one.owner != answers || one.symbol != &symbol || one.asked != trading_date) return false;
        if (trading_date) return one.time.from == ms;
        if (!one.time.holds(ms)) return false;
        const auto* const shown = one.carried ? shown_days : nullptr;
        return one.shown == shown && (!shown || one.rows == shown->stamps.size());
    };
    if (answers)
        for (const auto& one : told_days.days) {
            if (!answers_it(one)) continue;
            if (!one.hours) return std::nullopt;
            return CorrectedDay{*one.hours, one.bounds, one.date, one.carried, one.filed_at, std::nullopt,
                                one.session_open};
        }
#ifndef NDEBUG
    // A question for a day costs as much as a lookup.
    ++tz_util::ZoneRestoreScope::calendar_lookups_for_test;
#endif
    const auto date = trading_date ? *trading_date : recurring_date(ms, tz, session);
    const auto listed = listed_date(symbol, date);
    // Another day can have this instant all the same, such as a Saturday in front of a day off. The list of all
    // trading days shows it, or else those others do.
    const bool ask_others = !trading_date && listed != ListedDate::None;
    const auto* const its_row = ask_others && days ? dated_session(*days, ms) : nullptr;
    const auto its_date = its_row ? listed_trading_date(*its_row, tz, session) : date;
    const bool apart = ask_others && [&] {
        if (its_row) return its_date < date;
        const int held = shown_days ? native_day_partition_index(*shown_days, ms) : -1;
        if (held < 0) return false;
        const auto its = shown_days->trade_day[static_cast<std::size_t>(held)]
            + session_trading_date_shift_days(session);
        // Hours of its own end a day, whatever the bar on file holds.
        if (its > date && listed_date(symbol, its) == ListedDate::Session) return false;
        return its != date && TradingPeriod::extra_day(its, tz, session) != TradingPeriod::ExtraDay::none;
    }();

    const auto told = told_alone(symbol, days);
    // A date with hours of its own has each instant in them, also one that the usual ones count for an earlier date.
    // But it is over where these open the next one, unless they leave it out, such as a Saturday. Where they put a
    // night in front of the day, such a date lasts up to the next evening.
    const auto opened = trading_date ? std::nullopt : trading_day_at(ms, tz, session);
    auto day = opened;
    const auto usually_off = [&] { return !recurring_day(day->date, tz, session).traded; };
    const bool another = day && day->by == TradingDay::By::own_hours
        && (day->date > date || (day->date < date && usually_off()));
    // The usual hours can hold all of it in one piece of a later day, as 1900F3-1850:2 does a Saturday in the Monday's.
    // The break between its own hours, in which its midnight lies, is its own there, too.
    const auto in_its_break = [&] {
        return day->date < date && ms < day->closes && recurring_day(date, tz, session).open_ms <= ms;
    };
    const bool left_out = another && usually_off()
        && (evening_date(ms, tz, session) == day->date || in_its_break());
    const bool named = another && (left_out || day->trades_at(ms));
    // The time through which an answer for an instant holds, for a walk goes forth or back. One that goes by the shown
    // days as well ends with the row of theirs that has it.
    const auto holds_for = [&](const NativeDayPartition* shown) {
        const auto same = trading_day_unchanged(ms, tz, session);
        KeptAnswers::Stretch time{same.from, same.until};
        if (!shown || !time.holds(ms)) return time;
        const int row = native_day_partition_index(*shown, ms);
        const auto begins = shown->stamps[static_cast<std::size_t>(std::max(row, 0))];
        const auto ends = native_day_partition_until(*shown, ms);  // `ms` itself where none has it
        time.from = std::max(time.from, row < 0 ? ms : begins);
        time.until = std::min(time.until, ms < ends ? ends : ms < begins ? begins : time.until);
        return time;
    };
    if (!named) {
        if (listed == ListedDate::None) {
            if (!answers) return std::nullopt;
            note_quiet(*answers, date, symbol);
            // Such a stretch can end days ahead of the next listed date.
            if (!trading_date && !another && !quiet_at(*answers, ms))
                if (const auto time = holds_for(nullptr); time.holds(ms)) {
                    auto& kept = told_days.days[told_days.next++ % std::size(told_days.days)];
                    kept = ToldDay{};
                    kept.owner = answers;
                    kept.symbol = &symbol;
                    kept.time = time;
                }
            return std::nullopt;
        }
        if (its_row && apart) return std::nullopt;
        day = trading_day_behind(date - 1, tz, session);
        if (!day || (day->date > date && apart)) return std::nullopt;
        // A text that can't be read leaves the date to the usual hours. Behind the close of its own ones the list can
        // have opened the next date, while the usual ones still count for this one.
        if (day->date == date
            && (day->by != TradingDay::By::own_hours || (its_date > date && ms >= day->closes))) return std::nullopt;
    }

    const auto* const own = day->by == TradingDay::By::own_hours ? hours_of_its_own(symbol, day->date) : nullptr;
    // Hours that name days before the evening before are read for their date alone.
    std::optional<bool> held;
    if (const auto* const calendar = own ? native_calendar::kept_calendar(*own, tz) : nullptr;
        calendar && !calendar->dated()) {
        auto& hours = arg_cache(calendar->literal(), tz, ms);
        if (hours.ok && hours.parsed.days_back > 1) held = date_holds(hours, day->date, ms);
    }
    const bool carried = day->date > date && !(named && (left_out || !held));
    // Only the date moves: trading on a day off keeps its own time and the usual hours that hold it.
    const auto usual = recurring_day(day->date, tz, session);
    SessionPeriod bounds{day->opens, day->closes};
    if (!own && usual.traded) {
        bounds = {usual.open_ms, usual.close_ms};
    } else if (const auto* const calendar = own ? nullptr : native_calendar::kept_calendar(session, tz)) {
        // A listed date that these leave out can begin with a day off in front of it. Its own hours come behind that.
        const auto opens = session_start(calendar->on_day(day->date), day->date, bounds.open, tz);
        if (opens && *opens < bounds.close) bounds.open = std::max(bounds.open, *opens);
    }
    auto filed_at = bounds.open;
    if (own && carried && usual.traded) filed_at = std::max(filed_at, usual.open_ms);
    std::optional<int64_t> session_open;
    if (own)
        for (const auto& part : day->parts)
            if (part.begins == TradingDay::Part::Begins::anew && (!session_open || part.from <= ms))
                session_open = part.from;
    // Trading on a day off ahead of that opening is a session of its own.
    if (carried && session_open && *session_open > ms) session_open.reset();
    const auto& holding = own && (!carried || held.value_or(false)) ? *own : symbol.session;
    // A list of all trading days is asked for each instant.
    if (!answers || held || another || (days && !days->empty()))
        return CorrectedDay{holding, bounds, day->date, carried, filed_at, held, session_open};
    const auto* const shown = carried && !trading_date ? shown_days : nullptr;
    // An answer for a date is good for the same instant alone.
    const auto time = trading_date ? KeptAnswers::Stretch{ms, ms} : holds_for(shown);
    if (trading_date || time.holds(ms))
        told_days.days[told_days.next++ % std::size(told_days.days)]
            = {answers, &symbol, trading_date, time, &holding, bounds, day->date, filed_at, carried,
               session_open, shown, shown ? shown->stamps.size() : 0};
    return CorrectedDay{holding, bounds, day->date, carried, filed_at, held, session_open};
}

std::optional<internal::TradingCalendarScope::CorrectedDay>
internal::TradingCalendarScope::day_off_by_bar(int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const symbol = symbol_in_force(tz, session);
    if (!symbol || symbol->session_holidays.empty() || quiet_around(ms, tz, session).holds(ms)) return std::nullopt;
    // A list of all trading days says it itself.
    if (const auto* const listed = trading_calendar->days_; listed && !listed->empty()) return std::nullopt;
    const auto off = recurring_date(ms, tz, session);
    if (listed_date(*symbol, off) != ListedDate::Holiday) return std::nullopt;
    const auto* const served = trading_calendar->daily_;
    const auto* const shown = served && !served->empty() ? served : TradingPeriod::charted_days(tz, session);
    const int held = shown ? native_day_partition_index(*shown, ms) : -1;
    if (held < 0) return std::nullopt;
    const auto date = shown->trade_day[static_cast<std::size_t>(held)] + session_trading_date_shift_days(session);
    // The hours of that date by the clock.
    const auto date_of = [&](const UsualDay& day) { return session_trading_date(day.close, tz, session); };
    auto day = usual_day(ms, tz, session);
    while (day && date_of(*day) < date) day = usual_day(day->until, tz, session);
    if (date <= off || !day || date_of(*day) != date) return std::nullopt;
    return CorrectedDay{symbol->session, {day->from, day->close}, date, true, day->from, std::nullopt, std::nullopt};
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
    // Where the clock can't tell the parts of such a date apart, the run's own bars know which one it is.
    if (filed && (!filed->carried || filed->held.value_or(false))
        && native_calendar::piece_in_force(ms, tz, session)) {
        const auto seconds = native_calendar::fixed_bucket_ms(*tf) / 1000;
        const SessionPeriod bar{session_intraday_bucket_open_ms(ms, seconds, tz, session),
                                session_intraday_bucket_end_ms(ms, seconds, tz, session)};
        return bar.close > ms ? std::optional(bar) : std::nullopt;
    }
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
    // The print at the end of a part of such hours is still theirs.
    const auto ends_part = [&] {
        const auto before = corrected_day(ms - 1, tz, session);
        return before && before->date == filed->date && before->held.value_or(false);
    };
    const bool by_usual_hours = filed && filed->carried && !filed->held.value_or(false)
        && !(filed->held && ends_part());
    auto own = by_usual_hours ? window_open(ms, tz, session, width_ms) : std::nullopt;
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
    // The list of all trading days can open the next date in the pause behind this one, where the usual hours
    // still count for this one. The next date has its own opening then.
    const auto* const listed = !filed && clock->days_ ? dated_session(*clock->days_, ms) : nullptr;
    if (listed && listed_trading_date(*listed, tz, session) > date) return own;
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
    const auto* const usual = native_calendar::kept_calendar(session, tz);
    const auto entry = entry_day(usual, ms);
    const auto piece = entry ? native_calendar::piece_at(*usual, *entry, ms) : std::nullopt;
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
    } else if (piece) {
        look_at({piece->opens, piece->late_until});
        before = before || !piece->first;
        behind = piece->next != std::numeric_limits<int64_t>::max() || filed.has_value();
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
    // Where a row shows that the night in front of days off trades, it opens the date behind them, and nothing
    // opens on the evening of the last one.
    const auto opened = day ? day->date : date;
    const auto* const shown = openings ? first_early_opening(openings->holidays, opened) : nullptr;
    if (!shown || shown == openings->holidays.end() || shown->first != opened) return day_off(ms, tz, session);
    const auto night = night_before_days_off(opened, tz, session, symbol);
    const auto until = night ? day_part(recurring_date(*night, tz, session)) : 0;
    if (!night || shown->second >= until) return day_off(ms, tz, session);
    return ms < *night || ms >= until;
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
    // Every bar of a day asks for the same night.
    const auto* const answers = trading_calendar->kept_answers();
    const auto behind = [&] {
        if (answers)
            for (const auto& one : told_days.nights)
                if (one.owner == answers && one.symbol == symbol && one.usual == open && one.asked == date)
                    return one.opens;
        const auto night = open_behind_own_dates(open, date ? *date : recurring_date(open, tz, session), tz, session,
                                                 *symbol);
        auto& place = told_days.nights[told_days.next_night++ % std::size(told_days.nights)];
        if (answers) place = {answers, symbol, date, open, night};
        return night;
    }();
    return behind <= ms ? behind : open;
}

std::optional<int64_t> internal::TradingCalendarScope::told_ahead(
        int64_t date, const std::string& tz, const std::string& session) {
    std::optional<int64_t> opens;
    if (const auto* const symbol = symbol_in_force(tz, session))
        each_named_window(date, tz, session, symbol->session_corrections, [&](int64_t, const WallWindow& window, bool) {
            opens = std::min(window.first, opens.value_or(window.first));
            return false;
        });
    return opens;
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
    if (!symbol.session_holidays.empty()) note_holiday(trades_from(ms, openings.unit, symbol), symbol, openings);
    const auto* hours = openings.evenings
        ? native_calendar::kept_calendar(symbol.session, symbol.timezone) : nullptr;
    if (!hours) return;
    if (const auto night = native_calendar::weekend_night(*hours, ms, native_calendar::window_calendar_memo(*hours)))
        note_weekend(*night, *hours, openings);
}

void internal::TradingCalendarScope::name_shown_dates(
        const SymInfo& symbol, const Bar* bars, std::size_t n, EarlyOpenings& openings, bool of_chart) {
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
    // With a night in front of the day such a date goes on into the next one that the hours have. Where the run was told
    // that this one is off, it is a day by itself, and "D" shows it as one by the same rows.
    const bool ahead = !of_chart && openings.unit == CalendarPeriod::NONE
        && (!openings.days || openings.days->empty()) && night_ahead(tz, session);
    std::vector<int64_t> shown;
    for (const auto key : symbol.session_holidays) {
        const auto off = native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100);
        if (!recurring_day(off, tz, session).traded) continue;
        for (auto date = off - 6; ahead && date < off; ++date)
            if (only_bars_show(date, symbol, openings.days) && has_bar(date)) shown.push_back(date);
        if (!has_bar(off)) continue;
        for (auto date = off + 1; date < off + 8; ++date) {
            // A later day off counts for the same date.
            if (listed_date(symbol, date) == ListedDate::Holiday) continue;
            const bool by_bars = only_bars_show(date, symbol, openings.days);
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
    if (!date || traded.back().first <= *date || !only_bars_show(*date, symbol, openings.days)
        || (openings.days && dated_session(*openings.days, ms))) return false;
    if (!as_day_off) {
        auto days = std::move(openings.holidays).take_values();
        days.back().first = *date;
        openings.holidays = std::move(days);
    }
    name_date(*date, symbol, openings, as_day_off);
    return true;
}

bool internal::TradingCalendarScope::name_dates_behind_days_off(
        const SymInfo& symbol, const Bar* bars, std::size_t n, EarlyOpenings& openings) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    if ((openings.days && !openings.days->empty()) || night_ahead(tz, session)) return false;
    std::vector<int64_t> shown;
    for (const auto key : symbol.session_holidays) {
        const auto off = native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100);
        const auto usual = recurring_day(off, tz, session);
        if (!usual.traded || listed_date(symbol, off) != ListedDate::Holiday
            || !only_bars_show(off + 1, symbol, openings.days)) continue;
        const TradingCalendarScope usual_days(nullptr, nullptr, nullptr);
        const auto opens = session_covered_instant_ms(usual.close_ms, tz, session);
        const auto* const bar = std::lower_bound(bars, bars + n, usual.close_ms,
            [](const Bar& one, int64_t ms) { return one.timestamp < ms; });
        if (bar != bars + n && bar->timestamp < opens) shown.push_back(off + 1);
    }
    std::sort(shown.begin(), shown.end());
    shown.erase(std::unique(shown.begin(), shown.end()), shown.end());
    for (const auto date : shown) name_date(date, openings.dated ? *openings.dated : symbol, openings);
    return !shown.empty();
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
    }
}

bool internal::TradingCalendarScope::every_bar_counts() {
    return !trading_calendar || trading_calendar->every_bar_;
}

bool internal::TradingCalendarScope::on_chart_of_days() { return trading_calendar && trading_calendar->of_days_; }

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
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    std::pair<int64_t, int64_t> window{};
    const auto in_hours = [&] {
        return native_calendar::in_session(*calendar, ms, native_calendar::window_calendar_memo(*calendar), &window);
    };
    if (clock->days_)
        if (const auto* day = dated_session(*clock->days_, ms)) {
            if (!calendar || (!calendar->dated() && calendar->windows().size() < 2))
                return keep(day->first, day->second);
            // The day holds a bar in a break, too. It can be the print in front of that, so each part is kept alone.
            return !in_hours() || keep(std::max(day->first, window.first), std::min(day->second, window.second));
        }
    // The list gives all the hours of its dates, so a bar beside them is in no day, also on a date
    // that the usual hours leave out. A text that is open all day doesn't tell to which date an
    // evening behind the last one belongs.
    const auto by_list = [&]() -> std::optional<FiledDate> {
        if (filed || !clock->days_ || clock->days_->empty() || !calendar || calendar->all_day()) return std::nullopt;
        return filed_day(ms, recurring_date(ms, tz, session), tz, session);
    };
    if (!calendar || in_hours()) {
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
// from the day such a date can go on into the next one, and some hours say themselves which dates trade.
static native_calendar::AnyDayHours usual_hours(const native_calendar::SessionCalendar& hours) {
    auto& memo = native_calendar::window_calendar_memo(hours);
    if (native_calendar::names_each_date(hours) || native_calendar::splits_overnight(hours)) return {hours, memo};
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
    std::optional<int64_t> evening;  // the last row in the session of `next`, if that opens in the day behind `stamp`
    // Around the clock nothing tells where a day of the file begins.
    const auto* const calendar = native_calendar::kept_calendar(hours, tz);
    const bool opens = calendar && !calendar->all_day();
    auto outside = stamp;
    while (count && rows[count - 1].timestamp >= stamp) {
        const auto at = rows[count - 1].timestamp;
        const auto day = usual_day(at, tz, hours);
        if (opens && day && stamp < day->from && at < next && next < day->close) {
            // They come ahead of the next bar's stamp, but in its session.
            if (day->from - stamp < kMsPerDay) evening = at;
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
    // A bar can hold no others than those of the next bar's session: a Sunday's in a file that cuts its days at a
    // midnight. It counts with that session. Where the rows begin inside the bar, nothing tells what it held before.
    if (evening && count) return *evening;
    // No row dates the night in front of days off, either. It counts for the date behind them, which the evening
    // right before that date tells, unless the file has another bar from there on.
    const auto day = corrected_day(stamp, tz, session);
    const bool night = day && day->carried && stamp < day->bounds.open && day->bounds.open < next
        && night_ahead(tz, session) && opens_usual_day(stamp, tz, session);
    return night ? day->bounds.open : TradingPeriod::with_next_session(stamp, stamp, tz, session);
}

std::optional<internal::TradingCalendarScope::EndedTrading> internal::TradingCalendarScope::ended_trading(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto day = closing_day(ms, tz, session);
    if (!day) return std::nullopt;
    if (ms >= day->close) return EndedTrading{day->close, day->until};
    const auto own = corrected_day(ms, tz, session);
    const bool own_hours = own && !own->carried;
    const auto* const hours = native_calendar::kept_calendar(own_hours ? own->hours : session, tz);
    if (!hours) return std::nullopt;
    if (!own_hours && native_calendar::fills_the_day(*hours)) {
        // The next day has opened with this close. If nothing trades on it, the one before it has ended.
        const auto trades = [&](const UsualDay& date, int64_t at) {
            const auto filed = lists_days(tz, session)
                ? filed_day(at, recurring_date(at, tz, session), tz, session) : std::nullopt;
            return filed ? filed->trades : date.trades;
        };
        if (trades(*day, ms)) return std::nullopt;
        const auto before = closing_day(day->from - 1, tz, session);
        if (!before || before->close != day->from || !trades(*before, day->from - 1)) return std::nullopt;
        return EndedTrading{before->close, day->until};
    }
    // Hours with a break.
    if (!hours->dated() && hours->windows().size() < 2) return std::nullopt;
    const auto open = usual_hours(*hours);
    const auto date = native_calendar::session_day_at(open.calendar, ms, open.memo);
    if (!date) return std::nullopt;
    const auto& parts = date->spans;
    const auto behind = std::find_if(parts.begin(), parts.end(), [&](const auto& part) { return part.first > ms; });
    if (behind == parts.begin() || behind == parts.end() || ms < behind[-1].second) return std::nullopt;
    const auto close = behind[-1].second;
    if (native_calendar::in_extension(open.calendar, close, open.memo)) return std::nullopt;
    return EndedTrading{close, behind->first, true};
}

int64_t internal::TradingCalendarScope::trades_on_until(
        int64_t ms, const std::string& tz, const std::string& session) {
    if (lists_days(tz, session) || ended_trading(ms, tz, session)) return ms;
    const auto day = usual_day(ms, tz, session);
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!day || !hours || ms >= day->close) return ms;
    // Without a break only the close of the day ends trading.
    if (native_calendar::fills_the_day(*hours) || (!hours->dated() && hours->windows().size() < 2)) return day->close;
    const auto open = usual_hours(*hours);
    const auto date = native_calendar::session_day_at(open.calendar, ms, open.memo);
    if (!date) return ms;
    const auto part = std::find_if(date->spans.begin(), date->spans.end(),
                                   [ms](const auto& one) { return ms < one.second; });
    return part == date->spans.end() ? ms : std::min(part->second, day->close);
}

std::optional<internal::TradingCalendarScope::EndedTrading> internal::TradingCalendarScope::ended_by_print(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto* clock = trading_calendar;
    if (!clock || !clock->print_at_ || !clock->matches(tz, session)) return std::nullopt;
    // Most bars lie in the hours, with the one before.
    const auto* answers = clock->kept_answers();
    if (answers && answers->window.holds(ms)) return std::nullopt;
    const auto ended = ended_trading(ms, tz, session);
    return ended && clock->print_at_(clock->run_, ended->close, ms) ? ended : std::nullopt;
}

bool internal::TradingCalendarScope::closing_print(
        int64_t ms, const std::string& tz, const std::string& session) {
    return ended_by_print(ms, tz, session).has_value();
}

int64_t internal::TradingCalendarScope::instant_in_day(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto asked = [&] {
        const auto ended = ended_by_print(ms, tz, session);
        return ended && !ended->in_day ? ended->close - 1 : ms;
    };
    const auto* const clock = trading_calendar;
    auto* const known = clock && clock->print_at_ ? clock->days_meet_ : nullptr;
    if (!known || !known->meet) return asked();
    // No bar inside is that print, and by other hours than the symbol's none is (ended_by_print).
    if (known->hold(ms) || !clock->matches(tz, session)) return ms;
    if (!lists_days(tz, session)) {
        const auto at = asked();
        // Where nothing is listed, no bar inside a trading day of the hours ends another one (ended_trading).
        if (at == ms)
            if (const auto day = usual_day(ms, tz, session); day && day->trades && ms < day->close)
                known->keep(day->from, day->close);
        return at;
    }
    // The question of ended_by_print. Trading on a day off has the close of the day before in front of it, so there
    // each bar asks, and so does each one behind an early close.
    const auto* const answers = clock->kept_answers();
    const bool in_hours = answers && answers->window.holds(ms);
    if (const auto ended = ended_trading(ms, tz, session))
        return !in_hours && !ended->in_day && clock->print_at_(clock->run_, ended->close, ms) ? ended->close - 1 : ms;
    // On any other bar the lists give the same answer up to the close of its day, which is that of a listed day if one
    // holds the bar, unless a listed date begins to count before (unchanged_until).
    if (const auto day = closing_day(ms, tz, session); day && TradingPeriod::on_list(ms, tz, session))
        known->keep(ms, std::min({day->close, day->until, unchanged_until(ms, tz, session)}));
    return ms;
}

int64_t internal::TradingCalendarScope::within_ended_day(
        int64_t ms, const std::string& tz, const std::string& session) {
    // Nobody tells of a print outside a run.
    const auto* const clock = trading_calendar;
    if (!clock || !clock->print_at_) return ms;
    const auto* const known = clock->days_meet_;
    const auto* const hours = known ? nullptr : native_calendar::kept_calendar(session, tz);
    const bool meet = known ? known->meet : hours && native_calendar::fills_the_day(*hours);
    return meet ? instant_in_day(ms, tz, session) : ms;
}

int64_t internal::TradingCalendarScope::counted_at(
        int64_t ms, const std::string& tz, const std::string& session) {
    const auto covered = session_covered_instant_ms(ms, tz, session);
    if (covered == ms) return within_ended_day(ms, tz, session);
    return closing_print(ms, tz, session) || holds_evening(ms, tz, session) ? ms : covered;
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

// The midnight that ends the date of a close. From there on the next date can trade early.
static int64_t midnight_behind(int64_t close, const std::string& tz) {
    std::tm closed{};
    decompose_ms_local(close - 1, tz, closed);
    const auto date = native_calendar::native_civil_days(closed.tm_year + 1900, closed.tm_mon + 1, closed.tm_mday);
    return wall_minute_ms((date + 1) * 1440, tz);
}

std::optional<int64_t> internal::TradingCalendarScope::late_alone_until(
        int64_t before, int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    const auto* const listed = days_in_force();
    if (!hours || hours->all_day() || !native_calendar::each_within_one_date(*hours) || (listed && !listed->empty())
        || !quiet_around(ms, tz, session).holds(ms)) return std::nullopt;
    const auto day = usual_day(ms, tz, session);
    if (!day || ms < day->close || (day->from <= before && before <= day->close)) return std::nullopt;
    // From midnight on it is early trading of the next date.
    const auto midnight = midnight_behind(day->close, tz);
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

// Whether a file of days has at `bar` what trades on its date by the clock, as where a seller cuts his days at a
// midnight. Then the next date in front of it or behind it that the hours leave out, though they trade on it, has a bar
// as well: a Sunday on whose evening they open the Monday. With a bar for each trading date it has none. Hours within
// one date trade on no such date. There a Saturday with a bar has traded by itself.
static bool cut_at_midnights(const Bar* bars, std::size_t count, const Bar& bar, const std::string& tz,
                             const std::string& session) {
    const auto own = date_by_label(bar.timestamp, tz);
    if (!own) return false;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const auto holds_a_part_of_the_next = [&](int64_t date) {
        const auto next = internal::trading_day_behind(date, tz, session);
        const auto from = wall_minute_ms(date * 1440, tz), until = wall_minute_ms((date + 1) * 1440, tz);
        return next && std::any_of(next->parts.begin(), next->parts.end(), [&](const internal::TradingDay::Part& part) {
            return part.from < until && from < part.to;
        });
    };
    for (const int step : {-1, 1})
        for (int days = step; -7 <= days && days <= 7; days += step) {
            if (internal::named_by_hours(*own + days, tz, session) || !holds_a_part_of_the_next(*own + days)) continue;
            // The clock can have changed in between.
            const auto at = bar.timestamp + days * kMsPerDay;
            const auto* const its = std::lower_bound(bars, bars + count, at - kMsPerDay / 2,
                [](const Bar& one, int64_t ms) { return one.timestamp < ms; });
            if (its != bars + count && date_by_label(its->timestamp, tz) == *own + days) return true;
            break;
        }
    return false;
}

// Which of these days off have a bar of their own in a file of days, the exchange's or a ready chart. A bar with the
// stamp of such a date shows that somebody has traded on it, and the list of trading days (trading_day.hpp) says
// whether the next trading date has the same bar. It also knows the bar of a Saturday, which by the hours alone stands
// for the Monday behind it. But the night of a Monday can lie on Friday's evening, and a bar that opens there is the
// Monday's own.
//
// Where the hours run over midnight in one piece, a file that is cut there has a bar on a day off in any case: the
// evening of the next trading date lies in it. That shows nothing, and the day stays off. With `own_alone` it stays off
// beside a night apart as well.
static SessionHolidays days_off_with_bars(const SessionHolidays& off, const SymInfo& symbol, const Bar* bars,
                                          std::size_t count, internal::RowStamps how, const std::string& directory,
                                          bool own_alone = false) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto by_hours = [&](const Bar& bar) {
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        return internal::trading_day_of_row(bar.timestamp, how, tz, session);
    };
    internal::EarlyOpenings files;
    if (auto file = internal::days_on_file(bars, count, bars, how, internal::FileCut::none, {}, tz, session, directory))
        files.days_on_file.push_back(std::move(file));
    const internal::TradingCalendarScope with_file(nullptr, nullptr, &symbol, &files);
    const auto in_one_piece = [&](const internal::TradingDay& day) {
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const auto next = internal::trading_day_behind(day.date, tz, session);
        return day.parts.size() == 1 || (next && next->parts.size() == 1);
    };
    SessionHolidays found;
    for (const auto key : off) {
        const auto date = native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100);
        const auto* const bar = std::partition_point(bars, bars + count, [&](const Bar& one) {
            const auto day = by_hours(one);
            return !day || day->date < date;
        });
        const auto its = bar != bars + count ? by_hours(*bar) : std::nullopt;
        if (!its || its->date != date) continue;
        const auto own = internal::trading_day_of_row(bar->timestamp, how, tz, session);
        const auto front = bar != bars ? by_hours(bar[-1]) : std::nullopt;
        if (own && own->date < date && own->closes <= its->opens && (!front || front->date < own->date)) continue;
        // Round the clock its opening is the close of the day in front, so its last moment is asked for.
        const auto day = internal::trading_day_at(its->closes - 1, tz, session);
        if (day && day->by == internal::TradingDay::By::file && day->date == date
            && !((own_alone || in_one_piece(*its)) && cut_at_midnights(bars, count, *bar, tz, session)))
            found.push_back(key);
    }
    return found;
}

SessionHolidays internal::days_off_with_own_bar(const SymInfo& symbol, const FinerBars& days,
                                                const std::string& scratch_directory) {
    const NativeDayPartitionScope no_days(nullptr);
    return days_off_with_bars(symbol.session_holidays, symbol, days.bars, days.count, days.stamps, scratch_directory,
                              true);
}

void internal::TradingCalendarScope::drop_days_on_file(
        SymInfo& symbol, const std::vector<Bar>& days, const FinerBars& read,
        const std::string& scratch_directory) {
    const auto* const rows = read.bars;
    const auto count = read.count;
    if (!rows) return;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const NativeDayPartitionScope no_days(nullptr);
    if (!read.ms) {
        auto& off = symbol.session_holidays;
        const auto shown = days_off_with_bars(off, symbol, rows, count, read.stamps, scratch_directory);
        if (shown.empty()) return;
        const auto traded = days_off_with_bars(shown, symbol, days.data(), days.size(), internal::row_stamps(
            days.data(), days.size(), CalendarPeriod::DAY, tz, session), scratch_directory);
        off.erase(std::remove_if(off.begin(), off.end(), [&](std::int32_t key) {
            return std::find(traded.begin(), traded.end(), key) != traded.end();
        }), off.end());
        return;
    }
    // The next date that trades can be one that these rows alone show, such as a Saturday.
    EarlyOpenings shown;
    name_shown_dates(symbol, rows, count, shown);
    const SymInfo& dated = shown.dated ? *shown.dated : symbol;
    std::vector<int64_t> dates;  // of these bars, by the hours alone
    const auto read_dates = [&] {
        const TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const auto opened = opened_rows(days, CalendarPeriod::DAY, tz, session, SessionDates{}, rows,
                                        static_cast<int>(count), scratch_directory,
                                        told_by_shorter_rows(days, CalendarPeriod::DAY, read, tz, session));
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
        const TradingCalendarScope lists(nullptr, nullptr, &dated);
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
    const auto ended = ended_trading(row, symbol.timezone, symbol.session);
    return ended && !ended->in_day && row == ended->close;
}

bool internal::TradingCalendarScope::trades_outside(
        int64_t before, int64_t row, int64_t width, const SymInfo& symbol) {
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto day = usual_day(row, tz, session);
    if (!day || row <= day->close) return false;
    const auto own = corrected_day(row, tz, session);
    const bool dated = own && !own->carried;
    if (dated && (row == own->bounds.close || own->trades_at(row, tz))) return false;
    // The hours that a date has of its own can close behind the usual ones.
    const auto close = dated ? std::max(day->close, own->bounds.close) : day->close;
    return width <= 0 || (close <= before && row - before <= width) || row >= midnight_behind(close, tz);
}

int64_t internal::TradingCalendarScope::first_outside(
        const Bar* rows, std::size_t count, int64_t width, const SymInfo& symbol) {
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
            row = std::find_if(from(row, day->close), next, [&](const Bar& bar) {
                const auto before = &bar == rows ? std::numeric_limits<int64_t>::min() : (&bar)[-1].timestamp;
                return trades_outside(before, bar.timestamp, width, symbol);
            });
            if (row != next) found = row->timestamp;
        }
        row = next;
    }
    if (kept) *kept = {rows, found};
    return found;
}

bool internal::TradingCalendarScope::has_print(
        int64_t ms, const Bar* rows, std::size_t count, int64_t width, const SymInfo& symbol, bool announced) {
    const auto* const end = rows + count;
    const auto from = [&](int64_t at) {
        return std::lower_bound(rows, end, at, [](const Bar& bar, int64_t t) { return bar.timestamp < t; });
    };
    const auto* const row = from(ms);
    if (row == end || row->timestamp != ms) return false;
    const auto ended = ended_trading(ms, symbol.timezone, symbol.session);
    const auto day = usual_day(ms - 1, symbol.timezone, symbol.session);
    if (!ended || !day || (!day->trades && (row == rows || row[-1].timestamp < day->from))) return false;
    const bool early = !ended->in_day && ms < day->close;
    const auto next = row + 1 != end ? row[1].timestamp : ended->until;
    const bool apart = !early && width > 0 && next - ms > width;
    if (next < ended->until && !apart && !traded_early(next, symbol)) return false;
    if (announced) return true;
    if (first_outside(rows, count, width, symbol) < ms) return false;
    if (!early) return true;
    const auto* const today = from(day->from);
    if (today == rows) return false;
    const auto last = today[-1].timestamp;
    if (opens_at_close(last, symbol)) return true;
    // The last row of the day before can stand apart behind its print.
    const auto before = usual_day(last, symbol.timezone, symbol.session);
    return before && before->close < last && has_print(before->close, rows, count, width, symbol, announced);
}

// Whether a row inside the hours by the clock shows that its date trades, also one that they leave out. It
// does but for hours that say themselves which dates trade (names_each_date). With a night apart from the
// day that date begins on the evening before, and under a scope that keeps to the named days it doesn't trade.
bool internal::TradingCalendarScope::holds_on_any_date(const native_calendar::SessionCalendar& hours) {
    return !native_calendar::names_each_date(hours)
        && !(trading_calendar && trading_calendar->named_days_ && hours.declared_days()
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
    if (!calendar->dated()) return false;
    if (passes_session_filter(session, tz, ms)) return true;
    // Such hours say themselves which dates trade. But the exchange's own file can have a bar for one that they leave
    // out, such as a Saturday, and the rows can show it. A row counts for the next date then, if that has opened by
    // the text. Else it would count for the date before.
    const auto by_text = native_calendar::opened_day(*calendar, ms).date;
    const auto day = trading_day_at(ms, tz, session);
    return day && day->trades_at(ms) && (day->by == TradingDay::By::file || by_text >= day->date);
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
    ms = within_ended_day(ms, tz, session);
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

// Whether the hours in force on `date` have a night apart from the day.
static bool has_night(const native_calendar::SessionCalendar& calendar, int64_t date, const std::string& session) {
    const auto& hours = calendar.on_day(date - internal::session_trading_date_shift_days(session));
    return native_calendar::splits_overnight(hours) && native_calendar::first_day_part(hours);
}

bool internal::TradingPeriod::untold_date(int64_t date, const std::string& tz, const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar || names_date(*calendar, date, session)) return false;
    const auto* symbol = TradingCalendarScope::symbol_in_force(tz, session);
    const auto lists = [&](int64_t on, ListedDate as) { return symbol && listed_date(*symbol, on) == as; };
    if (lists(date, ListedDate::Session)) return false;
    if (calendar->on_day(date - session_trading_date_shift_days(session)).declared_days()) return true;
    const auto* days = TradingCalendarScope::days_in_force();
    return has_night(*calendar, date, session) && !(days && !days->empty())
        && !lists(next_named_date(*calendar, date, session), ListedDate::Holiday);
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

std::optional<int64_t> internal::TradingPeriod::goes_into(
        int64_t date, const std::string& tz, const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, tz);
    if (!calendar || !has_night(*calendar, date, session)
        || extra_day(date, tz, session) != ExtraDay::goes_on) return std::nullopt;
    return next_named_date(*calendar, date, session);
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
    // A file can stamp a week or a month ahead of its first hours, as at midnight. It is of the date that opens next.
    const int64_t opens = days ? days->stamps[static_cast<std::size_t>(held)]
                               : session_covered_instant_ms(*own, tz, session);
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
    // Trading on a day off counts for a later date, and a date with hours of its own for itself. If the held bar is
    // of an earlier one, the file has none for it. A requested day keeps the rows of such a date then. A week leaves
    // them out, like those of any other date that the file lacks.
    const auto day = TradingCalendarScope::corrected_day(ms, tz, session);
    if (day && (of_rows || (!day->carried && unit < CalendarPeriod::WEEK) || day->date <= filed + shift)) return false;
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
    const auto rows = TradingDays::at(open, tz, session, clock->weeks_, clock->days_);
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
        CalendarPeriod unit, int count, WeekCount weeks) {
    const auto held = at(ms, tz, session, unit, count, nullptr, weeks);
    const auto* clock = trading_calendar;
    if (unit < CalendarPeriod::WEEK || !clock || !clock->days_ || !clock->matches(tz, session)
        || (held && (clock->days_->empty() || TradingDays::at(ms, tz, session, clock->weeks_, clock->days_))))
        return held;
    // No day on file holds the bar. The usual hours tell the period, the listed day behind or before the bar
    // the rest. On hours with a night apart from the day the calendar has an answer of its own: there only a
    // listed day before the bar knows more, as where the list ends inside a week that it opened later.
    const auto first = joined_period(session_period_key(ms, tz, session, unit), unit, count, weeks).first;
    const auto of_day = [&](int64_t open) {
        const auto listed = at(open, tz, session, unit, count, nullptr, weeks);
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
    if (const auto rows = TradingDays::at(ms, tz, session, same_clock ? clock->weeks_ : nullptr,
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
    const auto rows = TradingDays::at(ms, tz, session, same_clock ? clock->weeks_ : nullptr,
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
        // The list can begin inside this period, behind rows of the run that the hours have dated. It is one period all
        // the same, and opens where the hours open it.
        if (begin == 0 && !rows->in_feed(0) && rows->listed->rows_ahead())
            result.open = std::min(result.open, opening_from(current, tz, session, unit));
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
        // If the usual hours open the next one for a date that has hours of its own, these say when it opens. A Monday
        // can open on its morning, although its night is usually Friday's evening, and up to then a Saturday that
        // trades lies in this week.
        if (const auto usual = period->next_open) {
            const auto own = !TradingCalendarScope::corrects_days(tz, session) ? std::nullopt
                : TradingCalendarScope::corrected_day(ms, tz, session, recurring_date(*usual, tz, session));
            period->next_open = own && !own->carried ? own->bounds.open : TradingCalendarScope::behind_own_dates(
                std::numeric_limits<int64_t>::max(), *usual, tz, session);
        }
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
