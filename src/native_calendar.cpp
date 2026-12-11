#include <pineforge/native_calendar.hpp>
#include <pineforge/run_failure.hpp>

#include "native_calendar_memo.hpp"
#include "runtime_ambient.hpp"
#include "session_grid_policy.hpp"
#include "timezone.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <limits>
#include <limits.h>
#include <new>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace pineforge::native_calendar {
inline namespace native_calendar_v2 {
namespace {

constexpr int64_t kMsPerSecond = 1000;
constexpr int64_t kMsPerMinute = 60 * kMsPerSecond;
constexpr int64_t kMsPerHour = 60 * kMsPerMinute;
constexpr int64_t kInt64Max = std::numeric_limits<int64_t>::max();
constexpr int64_t kInt64Min = std::numeric_limits<int64_t>::min();

// Week 0 Monday is 1969-12-29 (the Monday of the week containing 1970-01-01).
constexpr int64_t kWeekZeroMondayDays = -3;

struct CivilDate {
    int year = 1970;
    int month = 1;
    int day = 1;
};

struct CivilStamp {
    int year = 1970;
    int month = 1;
    int day = 1;
    int hour = 0;
    int minute = 0;
    int second = 0;
};

struct EpochSpan {
    int64_t start_ms = 0;
    int64_t end_ms = 0;
};

struct SessionDay {
    CivilDate open_date{};
    CivilDate nominal_date{};
    CivilDate trading_date{};
    int64_t origin_ms = 0;
    int64_t last_traded_ms = 0;
    int64_t next_origin_ms = 0;
    int64_t stamp_ms = 0, next_stamp_ms = 0;
    std::vector<EpochSpan> spans;
};

struct PeriodCore {
    int64_t open_ms = 0;
    int64_t eligible_open_ms = 0;
    int64_t last_traded_close_ms = 0;
    int64_t next_period_open_ms = 0;
};

struct FixedGridLeads {
    int64_t stamp_ms;
    int64_t grid_ms;  // Relative to the stamp.
    bool window_grid;
};

bool mul_ok(int64_t a, int64_t b, int64_t& out) {
    if (a == 0 || b == 0) {
        out = 0;
        return true;
    }
    if (a == kInt64Min || b == kInt64Min) return false;
    if (a > 0 && b > 0 && a > kInt64Max / b) return false;
    if (a < 0 && b < 0 && a < kInt64Max / b) return false;
    if (a > 0 && b < 0 && b < kInt64Min / a) return false;
    if (a < 0 && b > 0 && a < kInt64Min / b) return false;
    out = a * b;
    return true;
}

bool add_ok(int64_t a, int64_t b, int64_t& out) {
    if (b > 0 && a > kInt64Max - b) return false;
    if (b < 0 && a < kInt64Min - b) return false;
    out = a + b;
    return true;
}

int64_t floor_div(int64_t a, int64_t b) {
    if (b == 0) return 0;
    int64_t q = a / b;
    int64_t r = a % b;
    if (r != 0 && a < 0) --q;
    return q;
}

// Howard Hinnant's days_from_civil / civil_from_days, in this file's types:
// native_civil_days / native_civil_date (native_calendar.hpp) are the one copy
// of the arithmetic.
int64_t days_from_civil(int y, unsigned m, unsigned d) {
    return native_civil_days(y, static_cast<int>(m), static_cast<int>(d));
}

CivilDate civil_from_days(int64_t z) {
    const NativeCivilDate date = native_civil_date(z);
    return CivilDate{static_cast<int>(date.year), date.month, date.day};
}

bool valid_civil_date(int y, int m, int d) {
    if (y < 1 || y > 9999 || m < 1 || m > 12 || d < 1 || d > 31) return false;
    const CivilDate back = civil_from_days(days_from_civil(y, static_cast<unsigned>(m),
                                                          static_cast<unsigned>(d)));
    return back.year == y && back.month == m && back.day == d;
}

int weekday_sun0(const CivilDate& date) {
    const int64_t days = days_from_civil(date.year, static_cast<unsigned>(date.month),
                                         static_cast<unsigned>(date.day));
    return static_cast<int>(((days + 4) % 7 + 7) % 7);
}

CivilDate add_days(const CivilDate& date, int64_t n) {
    return civil_from_days(days_from_civil(date.year, static_cast<unsigned>(date.month),
                                           static_cast<unsigned>(date.day))
                           + n);
}

int cmp_stamp(const CivilStamp& a, const CivilStamp& b) {
    if (a.year != b.year) return a.year < b.year ? -1 : 1;
    if (a.month != b.month) return a.month < b.month ? -1 : 1;
    if (a.day != b.day) return a.day < b.day ? -1 : 1;
    if (a.hour != b.hour) return a.hour < b.hour ? -1 : 1;
    if (a.minute != b.minute) return a.minute < b.minute ? -1 : 1;
    if (a.second != b.second) return a.second < b.second ? -1 : 1;
    return 0;
}

bool is_utc_zone(std::string_view tz) {
    if (tz == "UTC") return true;
    const std::string n = tz_util::normalize_timezone_for_posix(std::string(tz));
    return n.empty() || n == "UTC" || n == "Etc/UTC";
}

int64_t utc_civil_ms(const CivilStamp& c) {
    const int64_t days = days_from_civil(c.year, static_cast<unsigned>(c.month),
                                         static_cast<unsigned>(c.day));
    int64_t secs = 0;
    if (!mul_ok(days, 86400, secs)) return 0;
    int64_t hms = static_cast<int64_t>(c.hour) * 3600 + static_cast<int64_t>(c.minute) * 60
                  + c.second;
    int64_t total = 0;
    if (!add_ok(secs, hms, total)) return 0;
    int64_t ms = 0;
    if (!mul_ok(total, 1000, ms)) return 0;
    return ms;
}

bool epoch_to_stamp_utc(int64_t ms, CivilStamp& out) {
    int64_t secs = ms / 1000;
    if (ms < 0 && ms % 1000 != 0) --secs;
    const time_t t = static_cast<time_t>(secs);
    if (static_cast<int64_t>(t) != secs) return false;
    std::tm g{};
    if (gmtime_r(&t, &g) == nullptr) return false;
    out.year = g.tm_year + 1900;
    out.month = g.tm_mon + 1;
    out.day = g.tm_mday;
    out.hour = g.tm_hour;
    out.minute = g.tm_min;
    out.second = g.tm_sec;
    return true;
}

// A zoned conversion below takes the zone's ScopedTimezone for itself. Under a
// guard its caller already holds for the same zone (session_day_from_open,
// one per session day) that inner guard finds the zone in force: it takes the
// recursive environment lock again and neither switches nor restores TZ.
bool epoch_to_stamp_local(int64_t ms, const std::string& tz, CivilStamp& out) {
    int64_t secs = ms / 1000;
    if (ms < 0 && ms % 1000 != 0) --secs;
    const time_t t = static_cast<time_t>(secs);
    if (static_cast<int64_t>(t) != secs) return false;
    std::tm loc{};
    if (is_utc_zone(tz)) {
        if (gmtime_r(&t, &loc) == nullptr) return false;
    } else {
        tz_util::ScopedTimezone guard(tz);
        if (localtime_r(&t, &loc) == nullptr) return false;
    }
    out.year = loc.tm_year + 1900;
    out.month = loc.tm_mon + 1;
    out.day = loc.tm_mday;
    out.hour = loc.tm_hour;
    out.minute = loc.tm_min;
    out.second = loc.tm_sec;
    return true;
}

bool stamp_matches_tm(const CivilStamp& c, const std::tm& t) {
    return t.tm_year + 1900 == c.year && t.tm_mon + 1 == c.month && t.tm_mday == c.day
           && t.tm_hour == c.hour && t.tm_min == c.minute && t.tm_sec == c.second;
}

std::optional<int64_t> mktime_candidate(const CivilStamp& c, int isdst, const std::string& tz) {
    std::tm t{};
    t.tm_year = c.year - 1900;
    t.tm_mon = c.month - 1;
    t.tm_mday = c.day;
    t.tm_hour = c.hour;
    t.tm_min = c.minute;
    t.tm_sec = c.second;
    t.tm_isdst = isdst;
    if (is_utc_zone(tz)) {
        // timegm is not required: UTC civil is exact integer math.
        return utc_civil_ms(c);
    }
    tz_util::ScopedTimezone guard(tz);
    const time_t sec = mktime(&t);
    // -1 is also a Unix second. The round trip verifies whether it fits.
    std::tm back{};
    if (localtime_r(&sec, &back) == nullptr) return std::nullopt;
    if (!stamp_matches_tm(c, back)) return std::nullopt;
    int64_t ms = 0;
    if (!mul_ok(static_cast<int64_t>(sec), 1000, ms)) return std::nullopt;
    return ms;
}

std::optional<int64_t> first_representable_at_or_after(const CivilStamp& declared,
                                                       const std::string& tz) {
    const int64_t naive = utc_civil_ms(declared);
    int64_t lo = 0;
    int64_t hi = 0;
    if (!add_ok(naive, -14 * kMsPerHour, lo) || !add_ok(naive, 14 * kMsPerHour, hi)) {
        return std::nullopt;
    }
    auto ge = [&](int64_t ms) -> int {
        CivilStamp got{};
        if (!epoch_to_stamp_local(ms, tz, got)) return 1;
        return cmp_stamp(got, declared);
    };
    // Leftmost epoch with local civil >= declared, inside [lo, hi].
    if (ge(hi) < 0) return std::nullopt;
    while (lo < hi) {
        const int64_t mid = lo + (hi - lo) / 2;
        if (ge(mid) >= 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    CivilStamp got{};
    if (!epoch_to_stamp_local(lo, tz, got)) return std::nullopt;
    if (cmp_stamp(got, declared) < 0) return std::nullopt;
    return lo;
}

std::optional<CivilResolution> resolve_stamp(const std::string& tz, const CivilStamp& c) {
    if (!valid_civil_date(c.year, c.month, c.day)) return std::nullopt;
    if (c.hour < 0 || c.hour > 23 || c.minute < 0 || c.minute > 59 || c.second < 0
        || c.second > 59) {
        return std::nullopt;
    }
    if (is_utc_zone(tz)) {
        CivilResolution r;
        r.epoch_ms = utc_civil_ms(c);
        r.kind = CivilKind::Unique;
        return r;
    }
    std::vector<int64_t> hits;
    for (int isdst : {0, 1}) {
        if (auto ms = mktime_candidate(c, isdst, tz)) {
            if (std::find(hits.begin(), hits.end(), *ms) == hits.end()) hits.push_back(*ms);
        }
    }
    if (hits.size() == 1) {
        return CivilResolution{*hits.begin(), CivilKind::Unique};
    }
    if (hits.size() >= 2) {
        std::sort(hits.begin(), hits.end());
        return CivilResolution{hits.front(), CivilKind::Fold};
    }
    auto gap = first_representable_at_or_after(c, tz);
    if (!gap) return std::nullopt;
    CivilStamp got{};
    if (!epoch_to_stamp_local(*gap, tz, got)) return std::nullopt;
    if (cmp_stamp(got, c) == 0) {
        // Unique that mktime(0/1) missed; still Unique.
        return CivilResolution{*gap, CivilKind::Unique};
    }
    return CivilResolution{*gap, CivilKind::Gap};
}

std::optional<int64_t> resolve_hms(const std::string& tz,
                                   CivilDate date,
                                   int minutes_from_midnight) {
    if (minutes_from_midnight >= 1440) {
        date = add_days(date, minutes_from_midnight / 1440);
        minutes_from_midnight %= 1440;
    }
    if (minutes_from_midnight < 0) return std::nullopt;
    auto r = resolve_stamp(tz,
                           CivilStamp{date.year, date.month, date.day, minutes_from_midnight / 60,
                                      minutes_from_midnight % 60, 0});
    if (!r) return std::nullopt;
    return r->epoch_ms;
}

bool day_allowed(const SessionCalendar& cal, const CivilDate& trading_date) {
    const int day_of_week_sun1 = weekday_sun0(trading_date) + 1;
    return (cal.day_mask() & static_cast<std::uint8_t>(1u << day_of_week_sun1)) != 0;
}

bool masks_window_opens(const SessionCalendar& cal) {
    const auto& declared_windows = cal.windows();
    if (declared_windows.size() < 2 || cal.day_mask() == 0xFE) return false;
    // Touching or overlapping declarations can spell a single continuous
    // session. A separate leg starts after an uncovered minute inside the cycle.
    for (const auto& w : declared_windows) {
        if (w.start_minutes() == cal.origin_minutes()) continue;
        const int before = (w.start_minutes() + 1439) % 1440;
        const auto covers = [before](const SessionWindow& other) {
            const bool after_open = before >= other.start_minutes();
            const bool before_close = before < other.end_minutes();
            return other.full_day() || (other.wraps() ? after_open || before_close
                                                      : after_open && before_close);
        };
        if (std::none_of(declared_windows.begin(), declared_windows.end(), covers)) return true;
    }
    return false;
}

// Every nominal date after the previous allowed date rolls into this
// boundary or beyond it. The same inverse applies to both ends of D/W/M.
CivilDate first_nominal_date(const SessionCalendar& cal, CivilDate boundary) {
    while (!day_allowed(cal, add_days(boundary, -1))) boundary = add_days(boundary, -1);
    return boundary;
}

bool same_civil_date(const CivilDate& a, const CivilDate& b) {
    return a.year == b.year && a.month == b.month && a.day == b.day;
}

// Recurring instance of one declared window on a civil date. Wrap and
// equal-start full-day end on the next civil date. 2400 ends at next midnight.
int64_t civil_minutes(const CivilDate& date, int minutes) {
    return days_from_civil(date.year, static_cast<unsigned>(date.month),
                           static_cast<unsigned>(date.day))
               * 1440
           + minutes;
}

bool civil_window_instance(const SessionWindow& w,
                           const CivilDate& date,
                           int64_t& start_cm,
                           int64_t& end_cm) {
    start_cm = civil_minutes(date, w.start_minutes());
    if (w.full_day()) {
        end_cm = civil_minutes(add_days(date, 1), w.start_minutes());
    } else if (w.wraps()) {
        end_cm = civil_minutes(add_days(date, 1), w.end_minutes());
    } else if (w.end_minutes() == 1440) {
        end_cm = civil_minutes(add_days(date, 1), 0);
    } else {
        end_cm = civil_minutes(date, w.end_minutes());
    }
    return end_cm > start_cm;
}

std::optional<int64_t> resolve_civil_minutes(const std::string& tz, int64_t cm) {
    const int64_t days = floor_div(cm, 1440);
    const int minutes = static_cast<int>(cm - days * 1440);
    return resolve_hms(tz, civil_from_days(days), minutes);
}

void merge_spans(std::vector<EpochSpan>& spans) {
    std::sort(spans.begin(), spans.end(),
              [](const EpochSpan& a, const EpochSpan& b) { return a.start_ms < b.start_ms; });
    std::size_t count = 0;
    for (const EpochSpan span : spans) {
        if (span.end_ms <= span.start_ms) continue;
        if (!count || spans[count - 1].end_ms < span.start_ms)
            spans[count++] = span;
        else
            spans[count - 1].end_ms = std::max(spans[count - 1].end_ms, span.end_ms);
    }
    spans.resize(count);
}

int64_t first_overlap_open(int64_t open_ms,
                           int64_t raw_end,
                           const std::vector<EpochSpan>& spans) {
    int64_t eligible = open_ms;
    bool any = false;
    for (const EpochSpan& s : spans) {
        const int64_t a = std::max(open_ms, s.start_ms);
        const int64_t b = std::min(raw_end, s.end_ms);
        if (b > a && (!any || a < eligible)) {
            eligible = a;
            any = true;
        }
    }
    return eligible;
}

std::optional<int64_t> origin_on(const SessionCalendar& cal, const CivilDate& open_date) {
    return resolve_hms(cal.timezone(), open_date, cal.origin_minutes());
}

std::optional<CivilStamp> local_stamp(const std::string& tz, int64_t ms);

int64_t last_span_end(const std::vector<EpochSpan>& spans, int64_t origin_ms) {
    int64_t last = origin_ms;
    bool any = false;
    for (const EpochSpan& s : spans) {
        if (s.end_ms > s.start_ms) {
            if (!any || s.end_ms > last) last = s.end_ms;
            any = true;
        }
    }
    return last;
}

// The part of session_day_from_open that asks libc: the cycle's opens and
// stamps, and each civil span rewritten in place as the instants it
// resolves to (a span that does not resolve is left empty). False when the
// cycle has no positive length.
bool resolve_session_day_instants(const SessionCalendar& cal, const CivilDate& open_date,
                                  SessionDay& day) {
    const auto start = origin_on(cal, open_date);
    const auto end = origin_on(cal, add_days(open_date, 1));
    if (!start || !end || *end <= *start) return false;
    day.origin_ms = day.stamp_ms = *start;
    day.next_origin_ms = day.next_stamp_ms = *end;
    const int lead = ::pineforge::internal::declared_stamp_lead(cal.literal());
    if (lead != 0) {
        const int64_t wall = civil_minutes(open_date, cal.origin_minutes() - lead);
        const auto stamp = resolve_civil_minutes(cal.timezone(), wall);
        const auto next_stamp = resolve_civil_minutes(cal.timezone(), wall + 1440);
        if (!stamp || !next_stamp) return false;
        day.stamp_ms = *stamp;
        day.next_stamp_ms = *next_stamp;
    }
    for (EpochSpan& civ : day.spans) {
        const auto a = resolve_civil_minutes(cal.timezone(), civ.start_ms);
        const auto b = resolve_civil_minutes(cal.timezone(), civ.end_ms);
        if (!a || !b) {
            civ = EpochSpan{};
            continue;
        }
        civ = EpochSpan{*a, *b};
    }
    return true;
}

bool resolve_day_from_open(const SessionCalendar& cal, const CivilDate& open_date, SessionDay& day) {
    if (!cal.valid()) return false;
    const int origin = cal.origin_minutes();
    const int64_t cycle_start_cm = civil_minutes(open_date, origin);
    const int64_t cycle_end_cm = civil_minutes(add_days(open_date, 1), origin);
    if (cycle_end_cm <= cycle_start_cm) return false;

    auto& spans = day.spans;
    spans.clear();
    const bool mask_by_window = masks_window_opens(cal);
    int64_t nominal_end_cm = cycle_start_cm;
    if (cal.all_day()) {
        spans.push_back(EpochSpan{cycle_start_cm, cycle_end_cm});
        nominal_end_cm = cycle_end_cm;
    } else {
        for (int n = -1; n <= 1; ++n) {
            const CivilDate inst_date = add_days(open_date, n);
            const bool allowed = !mask_by_window || day_allowed(cal, inst_date);
            for (const SessionWindow& w : cal.windows()) {
                int64_t start_cm = 0;
                int64_t end_cm = 0;
                if (!civil_window_instance(w, inst_date, start_cm, end_cm)) continue;
                const int64_t a = std::max(start_cm, cycle_start_cm);
                const int64_t b = std::min(end_cm, cycle_end_cm);
                if (b <= a) continue;
                // The nominal cycle date includes every window; the mask selects traded spans.
                nominal_end_cm = std::max(nominal_end_cm, b);
                if (allowed) spans.push_back(EpochSpan{a, b});
            }
        }
    }
    merge_spans(spans);
    CivilDate trading = open_date;
    if (nominal_end_cm > cycle_start_cm) {
        trading = civil_from_days(floor_div(nominal_end_cm - 1, 1440));
    }

    // A zoned calendar holds its zone for the whole day: at most one switch of
    // the process TZ before the first conversion and one restore after the
    // last (made by the thread's ZoneRestoreScope where one is open), whatever
    // the number of conversions between them. A UTC calendar takes no guard.
    const bool zoned = !is_utc_zone(cal.timezone());
    bool cycle_found = false;
    if (zoned) {
        const tz_util::ScopedTimezone day_zone(cal.timezone());
        cycle_found = resolve_session_day_instants(cal, open_date, day);
    }
    if (!zoned) {
        cycle_found = resolve_session_day_instants(cal, open_date, day);
    }
    if (!cycle_found) return false;
    merge_spans(spans);

    day.open_date = open_date;
    day.nominal_date = trading;
    if (mask_by_window && extends_past_midnight(cal)) {
        while (!day_allowed(cal, trading)) trading = add_days(trading, 1);
    }
    day.trading_date = trading;
    if (!mask_by_window && !day_allowed(cal, trading)) spans.clear();
    day.last_traded_ms = last_span_end(spans, day.origin_ms);
    return true;
}

std::optional<SessionDay> session_day_from_open(const SessionCalendar& cal,
                                                const CivilDate& open_date) {
    SessionDay day;
    if (!resolve_day_from_open(cal, open_date, day)) return std::nullopt;
    return day;
}

// ---------------------------------------------------------------------------
// Session days kept between memo-free interval lookups
// ---------------------------------------------------------------------------
//
// interval_containing(calendar, script_tf, input_tf, ms) is asked for one
// instant after another: a bar's own interval and its period's, then the next
// bar's, for every series that reads the calendar. Each answer reads the few
// session days the answer before it read, and resolving one of them is
// several civil conversions through libc, so the lookup keeps those days
// while its questions go on reading them. A question whose days are held
// costs arithmetic.
//
// What is kept is session_day_from_open's own answer, by the open date's day
// number. session_day_from_open itself is untouched; the lookups below read
// every day through read_session_day_from_open, which resolves it unless a
// memo-free interval lookup is running and already holds it. Days are held
// per calendar VALUE (every member, compared one by one) and per zone
// database root (TZDIR as libc reads it), so a day is never answered for
// another session, timezone or database. Only the memo-free interval lookup
// reads them, through IntervalDaysScope: every other entry resolves each day
// as it always did, and a caller-owned memo never comes this way at all.
//
// Bound. A day stays while the questions about the newest instant, or the
// instant before it, read it, and leaves at the first new instant after
// that. What is held is therefore what two instants' questions read -- a
// period's first and last days and their neighbours -- however many instants
// have been asked: it follows what one question reads and never their
// number, with no capacity to choose or to exceed. Calendars are held side
// by side, one such set each, until forget_interval_days releases the
// calling thread's sets. An evaluator's registration does that, so a run
// that registers and feeds its evaluators on one thread starts with none of
// an earlier run's days; a caller that registers nothing keeps its sets
// until its thread ends.

struct KeptSessionDay {
    int64_t open_day = 0;
    // IntervalDays::question of the last question that read it.
    std::uint64_t question = 0;
    // What session_day_from_open answered, an answer of none included.
    std::optional<SessionDay> day;
};

struct IntervalDays {
    // What the days were resolved for.
    SessionCalendar calendar;
    SessionDayMemo memo;
    std::string zone_root;
    // The effective fixed-grid stamp lead the days were resolved under.
    int64_t stamp_lead_ms = 0;
    // The newest instant asked about, and how many times the instant asked
    // about has changed: every question about one instant carries one number.
    bool asked = false;
    int64_t instant = 0;
    std::uint64_t question = 0;
    // Ascending by open day.
    std::vector<KeptSessionDay> days;
};

// The set the running memo-free interval lookup reads, and the calendar
// object it was handed: a day is read from the set for that object alone.
struct IntervalDaysReading {
    IntervalDays* kept = nullptr;
    const SessionCalendar* calendar = nullptr;
};

// One set per calendar value and zone database root the calling thread's
// memo-free interval lookups have asked about.
thread_local std::vector<std::unique_ptr<IntervalDays>> tl_interval_days;
// Empty outside a memo-free interval lookup.
thread_local IntervalDaysReading tl_interval_days_reading;

// session_day_from_open as the lookups below read it: from the set a running
// memo-free interval lookup holds for this very calendar object, resolved and
// added to it when the set does not hold the date, and plainly resolved
// everywhere else.
std::optional<SessionDay> read_session_day_from_open(const SessionCalendar& cal,
                                                     const CivilDate& open_date) {
    IntervalDays* const kept = tl_interval_days_reading.kept;
    if (kept == nullptr || tl_interval_days_reading.calendar != &cal) {
        return session_day_from_open(cal, open_date);
    }
    const int64_t open_day = days_from_civil(open_date.year,
                                             static_cast<unsigned>(open_date.month),
                                             static_cast<unsigned>(open_date.day));
    auto where = std::lower_bound(kept->days.begin(), kept->days.end(), open_day,
                                  [](const KeptSessionDay& held, int64_t day) {
                                      return held.open_day < day;
                                  });
    if (where == kept->days.end() || where->open_day != open_day) {
        // Resolved before it is kept, so a throw keeps nothing half-made.
        KeptSessionDay entry;
        entry.open_day = open_day;
        entry.day = session_day_from_open(cal, open_date);
        where = kept->days.insert(where, std::move(entry));
    }
    where->question = kept->question;
    return where->day;
}

// Every member parse_session sets. Both sides are valid: a set is made for a
// valid calendar only, and the lookup refuses any other before it asks.
bool same_calendar_value(const SessionCalendar& a, const SessionCalendar& b) {
    if (a.timezone() != b.timezone() || a.literal() != b.literal()) return false;
    if (a.day_mask() != b.day_mask() || a.origin_minutes() != b.origin_minutes()
        || a.all_day() != b.all_day()) {
        return false;
    }
    if (a.windows().size() != b.windows().size()) return false;
    for (std::size_t i = 0; i < a.windows().size(); ++i) {
        const SessionWindow& x = a.windows()[i];
        const SessionWindow& y = b.windows()[i];
        if (x.start_minutes() != y.start_minutes() || x.end_minutes() != y.end_minutes()
            || x.wraps() != y.wraps() || x.full_day() != y.full_day()) {
            return false;
        }
    }
    return true;
}

// The set of this calendar value under the zone database root in force, made
// when the calling thread holds none.
IntervalDays& interval_days_set(const SessionCalendar& calendar) {
    const char* const root_text = tz_util::environment_value("TZDIR");
    const std::string_view root(root_text != nullptr ? root_text : "");
    // The lead the fixed grids use under the run's declared day roll.
    const int64_t stamp_lead_ms =
        ::pineforge::internal::declared_stamp_lead(calendar.literal()) * kMsPerMinute;
    for (const std::unique_ptr<IntervalDays>& held : tl_interval_days) {
        if (std::string_view(held->zone_root) == root
            && held->stamp_lead_ms == stamp_lead_ms
            && same_calendar_value(held->calendar, calendar)) {
            return *held;
        }
    }
    auto fresh = std::make_unique<IntervalDays>();
    fresh->calendar = calendar;
    fresh->zone_root.assign(root.data(), root.size());
    fresh->stamp_lead_ms = stamp_lead_ms;
    tl_interval_days.push_back(std::move(fresh));
    return *tl_interval_days.back();
}

// That set for one question. A question about a new instant first drops the
// days the questions about the instant before it did not read.
IntervalDays& interval_days_for(const SessionCalendar& calendar, int64_t ms) {
    IntervalDays* const kept = &interval_days_set(calendar);
    if (!kept->asked || kept->instant != ms) {
        kept->asked = true;
        kept->instant = ms;
        ++kept->question;
        const std::uint64_t before = kept->question - 1;
        kept->days.erase(std::remove_if(kept->days.begin(), kept->days.end(),
                                        [before](const KeptSessionDay& held) {
                                            return held.question < before;
                                        }),
                         kept->days.end());
    }
    return *kept;
}

// Hands the memo-free interval lookup its calendar's set for one question.
class IntervalDaysScope {
public:
    IntervalDaysScope(const SessionCalendar& calendar, int64_t ms)
        : previous_(tl_interval_days_reading) {
        IntervalDays& kept = interval_days_for(calendar, ms);
        tl_interval_days_reading = IntervalDaysReading{&kept, &calendar};
    }
    ~IntervalDaysScope() { tl_interval_days_reading = previous_; }
    IntervalDaysScope(const IntervalDaysScope&) = delete;
    IntervalDaysScope& operator=(const IntervalDaysScope&) = delete;

private:
    IntervalDaysReading previous_;
};

std::optional<SessionDay> session_day_with_trading(const SessionCalendar& cal,
                                                   const CivilDate& trading) {
    for (int off : {0, -1, 1, -2, 2}) {
        auto d = read_session_day_from_open(cal, add_days(trading, off));
        if (d && same_civil_date(d->nominal_date, trading)) return d;
    }
    return std::nullopt;
}

std::optional<CivilStamp> local_stamp(const std::string& tz, int64_t ms) {
    CivilStamp c{};
    if (is_utc_zone(tz)) {
        if (!epoch_to_stamp_utc(ms, c)) return std::nullopt;
    } else {
        if (!epoch_to_stamp_local(ms, tz, c)) return std::nullopt;
    }
    return c;
}

std::optional<SessionDay> session_day_containing(const SessionCalendar& cal, int64_t ms) {
    if (!cal.valid()) return std::nullopt;
    auto loc = local_stamp(cal.timezone(), ms);
    if (!loc) return std::nullopt;
    const CivilDate local_date{loc->year, loc->month, loc->day};
    const CivilDate candidates[3] = {local_date, add_days(local_date, -1),
                                     add_days(local_date, 1)};
    for (const CivilDate& open_date : candidates) {
        auto day = read_session_day_from_open(cal, open_date);
        if (!day) continue;
        if (day->origin_ms <= ms && ms < day->next_origin_ms) return day;
    }
    return read_session_day_from_open(cal, local_date);
}

bool ms_in_spans(const std::vector<EpochSpan>& spans, int64_t ms) {
    for (const EpochSpan& s : spans) {
        if (ms >= s.start_ms && ms < s.end_ms) return true;
    }
    return false;
}

int64_t overlap_end(const std::vector<EpochSpan>& spans, int64_t open_ms, int64_t raw_end) {
    int64_t last = open_ms;
    bool any = false;
    for (const EpochSpan& s : spans) {
        const int64_t a = std::max(open_ms, s.start_ms);
        const int64_t b = std::min(raw_end, s.end_ms);
        if (b > a) {
            if (!any || b > last) last = b;
            any = true;
        }
    }
    return last;
}

int64_t unit_ms(TimeframeUnit unit) {
    switch (unit) {
    case TimeframeUnit::Second:
        return kMsPerSecond;
    case TimeframeUnit::Minute:
        return kMsPerMinute;
    default:
        return 0;
    }
}

// Fixed-length seconds matching the engine clock's day and week lengths
// (D=86400, W=604800). Months have no fixed length for compatibility checks
// such as D/nD→M or minutes→M.
std::optional<int64_t> known_period_seconds(const Timeframe& tf) {
    if (!tf.valid()) return std::nullopt;
    int64_t n = tf.count();
    int64_t s = 0;
    switch (tf.unit()) {
    case TimeframeUnit::Second:
        return n;
    case TimeframeUnit::Minute:
        if (!mul_ok(n, 60, s)) return std::nullopt;
        return s;
    case TimeframeUnit::Day:
        if (!mul_ok(n, 86400, s)) return std::nullopt;
        return s;
    case TimeframeUnit::Week:
        if (!mul_ok(n, 604800, s)) return std::nullopt;
        return s;
    case TimeframeUnit::Month:
        return std::nullopt;
    }
    return std::nullopt;
}

std::pair<int64_t, int64_t> calendar_day_bounds(const CivilDate& trading_date,
                                               int64_t trading_days,
                                               int count) {
    // The session's exchange-local trading year anchors the day groups.
    const int64_t year_start = days_from_civil(trading_date.year, 1, 1);
    const int64_t next_year_start = days_from_civil(trading_date.year + 1, 1, 1);
    const int64_t key = year_start + floor_div(trading_days - year_start, count) * count;
    return {key, std::min(key + count, next_year_start)};
}

std::optional<PeriodCore> calendar_core(const SessionCalendar& cal,
                                        TimeframeUnit unit,
                                        int count,
                                        int64_t ms) {
    auto day = session_day_containing(cal, ms);
    if (!day) return std::nullopt;
    const int64_t trading_days = days_from_civil(day->trading_date.year,
                                                 static_cast<unsigned>(day->trading_date.month),
                                                 static_cast<unsigned>(day->trading_date.day));
    int64_t key = 0;
    int64_t next_key = 0;
    CivilDate first_trading;
    CivilDate next_trading;
    if (unit == TimeframeUnit::Day) {
        const auto bounds = calendar_day_bounds(day->trading_date, trading_days, count);
        key = bounds.first;
        next_key = bounds.second;
        first_trading = civil_from_days(key);
        next_trading = civil_from_days(next_key);
    } else if (unit == TimeframeUnit::Week) {
        const int dow_mon0 = (weekday_sun0(day->trading_date) + 6) % 7;
        const int64_t monday_days = trading_days - dow_mon0;
        const int64_t week_i = floor_div(monday_days - kWeekZeroMondayDays, 7);
        key = floor_div(week_i, count) * count;
        next_key = key + count;
        first_trading = civil_from_days(kWeekZeroMondayDays + key * 7);
        next_trading = civil_from_days(kWeekZeroMondayDays + next_key * 7);
    } else if (unit == TimeframeUnit::Month) {
        const int64_t month_i =
            static_cast<int64_t>(day->trading_date.year) * 12 + (day->trading_date.month - 1);
        key = floor_div(month_i, count) * count;
        next_key = key + count;
        int y = static_cast<int>(floor_div(key, 12));
        int m = static_cast<int>(key - static_cast<int64_t>(y) * 12) + 1;
        first_trading = CivilDate{y, m, 1};
        int ny = static_cast<int>(floor_div(next_key, 12));
        int nm = static_cast<int>(next_key - static_cast<int64_t>(ny) * 12) + 1;
        next_trading = CivilDate{ny, nm, 1};
    } else {
        return std::nullopt;
    }
    if (masks_window_opens(cal) && extends_past_midnight(cal)) {
        first_trading = first_nominal_date(cal, first_trading);
        next_trading = first_nominal_date(cal, next_trading);
    }
    auto first = session_day_with_trading(cal, first_trading);
    auto nxt = session_day_with_trading(cal, next_trading);
    if (!first || !nxt) return std::nullopt;
    int64_t last = first->origin_ms;
    int64_t eligible = first->origin_ms;
    bool any = false;
    bool found_eligible = false;
    const int64_t first_ord = days_from_civil(first_trading.year,
                                              static_cast<unsigned>(first_trading.month),
                                              static_cast<unsigned>(first_trading.day));
    const int64_t next_ord = days_from_civil(next_trading.year,
                                             static_cast<unsigned>(next_trading.month),
                                             static_cast<unsigned>(next_trading.day));
    for (int64_t ord = first_ord; ord < next_ord; ++ord) {
        const CivilDate td = civil_from_days(ord);
        auto d = session_day_with_trading(cal, td);
        if (!d) continue;
        for (const EpochSpan& s : d->spans) {
            if (s.end_ms > s.start_ms) {
                if (!found_eligible) {
                    eligible = s.start_ms;
                    found_eligible = true;
                }
                break;
            }
        }
        if (found_eligible) break;
    }
    for (int64_t ord = next_ord - 1; ord >= first_ord; --ord) {
        const CivilDate td = civil_from_days(ord);
        auto d = session_day_with_trading(cal, td);
        if (!d) continue;
        if (d->last_traded_ms > d->origin_ms) {
            last = d->last_traded_ms;
            any = true;
            break;
        }
    }
    PeriodCore core;
    core.open_ms = first->origin_ms;
    core.eligible_open_ms = found_eligible ? eligible : first->origin_ms;
    core.last_traded_close_ms = any ? last : first->origin_ms;
    core.next_period_open_ms = nxt->origin_ms;
    return core;
}

EpochSpan fixed_grid_window(const SessionCalendar& cal, const SessionDay& day, int64_t ms) {
    if (!day.spans.empty()) {
        const EpochSpan* preceding = &day.spans.front();
        for (const EpochSpan& span : day.spans) {
            if (span.start_ms > ms) break;
            preceding = &span;
        }
        return *preceding;
    }
    // Even on a closed date the declared windows supply the grid, without
    // supplying any tradable instants.
    EpochSpan grid_window{};
    for (const SessionWindow& declared : cal.windows()) {
        const CivilDate window_date = declared.start_minutes() < cal.origin_minutes()
            ? add_days(day.open_date, 1) : day.open_date;
        int64_t wall_grid_start = 0, wall_grid_close = 0;
        if (!civil_window_instance(declared, window_date, wall_grid_start, wall_grid_close))
            continue;
        const auto resolved_grid_start = resolve_civil_minutes(cal.timezone(), wall_grid_start);
        if (!resolved_grid_start || *resolved_grid_start > ms) continue;
        const auto resolved_grid_close = resolve_civil_minutes(cal.timezone(), wall_grid_close);
        if (resolved_grid_close && *resolved_grid_close > *resolved_grid_start &&
            (grid_window.end_ms <= grid_window.start_ms || *resolved_grid_start > grid_window.start_ms))
            grid_window = {*resolved_grid_start, *resolved_grid_close};
    }
    return grid_window;
}

// Fixed cells use the session grid or a recorded window grid. The trading
// day still starts at the first window and supplies the spans.
// A roll moves the stamp, never the tradable spans. If one cell would
// bridge the whole break up to the next stamp, split it at the last close.
// Nominal grid openings within a longer closure remain grid openings.
std::optional<PeriodCore> fixed_day_core(const SessionCalendar& cal, const SessionDay& day, int64_t ms,
                                         int64_t bucket, FixedGridLeads leads) {
    const int64_t stamp = day.stamp_ms;
    const int64_t next_stamp = day.next_stamp_ms;
    const EpochSpan grid_window = leads.window_grid && bucket < 24 * kMsPerHour
        ? fixed_grid_window(cal, day, ms) : EpochSpan{};
    const bool from_window = grid_window.end_ms > grid_window.start_ms;
    const int64_t grid = from_window ? grid_window.start_ms : stamp - leads.grid_ms;
    const int64_t last_open = session_grid_policy::last_cell_open(grid, grid_window.end_ms, bucket);
    const int64_t idx = floor_div((from_window ? std::min(ms, last_open) : ms) - grid, bucket);
    int64_t offset = 0, open = 0, raw_end = 0;
    if (!mul_ok(idx, bucket, offset) || !add_ok(grid, offset, open)) return std::nullopt;
    if (from_window && open == last_open) raw_end = grid_window.end_ms;
    else if (!add_ok(open, bucket, raw_end)) return std::nullopt;
    const bool led = leads.stamp_ms != 0 || leads.grid_ms != 0;
    int64_t cell_open = open, cell_end = raw_end;
    if (stamp <= ms && ms < next_stamp) {
        if (led) {
            cell_open = std::max(open, stamp);
            cell_end = std::min(raw_end, next_stamp);
        }
        const int64_t close = day.last_traded_ms;
        if (!day.spans.empty() && open < close && close < next_stamp && raw_end >= next_stamp) {
            if (ms < close) cell_end = close;
            else { cell_open = close; cell_end = next_stamp; }
        }
    }
    return PeriodCore{cell_open, first_overlap_open(cell_open, cell_end, day.spans),
                      overlap_end(day.spans, cell_open, cell_end), cell_end};
}

FixedGridLeads fixed_grid_leads(const SessionCalendar& cal) {
    return {::pineforge::internal::declared_stamp_lead(cal.literal()) * kMsPerMinute,
            session_grid_policy::grid_lead_minutes(cal.literal()) * kMsPerMinute,
            session_grid_policy::windows_anchor_own_grid(cal.literal())};
}

// The last part of the trading cycle can already be on the following
// stamp's grid. Compare resolved instants: a civil break can cross a clock
// change and therefore need not last its nominal number of elapsed minutes.
template <typename NextDay>
std::optional<PeriodCore> fixed_stamp_cell(const SessionCalendar& cal, const SessionDay& day,
                                           int64_t ms, int64_t bucket, FixedGridLeads leads,
                                           NextDay next_day) {
    if (leads.stamp_ms != 0 && ms >= day.next_stamp_ms) {
        const auto next = next_day(add_days(day.open_date, 1));
        if (!next) return std::nullopt;
        return fixed_day_core(cal, *next, ms, bucket, leads);
    }
    return fixed_day_core(cal, day, ms, bucket, leads);
}

std::optional<PeriodCore> fixed_core(const SessionCalendar& cal,
                                     const Timeframe& tf,
                                     int64_t ms) {
    int64_t bucket = 0;
    if (!tf.valid() || !mul_ok(tf.count(), unit_ms(tf.unit()), bucket) || bucket <= 0) {
        return std::nullopt;
    }
    const auto leads = fixed_grid_leads(cal);
    auto day = session_day_containing(cal, ms);
    if (!day) return std::nullopt;
    return fixed_stamp_cell(cal, *day, ms, bucket, leads, [&](const CivilDate& date) {
        return read_session_day_from_open(cal, date);
    });
}

std::optional<PeriodCore> core_containing(const SessionCalendar& cal,
                                          const Timeframe& tf,
                                          int64_t ms) {
    if (!cal.valid() || !tf.valid()) return std::nullopt;
    if (tf.is_fixed()) return fixed_core(cal, tf, ms);
    return calendar_core(cal, tf.unit(), tf.count(), ms);
}

std::optional<int64_t> next_span_start_at_or_after(const SessionCalendar& cal, int64_t after) {
    auto day0 = session_day_containing(cal, after);
    if (!day0) return std::nullopt;
    for (int i = 0; i <= 800; ++i) {
        auto d = read_session_day_from_open(cal, add_days(day0->open_date, i));
        if (!d) return std::nullopt;
        for (const EpochSpan& s : d->spans) {
            if (s.end_ms <= after) continue;
            if (s.start_ms >= after) return s.start_ms;
            return after;
        }
    }
    return std::nullopt;
}

std::optional<int64_t> first_tradable_open(const SessionCalendar& cal,
                                           const Timeframe& tf,
                                           int64_t at_or_after) {
    if (tf.is_fixed()) {
        return next_span_start_at_or_after(cal, at_or_after);
    }
    auto core = core_containing(cal, tf, at_or_after);
    if (!core) return std::nullopt;
    int64_t t = at_or_after;
    for (int i = 0; i < 800; ++i) {
        auto n = core_containing(cal, tf, t);
        if (!n) return std::nullopt;
        if (n->open_ms >= at_or_after && n->last_traded_close_ms > n->open_ms) {
            return n->eligible_open_ms >= at_or_after ? n->eligible_open_ms : n->open_ms;
        }
        if (n->next_period_open_ms <= t) return std::nullopt;
        t = n->next_period_open_ms;
    }
    return std::nullopt;
}

void trim(std::string& s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
}

bool all_mask_digits(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (c < '1' || c > '7') return false;
    }
    return true;
}

bool tz_has_nul_or_control_or_space(std::string_view s) {
    for (unsigned char c : s) {
        if (c < 0x20 || c == 0x7F || std::isspace(c)) return true;
    }
    return false;
}

bool tz_is_utc_gmt_name(std::string_view s) {
    return s == "UTC" || s == "GMT" || s == "Etc/UTC" || s == "Etc/GMT";
}

bool tz_parse_uint_bounded(std::string_view s, int max_digits, int max_value, int& out) {
    if (s.empty() || static_cast<int>(s.size()) > max_digits) return false;
    int n = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const int d = c - '0';
        if (n > (max_value - d) / 10) return false;
        n = n * 10 + d;
    }
    if (n > max_value) return false;
    out = n;
    return true;
}

bool tz_utc_gmt_offset_accepted(std::string_view tz) {
    std::size_t prefix = 0;
    if (tz.size() >= 3 && tz.substr(0, 3) == "UTC")
        prefix = 3;
    else if (tz.size() >= 3 && tz.substr(0, 3) == "GMT")
        prefix = 3;
    else
        return false;
    if (prefix >= tz.size()) return false;
    const char sign = tz[prefix];
    if (sign != '+' && sign != '-') return false;
    const std::string_view body = tz.substr(prefix + 1);
    if (body.empty()) return false;
    std::string_view hour_s;
    std::string_view minute_s;
    const auto colon = body.find(':');
    if (colon != std::string_view::npos) {
        hour_s = body.substr(0, colon);
        minute_s = body.substr(colon + 1);
        if (minute_s.size() != 2) return false;
    } else if (body.size() <= 2) {
        hour_s = body;
        minute_s = {};
    } else if (body.size() == 3 || body.size() == 4) {
        hour_s = body.substr(0, body.size() - 2);
        minute_s = body.substr(body.size() - 2);
    } else {
        return false;
    }
    int hours = 0;
    int minutes = 0;
    if (!tz_parse_uint_bounded(hour_s, 2, 23, hours)) return false;
    if (!minute_s.empty() && !tz_parse_uint_bounded(minute_s, 2, 59, minutes)) return false;
    return true;
}

bool tz_looks_like_utc_gmt_offset(std::string_view tz) {
    if (tz.size() < 4) return false;
    if (tz.substr(0, 3) != "UTC" && tz.substr(0, 3) != "GMT") return false;
    const char sign = tz[3];
    return sign == '+' || sign == '-';
}

bool tz_iana_name_chars(std::string_view name) {
    if (name.empty() || name.size() > 255) return false;
    if (name.front() == '/' || name.back() == '/') return false;
    std::size_t i = 0;
    while (i < name.size()) {
        const auto slash = name.find('/', i);
        const auto part = name.substr(i, slash == std::string_view::npos ? std::string_view::npos
                                                                        : slash - i);
        if (part.empty() || part == "." || part == "..") return false;
        for (unsigned char c : part) {
            if (!(std::isalnum(c) || c == '_' || c == '+' || c == '-')) return false;
        }
        if (slash == std::string_view::npos) break;
        i = slash + 1;
    }
    return true;
}

struct TzLookupFailure {
    const char* call = nullptr;
    int error = 0;
    const char* directory = nullptr;
};

bool tz_name_absent(int error) {
    return error == ENOENT || error == ENOTDIR || error == ELOOP
        || error == ENAMETOOLONG || error == EISDIR;
}

[[noreturn]] void tz_raise_lookup_failure(const TzLookupFailure& failure) {
    if (failure.error == ENOMEM) {
        throw coded<std::bad_alloc>(RunFailureCode::out_of_memory, {}, std::bad_alloc{});
    }
    std::string message;
    if (failure.directory != nullptr) {
        message = "timezone database directory could not be resolved: ";
        message += failure.directory;
        message += " (";
        message += failure.call;
        message += " failed)";
    } else {
        message = failure.call;
        message += "(timezone) failed";
    }
    throw coded<std::system_error>(
        RunFailureCode::engine_unclassified_error, {},
        std::system_error(failure.error, std::generic_category(), message));
}

bool tzdir_realpath_dir(const char* path, std::string& out,
                       TzLookupFailure* failure = nullptr) {
    if (path == nullptr || path[0] == '\0') return false;
    char buf[PATH_MAX];
    char* resolved = nullptr;
    unsigned attempt = 0;
    do {
        resolved = ::realpath(path, buf);
    } while (resolved == nullptr && errno == EINTR && ++attempt < (failure ? 3u : 1u));
    if (resolved == nullptr) {
        if (failure) *failure = {"realpath", errno, path};
        return false;
    }
    struct stat st {};
    int status = 0;
    attempt = 0;
    do {
        status = ::stat(buf, &st);
    } while (status != 0 && errno == EINTR && ++attempt < (failure ? 3u : 1u));
    if (status != 0 || !S_ISDIR(st.st_mode)) {
        if (failure) {
            *failure = {status != 0 ? "stat" : "directory check",
                        status != 0 ? errno : ENOTDIR, path};
        }
        return false;
    }
    out.assign(buf);
    if (failure) *failure = {};
    return true;
}

// Effective zoneinfo root used by this libc for relative TZ names.
// macOS tzset(3) reads /var/db/timezone/zoneinfo and does not document TZDIR;
// probes on this Darwin libc ignore TZDIR. glibc tzfile.c uses TZDIR when
// nonempty (relative included) and the compile-time default only when TZDIR
// is unset or empty; a missing/non-directory TZDIR is fail-closed so names
// are not accepted from a tree libc will not read.
std::string tzdir_canonical(TzLookupFailure* failure = nullptr) {
    std::string out;
#if defined(__APPLE__)
    if (tzdir_realpath_dir("/var/db/timezone/zoneinfo", out, failure)) return out;
    if (failure && !tz_name_absent(failure->error)) return {};
    if (tzdir_realpath_dir("/usr/share/zoneinfo", out, failure)) return out;
    return {};
#elif defined(__GLIBC__)
    // Looked up under the environment lock: another thread's zone switch or
    // restore rewrites the environment, and the lookup must not walk it then.
    const char* env = tz_util::environment_value("TZDIR");
    if (env != nullptr && env[0] != '\0') {
        if (tzdir_realpath_dir(env, out, failure)) return out;
        return {};
    }
    if (tzdir_realpath_dir("/usr/share/zoneinfo", out, failure)) return out;
    return {};
#else
    if (tzdir_realpath_dir("/usr/share/zoneinfo", out, failure)) return out;
    return {};
#endif
}

// The timezone-content identity change. The content of the zone resources a descriptor names, as one
// value: FNV-1a 64 over the resource count, then each file's byte length and
// its bytes, in the descriptor's own order. Length-prefixed, so two files
// cannot concatenate into a third's digest, and seeded with the same offset
// basis the consumer's continuation accumulator uses. Byte order is the
// machine's, exactly as every other member of that fold.
//
// This is what a run's identity folds for its timezone. A path is not an
// input of the run; the rules the run actually read are. nullopt = a named
// resource could not be read back or is larger than any zone file, which is a
// backing fact that could not be established: the caller refuses the
// descriptor rather than hashing a hole.
constexpr std::uint64_t kTzFnvOffsetBasis = 1469598103934665603ULL;
constexpr std::uint64_t kTzFnvPrime = 1099511628211ULL;
constexpr std::size_t kTzResourceByteCap = 1u << 20;

void tz_fnv_bytes(std::uint64_t& h, const void* p, std::size_t n) {
    const auto* c = static_cast<const unsigned char*>(p);
    for (std::size_t i = 0; i < n; ++i) {
        h ^= c[i];
        h *= kTzFnvPrime;
    }
}

void tz_fnv_u64(std::uint64_t& h, std::uint64_t v) { tz_fnv_bytes(h, &v, sizeof v); }

// The whole of one zone resource, false when it cannot be read back or is
// larger than any zone file.
bool tz_read_resource(const std::string& path, std::string& bytes) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buffer[4096];
    bool failed = false;
    for (;;) {
        const ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            failed = true;
            break;
        }
        try {
            bytes.append(buffer, static_cast<std::size_t>(n));
        } catch (...) {
            failed = true;
            break;
        }
        if (bytes.size() > kTzResourceByteCap) {
            failed = true;
            break;
        }
    }
    ::close(fd);
    return !failed;
}

std::optional<std::uint64_t> tz_resource_digest(const std::vector<std::string>& paths) {
    std::uint64_t h = kTzFnvOffsetBasis;
    tz_fnv_u64(h, static_cast<std::uint64_t>(paths.size()));
    for (const std::string& path : paths) {
        std::string bytes;
        if (!tz_read_resource(path, bytes)) return std::nullopt;
        tz_fnv_u64(h, static_cast<std::uint64_t>(bytes.size()));
        tz_fnv_bytes(h, bytes.data(), bytes.size());
    }
    return h;
}

// With a failure record, distinguish found, absent and lookup failed. Without
// one, observational descriptor and optional acceleration callers retain one
// attempt per interrupted call and nullopt for failures. Both modes accumulate
// partial headers. Argument validation requests typed failures.
std::optional<std::string> tz_file_actual_path(std::string_view name,
                                             TzLookupFailure* failure = nullptr) {
    if (!tz_iana_name_chars(name)) return std::nullopt;
    const std::string dir = tzdir_canonical(failure);
    if (dir.empty()) return std::nullopt;
    std::string full = dir;
    full.push_back('/');
    full.append(name.begin(), name.end());
    char resolved[PATH_MAX];
    char* actual = nullptr;
    unsigned attempt = 0;
    do {
        actual = ::realpath(full.c_str(), resolved);
    } while (actual == nullptr && errno == EINTR && ++attempt < (failure ? 3u : 1u));
    if (actual == nullptr) {
        const int error = errno;
        if (failure && !tz_name_absent(error)) *failure = {"realpath", error, nullptr};
        return std::nullopt;
    }
    const std::string res(resolved);
    if (res != dir && res.rfind(dir + "/", 0) != 0) return std::nullopt;
    int fd = -1;
    attempt = 0;
    do {
        fd = ::open(res.c_str(), O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR && ++attempt < (failure ? 3u : 1u));
    if (fd < 0) {
        const int error = errno;
        if (failure && !tz_name_absent(error)) *failure = {"open", error, nullptr};
        return std::nullopt;
    }
    char mag[4] = {};
    std::size_t size = 0;
    do {
        ssize_t n = 0;
        attempt = 0;
        do {
            n = ::read(fd, mag + size, sizeof mag - size);
        } while (n < 0 && errno == EINTR && ++attempt < (failure ? 3u : 1u));
        if (n < 0) {
            const int error = errno;
            ::close(fd);
            if (failure && !tz_name_absent(error)) *failure = {"read", error, nullptr};
            return std::nullopt;
        }
        if (n == 0) break;
        size += static_cast<std::size_t>(n);
    } while (size < sizeof mag);
    ::close(fd);
    if (size != sizeof mag || std::memcmp(mag, "TZif", sizeof mag) != 0) return std::nullopt;
    return res;
}

bool tz_file_is_tzif(std::string_view name, bool report_failure = false) {
    TzLookupFailure failure;
    const auto path = tz_file_actual_path(name, report_failure ? &failure : nullptr);
    if (failure.call != nullptr) tz_raise_lookup_failure(failure);
    return path.has_value();
}

bool posix_consume_name(std::string_view s, std::size_t& p) {
    if (p >= s.size()) return false;
    if (s[p] == '<') {
        const auto end = s.find('>', p + 1);
        if (end == std::string_view::npos || end - (p + 1) < 3) return false;
        for (std::size_t i = p + 1; i < end; ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (!(std::isalnum(c) || c == '+' || c == '-')) return false;
        }
        p = end + 1;
        return true;
    }
    const std::size_t start = p;
    while (p < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[p]);
        if (std::isdigit(c) || c == '+' || c == '-' || c == ',') break;
        ++p;
    }
    return p - start >= 3;
}

bool posix_consume_offset(std::string_view s, std::size_t& p) {
    if (p < s.size() && (s[p] == '+' || s[p] == '-')) ++p;
    if (p >= s.size() || !std::isdigit(static_cast<unsigned char>(s[p]))) return false;
    int hours = 0;
    int digits = 0;
    while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p])) && digits < 2) {
        hours = hours * 10 + (s[p] - '0');
        ++p;
        ++digits;
    }
    if (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) return false;
    if (hours > 24) return false;
    auto colon_part = [&]() -> bool {
        if (p >= s.size() || s[p] != ':') return true;
        ++p;
        if (p >= s.size() || !std::isdigit(static_cast<unsigned char>(s[p]))) return false;
        int v = 0;
        int d = 0;
        while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p])) && d < 2) {
            v = v * 10 + (s[p] - '0');
            ++p;
            ++d;
        }
        if (d < 1 || v > 59) return false;
        return true;
    };
    if (!colon_part()) return false;
    if (!colon_part()) return false;
    return true;
}

bool posix_consume_rule(std::string_view s, std::size_t& p) {
    if (p >= s.size()) return false;
    if (s[p] == 'M') {
        ++p;
        int m = 0, n = 0, d = 0;
        if (p >= s.size() || !std::isdigit(static_cast<unsigned char>(s[p]))) return false;
        while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) {
            m = m * 10 + (s[p] - '0');
            ++p;
            if (m > 12) return false;
        }
        if (m < 1 || p >= s.size() || s[p] != '.') return false;
        ++p;
        if (p >= s.size() || !std::isdigit(static_cast<unsigned char>(s[p]))) return false;
        n = s[p] - '0';
        ++p;
        if (n < 1 || n > 5 || p >= s.size() || s[p] != '.') return false;
        ++p;
        if (p >= s.size() || !std::isdigit(static_cast<unsigned char>(s[p]))) return false;
        d = s[p] - '0';
        ++p;
        if (d > 6) return false;
    } else if (s[p] == 'J') {
        ++p;
        int n = 0;
        int digits = 0;
        if (p >= s.size() || !std::isdigit(static_cast<unsigned char>(s[p]))) return false;
        while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) {
            n = n * 10 + (s[p] - '0');
            ++p;
            ++digits;
            if (digits > 3 || n > 365) return false;
        }
        if (n < 1) return false;
    } else if (std::isdigit(static_cast<unsigned char>(s[p]))) {
        int n = 0;
        int digits = 0;
        while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) {
            n = n * 10 + (s[p] - '0');
            ++p;
            ++digits;
            if (digits > 3 || n > 365) return false;
        }
    } else {
        return false;
    }
    if (p < s.size() && s[p] == '/') {
        ++p;
        if (!posix_consume_offset(s, p)) return false;
    }
    return true;
}

bool tz_posix_spec_accepted(std::string_view s) {
    std::size_t p = 0;
    if (!posix_consume_name(s, p)) return false;
    if (!posix_consume_offset(s, p)) return false;
    if (p == s.size()) return true;
    if (!posix_consume_name(s, p)) return false;
    if (p < s.size() && (s[p] == '+' || s[p] == '-' || std::isdigit(static_cast<unsigned char>(s[p])))) {
        if (!posix_consume_offset(s, p)) return false;
    }
    if (p == s.size()) return true;
    if (s[p] != ',') return false;
    ++p;
    if (!posix_consume_rule(s, p)) return false;
    if (p >= s.size() || s[p] != ',') return false;
    ++p;
    if (!posix_consume_rule(s, p)) return false;
    return p == s.size();
}

struct TzClass {
    enum Kind { Reject, Utc, Offset, Tzfile, Posix } kind = Reject;
    std::string_view tzfile_name{};
};

bool tz_slash_is_file_path(std::string_view tz) {
    const auto slash = tz.find('/');
    const auto comma = tz.find(',');
    return slash != std::string_view::npos
        && (comma == std::string_view::npos || slash < comma);
}

TzClass timezone_classify(std::string_view tz, bool report_failure = false) {
    TzClass out;
    if (tz.empty()) {
        out.kind = TzClass::Utc;
        return out;
    }
    if (tz_has_nul_or_control_or_space(tz)) return out;
    if (tz_is_utc_gmt_name(tz)) {
        out.kind = TzClass::Utc;
        return out;
    }
    if (tz_looks_like_utc_gmt_offset(tz)) {
        out.kind = tz_utc_gmt_offset_accepted(tz) ? TzClass::Offset : TzClass::Reject;
        return out;
    }
    if (tz[0] == ':') {
        const std::string_view file = tz.substr(1);
        if (file.empty() || !tz_file_is_tzif(file, report_failure)) return out;
        out.kind = TzClass::Tzfile;
        out.tzfile_name = file;
        return out;
    }
    // POSIX DST rule times use '/' (M3.2.0/2). A slash before any comma is a
    // tzfile path (America/New_York, US/Eastern), not a POSIX spec.
    if (tz_slash_is_file_path(tz)) {
        if (!tz_file_is_tzif(tz, report_failure)) return out;
        out.kind = TzClass::Tzfile;
        out.tzfile_name = tz;
        return out;
    }
    // A bare name may also be a complete POSIX definition: its acceptance
    // cannot depend on whether the optional file lookup could be carried out.
    TzLookupFailure failure;
    if (tz_file_actual_path(tz, report_failure ? &failure : nullptr)) {
        out.kind = TzClass::Tzfile;
        out.tzfile_name = tz;
        return out;
    }
    if (tz_posix_spec_accepted(tz)) {
        out.kind = TzClass::Posix;
        return out;
    }
    if (failure.call != nullptr) tz_raise_lookup_failure(failure);
    return out;
}

bool timezone_spec_accepted(std::string_view tz) {
    return timezone_classify(tz).kind != TzClass::Reject;
}

bool posix_is_default_dst(std::string_view s) {
    std::size_t p = 0;
    if (!posix_consume_name(s, p) || !posix_consume_offset(s, p)) return false;
    if (p == s.size()) return false;
    if (!posix_consume_name(s, p)) return false;
    if (p < s.size()
        && (s[p] == '+' || s[p] == '-' || std::isdigit(static_cast<unsigned char>(s[p])))) {
        if (!posix_consume_offset(s, p)) return false;
    }
    return p == s.size();
}

int parse_hhmm(std::string_view s, bool allow_2400) {
    if (s.size() != 4) return -1;
    for (char c : s) {
        if (c < '0' || c > '9') return -1;
    }
    const int h = (s[0] - '0') * 10 + (s[1] - '0');
    const int m = (s[2] - '0') * 10 + (s[3] - '0');
    if (allow_2400 && h == 24 && m == 0) return 1440;
    if (h < 0 || h > 23 || m < 0 || m > 59) return -1;
    return h * 60 + m;
}

}  // namespace

bool timezone_accepted(std::string_view timezone) {
    return timezone_spec_accepted(timezone);
}

// Internal throwing form for argument validation. Keep the installed native
// predicate's observational false result and its callers' refusal contracts.
bool timezone_lookup_accepted(std::string_view timezone) {
    return timezone_classify(timezone, true).kind != TzClass::Reject;
}

bool TimezoneIdentityDescriptor::valid() const noexcept {
    if (semantics_version != kSemanticsVersion) return false;
    if (effective_definition.empty()) return false;
    for (const std::string& p : resource_paths) {
        if (p.empty() || p.front() != '/') return false;
    }
    switch (kind) {
        case TimezoneSourceKind::Utc:
        case TimezoneSourceKind::FixedOffset:
        case TimezoneSourceKind::PosixExplicit:
            return true;
        case TimezoneSourceKind::PosixDefaultDst:
        case TimezoneSourceKind::Tzfile:
            return !resource_paths.empty();
        default:
            return false;
    }
}

std::optional<TimezoneIdentityDescriptor>
timezone_identity_descriptor(std::string_view timezone) {
    const TzClass cls = timezone_classify(timezone);
    if (cls.kind == TzClass::Reject) return std::nullopt;

    TimezoneIdentityDescriptor d;
    d.semantics_version = TimezoneIdentityDescriptor::kSemanticsVersion;
    d.input.assign(timezone.begin(), timezone.end());
    d.zoneinfo_root = tzdir_canonical();
    const std::string norm =
        tz_util::normalize_timezone_for_posix(std::string(timezone.begin(), timezone.end()));

    auto finish = [&]() -> std::optional<TimezoneIdentityDescriptor> {
        // The resources are digested where they are still known to be
        // readable: identity time. Nothing downstream opens a file for the
        // run's identity; cycle_certificate reads a TZif zone's file once
        // more, for its transitions, and certifies nothing from it that
        // libc's own readings do not bear out.
        auto digest = tz_resource_digest(d.resource_paths);
        if (!digest) return std::nullopt;
        d.resource_digest = *digest;
        if (!d.valid()) return std::nullopt;
        return d;
    };

    if (cls.kind == TzClass::Utc || norm == "UTC") {
        d.kind = TimezoneSourceKind::Utc;
        d.effective_definition = "UTC";
        if (auto p = tz_file_actual_path("UTC")) d.resource_paths.push_back(*p);
        return finish();
    }

    if (cls.kind == TzClass::Offset) {
        d.kind = TimezoneSourceKind::FixedOffset;
        d.effective_definition = norm;
        return finish();
    }

    if (cls.kind == TzClass::Tzfile) {
        auto p = tz_file_actual_path(cls.tzfile_name);
        if (!p) return std::nullopt;
        d.kind = TimezoneSourceKind::Tzfile;
        d.effective_definition.assign(cls.tzfile_name.begin(), cls.tzfile_name.end());
        d.resource_paths.push_back(*p);
        return finish();
    }

    d.effective_definition.assign(timezone.begin(), timezone.end());
    if (posix_is_default_dst(timezone)) {
        auto p = tz_file_actual_path("posixrules");
        if (!p) return std::nullopt;
        d.kind = TimezoneSourceKind::PosixDefaultDst;
        d.resource_paths.push_back(*p);
        return finish();
    }
    if (timezone.find(',') != std::string_view::npos) {
        d.kind = TimezoneSourceKind::PosixExplicit;
        return finish();
    }
    d.kind = TimezoneSourceKind::FixedOffset;
    return finish();
}

std::optional<CivilResolution> resolve_civil(std::string_view timezone,
                                             int year,
                                             int month,
                                             int day,
                                             int hour,
                                             int minute,
                                             int second) {
    if (!timezone_spec_accepted(timezone)) return std::nullopt;
    return resolve_stamp(std::string(timezone),
                         CivilStamp{year, month, day, hour, minute, second});
}

bool SessionCalendar::valid() const noexcept {
    if (!valid_) return false;
    if (timezone_.empty()) return false;
    if ((day_mask_ & 0x01) != 0) return false;
    if ((day_mask_ & 0xFE) == 0) return false;
    if (all_day_) return windows_.empty() && origin_minutes_ == 0;
    if (windows_.empty()) return false;
    if (origin_minutes_ < 0 || origin_minutes_ >= 1440) return false;
    if (origin_minutes_ != windows_.front().start_minutes()) return false;
    for (const SessionWindow& w : windows_) {
        if (!w.valid()) return false;
    }
    return true;
}

std::optional<Timeframe> parse_timeframe(std::string_view text) {
    if (text.empty()) return std::nullopt;
    for (char c : text) {
        if (std::isspace(static_cast<unsigned char>(c))) return std::nullopt;
    }
    char suffix = 0;
    std::string_view digits = text;
    const char last = text.back();
    if (last == 'S' || last == 'D' || last == 'W' || last == 'M') {
        suffix = last;
        digits = text.substr(0, text.size() - 1);
    } else if (last < '0' || last > '9') {
        return std::nullopt;
    }
    int count = 1;
    if (digits.empty()) {
        if (suffix == 'S') return std::nullopt;
        if (suffix == 0) return std::nullopt;
        count = 1;
    } else {
        if (digits[0] == '0') return std::nullopt;
        int64_t n = 0;
        const int64_t count_max = std::numeric_limits<int>::max();
        for (char c : digits) {
            if (c < '0' || c > '9') return std::nullopt;
            const int digit = c - '0';
            if (n > (kInt64Max - digit) / 10) return std::nullopt;
            n = n * 10 + digit;
            if (n > count_max) return std::nullopt;
        }
        if (n < 1) return std::nullopt;
        count = static_cast<int>(n);
    }
    TimeframeUnit unit = TimeframeUnit::Minute;
    switch (suffix) {
    case 'S':
        unit = TimeframeUnit::Second;
        break;
    case 'D':
        unit = TimeframeUnit::Day;
        break;
    case 'W':
        unit = TimeframeUnit::Week;
        break;
    case 'M':
        unit = TimeframeUnit::Month;
        break;
    default:
        unit = TimeframeUnit::Minute;
        break;
    }
    if (unit == TimeframeUnit::Second || unit == TimeframeUnit::Minute) {
        int64_t dummy = 0;
        if (!mul_ok(count, unit_ms(unit), dummy)) return std::nullopt;
    }
    return Timeframe(unit, count, std::string(text));
}

TimeframeCompatibility compatibility(const Timeframe& input, const Timeframe& script) {
    TimeframeCompatibility out;
    if (!input.valid() || !script.valid()) {
        out.pairing = TimeframePairing::Invalid;
        return out;
    }
    if (input.literal() == script.literal()) {
        out.pairing = TimeframePairing::Passthrough;
        out.group_factor = 1;
        return out;
    }
    if (input.unit() == script.unit()) {
        if (script.count() < input.count()) {
            out.pairing = TimeframePairing::ScriptFiner;
            return out;
        }
        if (script.count() % input.count() == 0) {
            out.pairing = TimeframePairing::SameUnitMultiple;
            out.group_factor = script.count() / input.count();
            return out;
        }
        out.pairing = TimeframePairing::IndivisibleFixed;
        return out;
    }
    if (input.is_fixed() && script.is_fixed()) {
        int64_t in_ms = 0;
        int64_t sc_ms = 0;
        if (!mul_ok(input.count(), unit_ms(input.unit()), in_ms)
            || !mul_ok(script.count(), unit_ms(script.unit()), sc_ms)) {
            out.pairing = TimeframePairing::IndivisibleFixed;
            return out;
        }
        if (sc_ms < in_ms) {
            out.pairing = TimeframePairing::ScriptFiner;
            return out;
        }
        if (in_ms > 0 && sc_ms % in_ms == 0) {
            out.pairing = TimeframePairing::FixedDivisible;
            out.group_factor = sc_ms / in_ms;
            return out;
        }
        out.pairing = TimeframePairing::IndivisibleFixed;
        return out;
    }
    const auto in_secs = known_period_seconds(input);
    const auto sc_secs = known_period_seconds(script);
    if (in_secs && sc_secs && *sc_secs < *in_secs) {
        out.pairing = TimeframePairing::ScriptFiner;
        return out;
    }
    if (input.is_fixed() && script.is_calendar()) {
        out.pairing = TimeframePairing::FixedToCalendar;
        return out;
    }
    if ((input.unit() == TimeframeUnit::Day
         && (script.unit() == TimeframeUnit::Week || script.unit() == TimeframeUnit::Month))
        || (input.unit() == TimeframeUnit::Week && script.unit() == TimeframeUnit::Month)) {
        out.pairing = TimeframePairing::CalendarToCalendar;
        return out;
    }
    if (script.is_fixed()
        || (input.unit() == TimeframeUnit::Week && script.unit() == TimeframeUnit::Day)
        || (input.unit() == TimeframeUnit::Month
            && (script.unit() == TimeframeUnit::Day || script.unit() == TimeframeUnit::Week))) {
        out.pairing = TimeframePairing::ScriptFiner;
        return out;
    }
    out.pairing = TimeframePairing::IndivisibleFixed;
    return out;
}

bool pairing_aggregates(const TimeframeCompatibility& pairing) noexcept {
    switch (pairing.pairing) {
    case TimeframePairing::SameUnitMultiple:
    case TimeframePairing::FixedDivisible:
    case TimeframePairing::FixedToCalendar:
    case TimeframePairing::CalendarToCalendar:
        return true;
    case TimeframePairing::Passthrough:
    case TimeframePairing::ScriptFiner:
    case TimeframePairing::IndivisibleFixed:
    case TimeframePairing::StreamMonthlyInputRefused:
    case TimeframePairing::Invalid:
        return false;
    }
    return false;
}

TimeframeCompatibility stream_compatibility(const Timeframe& input, const Timeframe& script) {
    if (!input.valid() || !script.valid()) {
        TimeframeCompatibility out;
        out.pairing = TimeframePairing::Invalid;
        return out;
    }
    if (input.unit() == TimeframeUnit::Month) {
        TimeframeCompatibility out;
        out.pairing = TimeframePairing::StreamMonthlyInputRefused;
        return out;
    }
    return compatibility(input, script);
}

std::optional<SessionCalendar> parse_session(std::string_view session, std::string_view timezone) {
    if (!timezone_spec_accepted(timezone)) return std::nullopt;
    std::string tz(timezone.begin(), timezone.end());
    if (tz.empty()) tz = "UTC";
    std::string literal(session.begin(), session.end());
    std::string body = literal;
    trim(body);
    std::uint8_t day_mask = 0xFE;
    if (body.empty() || body == "24x7") {
        return SessionCalendar(std::move(tz), std::move(literal), {}, day_mask, 0, true);
    }
    const auto colon = body.rfind(':');
    if (colon != std::string::npos && colon + 1 < body.size()
        && all_mask_digits(std::string_view(body).substr(colon + 1))) {
        day_mask = 0;
        for (std::size_t i = colon + 1; i < body.size(); ++i) {
            day_mask = static_cast<std::uint8_t>(day_mask | (1u << (body[i] - '0')));
        }
        if ((day_mask & 0xFE) == 0) return std::nullopt;
        body = body.substr(0, colon);
        trim(body);
    }
    if (body.empty() || body == "24x7") {
        return SessionCalendar(std::move(tz), std::move(literal), {}, day_mask, 0, true);
    }
    std::vector<SessionWindow> windows;
    int origin_minutes = 0;
    std::size_t pos = 0;
    while (pos <= body.size()) {
        const auto comma = body.find(',', pos);
        std::string seg = body.substr(pos, comma == std::string::npos ? std::string::npos
                                                                      : comma - pos);
        trim(seg);
        if (seg.empty()) return std::nullopt;
        const auto dash = seg.find('-');
        if (dash != 4 || seg.size() != 9) return std::nullopt;
        const int start = parse_hhmm(std::string_view(seg).substr(0, 4), false);
        const int end = parse_hhmm(std::string_view(seg).substr(5, 4), true);
        if (start < 0 || end < 0) return std::nullopt;
        const bool full_day = (end != 1440 && start == end);
        const bool wraps = (!full_day && end < start);
        SessionWindow w(start, end, wraps, full_day);
        if (!w.valid()) return std::nullopt;
        if (windows.empty()) origin_minutes = start;
        windows.push_back(w);
        if (comma == std::string::npos) break;
        pos = comma + 1;
        if (pos > body.size()) return std::nullopt;
    }
    if (windows.empty()) return std::nullopt;
    return SessionCalendar(std::move(tz), std::move(literal), std::move(windows), day_mask,
                           origin_minutes, false);
}

bool in_session(const SessionCalendar& calendar, int64_t ms) {
    if (!calendar.valid()) return false;
    auto day = session_day_containing(calendar, ms);
    if (!day) return false;
    return ms_in_spans(day->spans, ms);
}

std::optional<int64_t> session_day_ordinal(const SessionCalendar& calendar, int64_t ms) {
    if (!calendar.valid()) return std::nullopt;
    auto day = session_day_containing(calendar, ms);
    if (!day) return std::nullopt;
    return days_from_civil(day->trading_date.year, static_cast<unsigned>(day->trading_date.month),
                           static_cast<unsigned>(day->trading_date.day));
}

std::optional<NativeSessionDay> session_day_at(const SessionCalendar& calendar, int64_t ms) {
    if (!calendar.valid()) return std::nullopt;
    auto day = session_day_containing(calendar, ms);
    if (!day) return std::nullopt;
    NativeSessionDay out;
    out.origin_ms = day->origin_ms;
    out.next_origin_ms = day->next_origin_ms;
    out.ordinal = days_from_civil(day->trading_date.year,
                                  static_cast<unsigned>(day->trading_date.month),
                                  static_cast<unsigned>(day->trading_date.day));
    out.spans.reserve(day->spans.size());
    for (const EpochSpan& span : day->spans) out.spans.emplace_back(span.start_ms, span.end_ms);
    return out;
}

std::optional<int64_t> session_week_ordinal(const SessionCalendar& calendar, int64_t ms) {
    if (!calendar.valid()) return std::nullopt;
    auto day = session_day_containing(calendar, ms);
    if (!day) return std::nullopt;
    const int64_t trading_days =
        days_from_civil(day->trading_date.year, static_cast<unsigned>(day->trading_date.month),
                        static_cast<unsigned>(day->trading_date.day));
    const int dow_mon0 = (weekday_sun0(day->trading_date) + 6) % 7;
    const int64_t monday_days = trading_days - dow_mon0;
    return floor_div(monday_days - kWeekZeroMondayDays, 7);
}

std::optional<int64_t> session_month_ordinal(const SessionCalendar& calendar, int64_t ms) {
    if (!calendar.valid()) return std::nullopt;
    auto day = session_day_containing(calendar, ms);
    if (!day) return std::nullopt;
    return static_cast<int64_t>(day->trading_date.year) * 12 + (day->trading_date.month - 1);
}

std::optional<int64_t> period_key(const SessionCalendar& calendar, const Timeframe& tf, int64_t ms) {
    if (!calendar.valid() || !tf.valid()) return std::nullopt;
    if (tf.unit() == TimeframeUnit::Day) {
        auto ord = session_day_ordinal(calendar, ms);
        if (!ord) return std::nullopt;
        return calendar_day_bounds(civil_from_days(*ord), *ord, tf.count()).first;
    }
    if (tf.unit() == TimeframeUnit::Week) {
        auto ord = session_week_ordinal(calendar, ms);
        if (!ord) return std::nullopt;
        return floor_div(*ord, tf.count()) * tf.count();
    }
    if (tf.unit() == TimeframeUnit::Month) {
        auto ord = session_month_ordinal(calendar, ms);
        if (!ord) return std::nullopt;
        return floor_div(*ord, tf.count()) * tf.count();
    }
    auto core = core_containing(calendar, tf, ms);
    if (!core) return std::nullopt;
    return core->open_ms;
}

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms,
                                                  const PeriodBounds& partition) {
    if (!calendar.valid() || !script_tf.valid() || !input_tf.valid()) return std::nullopt;
    const int64_t open = partition.open_ms;
    const int64_t next = partition.next_open_ms;
    if (open > ms || next <= ms) return std::nullopt;
    auto cycle = session_day_containing(calendar, open);
    if (!cycle) return std::nullopt;
    int64_t eligible = open;
    int64_t close = open;
    bool traded = false;
    // Walk session cycles, keeping only one day. Neither the calendar nor
    // the partition retains a table proportional to the requested range.
    while (cycle->origin_ms < next) {
        for (const auto& span : cycle->spans) {
            const int64_t first = std::max(open, span.start_ms);
            const int64_t last = std::min(next, span.end_ms);
            if (first >= last) continue;
            if (!traded) eligible = first;
            close = std::max(close, last);
            traded = true;
        }
        const int64_t successor = cycle->next_origin_ms;
        if (successor >= next) break;
        if (successor <= cycle->origin_ms) return std::nullopt;
        cycle = session_day_containing(calendar, successor);
        if (!cycle) return std::nullopt;
    }
    const auto next_input = first_tradable_open(calendar, input_tf, close);
    if (!next_input) return std::nullopt;
    return NativeInterval{open, eligible, close, next, *next_input};
}

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms) {
    if (!calendar.valid() || !script_tf.valid() || !input_tf.valid()) return std::nullopt;
    // Every session day the lookup below reads comes through the days kept
    // for this calendar, and is resolved only when they do not hold it.
    const IntervalDaysScope kept_days(calendar, ms);
    auto core = core_containing(calendar, script_tf, ms);
    if (!core) return std::nullopt;
    auto next_in = first_tradable_open(calendar, input_tf, core->last_traded_close_ms);
    if (!next_in) return std::nullopt;
    NativeInterval iv;
    iv.open_ms = core->open_ms;
    iv.eligible_open_ms = core->eligible_open_ms;
    iv.last_traded_close_ms = core->last_traded_close_ms;
    iv.next_period_open_ms = core->next_period_open_ms;
    iv.next_input_open_ms = *next_in;
    return iv;
}

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& tf,
                                                  int64_t ms) {
    return interval_containing(calendar, tf, tf, ms);
}

// Internal, absent from the installed headers and declared by its one caller
// (engine_security.cpp): releases every set of session days the calling
// thread's memo-free interval lookups keep. A lookup that is running keeps
// its own.
void forget_interval_days() noexcept {
    if (tl_interval_days_reading.kept != nullptr) return;
    tl_interval_days.clear();
    tl_interval_days.shrink_to_fit();
}

// Internal, absent from the installed headers and declared by its one caller
// (timeframe.cpp, the evaluator feed that asks the two memo-free interval
// lookups above for every input bar): the calendar parse_session makes of
// (session, timezone), read back from the sets above instead of parsed again
// for every bar. The calling thread's set of the same session text, the same
// timezone and the zone database root in force answers with the calendar it
// was made for. parse_session is asked only when there is none, and the
// calendar it returns then gets the set its first interval question would
// have made. So a calendar is parsed once for as long as its days are kept,
// nothing is kept that the lookups did not keep already, and
// forget_interval_days ends both together: a run that registers its
// evaluators parses its calendars itself. A text parse_session refuses keeps
// nothing and is asked again every time (null). A throw from the parse or
// from making the set leaves the sets as they were. The zone file is
// therefore read when the set is made and not again while it is held. The
// pointer is good until the calling thread's sets are next released.
const SessionCalendar* kept_calendar(std::string_view session, std::string_view timezone) {
    const char* const root_text = tz_util::environment_value("TZDIR");
    const std::string_view root(root_text != nullptr ? root_text : "");
    // parse_session keeps the session text as given and names an empty timezone UTC.
    const std::string_view zone = timezone.empty() ? std::string_view("UTC") : timezone;
    for (const std::unique_ptr<IntervalDays>& held : tl_interval_days) {
        if (std::string_view(held->zone_root) == root
            && std::string_view(held->calendar.literal()) == session
            && std::string_view(held->calendar.timezone()) == zone) {
            return &held->calendar;
        }
    }
    const auto parsed = parse_session(session, timezone);
    if (!parsed) return nullptr;
    return &interval_days_set(*parsed).calendar;
}

const SessionCalendar* window_mask_calendar(std::string_view session, std::string_view timezone) {
    if (session.find(',') == std::string_view::npos || session.find(':') == std::string_view::npos)
        return nullptr;
    const auto* cal = kept_calendar(session, timezone);
    return cal && masks_window_opens(*cal) ? cal : nullptr;
}

SessionDayMemo& window_calendar_memo(const SessionCalendar& calendar) {
    auto& set = interval_days_set(calendar);
    (void)set.memo.state(set.calendar);
    return set.memo;
}

// ---------------------------------------------------------------------------
// Caller-owned session-day memo (native_calendar_memo.hpp, the timezone lock profiling)
// ---------------------------------------------------------------------------
//
// Every function below is its memo-free namesake above, statement for
// statement, with the session days read through the memo: a day is resolved
// by session_day_from_open itself on its first read and handed out by
// address afterwards. An address stays valid until the next read of the same
// memo, so a caller copies what it keeps across a second read. The memo also
// keeps the last few intervals it answered and whether its calendar is valid:
// both are pure functions of the calendar value and the question.
//
// One lookup has an answer its namesake has not: the containing-day lookup of
// a zoned calendar answers an instant of a cycle the zone has certified from
// that cycle's day, without the instant's local date (State::CycleSlot,
// "Certified session-day cycles" below). The day it answers is the one the
// statement-for-statement lookup finds there.

struct SessionDayMemo::State {
    // session_day_from_open by the open date's day number, direct-mapped: the
    // days one lookup reads -- a date and its neighbours, a month of trading
    // dates -- never share a slot.
    static constexpr std::size_t kDaySlots = SessionDayMemo::kDayCapacity;
    // The local civil day of the last few whole seconds a zoned calendar was
    // asked about.
    static constexpr std::size_t kLocalSlots = 8;
    // The last few intervals answered: a run asks for one bar's interval
    // several times (its input and script interval, the next bar's facts,
    // every driver point), and the preflight asks for each bar once more.
    static constexpr std::size_t kIntervalSlots = 8;
    // The last few cycles a zoned calendar's containing-day lookup found the
    // exact way: a day's last interval asks for the next day's open, so a walk
    // reads two cycles in turn at every day's end.
    static constexpr std::size_t kCycleSlots = 2;

    struct DaySlot {
        bool used = false;
        // Whether session_day_from_open answered with a day for `open_day`:
        // `day` reads only then. An answer of none is kept like any other.
        bool present = false;
        int64_t open_day = 0;
        // Its spans' buffer is reserved when the memo binds its calendar and
        // only assigned into after, so the slot owns the same heap whichever
        // day it holds.
        SessionDay day;
    };
    struct LocalSlot {
        bool used = false;
        bool resolved = false;
        int64_t seconds = 0;
        int64_t local_day = 0;
    };
    // An interval is decided by the instant and each timeframe's unit and
    // count (the literal does not enter it).
    struct IntervalSlot {
        bool used = false;
        int64_t ms = 0;
        TimeframeUnit script_unit = TimeframeUnit::Minute;
        int script_count = 0;
        TimeframeUnit input_unit = TimeframeUnit::Minute;
        int input_count = 0;
        std::optional<NativeInterval> interval;
    };

    bool valid = false;
    bool utc = false;
    FixedGridLeads leads{};
    std::array<DaySlot, kDaySlots> days{};
    SessionDay scratch_day;
    std::array<LocalSlot, kLocalSlots> locals{};
    std::size_t next_local = 0;
    std::array<IntervalSlot, kIntervalSlots> intervals{};
    std::size_t next_interval = 0;
    // Intervals resolved rather than answered from `intervals`.
    std::uint64_t interval_resolutions = 0;
    // Times libc's local time was read for this calendar.
    std::uint64_t libc_local_reads = 0;
    // Session days resolved rather than answered from `days`.
    std::uint64_t day_resolutions = 0;

    // The zone's own transitions, for cycle_certificate: a constant offset
    // (UTC, a fixed offset), or the transition instants of the TZif file libc
    // reads for the zone, together with libc's own reading on each side of
    // every transition a certificate has needed. Read on first use.
    enum class ZoneKind : std::uint8_t { Unread, Constant, Table, Unsupported };
    struct ZoneReading {
        bool read = false;
        bool ok = false;
        std::int32_t offset_before = 0;
        std::int32_t offset_after = 0;
        bool dst_before = false;
        bool dst_after = false;
    };
    ZoneKind zone_kind = ZoneKind::Unread;
    std::vector<std::int64_t> zone_at;
    std::vector<ZoneReading> zone_readings;
    // Instants (seconds) at or after it follow the file's POSIX footer rule,
    // which the table does not list; INT64_MAX when that rule is one offset.
    std::int64_t zone_covered_until = 0;

    // A cycle [origin_ms, next_origin_ms) the exact containing-day lookup
    // found holding an instant, by its open date's day number, and what the
    // zone answered when cycle_certificate's question was put for that
    // instant. Certified: every lookup of every instant of the cycle is that
    // day, so a later instant in it is answered from the day alone, with no
    // local date read. Refused: its instants are read the exact way, and the
    // zone is not asked about it again while the entry is kept -- one
    // instant's refusal stands for the whole cycle, which only ever costs the
    // short cut. Values only: the day is read from `days` every time, so no
    // address is kept here. A UTC calendar notes none: its local date is
    // integer arithmetic, and it is read exactly as before.
    enum class CycleKind : std::uint8_t { None, Certified, Refused };
    struct CycleSlot {
        CycleKind kind = CycleKind::None;
        int64_t open_day = 0;
        int64_t origin_ms = 0;
        int64_t next_origin_ms = 0;
    };
    std::array<CycleSlot, kCycleSlots> cycles{};
    std::size_t next_cycle = 0;
};

namespace {

using MemoState = SessionDayMemo::State;

// epoch_to_stamp_local's zoned branch, for a zone already known not to be UTC.
bool epoch_to_stamp_zoned(int64_t ms, const std::string& tz, CivilStamp& out) {
    int64_t secs = ms / 1000;
    if (ms < 0 && ms % 1000 != 0) --secs;
    const time_t t = static_cast<time_t>(secs);
    if (static_cast<int64_t>(t) != secs) return false;
    std::tm loc{};
    {
        tz_util::ScopedTimezone guard(tz);
        if (localtime_r(&t, &loc) == nullptr) return false;
    }
    out.year = loc.tm_year + 1900;
    out.month = loc.tm_mon + 1;
    out.day = loc.tm_mday;
    out.hour = loc.tm_hour;
    out.minute = loc.tm_min;
    out.second = loc.tm_sec;
    return true;
}

// The day number of the civil date local_stamp(cal.timezone(), ms) reads.
// UTC's is gmtime_r's date as integer arithmetic; a zone's is localtime_r's,
// asked once per whole second and kept for the last kLocalSlots seconds.
bool memo_local_day(const SessionCalendar& cal, int64_t ms, MemoState& m, int64_t& out) {
    int64_t secs = ms / 1000;
    if (ms < 0 && ms % 1000 != 0) --secs;
    if (m.utc) {
        const time_t t = static_cast<time_t>(secs);
        if (static_cast<int64_t>(t) != secs) return false;
        out = floor_div(secs, 86400);
        return true;
    }
    for (const MemoState::LocalSlot& slot : m.locals) {
        if (slot.used && slot.seconds == secs) {
            out = slot.local_day;
            return slot.resolved;
        }
    }
    CivilStamp c{};
    ++m.libc_local_reads;
    const bool resolved = epoch_to_stamp_zoned(ms, cal.timezone(), c);
    const int64_t day = resolved ? days_from_civil(c.year, static_cast<unsigned>(c.month),
                                                   static_cast<unsigned>(c.day))
                                 : 0;
    MemoState::LocalSlot& slot = m.locals[m.next_local];
    m.next_local = (m.next_local + 1) % MemoState::kLocalSlots;
    slot.used = true;
    slot.resolved = resolved;
    slot.seconds = secs;
    slot.local_day = day;
    out = day;
    return resolved;
}

const SessionDay* memo_session_day_from_open(const SessionCalendar& cal,
                                             int64_t open_day,
                                             MemoState& m) {
    MemoState::DaySlot& slot =
        m.days[static_cast<std::uint64_t>(open_day) % MemoState::kDaySlots];
    if (!slot.used || slot.open_day != open_day) {
        // Resolved before the slot is touched, and the slot is a miss while it
        // is rewritten, so a throw leaves no half-written day behind.
        const bool present = resolve_day_from_open(cal, civil_from_days(open_day), m.scratch_day);
        ++m.day_resolutions;
        slot.used = false;
        slot.present = present;
        if (present) {
            std::swap(slot.day, m.scratch_day);
        } else {
            slot.day.spans.clear();
        }
        slot.open_day = open_day;
        slot.used = true;
    }
    return slot.present ? &slot.day : nullptr;
}

const SessionDay* memo_session_day_with_trading(const SessionCalendar& cal,
                                                const CivilDate& trading,
                                                MemoState& m) {
    const int64_t trading_day = days_from_civil(trading.year,
                                                static_cast<unsigned>(trading.month),
                                                static_cast<unsigned>(trading.day));
    for (int off : {0, -1, 1, -2, 2}) {
        const SessionDay* d = memo_session_day_from_open(cal, trading_day + off, m);
        if (d && same_civil_date(d->nominal_date, trading)) return d;
    }
    return nullptr;
}

// The certified cycle kept that holds `ms` (State::CycleSlot), or null. A zone
// found not to read its table (ZoneKind::Unsupported) certifies nothing more,
// and what it certified before is not used either.
const MemoState::CycleSlot* memo_certified_cycle(const MemoState& m, int64_t ms) {
    if (m.zone_kind == MemoState::ZoneKind::Unsupported) return nullptr;
    for (const MemoState::CycleSlot& cycle : m.cycles) {
        if (cycle.kind == MemoState::CycleKind::Certified && cycle.origin_ms <= ms
            && ms < cycle.next_origin_ms) {
            return &cycle;
        }
    }
    return nullptr;
}

// Notes the cycle an exact containing-day lookup found holding `ms`, with the
// zone's answer for it. Defined with the certified cycles below, whose
// question it asks; it reads no session day and never throws.
void memo_note_cycle(const SessionCalendar& cal, MemoState& m, int64_t ms, int64_t open_day,
                     int64_t origin_ms, int64_t next_origin_ms) noexcept;

// Also sets *open_day, when asked, to the day number of the day's open date.
const SessionDay* memo_session_day_containing(const SessionCalendar& cal,
                                              int64_t ms,
                                              MemoState& m,
                                              int64_t* open_day = nullptr) {
    if (!m.valid) return nullptr;
    // An instant of a certified cycle is that cycle's day: no local date is
    // read and no other open date is tried. The day comes from its slot like
    // any other, resolved again if the slot was taken since, and the exact
    // lookup below answers if it does not hold `ms`.
    if (const MemoState::CycleSlot* cycle = memo_certified_cycle(m, ms)) {
        const int64_t certified_day = cycle->open_day;
        const SessionDay* day = memo_session_day_from_open(cal, certified_day, m);
        if (day && day->origin_ms <= ms && ms < day->next_origin_ms) {
            if (open_day) *open_day = certified_day;
            return day;
        }
    }
    int64_t local_day = 0;
    if (!memo_local_day(cal, ms, m, local_day)) return nullptr;
    const int64_t candidates[3] = {local_day, local_day - 1, local_day + 1};
    for (int64_t candidate : candidates) {
        const SessionDay* day = memo_session_day_from_open(cal, candidate, m);
        if (!day) continue;
        if (day->origin_ms <= ms && ms < day->next_origin_ms) {
            if (open_day) *open_day = candidate;
            // After the answer is complete, and touching no day slot: `day`
            // stays good.
            memo_note_cycle(cal, m, ms, candidate, day->origin_ms, day->next_origin_ms);
            return day;
        }
    }
    if (open_day) *open_day = local_day;
    return memo_session_day_from_open(cal, local_day, m);
}

std::optional<PeriodCore> memo_calendar_core(const SessionCalendar& cal,
                                             TimeframeUnit unit,
                                             int count,
                                             int64_t ms,
                                             MemoState& m) {
    const SessionDay* day = memo_session_day_containing(cal, ms, m);
    if (!day) return std::nullopt;
    const CivilDate trading_date = day->trading_date;
    const int64_t trading_days = days_from_civil(trading_date.year,
                                                 static_cast<unsigned>(trading_date.month),
                                                 static_cast<unsigned>(trading_date.day));
    int64_t key = 0;
    int64_t next_key = 0;
    CivilDate first_trading;
    CivilDate next_trading;
    if (unit == TimeframeUnit::Day) {
        const auto bounds = calendar_day_bounds(trading_date, trading_days, count);
        key = bounds.first;
        next_key = bounds.second;
        first_trading = civil_from_days(key);
        next_trading = civil_from_days(next_key);
    } else if (unit == TimeframeUnit::Week) {
        const int dow_mon0 = (weekday_sun0(trading_date) + 6) % 7;
        const int64_t monday_days = trading_days - dow_mon0;
        const int64_t week_i = floor_div(monday_days - kWeekZeroMondayDays, 7);
        key = floor_div(week_i, count) * count;
        next_key = key + count;
        first_trading = civil_from_days(kWeekZeroMondayDays + key * 7);
        next_trading = civil_from_days(kWeekZeroMondayDays + next_key * 7);
    } else if (unit == TimeframeUnit::Month) {
        const int64_t month_i =
            static_cast<int64_t>(trading_date.year) * 12 + (trading_date.month - 1);
        key = floor_div(month_i, count) * count;
        next_key = key + count;
        int y = static_cast<int>(floor_div(key, 12));
        int mo = static_cast<int>(key - static_cast<int64_t>(y) * 12) + 1;
        first_trading = CivilDate{y, mo, 1};
        int ny = static_cast<int>(floor_div(next_key, 12));
        int nm = static_cast<int>(next_key - static_cast<int64_t>(ny) * 12) + 1;
        next_trading = CivilDate{ny, nm, 1};
    } else {
        return std::nullopt;
    }
    if (masks_window_opens(cal) && extends_past_midnight(cal)) {
        first_trading = first_nominal_date(cal, first_trading);
        next_trading = first_nominal_date(cal, next_trading);
    }
    const SessionDay* first = memo_session_day_with_trading(cal, first_trading, m);
    const bool has_first = first != nullptr;
    const int64_t first_origin = has_first ? first->origin_ms : 0;
    const SessionDay* nxt = memo_session_day_with_trading(cal, next_trading, m);
    if (!has_first || !nxt) return std::nullopt;
    const int64_t next_origin = nxt->origin_ms;
    int64_t last = first_origin;
    int64_t eligible = first_origin;
    bool any = false;
    bool found_eligible = false;
    const int64_t first_ord = days_from_civil(first_trading.year,
                                              static_cast<unsigned>(first_trading.month),
                                              static_cast<unsigned>(first_trading.day));
    const int64_t next_ord = days_from_civil(next_trading.year,
                                             static_cast<unsigned>(next_trading.month),
                                             static_cast<unsigned>(next_trading.day));
    for (int64_t ord = first_ord; ord < next_ord; ++ord) {
        const CivilDate td = civil_from_days(ord);
        const SessionDay* d = memo_session_day_with_trading(cal, td, m);
        if (!d) continue;
        for (const EpochSpan& s : d->spans) {
            if (s.end_ms > s.start_ms) {
                if (!found_eligible) {
                    eligible = s.start_ms;
                    found_eligible = true;
                }
                break;
            }
        }
        if (found_eligible) break;
    }
    for (int64_t ord = next_ord - 1; ord >= first_ord; --ord) {
        const CivilDate td = civil_from_days(ord);
        const SessionDay* d = memo_session_day_with_trading(cal, td, m);
        if (!d) continue;
        if (d->last_traded_ms > d->origin_ms) {
            last = d->last_traded_ms;
            any = true;
            break;
        }
    }
    PeriodCore core;
    core.open_ms = first_origin;
    core.eligible_open_ms = found_eligible ? eligible : first_origin;
    core.last_traded_close_ms = any ? last : first_origin;
    core.next_period_open_ms = next_origin;
    return core;
}

std::optional<PeriodCore> memo_fixed_core(const SessionCalendar& cal,
                                          const Timeframe& tf,
                                          int64_t ms,
                                          MemoState& m) {
    int64_t bucket = 0;
    if (!tf.valid() || !mul_ok(tf.count(), unit_ms(tf.unit()), bucket) || bucket <= 0) {
        return std::nullopt;
    }
    const SessionDay* day = memo_session_day_containing(cal, ms, m);
    if (!day) return std::nullopt;
    return fixed_stamp_cell(cal, *day, ms, bucket, m.leads, [&](const CivilDate& date) {
        return memo_session_day_from_open(cal, days_from_civil(date.year, date.month, date.day), m);
    });
}

std::optional<PeriodCore> memo_core_containing(const SessionCalendar& cal,
                                               const Timeframe& tf,
                                               int64_t ms,
                                               MemoState& m) {
    if (!m.valid || !tf.valid()) return std::nullopt;
    if (tf.is_fixed()) return memo_fixed_core(cal, tf, ms, m);
    return memo_calendar_core(cal, tf.unit(), tf.count(), ms, m);
}

std::optional<int64_t> memo_next_span_start_at_or_after(const SessionCalendar& cal,
                                                        int64_t after,
                                                        MemoState& m) {
    int64_t open_day = 0;
    if (!memo_session_day_containing(cal, after, m, &open_day)) return std::nullopt;
    for (int i = 0; i <= 800; ++i) {
        const SessionDay* d = memo_session_day_from_open(cal, open_day + i, m);
        if (!d) return std::nullopt;
        for (const EpochSpan& s : d->spans) {
            if (s.end_ms <= after) continue;
            if (s.start_ms >= after) return s.start_ms;
            return after;
        }
    }
    return std::nullopt;
}

std::optional<int64_t> memo_first_tradable_open(const SessionCalendar& cal,
                                                const Timeframe& tf,
                                                int64_t at_or_after,
                                                MemoState& m) {
    if (tf.is_fixed()) {
        return memo_next_span_start_at_or_after(cal, at_or_after, m);
    }
    auto core = memo_core_containing(cal, tf, at_or_after, m);
    if (!core) return std::nullopt;
    int64_t t = at_or_after;
    for (int i = 0; i < 800; ++i) {
        auto n = memo_core_containing(cal, tf, t, m);
        if (!n) return std::nullopt;
        if (n->open_ms >= at_or_after && n->last_traded_close_ms > n->open_ms) {
            return n->eligible_open_ms >= at_or_after ? n->eligible_open_ms : n->open_ms;
        }
        if (n->next_period_open_ms <= t) return std::nullopt;
        t = n->next_period_open_ms;
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Certified session-day cycles (the certified zoned-calendar lookup)
// ---------------------------------------------------------------------------
//
// cycle_certificate says of the session day holding an instant whether its
// whole cycle [origin, next origin) reads its facts from that day alone. It
// is certified when the zone's offset around the cycle is known transition
// by transition and every transition there is small and far from the next:
//
//   * the zone is UTC or one fixed offset, or -- under glibc or macOS, whose
//     mktime the argument below reads -- a TZif file whose table covers the
//     reach below: libc converts an instant with the table itself, so its
//     offset changes exactly at the listed instants and nowhere else between
//     them, and libc's own reading on both sides of each listed instant (and
//     their agreement from one to the next) is what the conditions test;
//   * within kCertifiedReachSeconds of the cycle (plus the spacing), every
//     transition that changes the offset or the daylight-saving flag moves
//     the offset by at most kCertifiedStepSeconds, between offsets at most
//     kCertifiedOffsetSeconds from UT; none is a backward move that keeps the
//     flag; and no two are within kCertifiedSpacingSeconds of each other.
//
// The zone is asked first, over the reach of every cycle within two days of
// the instant, and a day is resolved only where it holds; a cycle there spans
// a day and at most a step, so the one holding the instant is among them. An
// instant it refuses is read the exact way, with nothing asked on its behalf.
//
// Then a civil time within the reach resolves (resolve_stamp) to the first
// instant the local wall clock reaches it, whatever was resolved before:
//
//   * read once by the wall clock, mktime finds that instant from any start,
//     the transitions around it being days apart;
//   * read twice (a backward move, which flips the flag), mktime asked for
//     each flag finds the reading with it -- glibc, landing on the other
//     reading, probes a week (601200 s) at a time for an instant with the
//     flag asked and resolves with that instant's offset, and the spacing
//     puts the first such probe in the period on that side of the move;
//     macOS's mktime keeps no state -- and resolve_stamp keeps the earlier;
//   * never read (a forward move), the search over 14 hours either side of
//     it finds the move itself, which the offset bound keeps inside that span.
//
// Hence every origin within the reach is the first reach of its civil origin,
// and origins one day apart strictly increase, so those cycles tile. Before
// an instant of the cycle first reaches the next civil origin its wall clock
// is below it, and a step back costs at most three hours, so its local date
// is the cycle's open date, the one before or the one after. Those are
// exactly the candidates memo_session_day_containing tries, and only this day
// holds the instant. A day four or more days away cannot hold it either: a
// resolved origin lies within 26 hours of its civil origin read as UT (the
// largest offset TZif admits, or the search's 14-hour span), and 72 hours
// minus two 26-hour margins still leaves them apart. Every lookup of every
// instant of the cycle is therefore this day, and the reach's resolutions do
// not depend on the order they are made in.
//
// The containing-day lookup takes the same certificate for itself. When the
// exact lookup of a zoned calendar finds the day holding an instant, it puts
// cycle_certificate's question for that instant (memo_note_cycle) and keeps
// the cycle with the answer. An instant of a cycle kept as certified is then
// answered with that day at once: the exact lookup would find that day and no
// other, and what it would have resolved on the way -- the instant's local
// date, a neighbouring open date -- moves no resolution within the reach.
// Asking the zone resolves no session day, and a failure to read its table is
// a refusal, so a lookup returns what it did before and throws nothing new.

constexpr int64_t kSecondsPerDay = 86400;
constexpr int64_t kCertifiedStepSeconds = 3 * 3600;
// first_representable_at_or_after's span either side of a civil time.
constexpr int64_t kCertifiedOffsetSeconds = 14 * 3600;
// More than glibc's week-long probe plus a step.
constexpr int64_t kCertifiedSpacingSeconds = 8 * kSecondsPerDay;
constexpr int64_t kCertifiedReachSeconds = 22 * kSecondsPerDay;
// RFC 8536's bounds on a local time type's UT offset.
constexpr int64_t kTzifOffsetMin = -89999;
constexpr int64_t kTzifOffsetMax = 93599;

std::uint32_t tzif_u32(const unsigned char* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16)
        | (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

std::int64_t tzif_i64(const unsigned char* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return static_cast<std::int64_t>(v);
}

struct TzifCounts {
    std::uint32_t isut = 0, isstd = 0, leap = 0, time = 0, type = 0, chars = 0;
};

bool tzif_header(const std::string& b, std::size_t at, char& version, TzifCounts& c) {
    if (at > b.size() || b.size() - at < 44) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(b.data()) + at;
    if (std::memcmp(p, "TZif", 4) != 0) return false;
    version = static_cast<char>(p[4]);
    c.isut = tzif_u32(p + 20);
    c.isstd = tzif_u32(p + 24);
    c.leap = tzif_u32(p + 28);
    c.time = tzif_u32(p + 32);
    c.type = tzif_u32(p + 36);
    c.chars = tzif_u32(p + 40);
    return c.time <= 65536 && c.type <= 256 && c.chars <= 65536 && c.leap <= 65536
        && c.isstd <= 256 && c.isut <= 256;
}

// A POSIX TZ string naming one offset and no daylight-saving rule.
bool posix_single_offset(std::string_view s) {
    std::size_t p = 0;
    return posix_consume_name(s, p) && posix_consume_offset(s, p) && p == s.size();
}

// The 64-bit table of a version 2+ TZif file (RFC 8536): its transition
// instants, ascending, and whether instants after the last one keep one
// offset (an empty footer, or a footer with no daylight-saving rule). false
// for anything else this reader does not take: version 1 only, leap seconds,
// malformed counts or indices.
bool parse_tzif(const std::string& b, std::vector<std::int64_t>& at, bool& constant_tail) {
    char v1 = 0;
    TzifCounts c1;
    if (!tzif_header(b, 0, v1, c1) || v1 < '2') return false;
    const std::size_t v1_data = static_cast<std::size_t>(c1.time) * 5
        + static_cast<std::size_t>(c1.type) * 6 + c1.chars
        + static_cast<std::size_t>(c1.leap) * 8 + c1.isstd + c1.isut;
    const std::size_t h2 = 44 + v1_data;
    char v2 = 0;
    TzifCounts c;
    if (!tzif_header(b, h2, v2, c) || v2 < '2') return false;
    if (c.leap != 0 || c.type == 0) return false;
    if ((c.isstd != 0 && c.isstd != c.type) || (c.isut != 0 && c.isut != c.type)) return false;
    const std::size_t p = h2 + 44;
    const std::size_t data = static_cast<std::size_t>(c.time) * 9
        + static_cast<std::size_t>(c.type) * 6 + c.chars + c.isstd + c.isut;
    if (b.size() - p < data + 1) return false;
    const auto* u = reinterpret_cast<const unsigned char*>(b.data());
    std::vector<std::int64_t> times;
    times.reserve(c.time);
    for (std::uint32_t i = 0; i < c.time; ++i) {
        const std::int64_t t = tzif_i64(u + p + 8 * static_cast<std::size_t>(i));
        if (!times.empty() && t <= times.back()) return false;
        times.push_back(t);
    }
    const std::size_t idx = p + 8 * static_cast<std::size_t>(c.time);
    for (std::uint32_t i = 0; i < c.time; ++i) {
        if (u[idx + i] >= c.type) return false;
    }
    const std::size_t types = idx + c.time;
    for (std::uint32_t i = 0; i < c.type; ++i) {
        const auto utoff = static_cast<std::int32_t>(tzif_u32(u + types + 6 * static_cast<std::size_t>(i)));
        if (utoff < kTzifOffsetMin || utoff > kTzifOffsetMax) return false;
        if (u[types + 6 * static_cast<std::size_t>(i) + 4] > 1) return false;
    }
    const std::size_t f = p + data;
    if (b[f] != '\n') return false;
    const std::size_t end = b.find('\n', f + 1);
    if (end == std::string::npos) return false;
    const std::string_view footer(b.data() + f + 1, end - f - 1);
    constant_tail = footer.empty() || posix_single_offset(footer);
    at = std::move(times);
    return true;
}

// libc's local reading of one whole second in the calendar's zone: its UT
// offset and daylight-saving flag.
bool zone_libc_reading(const std::string& tz, std::int64_t secs, std::int32_t& offset, bool& dst,
                       MemoState& m) {
    const time_t t = static_cast<time_t>(secs);
    if (static_cast<std::int64_t>(t) != secs) return false;
    std::tm loc{};
    ++m.libc_local_reads;
    {
        tz_util::ScopedTimezone guard(tz);
        if (localtime_r(&t, &loc) == nullptr) return false;
    }
    if (loc.tm_sec > 59 || loc.tm_mon < 0 || loc.tm_mon > 11 || loc.tm_mday < 1) return false;
    const std::int64_t local = days_from_civil(loc.tm_year + 1900, static_cast<unsigned>(loc.tm_mon + 1),
                                               static_cast<unsigned>(loc.tm_mday)) * kSecondsPerDay
        + static_cast<std::int64_t>(loc.tm_hour) * 3600 + static_cast<std::int64_t>(loc.tm_min) * 60
        + loc.tm_sec;
    const std::int64_t off = local - secs;
    if (off < kTzifOffsetMin || off > kTzifOffsetMax) return false;
    offset = static_cast<std::int32_t>(off);
    dst = loc.tm_isdst > 0;
    return true;
}

void zone_load(const SessionCalendar& cal, MemoState& m) {
    if (m.zone_kind != MemoState::ZoneKind::Unread) return;
    m.zone_kind = MemoState::ZoneKind::Unsupported;
    if (m.utc) {
        m.zone_kind = MemoState::ZoneKind::Constant;
        return;
    }
    const TzClass cls = timezone_classify(cal.timezone());
    if (cls.kind == TzClass::Offset) {
        m.zone_kind = MemoState::ZoneKind::Constant;
        return;
    }
    if (cls.kind != TzClass::Tzfile) return;
#if !defined(__GLIBC__) && !defined(__APPLE__)
    // The resolution argument above rests on these two libcs' mktime.
    return;
#endif
    const auto path = tz_file_actual_path(cls.tzfile_name);
    if (!path) return;
    std::string bytes;
    if (!tz_read_resource(*path, bytes)) return;
    std::vector<std::int64_t> at;
    bool constant_tail = false;
    if (!parse_tzif(bytes, at, constant_tail)) return;
    m.zone_covered_until = constant_tail ? std::numeric_limits<std::int64_t>::max()
        : (at.empty() ? std::numeric_limits<std::int64_t>::min() : at.back());
    m.zone_readings.assign(at.size(), MemoState::ZoneReading{});
    m.zone_at = std::move(at);
    m.zone_kind = MemoState::ZoneKind::Table;
}

const MemoState::ZoneReading& zone_reading_at(const SessionCalendar& cal, MemoState& m,
                                              std::size_t i) {
    MemoState::ZoneReading& r = m.zone_readings[i];
    if (!r.read) {
        r.read = true;
        const std::int64_t t = m.zone_at[i];
        r.ok = t > std::numeric_limits<std::int64_t>::min()
            && zone_libc_reading(cal.timezone(), t - 1, r.offset_before, r.dst_before, m)
            && zone_libc_reading(cal.timezone(), t, r.offset_after, r.dst_after, m);
    }
    return r;
}

// The conditions above over [lo, hi] (seconds), widened by the spacing.
bool zone_window_certified(const SessionCalendar& cal, MemoState& m, std::int64_t lo, std::int64_t hi) {
    zone_load(cal, m);
    if (m.zone_kind == MemoState::ZoneKind::Constant) return true;
    if (m.zone_kind != MemoState::ZoneKind::Table) return false;
    if (m.zone_covered_until != std::numeric_limits<std::int64_t>::max()
        && (m.zone_covered_until < std::numeric_limits<std::int64_t>::min() + kCertifiedSpacingSeconds
            || hi >= m.zone_covered_until - kCertifiedSpacingSeconds)) {
        return false;
    }
    const auto& at = m.zone_at;
    const std::size_t b = static_cast<std::size_t>(
        std::lower_bound(at.begin(), at.end(), lo - kCertifiedSpacingSeconds) - at.begin());
    const std::size_t e = static_cast<std::size_t>(
        std::upper_bound(at.begin(), at.end(), hi + kCertifiedSpacingSeconds) - at.begin());
    // The readings of the transitions in the window and of one on each side
    // of it: each interval between two listed instants must read one offset.
    const std::size_t cb = b > 0 ? b - 1 : 0;
    const std::size_t ce = e < at.size() ? e + 1 : e;
    for (std::size_t i = cb; i < ce; ++i) {
        if (!zone_reading_at(cal, m, i).ok) return false;
    }
    for (std::size_t i = cb; i + 1 < ce; ++i) {
        const auto& left = m.zone_readings[i];
        const auto& right = m.zone_readings[i + 1];
        if (left.offset_after != right.offset_before || left.dst_after != right.dst_before) {
            // libc does not read this table: never certify from it.
            m.zone_kind = MemoState::ZoneKind::Unsupported;
            return false;
        }
    }
    std::int64_t last = std::numeric_limits<std::int64_t>::min();
    for (std::size_t i = b; i < e; ++i) {
        const auto& r = m.zone_readings[i];
        const std::int64_t step = static_cast<std::int64_t>(r.offset_after) - r.offset_before;
        // A listed instant that changes neither reading (a new abbreviation).
        if (step == 0 && r.dst_before == r.dst_after) continue;
        if (step > kCertifiedStepSeconds || step < -kCertifiedStepSeconds) return false;
        if (r.offset_before > kCertifiedOffsetSeconds || r.offset_before < -kCertifiedOffsetSeconds
            || r.offset_after > kCertifiedOffsetSeconds || r.offset_after < -kCertifiedOffsetSeconds) {
            return false;
        }
        if (step < 0 && r.dst_before == r.dst_after) return false;
        if (last != std::numeric_limits<std::int64_t>::min()
            && at[i] - last < kCertifiedSpacingSeconds) {
            return false;
        }
        last = at[i];
    }
    return true;
}

// cycle_certificate's question of the zone for `ms`: the conditions above over
// the reach of every cycle within two days of it. Where it holds, the cycle
// holding `ms` is one of them (it spans a day and at most a step).
bool zone_certifies_cycle_at(const SessionCalendar& cal, MemoState& m, int64_t ms) {
    const int64_t seconds = floor_div(ms, kMsPerSecond);
    const int64_t reach = kCertifiedReachSeconds + 2 * kSecondsPerDay;
    return zone_window_certified(cal, m, seconds - reach, seconds + reach);
}

void memo_note_cycle(const SessionCalendar& cal, MemoState& m, int64_t ms, int64_t open_day,
                     int64_t origin_ms, int64_t next_origin_ms) noexcept {
    // UTC reads no local date: there is nothing to save, and nothing is asked.
    if (m.utc) return;
    for (const MemoState::CycleSlot& cycle : m.cycles) {
        if (cycle.kind != MemoState::CycleKind::None && cycle.open_day == open_day
            && cycle.origin_ms == origin_ms && cycle.next_origin_ms == next_origin_ms) {
            // Asked already: certified or refused, the answer stands.
            return;
        }
    }
    bool certified = false;
    try {
        certified = zone_certifies_cycle_at(cal, m, ms);
    } catch (...) {
        // Reading the zone's table allocates. The lookup has its answer and
        // does not fail for a short cut it can do without: refused.
        certified = false;
    }
    MemoState::CycleSlot& slot = m.cycles[m.next_cycle];
    m.next_cycle = (m.next_cycle + 1) % MemoState::kCycleSlots;
    slot.kind = certified ? MemoState::CycleKind::Certified : MemoState::CycleKind::Refused;
    slot.open_day = open_day;
    slot.origin_ms = origin_ms;
    slot.next_origin_ms = next_origin_ms;
}

}  // namespace

SessionDayMemo::SessionDayMemo() noexcept = default;
SessionDayMemo::~SessionDayMemo() = default;

SessionDayMemo::SessionDayMemo(SessionDayMemo&& other) noexcept
    : calendar_(other.calendar_), state_(std::move(other.state_)) {
    other.calendar_ = nullptr;
}

SessionDayMemo& SessionDayMemo::operator=(SessionDayMemo&& other) noexcept {
    if (this == &other) return *this;
    calendar_ = other.calendar_;
    state_ = std::move(other.state_);
    other.calendar_ = nullptr;
    return *this;
}

void SessionDayMemo::reset() noexcept {
    state_.reset();
    calendar_ = nullptr;
}

std::uint64_t SessionDayMemo::interval_resolutions() const noexcept {
    return state_ ? state_->interval_resolutions : 0;
}

std::uint64_t SessionDayMemo::libc_local_reads() const noexcept {
    return state_ ? state_->libc_local_reads : 0;
}

std::uint64_t SessionDayMemo::day_resolutions() const noexcept {
    return state_ ? state_->day_resolutions : 0;
}

std::size_t SessionDayMemo::retained_days() const noexcept {
    std::size_t held = 0;
    if (state_) {
        for (const auto& slot : state_->days) {
            if (slot.used) ++held;
        }
    }
    return held;
}

std::size_t SessionDayMemo::retained_span_capacity() const noexcept {
    std::size_t capacity = 0;
    if (state_) {
        for (const auto& slot : state_->days) capacity += slot.day.spans.capacity();
    }
    return capacity;
}

// The loop in session_day_from_open pushes at most one span per declared
// window for each civil date n in {-1, 0, 1} from the open date, or the one
// span of an all-day calendar; merge_spans and the resolution that follows it
// keep or drop spans and never add one.
std::size_t session_day_span_bound(const SessionCalendar& calendar) noexcept {
    if (!calendar.valid()) return 0;
    return calendar.all_day() ? std::size_t{1} : 3 * calendar.windows().size();
}

SessionDayMemo::State& SessionDayMemo::state(const SessionCalendar& calendar) {
    if (state_ && calendar_ == &calendar && state_->leads.stamp_ms ==
            ::pineforge::internal::declared_stamp_lead(calendar.literal()) * kMsPerMinute)
        return *state_;
    return bind(calendar);
}

SessionDayMemo::State& SessionDayMemo::bind(const SessionCalendar& calendar) {
    auto fresh = std::make_unique<State>();
    fresh->valid = calendar.valid();
    fresh->utc = is_utc_zone(calendar.timezone());
    fresh->leads = fixed_grid_leads(calendar);
    // Every day slot's span buffer, now and for good (State::DaySlot): what
    // the memo owns is the same after its first lookup as after its millionth.
    const std::size_t spans = session_day_span_bound(calendar);
    for (auto& slot : fresh->days) slot.day.spans.reserve(spans);
    fresh->scratch_day.spans.reserve(spans);
    state_ = std::move(fresh);
    calendar_ = &calendar;
    return *state_;
}

namespace {

std::optional<NativeInterval> memo_interval_containing(const SessionCalendar& calendar,
                                                       const Timeframe& script_tf,
                                                       const Timeframe& input_tf,
                                                       int64_t ms,
                                                       MemoState& m) {
    if (!m.valid || !script_tf.valid() || !input_tf.valid()) return std::nullopt;
    auto core = memo_core_containing(calendar, script_tf, ms, m);
    if (!core) return std::nullopt;
    auto next_in = memo_first_tradable_open(calendar, input_tf, core->last_traded_close_ms, m);
    if (!next_in) return std::nullopt;
    NativeInterval iv;
    iv.open_ms = core->open_ms;
    iv.eligible_open_ms = core->eligible_open_ms;
    iv.last_traded_close_ms = core->last_traded_close_ms;
    iv.next_period_open_ms = core->next_period_open_ms;
    iv.next_input_open_ms = *next_in;
    return iv;
}

}  // namespace

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms,
                                                  SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    if (!m.valid || !script_tf.valid() || !input_tf.valid()) return std::nullopt;
    // Newest first: a repeated question is almost always one of the last two.
    for (std::size_t k = 1; k <= MemoState::kIntervalSlots; ++k) {
        const MemoState::IntervalSlot& slot =
            m.intervals[(m.next_interval + MemoState::kIntervalSlots - k)
                        % MemoState::kIntervalSlots];
        if (slot.used && slot.ms == ms && slot.script_unit == script_tf.unit()
            && slot.script_count == script_tf.count() && slot.input_unit == input_tf.unit()
            && slot.input_count == input_tf.count()) {
            return slot.interval;
        }
    }
    ++m.interval_resolutions;
    auto interval = memo_interval_containing(calendar, script_tf, input_tf, ms, m);
    MemoState::IntervalSlot& slot = m.intervals[m.next_interval];
    m.next_interval = (m.next_interval + 1) % MemoState::kIntervalSlots;
    slot.used = true;
    slot.ms = ms;
    slot.script_unit = script_tf.unit();
    slot.script_count = script_tf.count();
    slot.input_unit = input_tf.unit();
    slot.input_count = input_tf.count();
    slot.interval = interval;
    return interval;
}

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& tf,
                                                  int64_t ms,
                                                  SessionDayMemo& memo) {
    return interval_containing(calendar, tf, tf, ms, memo);
}

std::optional<NativeSessionDay> session_day_at(const SessionCalendar& calendar,
                                               int64_t ms,
                                               SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    if (!m.valid) return std::nullopt;
    const SessionDay* day = memo_session_day_containing(calendar, ms, m);
    if (!day) return std::nullopt;
    NativeSessionDay out;
    out.origin_ms = day->origin_ms;
    out.next_origin_ms = day->next_origin_ms;
    out.ordinal = days_from_civil(day->trading_date.year,
                                  static_cast<unsigned>(day->trading_date.month),
                                  static_cast<unsigned>(day->trading_date.day));
    out.spans.reserve(day->spans.size());
    for (const EpochSpan& span : day->spans) out.spans.emplace_back(span.start_ms, span.end_ms);
    return out;
}

bool in_session(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    if (!m.valid) return false;
    const SessionDay* day = memo_session_day_containing(calendar, ms, m);
    if (!day) return false;
    return ms_in_spans(day->spans, ms);
}

bool utc_calendar(const SessionCalendar& calendar, SessionDayMemo& memo) {
    return memo.state(calendar).utc;
}

std::optional<CycleCertificate> cycle_certificate(const SessionCalendar& calendar,
                                                  int64_t ms,
                                                  SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    if (!m.valid) return std::nullopt;
    // The certificate reader can shift a stamp but uses a single grid.
    // A grid lead or a window grid needs the interval reader instead.
    if (m.leads.grid_ms != 0 || m.leads.window_grid) return std::nullopt;
    // The zone first, over the reach of every cycle within two days of `ms`:
    // where it holds, the cycle holding `ms` is one of them (it spans a day
    // and at most a step). Nothing is resolved for an instant it refuses.
    if (!zone_certifies_cycle_at(calendar, m, ms)) return std::nullopt;
    const SessionDay* day = memo_session_day_containing(calendar, ms, m);
    if (!day || ms < day->origin_ms || ms >= day->next_origin_ms) return std::nullopt;
    CycleCertificate out;
    out.origin_ms = day->origin_ms;
    out.next_origin_ms = day->next_origin_ms;
    out.ordinal = days_from_civil(day->trading_date.year,
                                  static_cast<unsigned>(day->trading_date.month),
                                  static_cast<unsigned>(day->trading_date.day));
    out.stamp_lead_ms = day->origin_ms - day->stamp_ms;
    // One translation must describe both ends for the certified fast path.
    if (out.stamp_lead_ms != day->next_origin_ms - day->next_stamp_ms) return std::nullopt;
    out.spans.reserve(day->spans.size());
    for (const EpochSpan& span : day->spans) out.spans.emplace_back(span.start_ms, span.end_ms);
    return out;
}

int64_t fixed_bucket_ms(const Timeframe& tf) {
    int64_t bucket = 0;
    if (!tf.valid() || !mul_ok(tf.count(), unit_ms(tf.unit()), bucket) || bucket <= 0) return 0;
    return bucket;
}

ClippedDayEdges clipped_day_edges(const SessionCalendar& calendar, const Timeframe& tf,
                                  int64_t chart_open, SessionDayMemo& memo) {
    auto& m = memo.state(calendar);
    const bool window_mask = masks_window_opens(calendar);
    if (!m.valid || (!window_mask && m.leads.grid_ms == 0)) return {};
    const int64_t width = fixed_bucket_ms(tf);
    if (width <= 0 || (!window_mask && m.leads.grid_ms % width == 0)) return {};

    const auto* day = memo_session_day_containing(calendar, chart_open, m);
    if (!day || day->spans.empty()) return {};
    ClippedDayEdges edges;
    if (window_mask) {
        // Separate cycles can belong to one trading date. Keep the last
        // bar of the earlier cycle and the first of the later one.
        edges.opens = chart_open == day->spans.front().start_ms
            && !day_allowed(calendar, add_days(day->nominal_date, -1));
        edges.closes = chart_open >= day->spans.back().start_ms && chart_open < day->last_traded_ms
            && day->last_traded_ms - chart_open <= width && !day_allowed(calendar, day->nominal_date);
    }
    if (m.leads.grid_ms % width == 0 || day->spans.front().start_ms != day->origin_ms) return edges;
    const auto opening = fixed_day_core(calendar, *day, day->origin_ms, width, m.leads);
    if (!opening || opening->open_ms != day->origin_ms) return edges;
    const auto next = opening->next_period_open_ms;
    // Only adjacent eligible chart opens share an edge. A lunch break in
    // its own empty grid cell does not end or restart the trading day.
    if (next <= opening->open_ms || next - opening->open_ms >= width ||
        next >= day->last_traded_ms || (chart_open != opening->open_ms && chart_open != next))
        return edges;
    const auto following = fixed_day_core(calendar, *day, next, width, m.leads);
    if (!following || following->eligible_open_ms != next || following->last_traded_close_ms <= next)
        return edges;
    // The clipped bar's nominal width reaches into the next cell. That
    // cell also opens the day; if it is the closing cell, both close it.
    return {edges.opens || chart_open == next,
            edges.closes || (chart_open == opening->open_ms && following->last_traded_close_ms == day->last_traded_ms)};
}

}  // inline namespace native_calendar_v2
}  // namespace pineforge::native_calendar
