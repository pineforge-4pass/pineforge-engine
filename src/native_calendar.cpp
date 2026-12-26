#include <pineforge/native_calendar.hpp>
#include <pineforge/detail/diagnostic_input.hpp>
#include <pineforge/run_failure.hpp>

#include "canonical_json.hpp"
#include "engine_internal.hpp"
#include "memory_plan.hpp"
#include "native_calendar_memo.hpp"
#include "native_feed_period.hpp"
#include "runtime_ambient.hpp"
#include "session_grid_policy.hpp"
#include "timezone.hpp"
#include "trading_day.hpp"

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
#include <map>
#include <new>
#include <sys/stat.h>
#include <system_error>
#include <tuple>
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
    std::vector<EpochSpan> spans;
    // The hours of a date that has its own (OwnDates), else null. `moved` says
    // that such a date sets an edge of this day.
    const SessionCalendar* own = nullptr;
    bool moved = false;
    // The day as the list has it, where its parts meet (ListedDay), else null.
    std::shared_ptr<const internal::TradingDay> meets;
};

struct PeriodCore {
    int64_t open_ms = 0;
    int64_t eligible_open_ms = 0;
    int64_t last_traded_close_ms = 0;
    int64_t next_period_open_ms = 0;
    int64_t first_date = 0;  // a week's Monday or a month's first, in epoch days

    // A period can start on a closed day. Only its first traded span counts.
    bool opens_at_or_after(int64_t instant) const {
        return eligible_open_ms >= instant && last_traded_close_ms > eligible_open_ms;
    }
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

bool day_allowed(const SessionCalendar& cal, const CivilDate& trading_date) {
    const int day_of_week_sun1 = weekday_sun0(trading_date) + 1;
    return (cal.day_mask() & static_cast<std::uint8_t>(1u << day_of_week_sun1)) != 0;
}

// Touching or overlapping declarations can spell a single continuous
// session. A separate part starts after an uncovered minute inside the cycle.
bool opens_after_break(const SessionCalendar& cal, const SessionWindow& w) {
    const int before = (w.start_minutes() + 1439) % 1440;
    const auto covers = [before](const SessionWindow& other) {
        const bool after_open = before >= other.start_minutes();
        const bool before_close = before < other.end_minutes();
        return other.full_day() || (other.wraps() ? after_open || before_close : after_open && before_close);
    };
    return w.start_minutes() != cal.origin_minutes()
        && std::none_of(cal.windows().begin(), cal.windows().end(), covers);
}

bool has_window_break(const SessionCalendar& cal) {
    return std::any_of(cal.windows().begin(), cal.windows().end(),
                       [&](const SessionWindow& w) { return opens_after_break(cal, w); });
}

}  // namespace

// Named days, or a comma between two sessions, choose the days on which a
// window opens. Hours joined by U that name no days are one trading day: its
// date decides, so Sunday evening trades as Monday and Friday evening is shut.
// Split by a comma, both evenings trade as Monday (opens_both_evenings), also
// where a U behind the comma joins the bars of the two sessions.
bool masks_window_opens(const SessionCalendar& cal) {
    if (cal.day_mask() == 0xFE || !has_window_break(cal)) return false;
    return cal.declared_days() || cal.literal().find(',') != std::string::npos;
}

bool opens_both_evenings(const SessionCalendar& cal) {
    const auto& windows = cal.windows();
    if (windows.size() < 2 || cal.dated() || cal.declared_days() || !masks_window_opens(cal)) return false;
    return std::any_of(windows.begin(), windows.end(),
        [&](const SessionWindow& w) { return w.start_minutes() < cal.origin_minutes(); });
}

bool fills_the_day(const SessionCalendar& cal) {
    return cal.every_schedule([](const SessionCalendar& hours) {
        return !hours.windows().empty() && session_grid_policy::regular_end(hours) == 1440
            && !has_window_break(hours);
    });
}

namespace {

// What a run says of single dates beside a calendar. The dates with hours of their own are
// ascending. By hours of one entry such a date has the session day that these give it, but opens,
// trades and closes by its own. Hours of several entries ask the list of trading days
// (trading_day.hpp), which reads the same rows out of `symbol`.
struct OwnDates {
    // No window opens more days before its date.
    static constexpr int64_t most_days_back = 31;

    struct Row {
        int64_t date = 0;
        // The open date of its session day, and of the first session day that
        // ends with its opening.
        int64_t home = 0, from = 0;
        int64_t opens = 0;  // minutes since 1970 on the exchange clock
        std::shared_ptr<const SessionCalendar> calendar;  // one for all rows with its text
        const SessionCalendar& hours() const noexcept { return calendar->on_day(date); }
        // Hours that open with an evening take a night carried on to the date.
        // Others say that it has none.
        bool takes_nights() const noexcept { return opens < date * 1440; }
    };
    std::vector<Row> rows;
    bool beside = false;  // the usual hours trade beside them
    std::string text;     // of hours with several entries (ListedDates::text)
    std::shared_ptr<const SymInfo> symbol;  // none before somebody has told anything
    const SessionDates* trading_days = nullptr;

    static std::vector<Row> read(const SessionCalendar& calendar, const SessionCorrections& dates);

    // The first row whose session day opens on `open_day` or later.
    std::vector<Row>::const_iterator since(int64_t open_day) const {
        return std::lower_bound(rows.begin(), rows.end(), open_day,
                                [](const Row& row, int64_t day) { return row.home < day; });
    }
    // The first row from `first` through `last`.
    const Row* within(int64_t first, int64_t last) const {
        const auto row = std::lower_bound(rows.begin(), rows.end(), first,
                                          [](const Row& r, int64_t date) { return r.date < date; });
        return row != rows.end() && row->date <= last ? &*row : nullptr;
    }
    bool lists(int64_t date) const { return within(date, date) != nullptr; }
};

// Every nominal date after the previous allowed date rolls into this
// boundary or beyond it. The same inverse applies to both ends of D/W/M.
// Each date is read from the schedule in force on it, and a date without one
// allows nothing. With no allowed date in a year the boundary stays, and so
// does one with hours of its own that take no night.
CivilDate first_nominal_date(const SessionCalendar& cal, const CivilDate& boundary, const OwnDates* own) {
    const auto target = days_from_civil(boundary.year, boundary.month, boundary.day);
    if (const auto* row = own ? own->within(target, target) : nullptr; row && !row->takes_nights()) return boundary;
    CivilDate first = boundary;
    for (int step = 0; step < 366; ++step) {
        const CivilDate before = add_days(first, -1);
        const auto date = days_from_civil(before.year, before.month, before.day);
        if (day_allowed(cal.on_day(date), before) || (own && own->lists(date))) return first;
        first = before;
    }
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
    end_cm = start_cm + session_grid_policy::window_minutes(w);
    return end_cm > start_cm;
}

std::optional<int64_t> resolve_civil_minutes(const std::string& tz, int64_t cm) {
    // Keep the calendar's civil date bounds. Resolve each endpoint with
    // the offset in force at that minute on the symbol's clock.
    if (cm < native_civil_days(1, 1, 1) * 1440
        || cm >= native_civil_days(10000, 1, 1) * 1440) return std::nullopt;
    return wall_minute_ms(cm, tz);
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
    return resolve_civil_minutes(cal.timezone(), civil_minutes(open_date, cal.origin_minutes()));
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

// The part of session_day_from_open that asks libc: the cycle's two origins,
// and each civil span of `civil_union` rewritten in place as the instants it
// resolves to (a span that does not resolve is left empty). False when the
// cycle has no positive length.
bool resolve_session_day_instants(const SessionCalendar& cal, const CivilDate& open_date,
                                  int64_t& cycle_start, int64_t& cycle_end,
                                  std::vector<EpochSpan>& civil_union) {
    const auto start = origin_on(cal, open_date);
    const auto end = origin_on(cal, add_days(open_date, 1));
    if (!start || !end || *end <= *start) return false;
    cycle_start = *start;
    cycle_end = *end;
    for (EpochSpan& civ : civil_union) {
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

int64_t day_number(const CivilDate& date) { return civil_minutes(date, 0) / 1440; }
}  // namespace

// Reads the entries of a calendar by trading date.
struct ListedDates {
    static bool lists(const SessionCalendar& hours, int64_t date) {
        return hours.valid() && day_allowed(hours, civil_from_days(date));
    }

    // An entry repeats weekly, so a week shows every date it lists. After a
    // week without one, only another dated part can list the next.
    static std::optional<int64_t> from(const SessionCalendar& calendar, int64_t date) {
        for (const auto& part : calendar.parts_) {
            if (date >= part.until) continue;
            for (const auto end = std::min(part.until, date + 7); date < end; ++date)
                if (lists(calendar.on_day(date), date)) return date;
            date = part.until;
        }
        return std::nullopt;
    }

    static std::optional<int64_t> before(const SessionCalendar& calendar, int64_t date) {
        for (std::size_t i = calendar.parts_.size(); i-- > 0;) {
            const auto since = i ? calendar.parts_[i - 1].until : kInt64Min;
            if (date <= since) continue;
            for (const auto end = std::max(since, date - 7); date > end;) {
                --date;
                if (lists(calendar.on_day(date), date)) return date;
            }
            date = since;
        }
        return std::nullopt;
    }

    // Whether somebody has opened these hours on every day of the week (without_day_mask). Their
    // literal still says the days that they had. A text that names all seven days says the same.
    static bool on_any_day(const SessionCalendar& calendar) {
        const auto all_seven = [](const SessionCalendar& hours) { return hours.declared_days() == 0xFE; };
        return calendar.dated() && calendar.every_schedule(all_seven);
    }

    // The text by which the list of trading days knows these hours. Opened on every day, the first
    // entry of a time holds for each date of it.
    static const std::string& text(const SessionCalendar& calendar) {
        if (!on_any_day(calendar)) return calendar.literal();
        thread_local std::string all;
        all.clear();
        const SessionCalendar* hours = nullptr;
        for (std::size_t i = 0; i < calendar.parts_.size(); ++i) {
            const auto until = calendar.parts_[i].until;
            if (!hours) hours = calendar.parts_[i].schedule.get();
            if (i + 1 < calendar.parts_.size() && calendar.parts_[i + 1].until == until) continue;
            if (hours) {
                const auto& entry = hours->literal();
                all += hours->all_day() ? "24x7" : entry.substr(0, entry.find(':')) + ":1234567";
            }
            hours = nullptr;
            if (until == kInt64Max) break;
            const auto date = native_civil_date(until);
            all += '#' + std::to_string(date.year * 10000 + date.month * 100 + date.day) + '/';
        }
        return all;
    }

    // The same hours with a day for each date: every entry keeps its own ones, and the first one of a time has those,
    // too, that none of them names.
    static std::string with_each_date(const SessionCalendar& calendar) {
        std::string all;
        const auto& parts = calendar.parts_;
        for (auto part = parts.begin(); part != parts.end();) {
            const auto until = part->until;
            const auto end = std::find_if(part, parts.end(), [until](const auto& one) { return one.until != until; });
            unsigned named = 0;
            for (auto one = part; one != end; ++one)
                if (one->schedule) named |= one->schedule->trading_days();
            for (const char* between = ""; part != end; ++part) {
                if (!part->schedule) continue;
                const auto& entry = part->schedule->literal();
                const auto days = part->schedule->trading_days() | (*between ? 0U : ~named);
                all += between;
                all += part->schedule->all_day() ? "24x7" : entry.substr(0, entry.find(':')) + ':';
                for (unsigned day = 1; day <= 7 && !part->schedule->all_day(); ++day)
                    if (days & (1U << day)) all += static_cast<char>('0' + day);
                between = "|";
            }
            if (until == kInt64Max) break;
            const auto date = native_civil_date(until);
            all += '#' + std::to_string(date.year * 10000 + date.month * 100 + date.day) + '/';
        }
        return all;
    }

    // The entry that has a date there.
    static const SessionCalendar& on_each_date(const SessionCalendar& calendar, int64_t date) {
        const auto& own = calendar.on_day(date);
        const auto part = std::find_if(calendar.parts_.begin(), calendar.parts_.end(),
                                       [date](const auto& one) { return one.schedule && date < one.until; });
        return own.valid() || part == calendar.parts_.end() ? own : *part->schedule;
    }

    // Whether the calendar lists dates behind its last named one, too.
    static bool go_on(const SessionCalendar& calendar) {
        int64_t last = 0;
        for (const auto& part : calendar.parts_)
            if (part.until != kInt64Max) last = part.until;
        return from(calendar, last).has_value();
    }

    // Copies of a parsed calendar share its schedules, and no two parses do.
    // A calendar with several entries has at least one that could be read.
    static const std::shared_ptr<const SessionCalendar>& identity(const SessionCalendar& calendar) {
        return std::find_if(calendar.parts_.begin(), calendar.parts_.end(),
                            [](const auto& part) { return part.schedule != nullptr; })->schedule;
    }
};

std::optional<int64_t> named_date_from(const SessionCalendar& calendar, int64_t date) {
    return ListedDates::from(calendar, date);
}

std::optional<int64_t> named_date_before(const SessionCalendar& calendar, int64_t date) {
    return ListedDates::before(calendar, date);
}

namespace {

// The symbol out of which the list of trading days reads the hours that single dates have of their
// own. It keeps the days of a symbol by the place of that one in memory. So none gives its place to
// another one as long as a run lasts.
std::shared_ptr<const SymInfo> symbol_told(const SessionCalendar& calendar, const SessionCorrections& dates) {
    thread_local std::uint64_t generation = 0;
    thread_local std::vector<std::shared_ptr<const SymInfo>> told;
    const auto now = tz_util::ZoneRestoreScope::calendar_generation();
    if (now != generation) told.clear();
    generation = now;
    const auto& text = ListedDates::text(calendar);
    for (const auto& symbol : told)
        if (symbol->session == text && symbol->timezone == calendar.timezone()
            && symbol->session_corrections == dates) return symbol;
    auto symbol = std::make_shared<SymInfo>();
    symbol->timezone = calendar.timezone();
    symbol->session = text;
    symbol->session_corrections = dates;
    if (now) told.push_back(symbol);
    return symbol;
}

// Puts in force what a run says of single dates, for a question to the list of trading days. Where
// nobody has said anything the text of the hours alone answers, whatever is in force outside. The
// calendar asks for the day that has opened by a moment and has no row there. The list would take the
// moment for one if nobody showed it any rows, so it gets none here.
internal::TradingCalendarScope told_by(const OwnDates* own) {
    static const internal::RowsOfRun no_rows;
    return {nullptr, own ? own->trading_days : nullptr, own ? own->symbol.get() : nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr, false, nullptr, &no_rows};
}

const std::string& text_of(const SessionCalendar& calendar, const OwnDates* own) {
    return own ? own->text : ListedDates::text(calendar);
}

// The first trading day from `date` on.
std::optional<internal::TradingDay> trading_day_from(const SessionCalendar& calendar, int64_t date,
                                                     const OwnDates* own) {
    const auto told = told_by(own);
    return internal::trading_day_behind(date - 1, calendar.timezone(), text_of(calendar, own),
                                        internal::AskedFor::bars);
}

int64_t local_minute(const SessionCalendar& calendar, int64_t ms);

// Where each window of the hours lies on its own date, a date without a day opens by the clock all the same, when the
// last one did that they name: a Saturday, or a day off. So it is by hours of one entry. A row on it shows that it
// trades. When the clock opens a date, in minutes since 1970.
int64_t clock_opening(const SessionCalendar& calendar, int64_t date) {
    return date * 1440 + ListedDates::on_each_date(calendar, date).origin_minutes();
}
// The date that has opened last by `ms`, behind the trading day `last` and ahead of the `next` one.
int64_t date_by_clock(const SessionCalendar& calendar, int64_t last, int64_t next, int64_t ms) {
    const auto minute = local_minute(calendar, ms), today = floor_div(minute, 1440);
    return std::max(last, std::min(next - 1, today - (minute < clock_opening(calendar, today))));
}
// Where a date is over: with the opening of the next one, whether that has a day or not.
int64_t over_at(const SessionCalendar& calendar, int64_t date, const std::optional<internal::TradingDay>& next) {
    const auto opens = next ? next->opens : kInt64Max;
    if (!each_within_one_date(calendar) || (next && next->date <= date + 1)) return opens;
    return std::min(opens, wall_minute_ms(clock_opening(calendar, date + 1), calendar.timezone()));
}

// The date of the trading day that has opened last by then, or a later one that has none. None before the first one.
std::optional<int64_t> listed_date_at(const SessionCalendar& calendar, int64_t ms, const OwnDates* own) {
    std::optional<internal::TradingDay> day;
    {
        const auto told = told_by(own);
        day = internal::trading_day_at(ms, calendar.timezone(), text_of(calendar, own), internal::AskedFor::bars);
    }
    if (!day) return std::nullopt;
    if (!each_within_one_date(calendar) || date_by_clock(calendar, day->date, kInt64Max, ms) == day->date)
        return day->date;
    const auto next = trading_day_from(calendar, day->date + 1, own);
    return date_by_clock(calendar, day->date, next ? next->date : kInt64Max, ms);
}

// Whether the hours themselves name this date. Any other one, such as a Saturday, trades only if somebody says so.
bool hours_name(const SessionCalendar& calendar, int64_t date, const OwnDates* own = nullptr) {
    return internal::named_by_hours(date, calendar.timezone(), text_of(calendar, own));
}

// An instant in minutes since 1970 on the exchange's clock.
int64_t local_minute(const SessionCalendar& calendar, int64_t ms) {
    std::tm local{};
    decompose_ms_local(ms, calendar.timezone(), local);
    return native_civil_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday) * 1440
        + local.tm_hour * 60 + local.tm_min;
}

// Whether two parts of the day trade at one time of the clock.
bool parts_meet(const internal::TradingDay& day) {
    const auto holds = [](const auto& part, const auto& other) {
        const int64_t ahead = other.from - part.from, whole_day = 24 * kMsPerHour;
        return ahead - floor_div(ahead, whole_day) * whole_day < part.late_until - part.from;
    };
    for (auto part = day.parts.begin(); part != day.parts.end(); ++part)
        for (auto behind = part + 1; behind != day.parts.end(); ++behind)
            if (holds(*part, *behind) || holds(*behind, *part)) return true;
    return false;
}

// The piece of such a day that has opened last by `ms`.
std::optional<DayPiece> piece_of(const internal::TradingDay& day, int64_t ms) {
    const auto* part = day.parts.begin();
    const auto* const end = day.parts.end();
    while (part + 1 != end && part[1].from <= ms) ++part;
    const auto alone = [end](const auto* at) {
        return at == end || at->begins == internal::TradingDay::Part::Begins::anew;
    };
    if (!alone(part) || !alone(part + 1)) return std::nullopt;
    return DayPiece{part->from, part->counted_from, part->to, part->late_until,
                    part + 1 != end ? part[1].from : kInt64Max, part == day.parts.begin()};
}

std::shared_ptr<const internal::TradingDay> kept_if_parts_meet(const internal::TradingDay& day) {
    return parts_meet(day) ? std::make_shared<const internal::TradingDay>(day) : nullptr;
}

ListedDay listed_day(const SessionCalendar& calendar, const internal::TradingDay& day) {
    return {&calendar.on_day(day.date), day.date, local_minute(calendar, day.opens),
            local_minute(calendar, day.closes), parts_meet(day)};
}

}  // namespace

std::optional<DayPiece> piece_at(const SessionCalendar& calendar, const ListedDay& day, int64_t ms) {
    if (!day.parts_meet) return std::nullopt;
    const auto by_text = told_by(nullptr);
    const auto found = internal::trading_day_of(day.date, calendar.timezone(), ListedDates::text(calendar));
    return found ? piece_of(*found, ms) : std::nullopt;
}

std::optional<DayPiece> piece_in_force(int64_t ms, const std::string& tz, const std::string& hours) {
    const auto day = internal::trading_day_at(ms, tz, hours);
    return day && parts_meet(*day) ? piece_of(*day, ms) : std::nullopt;
}

// The last few answers about the days of several entries. One of them `holds` for more than what was asked, and nearly
// every bar asks the same again. Only a run has one zone database and a bound on what it keeps.
template <class Answer, class Holds, class Find>
static Answer kept_day(const SessionCalendar& calendar, const Holds& holds, const Find& find) {
    struct Kept {
        std::uint64_t generation = 0;
        std::shared_ptr<const SessionCalendar> calendar;
        Answer answer;
    };
    thread_local std::array<Kept, 8> kept;
    thread_local std::size_t next = 0;
    const auto generation = tz_util::ZoneRestoreScope::calendar_generation();
    if (!generation) return find();
    const auto& identity = ListedDates::identity(calendar);
    for (const auto& one : kept)
        if (one.generation == generation && one.calendar == identity && holds(one.answer)) return one.answer;
    const auto answer = find();
    kept[next++ % kept.size()] = {generation, identity, answer};
    return answer;
}

std::optional<ListedDay> listed_from(const SessionCalendar& calendar, int64_t date) {
    struct From {
        int64_t date = 0;
        std::optional<ListedDay> day;
    };
    const auto holds = [date](const From& one) {
        return one.date == date || (one.day && one.date <= date && date <= one.day->date);
    };
    return kept_day<From>(calendar, holds, [&] {
        const auto day = trading_day_from(calendar, date, nullptr);
        return From{date, day ? std::optional(listed_day(calendar, *day)) : std::nullopt};
    }).day;
}

std::optional<ListedDay> listed_before(const SessionCalendar& calendar, int64_t date) {
    const auto by_text = told_by(nullptr);
    const auto day = internal::trading_day_before(date, calendar.timezone(), ListedDates::text(calendar));
    return day ? std::optional(listed_day(calendar, *day)) : std::nullopt;
}

static OpenedDay find_opened_day(const SessionCalendar& calendar, int64_t ms) {
    const auto today = floor_div(local_minute(calendar, ms), 1440);
    std::optional<internal::TradingDay> found;
    {
        const auto by_text = told_by(nullptr);
        found = internal::trading_day_at(ms, calendar.timezone(), ListedDates::text(calendar));
    }
    const auto next = trading_day_from(calendar, found ? found->date + 1 : today, nullptr);
    const auto until = next ? next->opens : kInt64Max;
    if (found) return {listed_day(calendar, *found), found->opens, until};
    static const SessionCalendar closed;
    return {{&closed, today, today * 1440, today * 1440}, kInt64Min, until};
}

// Before the first opening the date is the instant's own.
static bool still_holds(const OpenedDay& day, int64_t ms) {
    return day.from_ms != kInt64Min && day.from_ms <= ms && ms < day.until_ms;
}

OpenedDay opened_day(const SessionCalendar& calendar, int64_t ms) {
    const auto holds = [ms](const OpenedDay& day) { return still_holds(day, ms); };
    return kept_day<OpenedDay>(calendar, holds, [&] { return find_opened_day(calendar, ms); });
}

OpenedDay opened_on_any_date(const SessionCalendar& calendar, int64_t ms) {
    struct OnAnyDate {  // kept beside the answers of opened_day()
        OpenedDay day;
    };
    const auto holds = [ms](const OnAnyDate& one) { return still_holds(one.day, ms); };
    return kept_day<OnAnyDate>(calendar, holds, [&] {
        OnAnyDate one{opened_day(calendar, ms)};
        if (names_each_date(calendar)) return one;
        // Nearly every instant lies in the day of a date that the entries name. That day is the same there, but it ends
        // where the clock opens the next date, whether they name this one or not.
        const auto over = one.day.from_ms == kInt64Min ? ms
            : wall_minute_ms(clock_opening(calendar, one.day.date + 1), calendar.timezone());
        if (ms < over) {
            one.day.until_ms = std::min(one.day.until_ms, over);
            return one;
        }
        one.day = opened_day(hours_on_any_day(calendar, window_calendar_memo(calendar)).calendar, ms);
        one.day.hours = &ListedDates::on_each_date(calendar, one.day.date);  // the memo's own can go before the answer
        return one;
    }).day;
}

std::optional<ListedDay> listed_on_any_date(const SessionCalendar& calendar, int64_t date) {
    if (names_each_date(calendar)) return std::nullopt;
    auto day = listed_from(hours_on_any_day(calendar, window_calendar_memo(calendar)).calendar, date);
    if (!day || day->date != date) return std::nullopt;
    day->hours = &ListedDates::on_each_date(calendar, date);
    return day;
}

std::optional<ListedDay> day_at_hand(const SessionCalendar& calendar, int64_t ms) {
    if (!calendar.dated()) return std::nullopt;
    const auto minute = local_minute(calendar, ms), today = floor_div(minute, 1440);
    for (const auto date : {today, today + 1}) {
        const auto& hours = calendar.on_day(date);
        if (!hours.valid() || hours.declared_days() || hours.windows().size() != 1
            || ListedDates::lists(hours, date)) continue;
        const auto& window = hours.windows().front();
        const int before = extends_past_midnight(hours) ? std::min(-1, window.start_day_offset()) : 0;
        const auto opens = (date + before) * 1440 + window.start_minutes();
        const auto closes = opens + session_grid_policy::window_minutes(window);
        if (opens <= minute && minute < closes)
            return in_session(calendar, ms) ? std::nullopt : std::optional(ListedDay{&hours, date, opens, closes});
    }
    return std::nullopt;
}

namespace {
// A window of a date, up to `end_cm`.
void add_window(const std::string& tz, int64_t start_cm, int64_t minutes, int64_t end_cm,
                std::vector<EpochSpan>& spans) {
    const auto a = resolve_civil_minutes(tz, start_cm);
    const auto b = resolve_civil_minutes(tz, std::min(start_cm + minutes, end_cm));
    if (!a || !b || *b <= *a) return;
    if (spans.size() == CacheDefaults::calendar_span_limit) merge_spans(spans);
    spans.push_back({*a, *b});
}

// Adds the usual hours in the time of a day beside which single dates have their own. They move
// neither its close nor its grid.
void add_usual_hours(const SessionCalendar& calendar, const std::string& text, SessionDay& day) {
    const auto by_text = told_by(nullptr);
    const auto& tz = calendar.timezone();
    for (auto usual = internal::trading_day_at(day.origin_ms, tz, text); usual && usual->opens < day.next_origin_ms;
         usual = internal::trading_day_behind(usual->date, tz, text))
        for (const auto& part : usual->parts)
            day.spans.push_back({std::max(part.from, day.origin_ms), std::min(part.to, day.next_origin_ms)});
    merge_spans(day.spans);
}

// The session day of a date that the list of trading days has. It lasts until the next one opens.
bool resolve_listed_day(const SessionCalendar& calendar, int64_t date, const OwnDates* own, SessionDay& day) {
    std::optional<internal::TradingDay> found;
    {
        const auto told = told_by(own);
        found = internal::trading_day_of(date, calendar.timezone(), text_of(calendar, own), internal::AskedFor::bars);
    }
    const auto next = trading_day_from(calendar, date + 1, own);
    if (!found) {
        // Such a date has no hours, and its bars are taken as they come. A later day can have opened ahead of it.
        const auto opens = wall_minute_ms(clock_opening(calendar, date), calendar.timezone());
        if (!each_within_one_date(calendar) || (next && next->opens <= opens)
            || !ListedDates::before(calendar, date)) return false;
        day.spans.clear();
        day.open_date = day.nominal_date = day.trading_date = civil_from_days(date);
        day.origin_ms = day.last_traded_ms = opens;
        day.next_origin_ms = over_at(calendar, date, next);
        day.own = nullptr;
        day.moved = next && own && own->lists(next->date);
        day.meets = nullptr;
        return true;
    }
    // The usual hours don't say when a date trades that they leave out, such as a Saturday. Within one date the bars of
    // such a one are taken as they come then, as by hours of one entry. With a night in front of it the list says it.
    auto trading = found->parts;
    if (found->by == internal::TradingDay::By::list && !hours_name(calendar, date, own)) {
        trading = {};
        const auto told = told_by(own);
        const auto listed = each_within_one_date(calendar) ? std::nullopt
            : internal::trading_day_of(date, calendar.timezone(), text_of(calendar, own));
        if (listed) trading = listed->parts;
    }
    day.spans.clear();
    for (const auto& part : trading) day.spans.push_back({std::max(part.from, found->opens), part.to});
    merge_spans(day.spans);
    day.open_date = civil_from_days(floor_div(local_minute(calendar, found->opens), 1440));
    day.nominal_date = day.trading_date = civil_from_days(date);
    day.origin_ms = found->opens;
    day.next_origin_ms = over_at(calendar, date, next);
    day.last_traded_ms = last_span_end(day.spans, day.origin_ms);
    const auto* const row = own ? own->within(date, date) : nullptr;
    day.own = row ? &row->hours() : nullptr;
    day.moved = row || (next && own && own->lists(next->date));
    day.meets = kept_if_parts_meet(*found);
    if (own && own->beside && day.moved) add_usual_hours(calendar, own->text, day);
    return true;
}

// A session day is read by its open date, or with several entries by its
// trading date: two listed dates can open on one civil date.
int64_t day_key(const SessionCalendar& cal, const SessionDay& day) {
    return day_number(cal.dated() ? day.trading_date : day.open_date);
}

std::optional<int64_t> next_day_key(const SessionCalendar& cal, int64_t key, const OwnDates* own) {
    if (!cal.dated()) return key + 1;
    const auto day = trading_day_from(cal, key + 1, own);
    return day ? std::optional(day->date) : std::nullopt;
}

bool resolve_day_from_open(const SessionCalendar& cal, const CivilDate& open_date, SessionDay& day) {
    if (!cal.valid()) return false;
    if (cal.dated()) return resolve_listed_day(cal, day_number(open_date), nullptr, day);
    const int64_t cycle_start_cm = civil_minutes(open_date, cal.origin_minutes());
    const int64_t cycle_end_cm = civil_minutes(add_days(open_date, 1), cal.origin_minutes());

    auto& spans = day.spans;
    spans.clear();
    const bool mask_by_window = masks_window_opens(cal);
    const bool both_evenings = opens_both_evenings(cal);
    int64_t nominal_end_cm = cycle_start_cm;
    // Intersect and merge on the original civil-minute grid *before*
    // resolving either endpoint. Repeated/overlapping declarations need
    // no temporary spans. Preserve the small-calendar path.
    constexpr std::size_t limit = CacheDefaults::calendar_span_limit;
    const bool dense = cal.windows().size() > limit / 3;
    std::array<std::uint16_t, 1440> ends;
    if (dense) ends.fill(0);
    if (cal.all_day()) {
        spans.push_back(EpochSpan{cycle_start_cm, cycle_end_cm});
        nominal_end_cm = cycle_end_cm;
    } else {
        for (int n = -1; n <= 1; ++n) {
            const CivilDate inst_date = add_days(open_date, n);
            const bool allowed = !mask_by_window || day_allowed(cal, inst_date);
            const bool evening = both_evenings && day_allowed(cal, add_days(inst_date, 1));
            for (const SessionWindow& w : cal.windows()) {
                int64_t start_cm = 0;
                int64_t end_cm = 0;
                if (!civil_window_instance(w, inst_date, start_cm, end_cm)) continue;
                const int64_t a = std::max(start_cm, cycle_start_cm);
                const int64_t b = std::min(end_cm, cycle_end_cm);
                if (b <= a) continue;
                // The nominal cycle date includes every window; the mask selects traded spans.
                nominal_end_cm = std::max(nominal_end_cm, b);
                if (!allowed && !(evening && w.start_minutes() >= cal.origin_minutes())) continue;
                if (!dense) spans.push_back(EpochSpan{a, b});
                else {
                    auto& end = ends[static_cast<std::size_t>(a - cycle_start_cm)];
                    end = std::max(end, static_cast<std::uint16_t>(b - cycle_start_cm));
                }
            }
        }
        // Windows that name their days can all close before the date they count from.
        nominal_end_cm = std::max(nominal_end_cm, civil_minutes(add_days(open_date, named_date_ahead(cal)), 1));
    }
    if (dense) {
        spans.reserve(limit);
        for (std::size_t i = 0; i < ends.size(); ++i) {
            if (!ends[i]) continue;
            const auto start = cycle_start_cm + static_cast<int64_t>(i);
            const auto end = cycle_start_cm + ends[i];
            if (spans.empty() || spans.back().end_ms < start)
                spans.push_back({start, end});
            else
                spans.back().end_ms = std::max(spans.back().end_ms, end);
        }
    } else {
        merge_spans(spans);
    }
    CivilDate trading = open_date;
    if (nominal_end_cm > cycle_start_cm) {
        trading = civil_from_days(floor_div(nominal_end_cm - 1, 1440));
    }

    int64_t cycle_start = 0;
    int64_t cycle_end = 0;
    // A zoned calendar holds its zone for the whole day: at most one switch of
    // the process TZ before the first conversion and one restore after the
    // last (made by the thread's ZoneRestoreScope where one is open), whatever
    // the number of conversions between them. A UTC calendar takes no guard.
    const bool zoned = !is_utc_zone(cal.timezone());
    bool cycle_found = false;
    if (zoned) {
        const tz_util::ScopedTimezone day_zone(cal.timezone());
        cycle_found = resolve_session_day_instants(cal, open_date, cycle_start, cycle_end,
                                                   spans);
    }
    if (!zoned) {
        cycle_found = resolve_session_day_instants(cal, open_date, cycle_start, cycle_end,
                                                   spans);
    }
    if (!cycle_found) return false;
    merge_spans(spans);

    day.open_date = open_date;
    day.origin_ms = cycle_start;
    day.next_origin_ms = cycle_end;
    day.nominal_date = trading;
    if (!mask_by_window && !day_allowed(cal, trading)) spans.clear();
    else if (extends_past_midnight(cal)) {
        while (!day_allowed(cal, trading)) trading = add_days(trading, 1);
    }
    day.trading_date = trading;
    day.last_traded_ms = last_span_end(spans, day.origin_ms);
    return true;
}

// Read as the hours of a corrected date are read everywhere (hours_of_date). A row
// that can't be read, or that names other days than its date, leaves the calendar's
// hours in force, and the first of two rows for one date counts.
std::vector<OwnDates::Row> OwnDates::read(const SessionCalendar& calendar, const SessionCorrections& dates) {
    std::map<int64_t, const std::string*> texts;
    for (const auto& [key, text] : dates)
        texts.try_emplace(native_civil_days(key / 10000, key / 100 % 100, key % 100), &text);

    const int64_t origin = calendar.origin_minutes();
    // The civil days from a session day's open date to its nominal date.
    const int64_t ahead = extends_past_midnight(calendar) ? std::max(1, named_date_ahead(calendar)) : 0;
    std::map<std::string_view, std::shared_ptr<const SessionCalendar>> calendars;
    std::vector<Row> found;
    found.reserve(texts.size());
    for (const auto& [date, text] : texts) {
        const auto& named = hours_of_date(*text, date);
        auto& parsed = calendars[named];
        if (!parsed) {
            auto read = parse_session(named, calendar.timezone(), as_written);
            if (!read) continue;
            parsed = std::make_shared<const SessionCalendar>(std::move(*read));
        }
        const auto& hours = parsed->on_day(date);
        if (!hours.valid() || ((hours.declared_days() || hours.windows().size() > 1)
                               && !day_allowed(hours, civil_from_days(date)))) continue;
        std::optional<int64_t> opens;
        if (hours.all_day()) opens = date * 1440;
        const int night = night_from(hours);
        for (const auto& w : hours.windows()) {
            const int day = opening_day(w.start_day_offset(), w.start_minutes(), night);
            const int64_t start = (date + day) * 1440 + w.start_minutes();
            if (day >= -most_days_back) opens = std::min(start, opens.value_or(start));
        }
        const int64_t home = date - ahead;
        // Hours that open with the next day leave this one nothing.
        if (!opens || *opens >= (home + 1) * 1440 + origin) continue;
        found.push_back({date, home, std::min(home - 1, floor_div(*opens - origin, 1440)), *opens, parsed});
    }
    return found;
}

// Gives the session day of `open_day` its part of the dates with hours of their
// own. Such a date begins with its first window and lasts until the next day
// opens; a day before it lasts until then.
void take_own_hours(const SessionCalendar& cal, const OwnDates& own, int64_t open_day, SessionDay& day) {
    const auto& tz = cal.timezone();
    auto row = own.since(open_day);
    const auto* mine = row != own.rows.end() && row->home == open_day ? &*row++ : nullptr;
    auto end = day.next_origin_ms;
    for (; row != own.rows.end() && row->home <= open_day + 1 + OwnDates::most_days_back; ++row) {
        // While the next date waits for a late opening of its own, a later one can open.
        const auto opens = row->from <= open_day + 1 ? resolve_civil_minutes(tz, row->opens) : std::nullopt;
        if (!opens || (row->from > open_day && end <= *opens)) continue;
        end = row->home == open_day + 1 ? *opens : std::min(end, *opens);
        day.moved = true;
    }

    const int64_t nominal = day_number(day.nominal_date), trading = day_number(day.trading_date);
    if (const auto opens = mine ? resolve_civil_minutes(tz, mine->opens) : std::nullopt) {
        day.own = &mine->hours();
        day.moved = true;
        day.open_date = civil_from_days(floor_div(mine->opens, 1440));
        day.trading_date = civil_from_days(mine->date);
        day.origin_ms = *opens;
        day.spans.clear();
        if (day.own->all_day()) add_window(tz, mine->opens, 1440, kInt64Max, day.spans);
        const int night = night_from(*day.own);
        for (const auto& w : day.own->windows()) {
            const int opens_on = opening_day(w.start_day_offset(), w.start_minutes(), night);
            if (opens_on < -OwnDates::most_days_back) continue;
            add_window(tz, (mine->date + opens_on) * 1440 + w.start_minutes(),
                       session_grid_policy::window_minutes(w), kInt64Max, day.spans);
        }
        const auto told = told_by(&own);
        if (const auto found = internal::trading_day_of(mine->date, tz, own.text)) day.meets = kept_if_parts_meet(*found);
    } else if (const auto* next = nominal < trading ? own.within(nominal, trading) : nullptr) {
        // The night is carried on to such a date. Without a night of its own,
        // that date leaves the time to the one before.
        auto date = next->date;
        if (!next->takes_nights()) {
            day.spans.clear();
            date = nominal;
            do --date;
            while (!day_allowed(cal, civil_from_days(date)) && !own.lists(date));
        }
        day.trading_date = civil_from_days(date);
    }
    // A day whose time a later date takes as a whole stays, without any length.
    day.origin_ms = std::min(day.origin_ms, end);
    day.next_origin_ms = end;
    for (auto& span : day.spans) span.end_ms = std::min(span.end_ms, end);
    merge_spans(day.spans);
    day.last_traded_ms = last_span_end(day.spans, day.origin_ms);
    if (!own.beside || !day.moved) return;

    // The usual hours in this day's time. They move neither its close nor its grid.
    SessionDay usual;
    for (auto date = std::min(open_day, day_number(day.open_date)) - 1;
         resolve_day_from_open(cal, civil_from_days(date), usual) && usual.origin_ms < end; ++date)
        for (const auto& span : usual.spans)
            day.spans.push_back({std::max(span.start_ms, day.origin_ms), std::min(span.end_ms, end)});
    merge_spans(day.spans);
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
// by side, one such set each, and a thread holds a fixed number of sets
// (kIntervalDaySets): a set that enough others were asked for after goes,
// and its text is parsed again when it is next asked for.
// forget_interval_days releases all the calling thread's sets. An
// evaluator's registration does that, so a run that registers and feeds its
// evaluators on one thread starts with none of an earlier run's days.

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
    // The newest instant asked about, and how many times the instant asked
    // about has changed: every question about one instant carries one number.
    bool asked = false;
    int64_t instant = 0;
    std::uint64_t question = 0;
    // Ascending by open day.
    std::vector<KeptSessionDay> days;
    std::size_t resident_bytes() const noexcept {
        std::size_t total = days.capacity() * sizeof(KeptSessionDay);
        for (const auto& entry : days)
            if (entry.day) total += entry.day->spans.capacity() * sizeof(EpochSpan);
        return total;
    }
};

// The set the running memo-free interval lookup reads, and the calendar
// object it was handed: a day is read from the set for that object alone.
struct IntervalDaysReading {
    IntervalDays* kept = nullptr;
    const SessionCalendar* calendar = nullptr;
};

// Sets are asked for in rounds of this many. A thread holds the sets of the
// present round and of the one before it, so at most two rounds of them. The
// cache of session arguments (session_time.cpp) keeps 32 texts, and a text can
// need a calendar in the script's zone and one in UTC: 64 covers them all.
constexpr std::size_t kIntervalDaySets = 64;

// One set per calendar value and zone database root the calling thread's
// memo-free interval lookups have asked about: first the tl_round_sets of the
// present round, then the ones not asked for since the round before it.
thread_local std::vector<std::unique_ptr<IntervalDays>> tl_interval_days;
thread_local std::size_t tl_round_sets = 0;
// The pointee stays put when the vector changes. Only kept_calendar sets
// this hint, so a hit still selects the first set matching its text key. It
// names a set of the present round.
thread_local const IntervalDays* tl_last_calendar = nullptr;
thread_local CalendarUse* active_calendar_use = nullptr;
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
        const auto more = entry.day ? entry.day->spans.capacity() * sizeof(EpochSpan) : 0;
        const auto room = kept->days.capacity() > kept->days.size() ? 0
            : std::max<std::size_t>(1, kept->days.size()) * sizeof(KeptSessionDay);
        if (kept->resident_bytes() + more + room > CacheDefaults::calendar_context_bytes)
            return std::move(entry.day);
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
            || x.wraps() != y.wraps() || x.full_day() != y.full_day()
            || x.separator_before() != y.separator_before()) {
            return false;
        }
    }
    return true;
}

// Takes the set at `at` into the present round. When the round is full a new
// one starts, and the sets nobody asked for during the full one go. A lent
// calendar therefore lasts until more than kIntervalDaySets other sets have
// joined after it was last asked for. A borrower that can ask for that many
// asks for its own again, and a borrow that is stored ends with the round: it
// is good for one calendar_generation only.
IntervalDays& join_round(std::size_t at) noexcept {
    auto& sets = tl_interval_days;
    std::swap(sets[tl_round_sets], sets[at]);
    // A lookup that is running keeps its own set.
    if (tl_round_sets >= kIntervalDaySets && tl_interval_days_reading.kept == nullptr) {
        sets.resize(tl_round_sets + 1);
        std::swap(sets.front(), sets.back());
        tl_round_sets = 0;
        tl_last_calendar = nullptr;
        tz_util::ZoneRestoreScope::forget_calendars();
    }
    return *sets[tl_round_sets++];
}

// The held set that matches, or null. The present round comes first, and only
// a set found after it has to move.
template <class Matches>
IntervalDays* held_interval_days(const Matches& matches) {
    auto& sets = tl_interval_days;
    const std::size_t round = tl_round_sets;
    for (std::size_t i = 0; i < round; ++i)
        if (matches(*sets[i])) return sets[i].get();
    for (std::size_t i = round; i < sets.size(); ++i)
        if (matches(*sets[i])) return &join_round(i);
    return nullptr;
}

// The set of this calendar value under the zone database root in force, made
// when the calling thread holds none.
IntervalDays& interval_days_set(const SessionCalendar& calendar) {
    const auto root = tz_util::ZoneRestoreScope::database_root();
    // A calendar out of a set of the present round is that set's own.
    for (std::size_t i = 0; i < tl_round_sets; ++i)
        if (&tl_interval_days[i]->calendar == &calendar
            && std::string_view(tl_interval_days[i]->zone_root) == root)
            return *tl_interval_days[i];
    IntervalDays* const held = held_interval_days([&](const IntervalDays& set) {
        return std::string_view(set.zone_root) == root
            && same_calendar_value(set.calendar, calendar);
    });
    if (held) return *held;
    auto fresh = std::make_unique<IntervalDays>();
    fresh->calendar = calendar;
    fresh->zone_root.assign(root.data(), root.size());
    tl_interval_days.push_back(std::move(fresh));
    return join_round(tl_interval_days.size() - 1);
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

// A reader returns either an owned day or a pointer into the memo. Do not
// hold a borrowed day across another read, even when it is the same date.
template <class ReadDay>
auto cycle_at(int64_t local_day, int64_t ms, ReadDay read_day, int64_t& open_day) {
    for (int offset : {0, -1, 1}) {
        open_day = local_day + offset;
        auto day = read_day(open_day);
        if (day && day->origin_ms <= ms && ms < day->next_origin_ms) return day;
    }
    open_day = local_day;
    return read_day(open_day);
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
    if (cal.dated()) {
        auto date = opened_day(cal, ms).date;
        if (each_within_one_date(cal) && date_by_clock(cal, date, kInt64Max, ms) != date)
            date = listed_date_at(cal, ms, nullptr).value_or(date);
        return read_session_day_from_open(cal, civil_from_days(date));
    }
    auto loc = local_stamp(cal.timezone(), ms);
    if (!loc) return std::nullopt;
    const int64_t local_day = days_from_civil(loc->year, static_cast<unsigned>(loc->month),
                                              static_cast<unsigned>(loc->day));
    int64_t open_day;
    return cycle_at(local_day, ms, [&](int64_t date) {
        return read_session_day_from_open(cal, civil_from_days(date));
    }, open_day);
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

// The session day with this nominal date. With several entries it is the one
// listed for the date.
template <class ReadDay>
auto day_of_date(const SessionCalendar& cal, int64_t ordinal, const ReadDay& read_day)
    -> decltype(read_day(ordinal)) {
    if (cal.dated()) return read_day(ordinal);
    const CivilDate date = civil_from_days(ordinal);
    for (int offset : {0, -1, 1, -2, 2, -named_date_ahead(cal)}) {
        auto day = read_day(ordinal + offset);
        if (day && same_civil_date(day->nominal_date, date)) return day;
    }
    return {};
}

// The first trading date from `date` on.
std::optional<int64_t> trading_date_from(const SessionCalendar& cal, int64_t date, const OwnDates* own) {
    if (cal.dated()) return next_day_key(cal, date - 1, own);
    while (!day_allowed(cal, civil_from_days(date)) && !(own && own->lists(date))) ++date;
    return date;
}

template <class ReadDay>
std::optional<PeriodCore> calendar_period(const SessionCalendar& cal, TimeframeUnit unit,
                                          int count, CivilDate trading_date, ReadDay read_day,
                                          internal::WeekCount weeks = internal::WeekCount::from_1969,
                                          const OwnDates* own = nullptr) {
    const int64_t trading_days = days_from_civil(trading_date.year,
                                                 static_cast<unsigned>(trading_date.month),
                                                 static_cast<unsigned>(trading_date.day));
    CivilDate first_trading;
    CivilDate next_trading;
    if (unit == TimeframeUnit::Day) {
        const auto bounds = calendar_day_bounds(trading_date, trading_days, count);
        first_trading = civil_from_days(bounds.first);
        next_trading = civil_from_days(bounds.second);
    } else if (unit == TimeframeUnit::Week || unit == TimeframeUnit::Month) {
        if (cal.restarts_periods_each_year()) weeks = internal::WeekCount::each_year;
        const auto dates = internal::joined_period(
            trading_days, unit == TimeframeUnit::Week ? CalendarPeriod::WEEK : CalendarPeriod::MONTH, count, weeks);
        first_trading = civil_from_days(dates.first);
        next_trading = civil_from_days(dates.last + 1);
    } else {
        return std::nullopt;
    }
    const int64_t first_date = day_number(first_trading);
    if (cal.dated() || splits_overnight(cal)) {
        // A period opens with its first trading day, and ends where the first
        // one after it opens. It can begin or end with a date that the entries
        // leave out, if that has a day by the clock.
        const bool by_clock = cal.dated() && each_within_one_date(cal);
        const auto opening = [&](const CivilDate& date) {
            const auto number = day_number(date);
            return by_clock && read_day(number) ? std::optional(number) : trading_date_from(cal, number, own);
        };
        const auto first = opening(first_trading), next = opening(next_trading);
        if (!first || !next) return std::nullopt;
        first_trading = civil_from_days(*first);
        next_trading = civil_from_days(*next);
        if (!cal.dated()) {
            first_trading = first_nominal_date(cal, first_trading, own);
            next_trading = first_nominal_date(cal, next_trading, own);
        }
    }
    const auto nominal_day = [&](int64_t ordinal) { return day_of_date(cal, ordinal, read_day); };
    const int64_t first_ord = days_from_civil(first_trading.year,
                                              static_cast<unsigned>(first_trading.month),
                                              static_cast<unsigned>(first_trading.day));
    const int64_t next_ord = days_from_civil(next_trading.year,
                                             static_cast<unsigned>(next_trading.month),
                                             static_cast<unsigned>(next_trading.day));
    const auto first = nominal_day(first_ord);
    const bool has_first = static_cast<bool>(first);
    const int64_t origin = has_first ? first->origin_ms : 0;
    const auto next = nominal_day(next_ord);
    if (!has_first || !next) return std::nullopt;
    PeriodCore core{origin, origin, origin, next->origin_ms, first_date};
    for (int64_t ord = first_ord; ord < next_ord; ++ord) {
        const auto d = nominal_day(ord);
        if (!d) continue;
        const auto span = std::find_if(d->spans.begin(), d->spans.end(),
            [](const EpochSpan& s) { return s.end_ms > s.start_ms; });
        if (span == d->spans.end()) continue;
        core.eligible_open_ms = span->start_ms;
        break;
    }
    for (int64_t ord = next_ord - 1; ord >= first_ord; --ord) {
        const auto d = nominal_day(ord);
        if (d && d->last_traded_ms > d->origin_ms) {
            core.last_traded_close_ms = d->last_traded_ms;
            break;
        }
    }
    return core;
}

std::optional<PeriodCore> calendar_core(const SessionCalendar& cal, TimeframeUnit unit, int count,
                                        int64_t ms, internal::WeekCount weeks) {
    auto day = session_day_containing(cal, ms);
    if (!day) return std::nullopt;
    return calendar_period(cal, unit, count, day->trading_date, [&](int64_t date) {
        return read_session_day_from_open(cal, civil_from_days(date));
    }, weeks);
}

// Resolve declared minutes on the exchange clock, independently of the
// traded spans. Joined windows may share a cell across a break.
// `until` holds an instant behind `ms`. It comes down to the first one from
// which another group of windows can count the cells.
std::optional<PeriodCore> fixed_day_core(const SessionCalendar& cal, const SessionDay& day, int64_t ms,
                                         int64_t bucket, int64_t* until = nullptr) {
    int64_t start = day.origin_ms, close = day.next_origin_ms, extended = close;
    int64_t restart = day.next_origin_ms;
    // Dates that are listed one by one, in the text or beside it, can be longer
    // than a civil day, and their hours count the cells as marked ones do.
    const bool listed = cal.dated() || day.moved;
    const auto piece = day.meets && bucket <= 24 * kMsPerHour ? piece_of(*day.meets, ms) : std::nullopt;
    const bool marked = piece || (bucket <= 24 * kMsPerHour && (day.own || cal.has_grid_marks()));
    session_grid_policy::HoursCell cell;
    if (piece) {
        // The clock can't tell the parts of this day apart. Each counts its bars from its own opening.
        start = piece->opens;
        close = piece->closes;
        extended = piece->late_until;
        restart = std::min(restart, piece->next);
        const auto unasked = [](int) { return std::optional<int64_t>(); };
        cell = *session_grid_policy::hours_cell(nullptr, {}, piece->counted_from, start, close, extended, ms, bucket,
                                                unasked);
        if (until) *until = std::min(*until, ms < close ? close : ms < extended ? extended : restart);
    } else if (marked) {
        // A date that a list alone names, such as a Saturday, has the hours of the last date before it.
        const auto date = day_number(day.trading_date);
        auto entry = date;
        while (cal.dated() && entry > date - 7 && !cal.on_day(entry).valid()) --entry;
        const auto& active = day.own ? *day.own : cal.on_day(entry);
        auto base = civil_minutes(day.open_date, active.origin_minutes());
        std::tm local{};
        decompose_ms_local(ms, active.timezone(), local);
        const auto now = civil_minutes({local.tm_year + 1900, local.tm_mon + 1, local.tm_mday},
                                       local.tm_hour * 60 + local.tm_min);
        // The grid starts again every civil day, also inside a session day
        // that spans dates without hours.
        const auto days = listed ? floor_div(now - base, 1440) : 0;
        base += days * 1440;
        const int minute = static_cast<int>(now - base);
        const auto group = session_grid_policy::grid_at(active, minute, bucket,
                                                        day.own ? static_cast<int>(days) : -1);
        const auto wall = [&](int offset) {
            return resolve_civil_minutes(active.timezone(), base + offset);
        };
        const auto anchor = wall(group.anchor), first = wall(group.open), last = wall(group.close);
        const auto end = group.extended == group.close ? last : wall(group.extended);
        if (!anchor || !first || !last || !end) return std::nullopt;
        if (group.next != 1440 || listed) {
            const auto next = wall(group.next);
            if (!next) return std::nullopt;
            restart = listed ? std::min(restart, *next) : *next;
        }
        if (until) {
            const auto edge = minute < 0 || minute >= 1440 ? std::nullopt
                : wall(session_grid_policy::grid_until(active, minute));
            *until = edge ? std::min(*until, *edge) : ms;
        }
        start = *first;
        close = *last;
        extended = *end;
        // A day of more than 24 hours closes on the last of these grids.
        if (listed && day.last_traded_ms > start && day.last_traded_ms < close)
            close = extended = day.last_traded_ms;
        const auto hours = session_grid_policy::hours_cell(&active, group, *anchor, start, close, extended, ms,
                                                           bucket, wall);
        if (!hours) return std::nullopt;
        cell = *hours;
    } else {
        const int64_t idx = floor_div(ms - start, bucket);
        int64_t offset = 0;
        if (!mul_ok(idx, bucket, offset) || !add_ok(start, offset, cell.open)) return std::nullopt;
        if (!add_ok(cell.open, bucket, cell.end)) return std::nullopt;
    }
    // A cell that closes its group runs on through the extension. Another one ends where
    // it is cut, at the latest where the grid starts again.
    const int64_t cell_end = marked && cell.closes(close) ? extended : std::min(cell.end, restart);
    const auto traded = overlap_end(day.spans, cell.open, cell_end);
    return PeriodCore{cell.open, first_overlap_open(cell.open, cell_end, day.spans),
                      traded == close && cell_end == extended ? extended : traded, cell_end};
}

std::optional<PeriodCore> fixed_core(const SessionCalendar& cal,
                                     const Timeframe& tf,
                                     int64_t ms) {
    int64_t bucket = 0;
    if (!tf.valid() || !mul_ok(tf.count(), unit_ms(tf.unit()), bucket) || bucket <= 0) {
        return std::nullopt;
    }
    auto day = session_day_containing(cal, ms);
    if (!day) return std::nullopt;
    return fixed_day_core(cal, *day, ms, bucket);
}

std::optional<PeriodCore> core_containing(const SessionCalendar& cal, const Timeframe& tf, int64_t ms,
                                          internal::WeekCount weeks = internal::WeekCount::from_1969) {
    if (!cal.valid() || !tf.valid()) return std::nullopt;
    if (tf.is_fixed()) return fixed_core(cal, tf, ms);
    return calendar_core(cal, tf.unit(), tf.count(), ms, weeks);
}

std::optional<int64_t> next_span_start_at_or_after(const SessionCalendar& cal, int64_t after) {
    auto day0 = session_day_containing(cal, after);
    if (!day0) return std::nullopt;
    std::optional<int64_t> key = day_key(cal, *day0);
    for (int i = 0; key && i <= 800; ++i, key = next_day_key(cal, *key, nullptr)) {
        auto d = read_session_day_from_open(cal, civil_from_days(*key));
        if (!d && cal.dated()) continue;
        if (!d) return std::nullopt;
        for (const EpochSpan& s : d->spans) {
            if (s.end_ms <= after) continue;
            if (s.start_ms >= after) return s.start_ms;
            return after;
        }
    }
    return std::nullopt;
}

std::optional<int64_t> first_tradable_open(const SessionCalendar& cal, const Timeframe& tf,
                                           int64_t at_or_after,
                                           internal::WeekCount weeks = internal::WeekCount::from_1969) {
    if (tf.is_fixed()) {
        return next_span_start_at_or_after(cal, at_or_after);
    }
    auto core = core_containing(cal, tf, at_or_after, weeks);
    if (!core) return std::nullopt;
    int64_t t = at_or_after;
    for (int i = 0; i < 800; ++i) {
        auto n = core_containing(cal, tf, t, weeks);
        if (!n) return std::nullopt;
        if (n->opens_at_or_after(at_or_after)) return n->eligible_open_ms;
        if (n->next_period_open_ms <= t) return std::nullopt;
        t = n->next_period_open_ms;
    }
    return std::nullopt;
}

void trim(std::string_view& s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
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
    std::string cut_file{};  // the zone's file, when it ends before its table does
};

bool tz_name_absent(int error) {
    return error == ENOENT || error == ENOTDIR || error == ELOOP
        || error == ENAMETOOLONG || error == EISDIR;
}

[[noreturn]] void tz_raise_lookup_failure(const TzLookupFailure& failure, std::string_view zone) {
    if (failure.error == ENOMEM) {
        throw coded<std::bad_alloc>(RunFailureCode::out_of_memory, {}, std::bad_alloc{});
    }
    if (!failure.cut_file.empty()) {
        throw coded<std::runtime_error>(
            RunFailureCode::engine_unclassified_error, {},
            "the file of time zone \"" + std::string(zone) + "\" is cut short: " + failure.cut_file);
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
// the Darwin libc tested here ignores TZDIR. glibc tzfile.c uses TZDIR when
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
    const auto root = tz_util::ZoneRestoreScope::database_root();
    if (!root.empty()) {
        if (tzdir_realpath_dir(root.data(), out, failure)) return out;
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

// Whether a TZif file holds its table to the end (tzif_table, below).
bool tzif_is_whole(const std::string& bytes);

// With a failure record, distinguish found, absent and lookup failed. Without
// one, observational descriptor and optional acceleration callers retain one
// attempt per interrupted call and nullopt for failures. Both modes accumulate
// partial reads. Argument validation requests typed failures. A file that is
// cut short is a failed lookup: libc drops it and reads the zone as UTC.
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
    struct OpenFile {
        int fd;
        ~OpenFile() { ::close(fd); }
    } const file{fd};
    std::string bytes;
    for (;;) {
        char part[4096];
        ssize_t n = 0;
        attempt = 0;
        do {
            n = ::read(file.fd, part, sizeof part);
        } while (n < 0 && errno == EINTR && ++attempt < (failure ? 3u : 1u));
        if (n < 0) {
            const int error = errno;
            if (failure && !tz_name_absent(error)) *failure = {"read", error, nullptr};
            return std::nullopt;
        }
        if (n == 0) break;
        bytes.append(part, static_cast<std::size_t>(n));
        if (bytes.size() >= 4 && bytes.compare(0, 4, "TZif") != 0) return std::nullopt;
        // Larger than any zone file: tz_read_resource refuses it for the run's identity.
        if (bytes.size() > kTzResourceByteCap) return res;
    }
    if (bytes.size() < 4) return std::nullopt;
    if (tzif_is_whole(bytes)) return res;
    if (failure) *failure = {"read", 0, nullptr, res};
    return std::nullopt;
}

bool tz_file_is_tzif(std::string_view name, bool report_failure = false) {
    TzLookupFailure failure;
    const auto path = tz_file_actual_path(name, report_failure ? &failure : nullptr);
    if (failure.call != nullptr) tz_raise_lookup_failure(failure, name);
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
    if (failure.call != nullptr) tz_raise_lookup_failure(failure, tz);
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

int clock_minutes(std::string_view s) {
    if (s.size() != 4) return -1;
    for (char c : s) {
        if (c < '0' || c > '9') return -1;
    }
    const int h = (s[0] - '0') * 10 + (s[1] - '0');
    const int m = (s[2] - '0') * 10 + (s[3] - '0');
    return h * 60 + m;
}

int parse_hhmm(std::string_view s, bool allow_2400) {
    const int minute = clock_minutes(s);
    return minute >= 0 && s[2] < '6' && (minute < 1440 || (allow_2400 && minute == 1440))
        ? minute : -1;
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

std::uint8_t SessionCalendar::trading_days() const noexcept {
    if (!valid_ || day_mask_) return day_mask_;
    // Only an uninterrupted midnight grid has no weekly break by default.
    return origin_minutes_ == 0 && session_grid_policy::regular_end(*this) == 1440
        && !has_window_break(*this) ? 0xFE : weekdays();
}

bool SessionCalendar::valid() const noexcept {
    if (!valid_) return false;
    if (timezone_.empty()) return false;
    if ((day_mask_ & 0x01) != 0) return false;
    if (dated()) return std::all_of(parts_.begin(), parts_.end(), [](const auto& part) {
        return !part.schedule || part.schedule->valid();
    });
    if (all_day_) return windows().empty() && origin_minutes_ == 0;
    if (windows().empty()) return false;
    if (origin_minutes_ < 0 || origin_minutes_ >= 1440) return false;
    if (origin_minutes_ != windows().front().start_minutes()) return false;
    for (const SessionWindow& w : windows()) {
        if (!w.valid()) return false;
    }
    return true;
}

std::optional<Timeframe> parse_timeframe(std::string_view text) {
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::timeframes_read_for_test;
#endif
    if (text.empty()) return std::nullopt;
    // A blank is no digit and no unit: what follows refuses it wherever it stands.
    auto suffix = DiagnosticCode::minutes;
    std::string_view digits = text;
    const char last = text.back();
    const auto code = pineforge::detail::input_code(last);
    if (code == DiagnosticCode::seconds || code == DiagnosticCode::daily ||
        code == DiagnosticCode::weekly || code == DiagnosticCode::monthly) {
        suffix = code;
        digits = text.substr(0, text.size() - 1);
    } else if (last < '0' || last > '9') {
        return std::nullopt;
    }
    int count = 1;  // What a suffix without digits means.
    if (!digits.empty()) {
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
    TimeframeUnit unit;
    switch (suffix) {
    case DiagnosticCode::seconds:
        unit = TimeframeUnit::Second;
        break;
    case DiagnosticCode::daily:
        unit = TimeframeUnit::Day;
        break;
    case DiagnosticCode::weekly:
        unit = TimeframeUnit::Week;
        break;
    case DiagnosticCode::monthly:
        unit = TimeframeUnit::Month;
        break;
    case DiagnosticCode::minutes:
        unit = TimeframeUnit::Minute;
        break;
    default:
        return std::nullopt;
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
    if (internal::native_feed_period(input) == internal::native_feed_period(script)) {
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
    case TimeframePairing::Invalid:
        return false;
    }
    return false;
}

TimeframeCompatibility stream_compatibility(const Timeframe& input, const Timeframe& script) {
    return compatibility(input, script);
}

namespace {
// A bare F is the preceding day. Consume just the shift, leaving any
// grid anchor or extended hours for the rest of the window decoder.
bool take_day_shift(std::string_view& suffix, int& offset) {
    if (suffix.empty() || suffix.front() != 'F') return true;
    suffix.remove_prefix(1);
    int days = 0;
    std::size_t digits = 0;
    while (digits < suffix.size() && suffix[digits] >= '0' && suffix[digits] <= '9') {
        const int digit = suffix[digits++] - '0';
        if (days > (INT_MAX - digit) / 10) return false;
        days = 10 * days + digit;
    }
    offset = digits ? -days : -1;
    suffix.remove_prefix(digits);
    return true;
}

// Return the next complete schedule and the first date of its successor.
std::string_view take_part(std::string_view& text, int64_t& until) {
    const auto hash = text.find('#');
    const auto part = text.substr(0, hash);
    if (hash == text.npos) {
        text = {};
        until = kInt64Max;
        return part;
    }
    text.remove_prefix(hash + 1);
    if (text.size() <= 9 || text[8] != '/') return {};
    int date = 0;
    for (char digit : text.substr(0, 8)) {
        if (digit < '0' || digit > '9') return {};
        date = 10 * date + (digit - '0');
    }
    const int year = date / 10000, month = date / 100 % 100, day = date % 100;
    if (year == 0 || month < 1 || month > 12 || day < 1 || day > 31) return {};
    until = days_from_civil(year, month, day);
    if (civil_from_days(until).day != day) return {};
    text.remove_prefix(9);
    return part;
}

// A part over midnight ends on its trading date, wherever it stands in the text:
// 0845-1345,1500-0500 are the hours 1500-0500,0845-1345. Here it comes to the front
// of its entry, so that no reader of the windows has to ask where it was written.
// Its mark, comma or U, goes over to the part that stood first. The order stays
//   * where the night or a part in front of it names its day by F. A bare F is the
//     day before, which is what a night without one says;
//   * where a part behind it opens earlier than the first one: such a text begins
//     with the evening, as 2000-2200,2230-0100,0900-1130,1330-1500 does.
void put_night_in_front(WindowText& text) {
    auto& windows = text.windows;
    const auto over_midnight = [](const WindowText::Range& w) { return 0 < w.close && w.close <= w.open; };
    std::size_t at = 0;
    while (at < windows.size() && !over_midnight(windows[at])) ++at;
    if (at == 0 || at == windows.size()) return;
    auto night = windows[at];
    if (night.start_day_offset != -1 || night.end_day_offset) return;
    for (std::size_t i = 0; i < at; ++i)
        if (windows[i].start_day_offset || windows[i].end_day_offset) return;
    for (auto i = at + 1; i < windows.size(); ++i)
        if (windows[i].open < windows[0].open) return;
    for (auto i = at; i > 0; --i) {
        auto part = windows[i - 1];
        if (i == 1) part.separator = night.separator;
        windows.set(i, part);
    }
    night.separator = '\0';
    windows.set(0, night);
    text.night_behind = true;
}
}  // namespace

bool read_windows(std::string_view text, WindowText& result) {
    auto body = text;
    trim(body);
    const auto colon = body.rfind(':');
    if (colon != body.npos && all_mask_digits(std::string_view(body).substr(colon + 1))) {
        for (const auto digit : std::string_view(body).substr(colon + 1))
            result.mask |= static_cast<std::uint8_t>(1u << (digit - '0'));
        body = body.substr(0, colon);
        trim(body);
    }
    if (body.empty() || pineforge::detail::input_code(body) == DiagnosticCode::full_day)
        return true;
    bool valid = true;
    std::size_t pos = 0;
    while (pos <= body.size()) {
        const auto separator = body.find_first_of(window_separators, pos);
        auto seg = body.substr(pos, separator - pos);
        trim(seg);
        const auto dash = seg.find('-');
        const auto token = std::string_view(seg);
        const auto left = token.substr(0, 4);
        const auto right = dash == seg.npos ? std::string_view{} : token.substr(dash + 1, 4);
        const int start = clock_minutes(left), end = clock_minutes(right);
        if (dash < 4 || parse_hhmm(left, false) < 0 || parse_hhmm(right, true) < 0)
            valid = false;
        if (dash >= 4 && start >= 0 && end >= 0) {
            int anchor = start, extended_start = start, extended_end = end;
            auto before_dash = token.substr(4, dash - 4);
            auto marks = token.substr(dash + 5);
            int start_offset = end <= start && end > 0 ? -1 : 0;
            int end_offset = 0;
            if (!take_day_shift(before_dash, start_offset) || !before_dash.empty()
                || !take_day_shift(marks, end_offset)) valid = false;
            while (!marks.empty()) {
                if (marks.front() == 'A' && marks.size() >= 5
                    && (anchor = parse_hhmm(marks.substr(1, 4), false)) >= 0) {
                    marks.remove_prefix(5);
                } else if (marks.front() == 'E' && marks.size() >= 10 && marks[5] == '-'
                           && (extended_start = parse_hhmm(marks.substr(1, 4), false)) >= 0
                           && (extended_end = parse_hhmm(marks.substr(6, 4), true)) >= 0) {
                    marks.remove_prefix(10);
                } else {
                    valid = false;
                    if (marks.front() != ':' && result.invalid_entry.empty())
                        result.invalid_entry = pos == 0 && separator == body.npos
                            ? text : seg;
                    break;
                }
            }
            result.windows.push_back({start, end, anchor, extended_start, extended_end,
                                      pos == 0 ? '\0' : body[pos - 1], start_offset, end_offset});
        }
        if (separator == body.npos) break;
        pos = separator + 1;
        // A comma in front of a U says on which days the windows open, the U how their bars count.
        if (body[separator] == ',' && pos < body.size() && body[pos] == 'U') ++pos;
    }
    put_night_in_front(result);
    return valid && !result.windows.empty();
}

std::optional<SessionCalendar> parse_session(std::string_view session, std::string_view timezone,
                                             AsWritten) {
    if (session.find_first_of("#|") != session.npos) {
        auto text = session;
        SessionCalendar result;
        int64_t until = kInt64Min;
        while (!text.empty()) {
            const auto previous = until;
            auto body = take_part(text, until);
            if (until <= previous) return std::nullopt;
            for (;;) {
                const auto bar = body.find('|');
                const auto part = body.substr(0, bar);
                auto parsed = part.empty() ? std::nullopt : parse_session(part, timezone, as_written);
                // Keep the date boundary even if a weekday entry is unreadable.
                // A later schedule must not fill the missing earlier dates.
                if (!parsed) {
                    result.parts_.push_back({{}, {}, until});
                } else {
                    if (!result.valid_) {
                        result.timezone_ = parsed->timezone_;
                        result.literal_.assign(session);
                        result.day_mask_ = parsed->day_mask_;
                        result.origin_minutes_ = parsed->origin_minutes_;
                        result.all_day_ = parsed->all_day_;
                        result.valid_ = true;
                    }
                    result.parts_.push_back({{}, std::make_shared<const SessionCalendar>(std::move(*parsed)), until});
                    auto& declarations = result.parts_.front().windows;
                    const auto& windows = result.parts_.back().schedule->windows();
                    declarations.insert(declarations.end(), windows.begin(), windows.end());
                }
                if (bar == body.npos) break;
                body.remove_prefix(bar + 1);
            }
        }
        if (!result.valid_) return std::nullopt;
        return result;
    }
    if (!timezone_spec_accepted(timezone)) return std::nullopt;
    std::string tz(timezone.begin(), timezone.end());
    if (tz.empty()) tz = "UTC";
    std::string literal(session.begin(), session.end());
    WindowText parsed;
    if (!read_windows(session, parsed)) return std::nullopt;
    const std::uint8_t day_mask = parsed.mask;
    if (parsed.windows.empty()) {
        return SessionCalendar(std::move(tz), std::move(literal), {}, day_mask, 0, true);
    }
    std::vector<SessionWindow> windows;
    windows.reserve(parsed.windows.size());
    for (const auto& w : parsed.windows) {
        windows.push_back(SessionWindow(w.open, w.close, w.anchor, w.extended_open,
                                        w.extended_close, w.separator, w.start_day_offset,
                                        w.end_day_offset));
    }
    const int origin_minutes = windows.front().start_minutes();
    return SessionCalendar(std::move(tz), std::move(literal), std::move(windows), day_mask,
                           origin_minutes, false);
}

// A night part and a day part each count their bars from their own opening, if
// the night closes before the day opens, more of it lies before midnight than
// after, and the break between them is no longer than the day.
static bool night_and_day(const std::vector<SessionWindow>& windows) {
    if (windows.size() != 2) return false;
    const auto& night = windows[windows[0].wraps() ? 0 : 1];
    const auto& day = windows[windows[0].wraps() ? 1 : 0];
    const int closes = night.end_minutes(), opens = day.start_minutes();
    return 0 < closes && closes < opens && opens < day.end_minutes()
        && day.end_minutes() < night.start_minutes() && closes < 24 * 60 - night.start_minutes()
        && opens - closes <= day.end_minutes() - opens;
}

// The bars of a day count from its first window's opening. The calendar writes
// that as U between two windows; its comma starts a new count. The comma also
// lets each window open on days of its own, as named days do. Hours past
// midnight that name none keep it in front of the U: with U alone the day on
// which the last window closes decides, and Friday's night would be lost. Each
// weekday or dated entry is hours of its own.
std::string joined_windows(std::string hours) {
    for (std::size_t from = 0, to = 0; from < hours.size(); from = to + 1) {
        to = std::min(hours.find_first_of("|#/", from), hours.size());
        const auto entry = std::string_view(hours).substr(from, to - from);
        if (entry.find(',') == entry.npos) continue;
        const auto calendar = parse_session(entry, "UTC", as_written);
        if (!calendar || night_and_day(calendar->windows())) continue;
        const bool own_days = !calendar->declared_days() && extends_past_midnight(*calendar);
        for (auto at = hours.find(',', from); at < to; at = hours.find(',', at + 1)) {
            if (hours[at + 1] == 'U') continue;  // joined by its writer
            if (own_days) {
                hours.insert(at + 1, 1, 'U');
                ++to;
            } else {
                hours[at] = 'U';
            }
        }
    }
    return hours;
}

std::optional<std::string_view> unreadable_entry(std::string_view hours) {
    for (std::size_t from = 0, to = 0; from <= hours.size(); from = to + 1) {
        to = std::min(hours.find_first_of("#|", from), hours.size());
        const auto entry = hours.substr(from, to - from);
        const std::size_t date = from > 0 && hours[from - 1] == '#' ? 9 : 0;
        if (date && (entry.size() < date || entry[8] != '/' || !parse_session_date(entry.substr(0, 8)))) return entry;
        if (date && names_day_off(entry.substr(date))) continue;  // closed, as with no hours behind the slash
        if (entry.size() > date && !parse_session(entry.substr(date), "UTC", as_written)) return entry;
    }
    return std::nullopt;
}

bool night_written_last(std::string_view hours) {
    for (std::size_t from = 0, to = 0; from < hours.size(); from = to + 1) {
        to = std::min(hours.find_first_of("|#/", from), hours.size());
        WindowText entry;
        if (read_windows(hours.substr(from, to - from), entry) && entry.night_behind) return true;
    }
    return false;
}

std::optional<std::string> dates_by_day_session(const std::string& hours, const SessionHolidays& off,
                                                const SessionCorrections& own) {
    if ((off.empty() && own.empty()) || !night_written_last(hours)) return std::nullopt;
    std::string args =
        "{\"hint\":\"A date in session_holidays or session_corrections is that of its day session, also"
        " where the hours have the day first, as here. Until 2.0.2 it was the one on which the night behind that"
        " session ends. Check these dates. Where the hours have the night first, this warning doesn't come.\","
        "\"session\":";
    internal::canonical_json::append_json_string(args, hours);
    args.push_back('}');
    return args;
}

namespace {
// One entry of hours as somebody has written it, without blanks: its parts, each with the mark in front of it, and the
// days that it names, with their colon.
struct WrittenHours {
    std::vector<std::string> parts;
    std::string days;

    explicit WrittenHours(std::string_view hours) {
        std::string text;
        for (const char c : hours)
            if (!std::isspace(static_cast<unsigned char>(c))) text += c;
        const auto colon = std::min(text.find(':'), text.size());
        days = text.substr(colon);
        for (std::size_t from = 0, to = 0; from < colon; from = to) {
            const auto clock = text.find_first_not_of(window_separators, from);
            to = std::min(text.find_first_of(window_separators, clock), colon);
            parts.push_back(text.substr(from, to - from));
        }
    }
    std::string clock_of(std::size_t part) const {
        return parts[part].substr(parts[part].find_first_not_of(window_separators));
    }
    // The same entry with this night in front, in the place of two of its parts. By the comma behind it the night trades
    // on Friday's evening and on Sunday's: with a U it would lose Friday's.
    std::string behind(const std::string& night, std::size_t one, std::size_t other) const {
        std::string day;
        for (std::size_t i = 0; i < parts.size(); ++i)
            if (i != one && i != other) day += day.empty() ? ',' + clock_of(i) : parts[i];
        return night + day + days;
    }
};
}  // namespace

std::optional<std::string> cut_at_midnight(const std::string& hours, std::string_view kind, const std::string& other) {
    constexpr int a_day = 24 * 60;
    WindowText text;
    if (hours.find_first_of("#|") != hours.npos || internal::goes_by_hours_alone(kind) || !read_windows(hours, text))
        return std::nullopt;
    const auto& windows = text.windows;
    const auto none = windows.size();
    auto evening = none, morning = none;  // the part that ends at midnight, and the one that begins there
    std::vector<std::pair<int, int>> by_clock;
    for (std::size_t i = 0; i < none; ++i) {
        const auto& part = windows[i];
        if (part.start_day_offset || part.end_day_offset) return std::nullopt;  // it goes over midnight, or has an F
        const int until = part.close == 0 || part.close == a_day - 1 ? a_day : part.close;
        if (until == a_day) evening = i;
        if (part.open == 0) morning = i;
        by_clock.emplace_back(part.open, until);
    }
    // A text that begins with the evening has the night in front of its day, though in two parts.
    if (evening == none || morning == none || evening == morning || evening == 0) return std::nullopt;
    for (std::size_t i = 0; i < none; ++i)
        if (i != morning && morning != 0 && windows[i].open < windows[0].open) return std::nullopt;
    std::sort(by_clock.begin(), by_clock.end());
    int closed = 0;
    bool rests = false;
    for (const auto& [from, until] : by_clock) {
        rests = rests || from > closed + 1;  // some write 0859 for an end at 0900
        closed = std::max(closed, until);
    }
    WrittenHours written(hours);
    const auto opens = written.clock_of(evening), closes = written.clock_of(morning);
    constexpr std::size_t plain = std::string_view("hhmm-hhmm").size();  // without marks of its own
    if (!rests || opens.size() != plain || closes.size() != plain) return std::nullopt;

    // Beside Monday to Friday one day of the weekend is named for its half of a night. The whole night needs no such day.
    const unsigned weekdays = SessionCalendar::weekdays(), weekend = text.mask & ~weekdays;
    if ((text.mask & weekdays) == weekdays && weekend && !(weekend & (weekend - 1))) written.days.clear();
    const auto write = written.behind(opens.substr(0, 5) + closes.substr(5), evening, morning);

    auto hint = (other.empty() ? "Your hours" : "The hours of " + other) + " are cut at midnight, so "
        + (morning == 0 ? "each calendar day counts as a trading day." : "the evening counts for the day in front of it.")
        + (other.empty() ? " If your market's evening belongs to the next day, no value of a day, a week or a month in"
                           " this run can be trusted, nor a chart of days: write `"
                         : " If that market's evening belongs to the next day, no value of its days, weeks and months in"
                           " this run can be trusted: write `") + write + "`.";
    std::string args;
    const auto add = [&](const char* name, const std::string& value) {
        args += std::string(args.empty() ? "{\"" : ",\"") + name + "\":";
        internal::canonical_json::append_json_string(args, value);
    };
    add("hint", hint);
    add("session", hours);
    if (!other.empty()) add("symbol", other);
    add("write", write);
    return args + '}';
}

std::optional<SessionCalendar> parse_session(std::string_view session, std::string_view timezone) {
    auto calendar = parse_session(joined_windows(std::string(session)), timezone, as_written);
    // A day, a week or a month ends where the next one opens. Behind the last hours of all there is none.
    if (calendar && calendar->dated() && !ListedDates::go_on(*calendar)) return std::nullopt;
    return calendar;
}

const SessionCalendar& schedule_at(const SessionCalendar& calendar, int64_t ms) {
    return calendar.dated() ? *opened_day(calendar, ms).hours : calendar;
}

const SessionCalendar& schedule_at(const SessionCalendar& calendar, int64_t ms, int64_t& until) {
    until = kInt64Max;
    if (!calendar.dated()) return calendar;
    const auto day = opened_day(calendar, ms);
    until = day.until_ms;
    return *day.hours;
}

bool in_session(const SessionCalendar& calendar, int64_t ms) {
    if (!calendar.valid()) return false;
    auto day = session_day_containing(calendar, ms);
    if (!day) return false;
    return ms_in_spans(day->spans, ms);
}

// The cached cycle is reusable across symbols. File its date only for the active reader.
static int64_t filed_ordinal(const SessionCalendar& calendar, int64_t ms, const SessionDay& day) {
    if (const auto filed = internal::TradingCalendarScope::corrected_day(ms, calendar.timezone(), calendar.literal()))
        return filed->date;
    const auto& date = day.trading_date;
    return native_civil_days(date.year, date.month, date.day);
}

std::optional<int64_t> session_day_ordinal(const SessionCalendar& calendar, int64_t ms) {
    if (!calendar.valid()) return std::nullopt;
    auto day = session_day_containing(calendar, ms);
    if (!day) return std::nullopt;
    return filed_ordinal(calendar, ms, *day);
}

std::optional<NativeSessionDay> session_day_at(const SessionCalendar& calendar, int64_t ms) {
    if (!calendar.valid()) return std::nullopt;
    auto day = session_day_containing(calendar, ms);
    if (!day) return std::nullopt;
    NativeSessionDay out;
    out.origin_ms = day->origin_ms;
    out.next_origin_ms = day->next_origin_ms;
    out.ordinal = filed_ordinal(calendar, ms, *day);
    out.spans.reserve(day->spans.size());
    for (const EpochSpan& span : day->spans) out.spans.emplace_back(span.start_ms, span.end_ms);
    return out;
}

std::optional<int64_t> session_week_ordinal(const SessionCalendar& calendar, int64_t ms) {
    const auto day = calendar.valid() ? session_day_containing(calendar, ms) : std::nullopt;
    if (!day) return std::nullopt;
    return floor_div(day_number(day->trading_date) - kWeekZeroMondayDays, 7);
}

std::optional<int64_t> session_month_ordinal(const SessionCalendar& calendar, int64_t ms) {
    const auto day = calendar.valid() ? session_day_containing(calendar, ms) : std::nullopt;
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
        const auto weeks = calendar.restarts_periods_each_year() ? internal::WeekCount::each_year
                                                               : internal::WeekCount::from_1969;
        const auto dates = internal::week_period(*ord * 7 + kWeekZeroMondayDays, tf.count(), weeks);
        return floor_div(dates.first - kWeekZeroMondayDays, 7);
    }
    if (tf.unit() == TimeframeUnit::Month) {
        auto ord = session_month_ordinal(calendar, ms);
        if (!ord) return std::nullopt;
        const int64_t from = calendar.restarts_periods_each_year() ? floor_div(*ord, 12) * 12 : 0;
        return from + floor_div(*ord - from, tf.count()) * tf.count();
    }
    auto core = core_containing(calendar, tf, ms);
    if (!core) return std::nullopt;
    return core->open_ms;
}

// The interval between a host's own bounds. `day_at` reads the session day that
// holds an instant, `next_open` the first input open from an instant on.
template <class DayAt, class NextOpen>
static std::optional<NativeInterval> interval_between(const PeriodBounds& partition, int64_t ms,
                                                      DayAt day_at, NextOpen next_open) {
    const int64_t open = partition.open_ms;
    const int64_t next = partition.next_open_ms;
    if (open > ms || next <= ms) return std::nullopt;
    auto cycle = day_at(open);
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
        cycle = day_at(successor);
        // Before a date without hours the same cycle can come back. No later
        // one follows then, and the walk must stop.
        if (!cycle || cycle->next_origin_ms <= successor) return std::nullopt;
    }
    const auto next_input = next_open(close);
    if (!next_input) return std::nullopt;
    return NativeInterval{open, eligible, close, next, *next_input};
}

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms,
                                                  const PeriodBounds& partition) {
    if (!calendar.valid() || !script_tf.valid() || !input_tf.valid()) return std::nullopt;
    return interval_between(
        partition, ms, [&](int64_t at) { return session_day_containing(calendar, at); },
        [&](int64_t at) { return first_tradable_open(calendar, input_tf, at); });
}

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms) {
    return interval_containing(calendar, script_tf, input_tf, ms, internal::WeekCount::from_1969);
}

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms,
                                                  internal::WeekCount weeks) {
    if (!calendar.valid() || !script_tf.valid() || !input_tf.valid()) return std::nullopt;
    // Every session day the lookup below reads comes through the days kept
    // for this calendar, and is resolved only when they do not hold it.
    const IntervalDaysScope kept_days(calendar, ms);
    auto core = core_containing(calendar, script_tf, ms, weeks);
    if (!core) return std::nullopt;
    auto next_in = first_tradable_open(calendar, input_tf, core->last_traded_close_ms, weeks);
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
std::size_t interval_day_bytes(const SessionCalendar& calendar) {
    return interval_days_set(calendar).resident_bytes();
}

void forget_interval_days() noexcept {
    if (tl_interval_days_reading.kept != nullptr) return;
    tz_util::ZoneRestoreScope::forget_calendars();
    tl_last_calendar = nullptr;
    tl_round_sets = 0;
    tl_interval_days.clear();
    tl_interval_days.shrink_to_fit();
}

CalendarUse::CalendarUse(internal::CalendarBinding& binding, const std::string& session,
                         const std::string& zone) noexcept
    : previous_(active_calendar_use), binding_(binding), session_(session), zone_(zone) {
    const auto generation = tz_util::ZoneRestoreScope::calendar_generation();
    if (binding.generation != generation) {
        binding.generation = generation;
        binding.zoned = binding.unzoned = nullptr;
        for (auto& minute : binding.minutes) minute = internal::CalendarBinding::Minute{};
    }
    active_calendar_use = generation ? this : nullptr;
}

CalendarUse::~CalendarUse() { active_calendar_use = previous_; }

internal::CalendarBinding* CalendarUse::for_zone(std::string_view zone) noexcept {
    const auto* use = active_calendar_use;
    return use && use->zone_.data() == zone.data() && use->zone_.size() == zone.size()
        && use->binding_.generation == tz_util::ZoneRestoreScope::calendar_generation()
        ? &use->binding_ : nullptr;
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
// pointer is good until more than kIntervalDaySets other sets have joined
// after it (join_round), or the calling thread's sets are released.
static const SessionCalendar* lookup_calendar(std::string_view session, std::string_view timezone) {
#ifndef NDEBUG
    ++tz_util::ZoneRestoreScope::calendar_lookups_for_test;
#endif
    const auto root = tz_util::ZoneRestoreScope::database_root();
    // Read as written, a calendar keeps the session text as given. An empty timezone is named UTC.
    const std::string_view zone = timezone.empty() ? std::string_view("UTC") : timezone;
    const auto matches = [&](const IntervalDays& held) {
        return std::string_view(held.zone_root) == root
            && std::string_view(held.calendar.literal()) == session
            && std::string_view(held.calendar.timezone()) == zone;
    };
    if (tl_last_calendar && matches(*tl_last_calendar)) return &tl_last_calendar->calendar;
    if (const IntervalDays* const held = held_interval_days(matches)) {
        tl_last_calendar = held;
        return &held->calendar;
    }
    const auto parsed = parse_session(session, timezone, as_written);
    if (!parsed) return nullptr;
    tl_last_calendar = &interval_days_set(*parsed);
    return &tl_last_calendar->calendar;
}

const SessionCalendar* kept_calendar(std::string_view session, std::string_view timezone) {
    const auto same_view = [](std::string_view a, std::string_view b) {
        return a.data() == b.data() && a.size() == b.size();
    };
    auto* use = active_calendar_use;
    if (use && same_view(session, use->session_)
        && (timezone.empty() || same_view(timezone, use->zone_))
        && use->binding_.generation == tz_util::ZoneRestoreScope::calendar_generation()) {
        auto& calendar = timezone.empty() ? use->binding_.unzoned : use->binding_.zoned;
        if (!calendar) {
            calendar = lookup_calendar(session, timezone);
            if (use->zone_.empty() || use->zone_ == "UTC")
                use->binding_.zoned = use->binding_.unzoned = calendar;
        }
        return calendar;
    }
    return lookup_calendar(session, timezone);
}

const std::string& hours_of_date(const std::string& text, int64_t date) {
    const auto weekday = ((date + 4) % 7 + 7) % 7 + 1;
    if ((SessionCalendar::weekdays() & (1u << weekday)) || text.find_first_of(window_separators) == text.npos
        || text.find_first_of(":#|") != text.npos) return text;
    // A caller keeps the answer by its address, and few texts are read so.
    thread_local std::map<std::string, std::string> on_any_day;
    auto& named = on_any_day[text];
    if (named.empty()) named = text + ":1234567";
    return named;
}

const SessionCalendar* window_mask_calendar(std::string_view session, std::string_view timezone,
                                            int64_t ms) {
    const auto* cal = kept_calendar(session, timezone);
    return cal && masks_window_opens(schedule_at(*cal, ms)) ? cal : nullptr;
}

SessionDayMemo& window_calendar_memo(const SessionCalendar& calendar) {
    auto& set = interval_days_set(calendar);
    set.memo.live_beside(set.calendar);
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
// keeps the last few stretches of intervals it answered from and whether its
// calendar is valid: both are pure functions of the calendar value and the
// question.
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
    // The last few stretches answered from: a run asks for one bar's interval
    // several times (its input and script interval, the next bar's facts,
    // every driver point), the preflight asks for each bar once more, and the
    // bars of one stretch follow each other by addition.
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
    // count (the literal does not enter it). An empty slot holds no instant.
    struct IntervalSlot {
        // Whether the calendar has an interval there: an answer of none is
        // kept like any other.
        bool present = false;
        std::uint8_t script_unit = 0;
        std::uint8_t input_unit = 0;
        int script_count = 0;
        int input_count = 0;
        IntervalStretch stretch;
    };

    bool valid = false;
    bool utc = false;
    bool for_copies = false;  // the calendar lives beside the memo, and its copies have this state, too
    OwnDates own;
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

    // The time between two clock changes that memo_steady was asked about last. None at first.
    int64_t steady_from = 0, steady_until = -1;
    // The bar of one day that was worked out last for each weekday (memo_day_bar), by the open date's day number.
    struct DayBar {
        bool used = false;
        int64_t open_day = 0;
        NativeInterval bar{};
    };
    std::array<DayBar, 7> day_bars{};

    // The date that session_day_ordinal answered with last, and the instants
    // [date_from, date_until) that all have it. A program is told the date of
    // each of its bars, and mostly that is the date of the one before.
    int64_t date = 0, date_from = 0, date_until = 0;

    // The same hours open on every day (hours_on_any_day).
    struct AnyDay {
        SessionCalendar calendar;
        SessionDayMemo memo;
    };
    std::optional<AnyDay> any_day;

    // What keep_day_edge was told, for each edge with two places a weekday.
    struct KeptEdge {
        bool used = false;
        int64_t stamp = 0, at = 0;
    };
    std::array<std::array<KeptEdge, 14>, 9> day_edges{};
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

// Whether the zone keeps one offset from `from` through `until`, with every clock change days away. The wall
// clock runs with the epoch there: what it reads at one instant, it reads whole days later as many days later.
// Defined with the certified cycles below. It never throws: a zone that can't be read isn't steady, and neither is
// one whose changes the memo hasn't read yet. It takes no memory for them in the middle of a run.
bool memo_steady(const SessionCalendar& cal, MemoState& m, int64_t from, int64_t until) noexcept;

constexpr int64_t kDayMs = 24 * kMsPerHour;

// The weekdays alone tell the hours of such a calendar, so between two clock changes a day is the one of a week
// before, moved by a week. Dates with entries or hours of their own have to be read one by one.
bool repeats_weekly(const SessionCalendar& cal, const MemoState& m) {
    return !cal.dated() && m.own.rows.empty();
}

// Makes the memo's scratch day that of `open_day` from one some weeks before it that is still kept.
bool take_day_of_weeks_before(const SessionCalendar& cal, int64_t open_day, MemoState& m) {
    if (!repeats_weekly(cal, m)) return false;
    for (int64_t days = 7; days < static_cast<int64_t>(MemoState::kDaySlots); days += 7) {
        const MemoState::DaySlot& kept =
            m.days[static_cast<std::uint64_t>(open_day - days) % MemoState::kDaySlots];
        if (!kept.used || !kept.present || kept.open_day != open_day - days) continue;
        const int64_t by = days * kDayMs;
        if (!memo_steady(cal, m, kept.day.origin_ms, kept.day.next_origin_ms + by)) return false;
        SessionDay& day = m.scratch_day;
        day = kept.day;  // its spans fit into the buffer that is reserved there
        for (CivilDate* date : {&day.open_date, &day.nominal_date, &day.trading_date})
            *date = add_days(*date, days);
        for (int64_t* at : {&day.origin_ms, &day.last_traded_ms, &day.next_origin_ms}) *at += by;
        for (EpochSpan& span : day.spans) {
            span.start_ms += by;
            span.end_ms += by;
        }
        return true;
    }
    return false;
}

const SessionDay* memo_session_day_from_open(const SessionCalendar& cal,
                                             int64_t open_day,
                                             MemoState& m) {
    MemoState::DaySlot& slot =
        m.days[static_cast<std::uint64_t>(open_day) % MemoState::kDaySlots];
    if (!slot.used || slot.open_day != open_day) {
        // Resolved before the slot is touched, and the slot is a miss while it
        // is rewritten, so a throw leaves no half-written day behind.
        bool present = false;
        if (cal.dated()) {
            present = resolve_listed_day(cal, open_day, &m.own, m.scratch_day);
        } else {
            present = take_day_of_weeks_before(cal, open_day, m)
                || resolve_day_from_open(cal, civil_from_days(open_day), m.scratch_day);
            m.scratch_day.own = nullptr;
            m.scratch_day.moved = false;
            m.scratch_day.meets = nullptr;
            if (present && !m.own.rows.empty()) take_own_hours(cal, m.own, open_day, m.scratch_day);
        }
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

// Also sets *open_day, when asked, to the number the day is read by (day_key).
const SessionDay* memo_session_day_containing(const SessionCalendar& cal,
                                              int64_t ms,
                                              MemoState& m,
                                              int64_t* open_day = nullptr) {
    if (!m.valid) return nullptr;
    const auto holds = [ms](const SessionDay* day) {
        return day && day->origin_ms <= ms && ms < day->next_origin_ms;
    };
    // An instant of a certified cycle is that cycle's day: no local date is
    // read and no other open date is tried. The day comes from its slot like
    // any other, resolved again if the slot was taken since, and the exact
    // lookup below answers if it does not hold `ms`.
    if (const MemoState::CycleSlot* cycle = memo_certified_cycle(m, ms)) {
        const int64_t certified_day = cycle->open_day;
        const SessionDay* day = memo_session_day_from_open(cal, certified_day, m);
        if (holds(day)) {
            if (open_day) *open_day = certified_day;
            return day;
        }
    }
    // Between two clock changes the days open 24 hours apart, so the last cycle
    // kept tells the number of the one that holds `ms`, and no local date is read.
    if (const auto& last = m.cycles[(m.next_cycle + MemoState::kCycleSlots - 1) % MemoState::kCycleSlots];
        last.kind == MemoState::CycleKind::Certified && repeats_weekly(cal, m)
        && memo_steady(cal, m, std::min(ms, last.origin_ms), std::max(ms, last.next_origin_ms))) {
        const int64_t number = last.open_day + floor_div(ms - last.origin_ms, kDayMs);
        if (const SessionDay* day = memo_session_day_from_open(cal, number, m); holds(day)) {
            m.cycles[m.next_cycle] = {MemoState::CycleKind::Certified, number, day->origin_ms, day->next_origin_ms};
            m.next_cycle = (m.next_cycle + 1) % MemoState::kCycleSlots;
            if (open_day) *open_day = number;
            return day;
        }
    }
    const auto read = [&](int64_t date) { return memo_session_day_from_open(cal, date, m); };
    if (cal.dated()) {
        const auto date = listed_date_at(cal, ms, &m.own);
        const SessionDay* const day = date ? read(*date) : nullptr;
        if (open_day && date) *open_day = *date;
        if (holds(day)) memo_note_cycle(cal, m, ms, *date, day->origin_ms, day->next_origin_ms);
        return day;
    }
    int64_t local_day = 0, candidate = 0;
    if (!memo_local_day(cal, ms, m, local_day)) return nullptr;
    const SessionDay* day = cycle_at(local_day, ms, read, candidate);
    if (!m.own.rows.empty() && !holds(day)) {
        // Hours of a date's own can open further from its session day's open
        // date, and the day before it lasts until then.
        int64_t found = candidate;
        for (auto row = m.own.since(local_day - 2); found == candidate && row != m.own.rows.end()
             && row->home <= local_day + OwnDates::most_days_back; ++row)
            for (const int64_t open : {row->home, row->home - 1})
                if (holds(read(open))) found = open;
        candidate = found;
        day = read(candidate);
    }
    if (open_day) *open_day = candidate;
    // Only certify a containing cycle, never the fallback local date.
    if (holds(day)) memo_note_cycle(cal, m, ms, candidate, day->origin_ms, day->next_origin_ms);
    return day;
}

// The end of `day`, the one `ms` was found on, where every instant up to it
// reads that day too: in UTC, whose days tile, and in a certified cycle.
// Elsewhere `ms` itself: the next instant is asked on its own, as ever.
int64_t same_day_until(const SessionDay& day, int64_t ms, const MemoState& m) {
    return day.origin_ms <= ms && (m.utc || memo_certified_cycle(m, ms)) ? day.next_origin_ms : ms;
}

// The three below also say, when asked, up to which instant (*until) the bars
// are counted the way `ms` is. A calendar bar follows from its trading date
// alone, so all of its day answers alike.
std::optional<PeriodCore> memo_calendar_core(const SessionCalendar& cal,
                                             TimeframeUnit unit,
                                             int count,
                                             int64_t ms,
                                             MemoState& m,
                                             int64_t* until = nullptr) {
    const SessionDay* day = memo_session_day_containing(cal, ms, m);
    if (!day) return std::nullopt;
    if (until) *until = same_day_until(*day, ms, m);
    return calendar_period(cal, unit, count, day->trading_date, [&](int64_t date) {
        return memo_session_day_from_open(cal, date, m);
    }, internal::WeekCount::from_1969, &m.own);
}

std::optional<PeriodCore> memo_fixed_core(const SessionCalendar& cal,
                                          const Timeframe& tf,
                                          int64_t ms,
                                          MemoState& m,
                                          int64_t* until = nullptr) {
    int64_t bucket = 0;
    if (!tf.valid() || !mul_ok(tf.count(), unit_ms(tf.unit()), bucket) || bucket <= 0) {
        return std::nullopt;
    }
    const SessionDay* day = memo_session_day_containing(cal, ms, m);
    if (!day) return std::nullopt;
    if (until) *until = same_day_until(*day, ms, m);
    return fixed_day_core(cal, *day, ms, bucket, until && *until > ms ? until : nullptr);
}

std::optional<PeriodCore> memo_core_containing(const SessionCalendar& cal,
                                               const Timeframe& tf,
                                               int64_t ms,
                                               MemoState& m,
                                               int64_t* until = nullptr) {
    if (!m.valid || !tf.valid()) return std::nullopt;
    if (tf.is_fixed()) return memo_fixed_core(cal, tf, ms, m, until);
    return memo_calendar_core(cal, tf.unit(), tf.count(), ms, m, until);
}

std::optional<int64_t> memo_next_span_start_at_or_after(const SessionCalendar& cal,
                                                        int64_t after,
                                                        MemoState& m) {
    int64_t open_day = 0;
    if (!memo_session_day_containing(cal, after, m, &open_day)) return std::nullopt;
    std::optional<int64_t> key = open_day;
    for (int i = 0; key && i <= 800; ++i, key = next_day_key(cal, *key, &m.own)) {
        const SessionDay* d = memo_session_day_from_open(cal, *key, m);
        if (!d && cal.dated()) continue;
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
        if (n->opens_at_or_after(at_or_after)) return n->eligible_open_ms;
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
// With several entries a cycle can last longer, over dates without hours. The
// lookup then goes by the openings themselves (opened_day), not by the local
// date, so every instant from the cycle's opening to the next one is this day.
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
// The most clock changes a memo keeps of its zone. A zone whose file lists
// more is read the exact way, with the same answers.
constexpr std::size_t kMostZoneChanges = 512;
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

// The table that counts in a TZif file (RFC 8536): the only one of version 1,
// and the second one, with a footer behind it, of every later version.
struct TzifTable {
    TzifCounts count;
    std::size_t at = 0;      // where its transition instants begin
    std::size_t footer = 0;  // the newline that opens the footer, 0 in version 1
};

// nullopt for a file that ends before this table does, or names no local time.
std::optional<TzifTable> tzif_table(const std::string& b) {
    TzifTable table;
    char version = 0;
    // Where the data of the table with its header at `at` ends, 0 without a header.
    const auto end_of = [&](std::size_t at, std::size_t time_size) {
        if (!tzif_header(b, at, version, table.count)) return std::size_t{0};
        const TzifCounts& c = table.count;
        table.at = at + 44;
        return table.at + c.time * (time_size + 1) + c.type * std::size_t{6} + c.chars
            + c.leap * (time_size + 4) + c.isstd + c.isut;
    };
    std::size_t end = end_of(0, 4);
    const bool has_second = end != 0 && version != 0;
    if (has_second) end = end_of(end, 8);
    if (end == 0 || end > b.size() || table.count.type == 0) return std::nullopt;
    if (!has_second) return table;
    if (end == b.size() || b[end] != '\n' || b.find('\n', end + 1) == std::string::npos) return std::nullopt;
    table.footer = end;
    return table;
}

bool tzif_is_whole(const std::string& bytes) { return tzif_table(bytes).has_value(); }

// A POSIX TZ string naming one offset and no daylight-saving rule.
bool posix_single_offset(std::string_view s) {
    std::size_t p = 0;
    return posix_consume_name(s, p) && posix_consume_offset(s, p) && p == s.size();
}

// The 64-bit table of a version 2+ TZif file: its transition
// instants, ascending, and whether instants after the last one keep one
// offset (an empty footer, or a footer with no daylight-saving rule). false
// for anything else this reader does not take: version 1 only, leap seconds,
// malformed counts or indices.
bool parse_tzif(const std::string& b, std::vector<std::int64_t>& at, bool& constant_tail) {
    const auto table = tzif_table(b);
    if (!table || table->footer == 0) return false;
    const TzifCounts& c = table->count;
    if (c.leap != 0) return false;
    if ((c.isstd != 0 && c.isstd != c.type) || (c.isut != 0 && c.isut != c.type)) return false;
    const std::size_t p = table->at;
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
    const std::size_t f = table->footer + 1;
    const std::string_view footer(b.data() + f, b.find('\n', f) - f);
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
    if (!parse_tzif(bytes, at, constant_tail) || at.size() > kMostZoneChanges) return;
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

// The changes that the zone lists on both sides of `from` bound the answer. With the conditions above for that
// whole time libc reads one offset in it, and two days from either change a wall-clock time is read only once.
bool memo_steady(const SessionCalendar& cal, MemoState& m, int64_t from, int64_t until) noexcept {
    if (m.steady_from <= from && until <= m.steady_until) return true;
    if (m.zone_kind == MemoState::ZoneKind::Unread && !m.utc) return false;
    // The years of a civil date (resolve_civil_minutes), two days less on either side.
    constexpr int64_t first = native_civil_days(1, 1, 3) * kSecondsPerDay;
    constexpr int64_t last = native_civil_days(9999, 12, 29) * kSecondsPerDay;
    constexpr int64_t apart = 2 * kSecondsPerDay;
    try {
        zone_load(cal, m);
        if (m.zone_kind != MemoState::ZoneKind::Constant && m.zone_kind != MemoState::ZoneKind::Table) return false;
        const auto next = std::upper_bound(m.zone_at.begin(), m.zone_at.end(), floor_div(from, kMsPerSecond));
        const int64_t begins = next == m.zone_at.begin() ? first : std::max(first, next[-1] + apart);
        const int64_t ends = next == m.zone_at.end() ? last : std::min(last, *next - apart);
        if (from < begins * kMsPerSecond || ends * kMsPerSecond < until
            || !zone_window_certified(cal, m, begins, ends)) return false;
        m.steady_from = begins * kMsPerSecond;
        m.steady_until = ends * kMsPerSecond;
        return true;
    } catch (...) {
        return false;  // without memory for the zone's table the exact way answers
    }
}

void memo_note_cycle(const SessionCalendar& cal, MemoState& m, int64_t ms, int64_t open_day,
                     int64_t origin_ms, int64_t next_origin_ms) noexcept {
    // UTC reads no local date: there is nothing to save, and nothing is asked. But by several entries a day has to be
    // looked for among theirs, in UTC as well, and there the clock never changes.
    if (m.utc && !cal.dated()) return;
    for (const MemoState::CycleSlot& cycle : m.cycles) {
        if (cycle.kind != MemoState::CycleKind::None && cycle.open_day == open_day
            && cycle.origin_ms == origin_ms && cycle.next_origin_ms == next_origin_ms) {
            // Asked already: certified or refused, the answer stands.
            return;
        }
    }
    bool certified = false;
    try {
        certified = m.utc || zone_certifies_cycle_at(cal, m, ms);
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
    if (state_) state_->for_copies = false;
    other.calendar_ = nullptr;
}

SessionDayMemo& SessionDayMemo::operator=(SessionDayMemo&& other) noexcept {
    if (this == &other) return *this;
    calendar_ = other.calendar_;
    state_ = std::move(other.state_);
    if (state_) state_->for_copies = false;
    other.calendar_ = nullptr;
    return *this;
}

void SessionDayMemo::reset() noexcept {
    state_.reset();
    calendar_ = nullptr;
}

void SessionDayMemo::live_beside(const SessionCalendar& own) { state(own).for_copies = true; }

void SessionDayMemo::own_hours(const SessionCalendar& calendar, const SessionCorrections& dates, bool beside,
                               const SessionDates* trading_days) {
    const bool listed = calendar.dated();
    if (!calendar.valid() || (dates.empty() && !listed)) return;
    State& m = bind(calendar);
    m.own.rows = OwnDates::read(calendar, dates);
    m.own.beside = beside;
    m.own.text = ListedDates::text(calendar);
    m.own.symbol = symbol_told(calendar, dates);
    m.own.trading_days = trading_days;
    // As in bind(): the room for every day slot, once.
    std::size_t spans = session_day_span_bound(calendar);
    for (const auto& row : m.own.rows) spans = std::max(spans, session_day_span_bound(row.hours()));
    if (beside) spans += 3 * session_day_span_bound(calendar);
    for (auto& slot : m.days) slot.day.spans.reserve(spans);
    m.scratch_day.spans.reserve(spans);
}

bool SessionDayMemo::has_own_hours() const noexcept { return state_ && !state_->own.rows.empty(); }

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
    const auto count = calendar.max_window_count();
    return count > CacheDefaults::calendar_span_limit / 3 ? CacheDefaults::calendar_span_limit
        : std::max<std::size_t>(1, 3 * count);
}

SessionDayMemo::State& SessionDayMemo::bind(const SessionCalendar& calendar) {
    auto fresh = std::make_unique<State>();
    fresh->valid = calendar.valid();
    fresh->utc = is_utc_zone(calendar.timezone());
    // Every day slot's span buffer, now and for good (State::DaySlot): what
    // the memo owns is the same after its first lookup as after its millionth.
    const std::size_t spans = session_day_span_bound(calendar);
    for (auto& slot : fresh->days) slot.day.spans.reserve(spans);
    fresh->scratch_day.spans.reserve(spans);
    if (calendar.dated()) fresh->own.text = ListedDates::text(calendar);
    state_ = std::move(fresh);
    calendar_ = &calendar;
    return *state_;
}

SessionDayMemo::State& SessionDayMemo::state_elsewhere(const SessionCalendar& calendar) {
    // Two copies of one text can still count their weeks and months otherwise, or have their dated entries on
    // other days.
    const bool copy = state_ && state_->for_copies && !calendar.dated()
        && calendar_->restarts_periods_each_year() == calendar.restarts_periods_each_year()
        && same_calendar_value(*calendar_, calendar);
    return copy ? *state_ : bind(calendar);
}

// A window takes nine characters and a separator, and the text with the most
// windows needs the most room: every window takes three spans of every day
// that a memo keeps. One set of such a text is made here and read.
std::uint64_t day_memory_bytes(std::size_t length) {
    std::string text = "0000-0001";
    while (text.size() + 10 <= length) text += ",0000-0001";
    IntervalDays set;
    set.calendar = *parse_session(text, "UTC", as_written);
    (void)set.memo.state(set.calendar);
    const auto spans = set.memo.retained_span_capacity() + session_day_span_bound(set.calendar);
    return sizeof(IntervalDays) + sizeof(MemoState) + spans * sizeof(EpochSpan)
        + kMostZoneChanges * (sizeof(std::int64_t) + sizeof(MemoState::ZoneReading))
        + set.calendar.part_capacity_bytes()
        + set.calendar.windows().capacity() * sizeof(SessionWindow)
        + 3 * (length + 1); // the text, the name of its zone and the zones' directory
}

// The texts that stand in the script fit in one round.
std::uint64_t kept_calendar_bytes(std::size_t length, bool made) {
    // Two rounds, and the set that joins before an old round goes.
    const std::uint64_t sets = made ? 2 * kIntervalDaySets + 1 : kIntervalDaySets;
    return sets * day_memory_bytes(length)
        + pineforge::detail::growing_slots(sets) * sizeof(std::unique_ptr<IntervalDays>);
}

namespace {

// The bar of one day from that of a week before, if both lie between the same two clock changes. It follows
// from its trading date alone, so all of a session day answers alike.
template <class Ask>
std::optional<NativeInterval> memo_day_bar(const SessionCalendar& calendar, int64_t ms, MemoState& m,
                                           int64_t* until, const Ask& ask) {
    int64_t open_day = 0;
    const SessionDay* const day = memo_session_day_containing(calendar, ms, m, &open_day);
    if (!day) return std::nullopt;
    MemoState::DayBar& kept = m.day_bars[static_cast<std::size_t>(open_day - 7 * floor_div(open_day, 7))];
    const int64_t by = (open_day - kept.open_day) * kDayMs;
    const auto& bar = kept.bar;
    if (kept.used && (!by || memo_steady(calendar, m, bar.open_ms + std::min<int64_t>(by, 0),
                                         bar.next_input_open_ms + std::max<int64_t>(by, 0)))) {
        if (until) *until = same_day_until(*day, ms, m);
        kept.bar = interval_moved(bar, by);
        kept.open_day = open_day;
        return kept.bar;
    }
    const auto answer = ask();
    if (answer) kept = {true, open_day, *answer};
    return answer;
}

std::optional<NativeInterval> memo_interval_containing(const SessionCalendar& calendar,
                                                       const Timeframe& script_tf,
                                                       const Timeframe& input_tf,
                                                       int64_t ms,
                                                       MemoState& m,
                                                       int64_t* until = nullptr) {
    if (!m.valid || !script_tf.valid() || !input_tf.valid()) return std::nullopt;
    const auto ask = [&]() -> std::optional<NativeInterval> {
        auto core = memo_core_containing(calendar, script_tf, ms, m, until);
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
    };
    return single_days(script_tf) && single_days(input_tf) && repeats_weekly(calendar, m)
        ? memo_day_bar(calendar, ms, m, until, ask) : ask();
}

// The first listed instant behind `ms` at which the zone's clock changes.
int64_t next_clock_change(const MemoState& m, int64_t ms) {
    const auto next = std::upper_bound(m.zone_at.begin(), m.zone_at.end(),
                                       floor_div(ms, kMsPerSecond));
    return next == m.zone_at.end() || *next > kInt64Max / kMsPerSecond
        ? kInt64Max : *next * kMsPerSecond;
}

bool same_interval(const NativeInterval& a, const NativeInterval& b) {
    return a.open_ms == b.open_ms && a.eligible_open_ms == b.eligible_open_ms
        && a.last_traded_close_ms == b.last_traded_close_ms
        && a.next_period_open_ms == b.next_period_open_ms
        && a.next_input_open_ms == b.next_input_open_ms;
}

// How many bars like `bar`, itself among them, follow each other up to
// `until`. One that trades from its open to the next one's is followed by
// bars of the same shape as long as they close inside its traded span. The
// last whole one can close together with the span, and the next input then
// opens behind a break: that one is asked for, and left out if it differs.
int64_t bars_alike(const SessionCalendar& calendar, const Timeframe& script_tf,
                   const Timeframe& input_tf, const NativeInterval& bar, int64_t length,
                   int64_t until, MemoState& m) {
    const int64_t end = bar.next_period_open_ms;
    if (!input_tf.is_fixed() || end - bar.open_ms != length || bar.eligible_open_ms != bar.open_ms
        || bar.last_traded_close_ms != end || bar.next_input_open_ms != end) return 1;
    const SessionDay* day = memo_session_day_containing(calendar, bar.open_ms, m);
    if (!day) return 1;
    int64_t bars = 1;
    for (const EpochSpan& span : day->spans)
        if (span.start_ms <= bar.open_ms && end <= span.end_ms)
            bars = (std::min(until, span.end_ms) - bar.open_ms) / length;
    if (bars <= 1) return 1;
    const auto last = interval_moved(bar, (bars - 1) * length);
    const auto asked = memo_interval_containing(calendar, script_tf, input_tf, last.open_ms, m);
    return asked && same_interval(*asked, last) ? bars : bars - 1;
}

// How far the answer for `ms`, which is `out.interval`, reaches. `until` is
// where the count of its day ends (memo_core_containing); the clock's next
// change ends it too. A calendar bar answers for all of that, a fixed one for
// itself and for the bars alike behind it.
void extend_stretch(const SessionCalendar& calendar, const Timeframe& script_tf,
                    const Timeframe& input_tf, int64_t ms, int64_t until, MemoState& m,
                    IntervalStretch& out) {
    if (until <= ms) return;
    until = std::min(until, next_clock_change(m, ms));
    if (const int64_t length = fixed_bucket_ms(script_tf); length > 0) {
        const int64_t bars = bars_alike(calendar, script_tf, input_tf, out.interval, length, until, m);
        if (bars > 1) out.length_ms = length;
        until = std::min(until, out.interval.next_period_open_ms + (bars - 1) * length);
    }
    out.through_ms = std::max(ms, until - 1);
}

// The stretch kept that holds `ms`, resolved first if none does. Null where
// the calendar has no interval.
IntervalStretch* memo_stretch(const SessionCalendar& calendar, const Timeframe& script_tf,
                              const Timeframe& input_tf, int64_t ms, MemoState& m) {
    if (!m.valid || !script_tf.valid() || !input_tf.valid()) return nullptr;
    const auto script_unit = static_cast<std::uint8_t>(script_tf.unit());
    const auto input_unit = static_cast<std::uint8_t>(input_tf.unit());
    // Newest first: a repeated question is almost always one of the last two.
    for (std::size_t k = 1; k <= MemoState::kIntervalSlots; ++k) {
        MemoState::IntervalSlot& slot =
            m.intervals[(m.next_interval + MemoState::kIntervalSlots - k)
                        % MemoState::kIntervalSlots];
        if (slot.stretch.holds(ms) && slot.script_unit == script_unit
            && slot.script_count == script_tf.count() && slot.input_unit == input_unit
            && slot.input_count == input_tf.count()) {
            return slot.present ? &slot.stretch : nullptr;
        }
    }
    ++m.interval_resolutions;
    int64_t until = ms;
    const auto interval = memo_interval_containing(calendar, script_tf, input_tf, ms, m, &until);
    IntervalStretch stretch;
    stretch.from_ms = stretch.through_ms = ms;
    if (interval) {
        stretch.interval = *interval;
        try {
            extend_stretch(calendar, script_tf, input_tf, ms, until, m, stretch);
        } catch (...) {
            // The question has its answer and doesn't fail for the bars behind it.
            stretch.through_ms = ms;
            stretch.length_ms = 0;
        }
    }
    MemoState::IntervalSlot& slot = m.intervals[m.next_interval];
    m.next_interval = (m.next_interval + 1) % MemoState::kIntervalSlots;
    slot.present = interval.has_value();
    slot.script_unit = script_unit;
    slot.input_unit = input_unit;
    slot.script_count = script_tf.count();
    slot.input_count = input_tf.count();
    slot.stretch = stretch;
    return slot.present ? &slot.stretch : nullptr;
}

}  // namespace

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms,
                                                  SessionDayMemo& memo) {
    IntervalStretch* stretch = memo_stretch(calendar, script_tf, input_tf, ms, memo.state(calendar));
    if (!stretch) return std::nullopt;
    return stretch->at(ms);
}

std::optional<IntervalStretch> interval_stretch(const SessionCalendar& calendar,
                                                const Timeframe& script_tf,
                                                const Timeframe& input_tf,
                                                int64_t ms,
                                                SessionDayMemo& memo) {
    IntervalStretch* stretch = memo_stretch(calendar, script_tf, input_tf, ms, memo.state(calendar));
    if (!stretch) return std::nullopt;
    const NativeInterval bar = stretch->at(ms);
    IntervalStretch answer = *stretch;
    answer.interval = bar;
    answer.ahead_ms = 0;
    return answer;
}

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& tf,
                                                  int64_t ms,
                                                  SessionDayMemo& memo) {
    return interval_containing(calendar, tf, tf, ms, memo);
}

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms,
                                                  const PeriodBounds& partition,
                                                  SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    if (!m.valid || !script_tf.valid() || !input_tf.valid()) return std::nullopt;
    return interval_between(
        partition, ms, [&](int64_t at) { return memo_session_day_containing(calendar, at, m); },
        [&](int64_t at) { return memo_first_tradable_open(calendar, input_tf, at, m); });
}

std::optional<internal::TradingPeriod> period_of_day(const SessionCalendar& calendar,
                                                     TimeframeUnit unit, int count,
                                                     int64_t trading_date,
                                                     internal::WeekCount weeks,
                                                     SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    if (!m.valid) return std::nullopt;
    const auto core = calendar_period(calendar, unit, count, civil_from_days(trading_date),
                                      [&](int64_t date) {
        return memo_session_day_from_open(calendar, date, m);
    }, weeks, &m.own);
    if (!core) return std::nullopt;
    return internal::TradingPeriod{core->first_date, core->open_ms, core->last_traded_close_ms,
                                   core->next_period_open_ms};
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
    out.ordinal = filed_ordinal(calendar, ms, *day);
    out.spans.reserve(day->spans.size());
    for (const EpochSpan& span : day->spans) out.spans.emplace_back(span.start_ms, span.end_ms);
    return out;
}

static MemoState::KeptEdge& kept_edge(MemoState& m, DayEdge edge, int64_t stamp) {
    const int64_t halves = floor_div(stamp, kDayMs / 2);
    return m.day_edges[static_cast<std::size_t>(edge)][static_cast<std::size_t>(halves - 14 * floor_div(halves, 14))];
}

std::optional<int64_t> day_edge_of_another_week(const SessionCalendar& calendar, DayEdge edge, int64_t stamp,
                                                SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    const MemoState::KeptEdge& kept = kept_edge(m, edge, stamp);
    const int64_t by = stamp - kept.stamp;
    if (!kept.used || by % (7 * kDayMs) != 0) return std::nullopt;
    // The days around a stamp say for which one it stands, up to the ones of a week before and behind.
    constexpr int64_t around = 8 * kDayMs;
    if (by && !memo_steady(calendar, m, std::min(stamp, kept.stamp) - around, std::max(stamp, kept.stamp) + around))
        return std::nullopt;
    return kept.at + by;
}

void keep_day_edge(const SessionCalendar& calendar, DayEdge edge, int64_t stamp, int64_t at, SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    if (!m.valid || !repeats_weekly(calendar, m)) return;
    // Another week's question needs the clock changes of the zone. The first edge reads them, so that the memo takes
    // no more memory behind it.
    try {
        zone_load(calendar, m);
    } catch (...) {
        return;  // without memory for them the exact way answers
    }
    kept_edge(m, edge, stamp) = {true, stamp, at};
}

// Only a yes is kept, as the stamp itself: nearly every row has one.
template <class Ask>
static bool kept_yes(const SessionCalendar& calendar, DayEdge edge, int64_t ms, SessionDayMemo& memo,
                     const Ask& ask) {
    if (day_edge_of_another_week(calendar, edge, ms, memo)) return true;
    if (!ask()) return false;
    keep_day_edge(calendar, edge, ms, ms, memo);
    return true;
}

bool names_its_date(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    if (calendar.dated()) return false;
    return kept_yes(calendar, DayEdge::Named, ms, memo, [&] {
        const auto any_day = hours_on_any_day(calendar, memo);
        const auto date = session_day_ordinal(any_day.calendar, ms, any_day.memo);
        return date && day_allowed(calendar, civil_from_days(*date));
    });
}

bool counts_for_its_date(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    if (calendar.dated()) return false;
    return kept_yes(calendar, DayEdge::Counted, ms, memo, [&] {
        const auto date = session_day_ordinal(calendar, ms, memo);
        const auto any_day = hours_on_any_day(calendar, memo);
        return date && date == session_day_ordinal(any_day.calendar, ms, any_day.memo);
    });
}

std::optional<int64_t> session_day_ordinal(const SessionCalendar& calendar, int64_t ms,
                                           SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    // A symbol with dates of its own can file two instants of one day under
    // two dates, so there each one is asked for.
    const bool listed = internal::TradingCalendarScope::lists_days(calendar.timezone(), calendar.literal());
    if (!listed && m.date_from <= ms && ms < m.date_until) return m.date;
    const SessionDay* day = memo_session_day_containing(calendar, ms, m);
    if (!day) return std::nullopt;
    const int64_t date = filed_ordinal(calendar, ms, *day);
    if (!listed) {
        m.date = date;
        m.date_from = ms;
        m.date_until = same_day_until(*day, ms, m);
    }
    return date;
}

bool in_session(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo,
                std::pair<int64_t, int64_t>* window) {
    MemoState& m = memo.state(calendar);
    if (!m.valid) return false;
    const SessionDay* day = memo_session_day_containing(calendar, ms, m);
    if (!day || !ms_in_spans(day->spans, ms)) return false;
    // Every instant of a certified cycle reads its day; in UTC the cycles tile.
    if (window && !calendar.dated() && (m.utc || memo_certified_cycle(m, ms))) {
        for (const EpochSpan& span : day->spans)
            if (span.start_ms <= ms && ms < span.end_ms)
                *window = {std::max(span.start_ms, day->origin_ms),
                           std::min(span.end_ms, day->next_origin_ms)};
    }
    return true;
}

std::optional<int64_t> next_traded(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    return m.valid ? memo_next_span_start_at_or_after(calendar, ms, m) : std::nullopt;
}

bool trades_beside_own_hours(const SessionCalendar& calendar, int64_t ms, const SessionDayMemo& memo) {
    return memo.has_own_hours() && in_session(calendar, ms);
}

const SessionWindow* first_day_part(const SessionCalendar& hours) {
    const SessionWindow* first = nullptr;
    for (const SessionWindow& w : hours.windows())
        if (w.start_minutes() < (first ? first->start_minutes() : hours.origin_minutes())
            && opens_after_break(hours, w)) first = &w;
    return first;
}

// The evening that opens on this date and holds `ms`. Its own window, not the
// span: a day window can follow without a break.
static std::optional<EpochSpan> evening_at(const SessionCalendar& hours, const CivilDate& opens, int64_t ms) {
    for (const SessionWindow& w : hours.windows()) {
        int64_t start_cm = 0;
        int64_t end_cm = 0;
        if (w.start_minutes() < hours.origin_minutes()
            || !civil_window_instance(w, opens, start_cm, end_cm)) continue;
        const auto open = resolve_civil_minutes(hours.timezone(), start_cm);
        const auto close = resolve_civil_minutes(hours.timezone(), end_cm);
        if (open && close && *open <= ms && ms < *close) return EpochSpan{*open, *close};
    }
    return std::nullopt;
}

std::optional<WeekendNight> weekend_night(const SessionCalendar& calendar,
                                          int64_t ms, SessionDayMemo& memo) {
    if (!opens_both_evenings(calendar)) return std::nullopt;
    const SessionDay* day = memo_session_day_containing(calendar, ms, memo.state(calendar));
    if (!day) return std::nullopt;
    const auto next = add_days(day->open_date, 1);
    const bool sunday = day_allowed(calendar, next);
    if (sunday == day_allowed(calendar, day->open_date)) return std::nullopt;
    const auto evening = evening_at(calendar, day->open_date, ms);
    if (!evening) return std::nullopt;
    return WeekendNight{evening->start_ms, evening->end_ms, day_number(day->trading_date), sunday};
}

bool open_with_input(const SessionCalendar& calendar, const NativeInterval* begun, int64_t first,
                     NativeInterval& bar, SessionDayMemo& memo) {
    if (!opens_both_evenings(calendar)) return false;
    if (begun && begun->next_period_open_ms == bar.next_period_open_ms) {
        bar.open_ms = begun->open_ms;
        bar.eligible_open_ms = begun->eligible_open_ms;
        return false;
    }
    const auto night = weekend_night(calendar, bar.eligible_open_ms, memo);
    if (!night || night->sunday) return false;
    const SessionDay* sunday = memo_session_day_from_open(calendar, night->date - 1, memo.state(calendar));
    if (!sunday || sunday->spans.empty() || first < sunday->origin_ms) return false;
    bar.open_ms = sunday->origin_ms;
    bar.eligible_open_ms = sunday->spans.front().start_ms;
    return true;
}

// The first day on a list of all trading days that ends behind `ms`, or null.
static const SessionDates::value_type* listed_behind(const SessionDates* days, int64_t ms) {
    if (!days) return nullptr;
    const auto* const day = std::upper_bound(days->begin(), days->end(), ms,
        [](int64_t at, const auto& listed) { return at < listed.second; });
    return day != days->end() ? day : nullptr;
}

NativeInterval opened_with_row(const SessionCalendar& calendar, const Timeframe& input, NativeInterval cell,
                               int64_t row, const SessionDates* trading_days, SessionDayMemo& memo) {
    const auto* const day = listed_behind(trading_days, row);
    const bool listed = day && day->first <= row;
    const auto opens = listed ? day->first : row;
    // A date that trades in its evening alone ends in this cell. A day that opens early goes on into the next one.
    const bool early = listed && cell.last_traded_close_ms <= opens && cell.next_period_open_ms < day->second;
    const auto its = early ? interval_containing(calendar, input, cell.next_period_open_ms, memo) : std::nullopt;
    // The cell of a date that the hours leave out has no trading.
    const bool shut = cell.last_traded_close_ms <= cell.open_ms;
    if (its) {
        cell = *its;
        cell.open_ms = cell.eligible_open_ms = opens;
    } else if (shut || opens < cell.last_traded_close_ms) {
        cell = opened_with_bar(cell, opens);
    }
    const auto* const next = listed && day + 1 != trading_days->end() ? day + 1 : nullptr;
    if (!next || next->first >= cell.next_period_open_ms) return cell;
    cell.last_traded_close_ms = std::min(cell.last_traded_close_ms, day->second);
    cell.next_period_open_ms = next->first;
    cell.next_input_open_ms = std::min(cell.next_input_open_ms, next->first);
    return cell;
}

std::optional<int64_t> left_out_until(const SessionCalendar& calendar, const Timeframe& tf,
                                      const SessionDates* trading_days, int64_t ms, SessionDayMemo& memo) {
    const auto* const next = listed_behind(trading_days, ms);
    constexpr int64_t whole_day = 86'400'000;
    if (!next && trading_days && !trading_days->empty() && ms - trading_days->back().second < whole_day) {
        // The last one. Its date has nothing more behind its close, and of later dates the list says nothing.
        const auto last = trading_days->back().second - 1;
        const auto date = in_session(calendar, last, memo) ? session_day_at(calendar, last, memo) : std::nullopt;
        const bool shut = date && !date->spans.empty() && ms < date->spans.back().second;
        return shut ? std::optional<int64_t>(date->spans.back().second) : std::nullopt;
    }
    if (!next || next == trading_days->begin() || next->first <= ms) return std::nullopt;
    const auto slot = interval_containing(calendar, tf, next->first, memo);
    return slot && ms < slot->open_ms ? std::optional<int64_t>(slot->open_ms) : std::nullopt;
}

std::optional<int64_t> closed_until(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms,
                                    int64_t previous, int64_t at, SessionDayMemo& memo) {
    using Lists = internal::TradingCalendarScope;
    const Lists dates(nullptr, nullptr, &symbol);
    const auto& tz = calendar.timezone();
    const auto& session = calendar.literal();
    const auto listed = Lists::corrected_day(ms, tz, session);
    const bool off = listed && listed->carried;
    // A date with hours of its own has no others. They name no weekday, and the
    // closed weekend before a Monday counts for it: only an evening trades there.
    const bool usual = in_session(calendar, ms, memo);
    const bool due = listed && !off
        ? listed->trades_at(ms, tz) && (usual || ms >= listed->bounds.open) : usual;
    if (!due) return ms + 1;

    const auto& hours = schedule_at(calendar, ms);
    const SessionDay* day = splits_overnight(hours)
        ? memo_session_day_containing(calendar, ms, memo.state(calendar)) : nullptr;
    if (const auto evening = day ? evening_at(hours, day->open_date, ms) : std::nullopt) {
        // The default week leaves out Saturday and Sunday, a list its days off.
        const bool default_week = opens_both_evenings(calendar);
        const auto last = day_number(day->trading_date);
        for (auto date = day_number(day->open_date); date <= last; ++date) {
            const auto own = Lists::corrected_day(ms, tz, session, date);
            if (own ? !own->carried : !default_week || day_allowed(calendar, civil_from_days(date))) continue;
            // It lies beside a day off: open as a whole or not at all.
            if (previous < evening->start_ms && evening->end_ms <= at) return evening->end_ms;
            return std::nullopt;
        }
    }
    // Trading on a day off is taken as it comes.
    if (off) return ms + 1;
    return std::nullopt;
}

// Nothing traded before `quiet`. The first slot that can lack a bar then opens there or later.
static int64_t after_quiet(const SessionCalendar& calendar, const Timeframe& tf, int64_t expected,
                           int64_t quiet, SessionDayMemo& memo) {
    if (expected >= quiet) return expected;
    auto slot = interval_containing(calendar, tf, quiet - 1, memo);
    if (!slot) return expected;
    // Before a Monday a bar that didn't trade on Friday's evening can still open on Sunday's.
    constexpr int64_t any_time = std::numeric_limits<int64_t>::max();
    const bool sunday = !tf.is_fixed() && open_with_input(calendar, nullptr, any_time, *slot, memo)
        && slot->eligible_open_ms >= quiet;
    return std::max(expected, sunday ? slot->eligible_open_ms : slot->next_input_open_ms);
}

int64_t next_open_with_bars(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input_tf,
                            int64_t expected, int64_t previous, int64_t at, SessionDayMemo& memo,
                            int64_t quiet, const SessionDates* trading_days) {
    expected = after_quiet(calendar, input_tf, expected, quiet, memo);
    const bool weeks = weeks_or_months(input_tf);
    // No bar is due where the list of all trading days has no day.
    const auto pass_left_out = [&] {
        const auto opens = expected < at ? left_out_until(calendar, input_tf, trading_days, expected, memo)
                                         : std::nullopt;
        if (opens) expected = *opens;
        return opens.has_value();
    };
    (void)pass_left_out();
    if (!input_tf.is_fixed() && (expected < at || weeks)) {
        // One bar can hold trading on a day off and the next date that trades. Then that date has none of its own.
        const auto early = previous < expected
            ? early_chart_bar(calendar, symbol, input_tf, previous, memo, trading_days) : std::nullopt;
        if (early && early->next_open_ms <= at) {
            const auto held = interval_containing(calendar, input_tf, early->next_open_ms - 1, memo);
            if (held) expected = std::max(expected, held->next_input_open_ms);
            (void)pass_left_out();
        }
        if (expected >= at) {
            // A week or a month can open with a day off that lies in the calendar's one before it.
            const auto opened = weeks && at < expected && !(early && at < early->next_open_ms)
                ? early_chart_bar(calendar, symbol, input_tf, at, memo, trading_days) : std::nullopt;
            return opened && opened->open_ms == at && expected < opened->next_open_ms ? at : expected;
        }
        // A day, a week or a month has a bar unless all of its dates are off. The
        // next bar is then the one with the first date that trades.
        const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
        const auto listed = internal::TradingCalendarScope::corrected_day(
            expected, calendar.timezone(), calendar.literal());
        const bool off = listed && listed->carried;
        auto next = interval_containing(calendar, input_tf, off ? listed->bounds.close - 1 : expected, memo);
        if (!next) return expected;
        auto due = off ? std::max(expected, next->eligible_open_ms) : expected;
        // The list of all trading days has one day for a date off that trades and for the date for which this counts.
        // So a week or a month can have trading and no bar. The list doesn't say what was ahead of its first day.
        const auto* const day = weeks ? listed_behind(trading_days, expected) : nullptr;
        const auto counted = day && (day != trading_days->begin() || day->first <= expected)
            ? interval_containing(calendar, input_tf, day->second - 1, memo) : std::nullopt;
        if (counted && next->open_ms < counted->open_ms) {
            next = counted;
            due = next->eligible_open_ms;
        }
        // The bar that came can open with trading on a day off before that, in any part of the hours.
        const auto opened = at < due
            ? early_chart_bar(calendar, symbol, input_tf, at, memo, trading_days) : std::nullopt;
        if (opened && opened->open_ms == at) return at;
        // Before a Monday the bar that came names the evening that traded.
        return open_with_input(calendar, nullptr, at, *next, memo) && next->eligible_open_ms == at ? at : due;
    }
    while (expected < at) {
        if (pass_left_out()) continue;
        const auto closed = closed_until(calendar, symbol, expected, previous, at, memo);
        const auto slot = closed ? interval_containing(calendar, input_tf, *closed - 1, memo) : std::nullopt;
        if (!slot || slot->next_input_open_ms <= expected) break;
        expected = slot->next_input_open_ms;
    }
    return expected;
}

// Whether the hours put a night ahead of the day and leave this date out, such as a Saturday. They
// file the evening in front of it, and what trades on it, with the next date that they name.
static bool left_out(const SessionCalendar& calendar, int64_t date) {
    return !calendar.dated() && first_day_part(calendar) && !day_allowed(calendar, civil_from_days(date));
}

// The date on which the minute before `close` lies.
static int64_t date_closed_at(const SessionCalendar& calendar, int64_t close) {
    std::tm local{};
    decompose_ms_local(close - 1, calendar.timezone(), local);
    return days_from_civil(local.tm_year + 1900, static_cast<unsigned>(local.tm_mon + 1),
                           static_cast<unsigned>(local.tm_mday));
}

// When the day part of a date opens behind its night.
static std::optional<int64_t> day_part_opens(const SessionCalendar& calendar, int64_t date) {
    const auto* const first = first_day_part(calendar);
    return first ? resolve_civil_minutes(calendar.timezone(), date * 1440 + first->start_minutes()) : std::nullopt;
}

// Whether a bar that closes there ends with the day part of such a date (EarlyDay::close).
static bool closes_left_out(const SessionCalendar& calendar, int64_t close) {
    if (calendar.dated() || !first_day_part(calendar)) return false;
    const auto date = date_closed_at(calendar, close);
    if (!left_out(calendar, date)) return false;
    const auto opens = day_part_opens(calendar, date);
    return opens && *opens < close;
}
// A bar within the day has no close by the hours there.
static bool closes_left_out(const SessionCalendar& calendar, const NativeInterval& bar) {
    return bar.eligible_open_ms < bar.last_traded_close_ms && closes_left_out(calendar, bar.last_traded_close_ms);
}

// The same on hours within one date, where a row has shown that such a date trades (end_day_off_with).
static bool closes_shown(const SessionCalendar& calendar, const NativeInterval& bar, SessionDayMemo& memo) {
    if (!within_one_date(calendar) || bar.eligible_open_ms >= bar.last_traded_close_ms) return false;
    const auto date = date_closed_at(calendar, bar.last_traded_close_ms);
    return !day_allowed(calendar, civil_from_days(date)) && !memo.state(calendar).own.within(date, date);
}

bool trading_ends_with(const SessionCalendar& calendar, const SymInfo& symbol, const NativeInterval& script,
                       const NativeInterval& input, std::optional<int64_t> print, SessionDayMemo& memo) {
    // Neither the usual hours nor a day off know when a date is over that the hours leave out.
    if (closes_left_out(calendar, script) || closes_shown(calendar, script, memo))
        return std::max(input.last_traded_close_ms, input.next_period_open_ms) >= script.last_traded_close_ms;
    const auto by_hours = [&] { return trading_ends_with(calendar, script, input, print, memo); };
    if (symbol.session_corrections.empty() && symbol.session_holidays.empty()) return by_hours();
    bool own_hours_trade = false;
    {
        const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
        if (const auto day = internal::TradingCalendarScope::corrected_day(
                input.eligible_open_ms, calendar.timezone(), calendar.literal())) {
            // Trading on a day off has no hours of its own. The usual ones end it.
            if (day->carried) return by_hours();
            own_hours_trade = day->trades_at(input.eligible_open_ms, calendar.timezone());
        }
    }
    // A bar behind the close of its day has at most a print at that close.
    if (!own_hours_trade && script.last_traded_close_ms <= script.eligible_open_ms) return by_hours();
    return next_open_with_bars(calendar, symbol, *parse_timeframe("1"), input.next_period_open_ms,
                               input.open_ms, script.next_period_open_ms, memo) >= script.next_period_open_ms;
}

int64_t first_day_open(const SessionCalendar& calendar, const SymInfo* symbol,
                       const NativeInterval& bar, int64_t first, const SessionDates* trading_days) {
    auto open = bar.eligible_open_ms;
    if (symbol && !(symbol->session_corrections.empty() && symbol->session_holidays.empty())) {
        // The first input can show that a day off trades.
        internal::EarlyOpenings openings;
        internal::TradingCalendarScope::note_early_opening(first, *symbol, openings);
        const internal::TradingCalendarScope dates(nullptr, nullptr, symbol, &openings);
        open = internal::TradingCalendarScope::first_traded_open(
            open, bar.next_period_open_ms, calendar.timezone(), calendar.literal());
    }
    if (const auto* const day = listed_behind(trading_days, bar.open_ms);
        day && day->first < bar.next_period_open_ms) open = std::max(open, day->first);
    return open <= first ? std::max(open, bar.open_ms) : bar.open_ms;
}

// Where a period of several dates ends by the days off that `symbol` lists: as the first of those
// behind its last date that trades opens. `close` is the end of its hours. The calendar's own end
// where its last day trades, and where none does.
static int64_t end_by_dates(const SessionCalendar& calendar, const SymInfo& symbol, const PeriodBounds& period,
                            int64_t close, SessionDayMemo& memo) {
    const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
    auto end = period.next_open_ms;
    for (auto at = close - 1; at >= period.open_ms;) {
        const auto day = session_day_at(calendar, at, memo);
        if (!day || day->origin_ms > at) break;
        if (!day->spans.empty()) {
            const auto listed = internal::TradingCalendarScope::corrected_day(
                day->spans.back().second - 1, calendar.timezone(), calendar.literal());
            if (!listed || !listed->carried) return end;
            end = day->origin_ms;
        }
        at = day->origin_ms - 1;
    }
    return period.next_open_ms;
}

std::optional<PeriodBounds> early_period(const SessionCalendar& calendar, const SymInfo& symbol,
                                         const Timeframe& tf, int64_t ms, SessionDayMemo& memo, int64_t width_ms) {
    if (symbol.session_holidays.empty()) return std::nullopt;
    using Lists = internal::TradingCalendarScope;
    const Lists dates(nullptr, nullptr, &symbol);
    const auto& tz = calendar.timezone();
    const auto& session = calendar.literal();
    const auto day = Lists::corrected_day(ms, tz, session);
    if (!day || !day->carried) return std::nullopt;
    const auto open = Lists::early_open(ms, tz, session, day, width_ms);
    const auto period = interval_containing(calendar, tf, day->bounds.open, memo);
    if (!open || !period || *open >= period->open_ms) return std::nullopt;
    return PeriodBounds{*open, period->next_period_open_ms};
}

std::optional<NativeInterval> last_date_held(const SessionCalendar& calendar, const SymInfo* symbol,
                                             const Timeframe& input, const SessionDates* trading_days,
                                             int64_t ms, SessionDayMemo& memo) {
    if (!single_days(input)) return std::nullopt;
    const auto* const day = listed_behind(trading_days, ms);
    const bool listed = day && day->first == ms;
    const auto off = listed || !symbol ? std::nullopt : early_period(calendar, *symbol, input, ms, memo);
    if (!listed && (!off || off->open_ms != ms)) return std::nullopt;
    const auto last = (listed ? day->second : off->next_open_ms) - 1;
    // A date that the hours leave out, such as a Saturday, has no cell of its own (row_beside_left_out).
    if (listed && !in_session(calendar, last, memo)) return std::nullopt;
    const auto date = interval_containing(calendar, input, last, memo);
    return date && ms < date->open_ms ? date : std::nullopt;
}

std::optional<PeriodBounds> early_chart_bar(const SessionCalendar& calendar, const SymInfo& symbol,
                                            const Timeframe& chart, int64_t ms, SessionDayMemo& memo,
                                            const SessionDates* trading_days, int64_t width_ms) {
    auto bar = early_period(calendar, symbol, chart, ms, memo, width_ms);
    // A list of all trading days has that trading in the day for which it counts.
    if (const auto* const day = listed_behind(trading_days, ms); day && day->first <= ms) {
        const auto own = interval_containing(calendar, chart, day->second - 1, memo);
        if (own && ms < own->open_ms)
            bar = PeriodBounds{bar ? std::min(bar->open_ms, day->first) : day->first, own->next_period_open_ms};
    }
    const auto period = bar && !single_days(chart)
        ? interval_containing(calendar, chart, bar->next_open_ms - 1, memo) : std::nullopt;
    if (!period) return bar;
    bar->next_open_ms = end_by_dates(calendar, symbol, {period->open_ms, bar->next_open_ms},
                                     period->last_traded_close_ms, memo);
    if (const auto* const next = listed_behind(trading_days, period->next_period_open_ms))
        bar->next_open_ms = std::min(bar->next_open_ms, next->first);
    return bar;
}

// Files a bar in order of time, true where that changes the list. Of two with one end the
// earlier opening stays.
static bool add_bar(EarlyDays& days, int64_t open, int64_t end) {
    const auto at = std::lower_bound(days.begin(), days.end(), end,
        [](const auto& day, int64_t ms) { return day.second < ms; });
    if (at == days.end() || at->second != end) days.emplace(at, open, end);
    else if (open < at->first) at->first = open;
    else return false;
    return true;
}

namespace {

// A date that the hours leave out and that trades: when its trading day opens, with the night in front
// of it, when that is over, and when the next one opens.
struct LeftOutDay {
    int64_t date, open, close, next;
};

// The night and the day part of a date by the usual hours, also of one that they leave out.
const SessionDay* day_on_any_date(const SessionCalendar& calendar, int64_t date, SessionDayMemo& memo) {
    const auto hours = hours_on_any_day(calendar, memo);
    const auto* const day = memo_session_day_from_open(hours.calendar, date - 1, hours.memo.state(hours.calendar));
    return day && !day->spans.empty() && day_number(day->trading_date) == date ? day : nullptr;
}

// The same for the one that holds `ms`.
const SessionDay* any_day_at(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    const auto hours = hours_on_any_day(calendar, memo);
    const auto* const day = memo_session_day_containing(hours.calendar, ms, hours.memo.state(hours.calendar));
    return day && !day->spans.empty() && day->origin_ms <= ms && ms < day->next_origin_ms ? day : nullptr;
}

}  // namespace

std::optional<int64_t> close_on_any_day(const SessionCalendar& calendar, int64_t ms, int64_t open,
                                        int64_t next_open, SessionDayMemo& memo) {
    const auto* const day = names_each_date(calendar) ? nullptr : any_day_at(calendar, ms, memo);
    if (!day) return std::nullopt;
    const auto date = day_number(day->trading_date);
    if (hours_name(calendar, date) || memo.state(calendar).own.lists(date)) return std::nullopt;
    std::optional<int64_t> close;
    for (const auto& span : day->spans)
        if (span.start_ms < next_open && open < span.end_ms) close = std::min(span.end_ms, next_open);
    return close;
}

bool closes_into_left_out(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    const auto day = session_day_at(calendar, ms, memo);
    if (!day || !day->spans.empty()) return false;
    const auto before = session_day_at(calendar, ms - 1, memo);
    return before && !before->spans.empty() && before->spans.back().second == ms;
}

// The bar of one day that holds `ms`. A Monday's begins on Friday's evening where the hours put its night there.
static std::optional<NativeInterval> bar_of_one_day(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    static const auto one_day = *parse_timeframe("1D");
    return interval_containing(calendar, one_day, ms, memo);
}

NativeInterval without_shut_evening(const SessionCalendar& calendar, const Timeframe& chart, const Timeframe& input,
                                    const NativeInterval& bar, SessionDayMemo& memo) {
    const auto night = weekend_night(calendar, bar.next_period_open_ms, memo);
    const auto monday = night && night->sunday ? bar_of_one_day(calendar, night->open_ms, memo) : std::nullopt;
    const auto ended = monday ? interval_containing(calendar, chart, input, bar.open_ms,
                                                    {bar.open_ms, monday->open_ms}, memo) : std::nullopt;
    return ended.value_or(bar);
}

// When the hours open the day of a row that is stamped at `ms`, right in front of its date, if they open it on an
// evening before: a Monday on Friday's. Else none.
static std::optional<int64_t> evening_of_hours(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    if (calendar.dated() || !first_day_part(calendar)) return std::nullopt;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const auto* const any = any_day_at(calendar, ms, memo);
    if (!any || any->origin_ms != ms || !day_allowed(calendar, any->trading_date)) return std::nullopt;
    const auto day = bar_of_one_day(calendar, ms, memo);
    return day && day->open_ms < ms ? std::optional(day->open_ms) : std::nullopt;
}

// The hours put the night of such a day on that earlier evening, and the market can have it right in front of the date.
// When it opens there and its date, if `ms` lies in it. Else none.
static std::optional<std::pair<int64_t, int64_t>> night_in_front(const SessionCalendar& calendar, int64_t ms,
                                                                 SessionDayMemo& memo) {
    if (calendar.dated() || !first_day_part(calendar) || in_session(calendar, ms, memo)) return std::nullopt;
    const auto* const any = any_day_at(calendar, ms, memo);
    if (!any || !ms_in_spans(any->spans, ms)) return std::nullopt;
    const std::pair<int64_t, int64_t> night{any->origin_ms, day_number(any->trading_date)};
    return evening_of_hours(calendar, night.first, memo) ? std::optional(night) : std::nullopt;
}

std::optional<int64_t> close_in_night(const SessionCalendar& calendar, int64_t open, int64_t next_open,
                                      SessionDayMemo& memo) {
    if (!night_in_front(calendar, open, memo)) return std::nullopt;
    return overlap_end(any_day_at(calendar, open, memo)->spans, open, next_open);
}

// The day that holds `ms` can have hours of its own that open with an evening, while the usual ones open its night on
// an evening before as well: a Monday's on Friday's. Then both evenings, the usual one first. Else none.
static std::optional<std::pair<int64_t, int64_t>> own_night_in_front(const SessionCalendar& calendar, int64_t ms,
                                                                     SessionDayMemo& memo) {
    if (!memo.has_own_hours() || !first_day_part(calendar)) return std::nullopt;
    const auto* const day = memo_session_day_containing(calendar, ms, memo.state(calendar));
    if (!day || !day->own) return std::nullopt;
    const auto opens = day->origin_ms;
    const auto whole = bar_of_one_day(calendar, opens, memo);
    return whole && whole->open_ms < opens ? std::optional(std::pair(whole->open_ms, opens)) : std::nullopt;
}

// Whether bars are taken as they come at `ms`, in the night of `date`: on a listed day off, and beside the hours that
// the date has of its own.
static bool taken_as_they_come(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms, int64_t date) {
    using Lists = internal::TradingCalendarScope;
    const Lists dates(nullptr, nullptr, &symbol);
    const auto listed = Lists::corrected_day(ms, calendar.timezone(), calendar.literal(), date);
    return listed && (listed->carried || !listed->trades_at(ms, calendar.timezone()));
}

std::optional<int64_t> shown_evening(const SessionCalendar& calendar, const Timeframe& input, const Bar* rows,
                                     std::size_t count, SessionDayMemo& memo) {
    if (input.is_fixed() || calendar.dated() || !first_day_part(calendar)) return std::nullopt;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    for (const auto* const end = rows + count; rows != end; ++rows) {
        const auto stamp = rows->timestamp;
        if (evening_of_hours(calendar, stamp, memo)) return stamp;
        // Or they open a Monday here themselves, on the evening in front of a date that they leave out.
        const auto* const any = any_day_at(calendar, stamp, memo);
        if (!any || any->origin_ms != stamp || day_allowed(calendar, any->trading_date)) continue;
        const auto day = bar_of_one_day(calendar, stamp, memo);
        if (day && day->open_ms == stamp) return stamp;
    }
    return std::nullopt;
}

int64_t evening_by_other_rows(const SessionCalendar& calendar, int64_t open, int64_t first,
                              const std::optional<int64_t>& shown, SessionDayMemo& memo) {
    if (!shown || first < *shown) return open;
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const auto other = bar_of_one_day(calendar, *shown, memo);
    if (!other || other->open_ms == *shown) return open;  // the market keeps to the evening of the hours
    const auto date = session_day_ordinal(calendar, open, memo);
    if (!date || memo.state(calendar).own.lists(*date)) return open;
    const auto* const day = day_on_any_date(calendar, *date, memo);
    return day && day->origin_ms <= first ? std::max(open, day->origin_ms) : open;
}

int64_t evening_by_row(const SessionCalendar& calendar, const Timeframe& input, int64_t open, int64_t first,
                       SessionDayMemo& memo) {
    if (calendar.dated() || !first_day_part(calendar)) return open;
    {
        // The usual hours tell for which date an evening counts. One with hours of its own opens with them.
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const auto date = session_day_ordinal(calendar, open, memo);
        if (!date) return open;
        if (const auto* const own = memo.state(calendar).own.within(*date, *date)) {
            const auto opens = resolve_civil_minutes(calendar.timezone(), own->opens);
            return opens && *opens <= first ? std::max(open, *opens) : open;
        }
        const auto* const day = any_day_at(calendar, first, memo);
        if (day && day_number(day->trading_date) == *date && open < day->origin_ms
            && (input.is_fixed() ? first < day->spans.front().end_ms : first == day->origin_ms))
            return day->origin_ms;
    }
    if (!input.is_fixed()) return open;
    // A list can open the day behind that evening.
    return std::max(open, internal::TradingCalendarScope::evening_open(
        first, open, calendar.timezone(), calendar.literal()));
}

namespace {

// A later date with hours of its own can open on such a date behind its `close`, before the evening does. When it
// opens then, or nothing.
std::optional<int64_t> opens_before_evening(const SessionCalendar& calendar, int64_t date, int64_t close,
                                            SessionDayMemo& memo) {
    const auto* const own = memo.state(calendar).own.within(date + 1, date + 7);
    const auto opens = own ? resolve_civil_minutes(calendar.timezone(), own->opens) : std::nullopt;
    const auto* const usual = opens && close <= *opens ? day_on_any_date(calendar, date, memo) : nullptr;
    return usual && *opens < usual->next_origin_ms ? opens : std::nullopt;
}

// When the day behind such a date opens by the hours, as long as no row shows an earlier evening.
int64_t opens_behind(const SessionCalendar& calendar, int64_t date, SessionDayMemo& memo) {
    int64_t open = kInt64Max;
    for (auto next = date + 1; next < date + 8 && open == kInt64Max; ++next) {
        if (!day_allowed(calendar, civil_from_days(next))) continue;
        if (const auto* const day = day_on_any_date(calendar, next, memo)) open = day->origin_ms;
    }
    return open;
}

// Those of a list of all trading days. Its days say themselves when they open and close.
std::vector<LeftOutDay> left_out_days(const SessionCalendar& calendar, const SessionDates& listed,
                                      SessionDayMemo& memo) {
    std::vector<LeftOutDay> found;
    if (calendar.dated() || !first_day_part(calendar)) return found;
    for (const auto& day : listed) {
        if (!found.empty() && found.back().next == kInt64Max) found.back().next = day.first;
        const auto date = date_closed_at(calendar, day.second);
        if (left_out(calendar, date)) found.push_back({date, day.first, day.second, kInt64Max});
    }
    if (!found.empty() && found.back().next == kInt64Max)
        found.back().next = opens_behind(calendar, found.back().date, memo);
    return found;
}

// Without such a list its hours in `symbol` name the date, or its rows show that it trades. A night in
// front of days off without a row is part of it as well. The first row behind it says with which
// evening the next day opens. A row of a day has the night in front of it and shows less: this date
// and the next one that trades both begin with that night, so both have to have a row.
std::vector<LeftOutDay> left_out_days(const SessionCalendar& calendar, const SymInfo& symbol,
                                      const Timeframe& input, const Bar* bars, std::size_t count,
                                      SessionDayMemo& memo) {
    std::vector<LeftOutDay> found;
    if (calendar.dated() || !first_day_part(calendar)) return found;
    using Lists = internal::TradingCalendarScope;
    using Period = internal::TradingPeriod;
    const Lists dates(nullptr, nullptr, &symbol);
    const auto& tz = calendar.timezone();
    const auto& session = calendar.literal();
    const auto* const end = bars ? bars + count : bars;
    const auto row_from = [&](int64_t at) {
        return std::lower_bound(bars, end, at, [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
    };
    const bool of_days = !input.is_fixed();
    // When the next date is over that trades by the hours and the days off.
    const auto over_behind = [&](int64_t date) {
        const auto& off = symbol.session_holidays;
        for (auto next = date + 1; next < date + 8; ++next) {
            const auto civil = native_civil_date(next);
            if (!day_allowed(calendar, civil_from_days(next))
                || std::find(off.begin(), off.end(), civil.year * 10000 + civil.month * 100 + civil.day)
                    != off.end()) continue;
            if (const auto* const day = day_on_any_date(calendar, next, memo)) return day->next_origin_ms;
        }
        return kInt64Min;
    };
    const auto add = [&](int64_t date, std::optional<SessionPeriod> own) {
        const auto* const usual = day_on_any_date(calendar, date, memo);
        const auto opens = day_part_opens(calendar, date);
        if (!usual || !opens) return;
        const int64_t night = usual->origin_ms, until = usual->next_origin_ms;
        LeftOutDay day{date, own ? own->open : night, own ? own->close : usual->spans.back().end_ms,
                       opens_behind(calendar, date, memo)};
        // Hours of its own without the night leave that one to the next date.
        if (own && own->open >= *opens) return;
        const auto* const traded = row_from(of_days ? night : *opens);
        bool trades = traded != end && traded->timestamp < (of_days ? until : day.close);
        if (of_days && trades && traded->timestamp < *opens)
            trades = traded + 1 != end && traded[1].timestamp < over_behind(date);
        if (!own && !trades) return;
        if (!of_days && trades && traded != bars && traded[-1].timestamp < night) {
            const auto before = traded[-1].timestamp;
            const auto* const last = any_day_at(calendar, before, memo);
            const auto origin = last ? last->origin_ms : before;
            const auto by_day = last ? day_part_opens(calendar, day_number(last->trading_date)) : std::nullopt;
            if (by_day && before < *by_day) day.open = std::min(day.open, origin);
        }
        if (const auto early = opens_before_evening(calendar, date, day.close, memo)) day.next = *early;
        else if (const auto* const behind = row_from(until); behind != end)
            if (const auto* const next = any_day_at(calendar, behind->timestamp, memo)) day.next = next->origin_ms;
        found.push_back(day);
    };
    std::vector<int64_t> named;
    for (const auto& [key, text] : symbol.session_corrections)
        named.push_back(native_civil_days(key / 10000, key / 100 % 100, key % 100));
    // Shorter rows that go on behind the next date without one by day on it show a day off, and there is no day
    // to go on into.
    const auto apart = [&](int64_t date) {
        const auto kind = Period::extra_day(date, tz, session);
        if (of_days || kind != Period::ExtraDay::goes_on) return kind == Period::ExtraDay::apart;
        const auto next = Period::goes_into(date, tz, session);
        const auto opens = next ? day_part_opens(calendar, *next) : std::nullopt;
        const auto* const usual = opens ? day_on_any_date(calendar, *next, memo) : nullptr;
        const auto* const row = usual ? row_from(*opens) : end;
        return row != end && row->timestamp >= usual->spans.back().end_ms;
    };
    if (count && bars) {
        // Few dates are left out, and each of them is one question.
        const auto last = date_closed_at(calendar, end[-1].timestamp + 1);
        for (auto date = date_closed_at(calendar, bars->timestamp + 1); date <= last; ++date)
            if (left_out(calendar, date) && std::find(named.begin(), named.end(), date) == named.end()
                && apart(date)) add(date, std::nullopt);
    }
    for (const auto date : named) {
        if (!left_out(calendar, date)) continue;
        const auto own = Lists::corrected_day(date * 1440 * kMsPerMinute, tz, session, date);
        if (own && own->date == date) add(date, own->bounds);
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.date < b.date; });
    return found;
}

// The night that opens at `open` can come right behind such a date whose day part has a row. When the
// trading of that date is over, or nothing.
std::optional<int64_t> left_out_before(const SessionCalendar& calendar, const Bar* bars, std::size_t count,
                                       int64_t open, SessionDayMemo& memo) {
    const auto* const day = any_day_at(calendar, open - 1, memo);
    if (!day) return std::nullopt;
    const int64_t date = day_number(day->trading_date), close = day->spans.back().end_ms;
    const auto opens = left_out(calendar, date) ? day_part_opens(calendar, date) : std::nullopt;
    if (!opens) return std::nullopt;
    const auto* const row = std::lower_bound(bars, bars + count, *opens,
        [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
    return row != bars + count && row->timestamp < close ? std::optional<int64_t>(close) : std::nullopt;
}

// Ends the bar of the chart that counts such a date with it, and opens the next one behind it.
void add_left_out_day(const SessionCalendar& calendar, const Timeframe& chart, const LeftOutDay& day,
                      EarlyDays& days, SessionDayMemo& memo) {
    if (day.next == kInt64Max || day.next < day.close) return;
    int64_t open = day.open;
    if (single_days(chart)) {
        // An evening of days off that trade can have opened it already.
        for (const auto& bar : days)
            if (bar.first < day.open && day.open < bar.second) open = bar.first;
    } else {
        const auto period = period_of_day(calendar, chart.unit(), chart.count(), day.date,
                                          internal::WeekCount::from_1969, memo);
        // Nothing moves where the next day counts in the same bar.
        if (!period || !period->next_open || day.next <= *period->next_open) return;
        open = period->open;
        for (const auto& bar : days)
            if (period->open < bar.second && bar.second <= day.next) open = bar.first;
    }
    EarlyDay own{open, day.next}, behind;
    own.close = day.close;
    const auto held = std::find_if(days.begin(), days.end(),
        [&](const auto& bar) { return bar.first <= day.next && day.next < bar.second; });
    if (held != days.end()) behind = *held;
    else if (const auto usual = interval_containing(calendar, chart, day.next, memo))
        behind = {usual->open_ms, usual->next_period_open_ms};
    behind.first = day.next;
    days.erase(std::remove_if(days.begin(), days.end(),
        [&](const auto& bar) { return open <= bar.first && bar.first <= day.next; }), days.end());
    auto at = std::upper_bound(days.begin(), days.end(), open,
        [](int64_t ms, const auto& bar) { return ms < bar.first; });
    at = days.insert(at, own) + 1;
    if (behind.first < behind.second) days.insert(at, behind);
}

// Without a night in front of the day such a date is a bar of its own by the hours of any day. Only
// trading on a day off can have opened that bar before: it counts for the next date that trades. A row
// at `ms` on such a date ends the chart's day with it then. True where that changes the list.
bool end_day_off_with(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& chart, int64_t ms,
                      EarlyDays& days, SessionDayMemo& memo) {
    if (!single_days(chart) || !within_one_date(calendar)) return false;
    const auto held = std::find_if(days.begin(), days.end(),
        [&](const auto& bar) { return bar.first <= ms && ms < bar.second; });
    if (held == days.end() || held->close > ms) return false;
    const auto* const any = any_day_at(calendar, ms, memo);
    if (!any || !ms_in_spans(any->spans, ms)) return false;
    const int64_t date = day_number(any->trading_date), close = any->spans.back().end_ms;
    // Hours of its own say themselves when the date is over, and as a day off it counts for a later one.
    const auto civil = native_civil_date(date);
    const auto& off = symbol.session_holidays;
    if (day_allowed(calendar, any->trading_date) || memo.state(calendar).own.within(date, date)
        || std::find(off.begin(), off.end(), civil.year * 10000 + civil.month * 100 + civil.day) != off.end())
        return false;
    const auto usual = interval_containing(calendar, chart, ms, memo);
    if (!usual || usual->open_ms <= held->first) return false;
    held->second = usual->next_period_open_ms;
    held->close = close;
    return true;
}

// A row of a live run at `ms`, behind the one at `before`. The first one in the day part of such a date
// ends the chart's day with it, and the first one behind it says with which evening the next day opens.
// True where that changes the list.
bool note_left_out_row(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& chart, int64_t ms,
                       int64_t before, EarlyDays& days, SessionDayMemo& memo) {
    if (calendar.dated()) return false;
    if (!first_day_part(calendar)) return end_day_off_with(calendar, symbol, chart, ms, days, memo);
    const auto* const any = any_day_at(calendar, ms, memo);
    if (!any) return false;
    const int64_t date = day_number(any->trading_date), origin = any->origin_ms, close = any->spans.back().end_ms;
    const auto passed = std::find_if(days.begin(), days.end(), [&](const auto& bar) {
        return bar.first < bar.close && before < bar.close && bar.close <= origin && bar.second != origin; });
    if (passed != days.end()) {
        // The next day has opened before this evening then.
        if (opens_before_evening(calendar, date_closed_at(calendar, passed->close), passed->close, memo)) return false;
        const auto next = passed + 1;
        const bool behind = next != days.end() && next->first == passed->second;
        // Trading on a day off can have opened its own bar there.
        const bool opened = std::any_of(next, days.end(), [&](const auto& bar) { return bar.first == origin; });
        passed->second = origin;
        if (behind && !opened && origin < next->second) next->first = origin;
        else if (behind) days.erase(next);  // nothing traded in it
        return true;
    }
    if (!left_out(calendar, date)) return false;
    const auto held = std::find_if(days.begin(), days.end(),
        [&](const auto& bar) { return bar.first <= ms && ms < bar.second; });
    const auto opens = day_part_opens(calendar, date);
    if (!opens || ms < *opens || ms >= close || !single_days(chart)
        || (held != days.end() && held->close > ms)) return false;
    {
        const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
        using Period = internal::TradingPeriod;
        if (Period::extra_day(date, calendar.timezone(), calendar.literal()) != Period::ExtraDay::apart) return false;
    }
    int64_t open = origin;
    if (held != days.end()) open = held->first;
    else if (const auto usual = interval_containing(calendar, chart, ms, memo)) open = usual->open_ms;
    const auto early = opens_before_evening(calendar, date, close, memo);
    add_left_out_day(calendar, chart, {date, open, close, early ? *early : opens_behind(calendar, date, memo)}, days,
                     memo);
    return true;
}

}  // namespace

// The last day on the list of all trading days that opens within these bounds, or null.
static const SessionDates::value_type* last_listed(const SessionDates* days, int64_t open, int64_t next_open) {
    if (!days) return nullptr;
    const auto* const next = std::lower_bound(days->begin(), days->end(), next_open,
        [](const auto& day, int64_t ms) { return day.first < ms; });
    return next == days->begin() || next[-1].first < open ? nullptr : next - 1;
}

std::optional<int64_t> left_out_close(const SessionCalendar& calendar, const PeriodBounds& bounds,
                                      const SessionDates* trading_days) {
    const auto* const day = last_listed(trading_days, bounds.open_ms, bounds.next_open_ms);
    return day && closes_left_out(calendar, day->second) ? std::optional<int64_t>(day->second) : std::nullopt;
}

NativeInterval ended_by_list(const SessionCalendar& calendar, NativeInterval bar, const SessionDates* trading_days) {
    if (!each_within_one_date(calendar) || bar.eligible_open_ms >= bar.last_traded_close_ms) return bar;
    const auto* const day = last_listed(trading_days, bar.open_ms, bar.next_period_open_ms);
    if (day && bar.last_traded_close_ms < day->second && !hours_name(calendar, date_closed_at(calendar, day->second)))
        bar.last_traded_close_ms = day->second;
    return bar;
}

// Whether such dates can end the bars of a chart from these inputs. One of several days counts the
// dates itself.
static bool ends_with_left_out_days(const Timeframe& input, const Timeframe& chart) {
    return input.is_fixed() ? single_days(chart) || weeks_or_months(chart)
                            : single_days(input) && weeks_or_months(chart);
}

void end_with_left_out_days(const SessionCalendar& calendar, const Timeframe& input, const Timeframe& chart,
                            const SessionDates& trading_days, EarlyDays& days, SessionDayMemo& memo,
                            int64_t from) {
    if (!ends_with_left_out_days(input, chart)) return;
    for (auto day : left_out_days(calendar, trading_days, memo)) {
        if (day.close <= from) continue;
        // A row of a day opens with the evening that the hours give it, whether that trades or not.
        if (!input.is_fixed()) day.next = std::min(day.next, opens_behind(calendar, day.date, memo));
        add_left_out_day(calendar, chart, day, days, memo);
    }
}

bool note_early_day(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input,
                    const Timeframe& chart, int64_t ms, EarlyDays& days, SessionDayMemo& memo,
                    const SessionDates* trading_days, std::optional<int64_t> row_before) {
    // What trades up to the close of a date that the hours leave out is its own, also beside a day off.
    if (std::any_of(days.begin(), days.end(), [ms](const auto& day) { return day.first <= ms && ms < day.close; }))
        return false;
    const auto opened = early_chart_bar(calendar, symbol, chart, ms, memo, trading_days, fixed_bucket_ms(input));
    const bool changed = opened && add_bar(days, opened->open_ms, opened->next_open_ms);
    if (!row_before) return changed;
    const bool listed = trading_days && !trading_days->empty();
    // The dates to come that the hours leave out keep their bars.
    if (changed && listed) end_with_left_out_days(calendar, input, chart, *trading_days, days, memo, ms);
    if (changed && !listed && ends_with_left_out_days(input, chart))
        for (const auto& day : left_out_days(calendar, symbol, input, nullptr, 0, memo))
            if (day.close > ms) add_left_out_day(calendar, chart, day, days, memo);
    // The list has all of them, and when the days behind them open.
    if (listed) return changed;
    return note_left_out_row(calendar, symbol, chart, ms, *row_before, days, memo) || changed;
}

EarlyDays held_nights(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input,
                      const Timeframe& chart, const Bar* bars, std::size_t count, SessionDayMemo& memo) {
    EarlyDays nights;
    if (!bars || !input.is_fixed() || !joins_dates(input, chart)
        || (!calendar.dated() && !first_day_part(calendar))) return nights;
    using Lists = internal::TradingCalendarScope;
    const Lists dates(nullptr, nullptr, &symbol);
    const auto& tz = calendar.timezone();
    const auto& session = calendar.literal();
    // A day part without rows and the next night lie between such a night and the day part for which
    // it counts. That is a day, or an hour less where the clocks change.
    constexpr int64_t apart = 23 * int64_t{3'600'000};
    for (std::size_t i = 1; i < count; ++i) {
        const auto before = bars[i - 1].timestamp, now = bars[i].timestamp;
        if (now - before < apart) continue;
        // Two rows say that both are of one date, and the hours say for which one that counts.
        const auto shown = internal::two_leg_trading_day_stamps(tz, session, bars + i - 1, 2, {}, true);
        if (shown.size() < 2 || shown.front() > before || now >= shown[1]) continue;
        const auto date = session_day_ordinal(calendar, now, memo);
        // The lists can say it, too, or the hours themselves.
        if (!date || session_day_ordinal(calendar, before, memo) == date) continue;
        const auto period = period_of_day(calendar, chart.unit(), chart.count(), *date,
                                          internal::WeekCount::from_1969, memo);
        if (!period || !period->last_close || !period->next_open || shown.front() >= period->open) continue;
        nights.emplace_back(shown.front(), end_by_dates(calendar, symbol, {period->open, *period->next_open},
                                                        *period->last_close, memo));
    }
    return nights;
}

// The bars of a chart that open or end so by the lists.
static EarlyDays days_by_lists(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input,
                               const Timeframe& chart, const Bar* bars, std::size_t count, SessionDayMemo& memo,
                               const SessionDates* trading_days) {
    EarlyDays days;
    // The chart's own bars of one or several days stay with their dates.
    if ((symbol.session_holidays.empty() && !trading_days)
        || !(weeks_or_months(chart) ? input.valid() : joins_dates(input, chart))) return days;
    if (!bars) count = 0;
    const auto row_from = [&](int64_t at) {
        return std::lower_bound(bars, bars + count, at,
            [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
    };
    if (count && !symbol.session_holidays.empty()) {
        internal::EarlyOpenings openings;
        openings.width_ms = fixed_bucket_ms(input);
        internal::TradingCalendarScope::find_early_openings(symbol, bars, count, openings);
        for (const auto& row : openings.holidays) {
            // Hours of the date's own can hold this trading already. Then they say when the date opens.
            const auto* const first = row_from(row.second);
            const auto* const day = first == bars + count ? nullptr
                : memo_session_day_containing(calendar, first->timestamp, memo.state(calendar));
            if (!day || day_number(day->trading_date) != row.first)
                (void)note_early_day(calendar, symbol, input, chart, row.second, days, memo, trading_days);
        }
    }
    // On a list of all trading days the first one of a bar can begin in the bar before. That one
    // ends there, and a row there opens the bar of its day.
    auto until = std::numeric_limits<int64_t>::min();
    while (const auto* const day = listed_behind(trading_days, until)) {
        const auto own = interval_containing(calendar, chart, day->second - 1, memo);
        until = own ? std::max(day->second, own->next_period_open_ms) : day->second;
        if (!own || day->first >= own->open_ms) continue;
        const auto before = interval_containing(calendar, chart, day->first, memo);
        if (before && before->open_ms < day->first) (void)add_bar(days, before->open_ms, day->first);
        if (const auto* const row = row_from(day->first); row != bars + count)
            (void)note_early_day(calendar, symbol, input, chart, row->timestamp, days, memo, trading_days);
    }
    if (single_days(chart)) return days;
    for (const int date : symbol.session_holidays) {
        const auto period = period_of_day(calendar, chart.unit(), chart.count(),
            native_civil_days(date / 10000, date / 100 % 100, date % 100), internal::WeekCount::from_1969, memo);
        if (!period || !period->last_close || !period->next_open) continue;
        const auto end = end_by_dates(calendar, symbol, {period->open, *period->next_open},
                                      *period->last_close, memo);
        if (end != *period->next_open) (void)add_bar(days, period->open, end);
    }
    // A weekend that no list names can trade behind the days off that end a bar. It goes on then.
    for (auto& day : days) {
        const auto* const behind = row_from(day.second);
        if (behind == bars + count
            || early_chart_bar(calendar, symbol, chart, behind->timestamp, memo, trading_days,
                               fixed_bucket_ms(input))) continue;
        const auto usual = interval_containing(calendar, chart, behind->timestamp, memo);
        if (usual && usual->open_ms < day.second) day.second = usual->next_period_open_ms;
    }
    return days;
}

EarlyDays early_days(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input,
                     const Timeframe& chart, const Bar* bars, std::size_t count, SessionDayMemo& memo,
                     const SessionDates* trading_days, bool nights) {
    auto days = days_by_lists(calendar, symbol, input, chart, bars, count, memo, trading_days);
    if (!nights) return days;
    const bool listed = trading_days && !trading_days->empty();
    if (!listed && bars && single_days(chart) && within_one_date(calendar))
        for (const auto& day : EarlyDays(days)) {
            const auto* row = std::lower_bound(bars, bars + count, day.first,
                [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
            while (row != bars + count && row->timestamp < day.second
                   && !end_day_off_with(calendar, symbol, chart, row->timestamp, days, memo)) ++row;
        }
    if (!listed) for (const auto& night : held_nights(calendar, symbol, input, chart, bars, count, memo)) {
        // The bar before it ends there.
        const auto open = night.first;
        const auto at = std::lower_bound(days.begin(), days.end(), open,
            [](const auto& day, int64_t ms) { return day.second < ms; });
        const auto before = interval_containing(calendar, chart, open - 1, memo);
        if (at != days.end() && at->first < open) at->second = open;
        else if (before && open < before->next_period_open_ms) (void)add_bar(days, before->open_ms, open);
        (void)add_bar(days, open, night.second);
        const auto close = left_out_before(calendar, bars, count, open, memo);
        const auto ended = std::find_if(days.begin(), days.end(),
            [open](const auto& day) { return day.second == open; });
        if (close && ended != days.end()) ended->close = *close;
    }
    if (listed) end_with_left_out_days(calendar, input, chart, *trading_days, days, memo);
    else if (ends_with_left_out_days(input, chart))
        for (const auto& day : left_out_days(calendar, symbol, input, bars, count, memo))
            add_left_out_day(calendar, chart, day, days, memo);
    return days;
}

// By a list of all trading days, which says itself when the date and the one behind it trade.
static std::optional<NativeInterval> row_on_list(const SessionCalendar& calendar, const Timeframe& input,
                                                 const SessionDates& listed, int64_t ms, SessionDayMemo& memo) {
    const auto* const day = listed_behind(&listed, ms);
    if (!day) return std::nullopt;
    const bool own = closes_left_out(calendar, day->second);
    const bool behind = day != listed.begin() && closes_left_out(calendar, day[-1].second);
    const auto usual = own || behind ? interval_containing(calendar, input, day->second - 1, memo) : std::nullopt;
    if (!usual) return std::nullopt;
    // A row of a day opens with the evening that the hours give it, whether that trades or not.
    const auto evening_behind = [&](const auto& ended) {
        return opens_behind(calendar, date_closed_at(calendar, ended.second), memo);
    };
    PeriodBounds bounds{day->first, usual->next_period_open_ms};
    if (behind) bounds.open_ms = std::min(bounds.open_ms, evening_behind(day[-1]));
    if (own) bounds.next_open_ms = std::min(bounds.next_open_ms, evening_behind(*day));
    if (day + 1 != listed.end()) bounds.next_open_ms = std::min(bounds.next_open_ms, day[1].first);
    auto row = interval_containing(calendar, input, input, ms, bounds, memo);
    if (row && own) {
        row->last_traded_close_ms = day->second;
        row->next_input_open_ms = bounds.next_open_ms;
    }
    return row;
}

std::optional<NativeInterval> row_beside_left_out(const SessionCalendar& calendar, const Timeframe& input,
                                                  const EarlyDays& days, const SessionDates* trading_days,
                                                  int64_t ms, SessionDayMemo& memo) {
    if (!single_days(input)) return std::nullopt;
    if (trading_days && !trading_days->empty()) return row_on_list(calendar, input, *trading_days, ms, memo);
    const auto usual = days.empty() ? std::nullopt : interval_containing(calendar, input, ms, memo);
    if (!usual) return std::nullopt;
    const auto day = std::find_if(days.begin(), days.end(), [&](const auto& bar) {
        return bar.first < bar.close && usual->open_ms < bar.second && bar.second < usual->next_period_open_ms; });
    if (day == days.end()) return std::nullopt;
    const bool own = ms < day->close;
    auto row = interval_containing(calendar, input, input, ms,
        own ? PeriodBounds{usual->open_ms, day->second} : PeriodBounds{day->second, usual->next_period_open_ms}, memo);
    if (row && own) {
        row->last_traded_close_ms = day->close;
        row->next_input_open_ms = day->second;
    }
    return row;
}

std::optional<NativeInterval> early_day(const SessionCalendar& calendar, const Timeframe& chart,
                                        const Timeframe& input, const EarlyDays& days, int64_t ms,
                                        SessionDayMemo& memo) {
    const auto later = std::upper_bound(days.begin(), days.end(), ms,
        [](int64_t at, const auto& day) { return at < day.first; });
    if (later == days.begin()) return std::nullopt;
    const PeriodBounds bounds{later[-1].first, later[-1].second};
    if (ms >= bounds.next_open_ms) {
        // The days off that end a bar of several dates and don't trade still count for it.
        const auto usual = single_days(chart) ? std::nullopt : interval_containing(calendar, chart, ms, memo);
        if (!usual || usual->open_ms >= bounds.next_open_ms) return std::nullopt;
        ms = bounds.open_ms;
    }
    auto bar = interval_containing(calendar, chart, input, ms, bounds, memo);
    // The usual hours can have an evening behind it that doesn't trade.
    if (bar && bounds.open_ms < later[-1].close) bar->last_traded_close_ms = later[-1].close;
    return bar;
}

bool beside_listed_days(const SessionCalendar& calendar, const SessionDates& trading_days, int64_t ms,
                        SessionDayMemo& memo) {
    return left_out_until(calendar, *parse_timeframe("1"), &trading_days, ms, memo) && in_session(calendar, ms, memo);
}

// The first instant from `ms` on that trades. `at` or a later one: none before `at` does.
static int64_t next_trading(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms, int64_t at,
                            SessionDayMemo& memo, const SessionDates* trading_days = nullptr) {
    // An evening beside a day off can trade until it is over.
    constexpr int64_t never = std::numeric_limits<int64_t>::max();
    const auto minute = parse_timeframe("1");
    return next_open_with_bars(calendar, symbol, *minute, ms, never, at, memo, kNothingSaid, trading_days);
}

bool in_extension(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    if ((!calendar.has_grid_marks() && !memo.has_own_hours()) || in_session(calendar, ms, memo)) return false;
    const auto minute = interval_containing(calendar, *parse_timeframe("1"), ms, memo);
    return minute && minute->eligible_open_ms < ms && ms < minute->last_traded_close_ms;
}

// A date that the hours leave out, such as a Saturday, goes by them all the same if the market trades on
// it. One that an entry names, or that has hours of its own, goes by those alone. `open` are the same hours
// on any day.
static bool on_left_out_date(const SessionCalendar& hours, const SymInfo& symbol, const AnyDayHours& open,
                             int64_t ms) {
    const auto* const day = memo_session_day_containing(open.calendar, ms, open.memo.state(open.calendar));
    if (!day) return false;
    const auto date = day_number(day->trading_date);
    if (ListedDates::lists(hours.on_day(date), date)) return false;
    const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
    const auto listed = internal::TradingCalendarScope::corrected_day(ms - 1, hours.timezone(), hours.literal());
    return !listed || listed->carried;
}

std::optional<RowsBehindClose> rows_behind_close(const Bar* rows, std::size_t count, const Timeframe& timeframe,
                                                 const SymInfo& symbol) {
    // Only an E lets hours go on behind their close, and few have one.
    const auto goes_on = [](const std::string& hours) { return hours.find('E') != hours.npos; };
    const auto& own = symbol.session_corrections;
    if (!goes_on(symbol.session)
        && std::none_of(own.begin(), own.end(), [&](const auto& date) { return goes_on(date.second); }))
        return std::nullopt;
    const auto hours = parse_session(symbol.session.empty() ? "24x7" : symbol.session,
                                     symbol.timezone.empty() ? "UTC" : symbol.timezone, as_written);
    if (!hours) return std::nullopt;  // a run with them is refused
    SessionDayMemo memo;
    memo.own_hours(*hours, own);
    RowsBehindClose out;
    out.count = count;
    int64_t until = std::numeric_limits<int64_t>::min();  // the end of the hours that held the row before
    for (std::size_t i = 0; i < count; ++i) {
        const auto ms = rows[i].timestamp;
        if (i && ms <= rows[i - 1].timestamp) return std::nullopt;  // the run refuses such rows by name
        if (ms < until) continue;
        std::pair<int64_t, int64_t> window{ms, ms};
        if (in_session(*hours, ms, memo, &window)) {
            until = window.second;
            continue;
        }
        const bool named = in_extension(*hours, ms, memo);
        const auto by = named ? AnyDayHours{*hours, memo} : hours_on_any_day(*hours, memo);
        if (!named && !(in_extension(by.calendar, ms, by.memo) && on_left_out_date(*hours, symbol, by, ms))) continue;
        const auto bar = interval_containing(by.calendar, timeframe, ms, by.memo);
        if (!bar || bar->open_ms >= ms) continue;
        out.places.emplace_back(i, bar->open_ms);
        if (i && rows[i - 1].timestamp >= bar->open_ms) --out.count;
    }
    if (out.places.empty()) return std::nullopt;
    return out;
}

void RowsBehindClose::copy(const Bar* rows, std::size_t given, Bar* to) const {
    std::size_t read = 0;
    for (const auto& [place, open] : places) {
        to = std::copy(rows + read, rows + place, to);
        const Bar& row = rows[place];
        read = place + 1;
        if (place == 0 || rows[place - 1].timestamp < open) {
            *to = row;
            (to++)->timestamp = open;
            continue;
        }
        join(to[-1], row);
    }
    std::copy(rows + read, rows + given, to);
}

void RowsBehindClose::join(Bar& to, const Bar& row) noexcept {
    to.high = std::max(to.high, row.high);
    to.low = std::min(to.low, row.low);
    to.close = row.close;
    to.volume += row.volume;
}

std::optional<BarBeforeClose> bar_before_close(const SessionCalendar& calendar, const SymInfo& symbol,
                                               const Timeframe& timeframe, int64_t ms, SessionDayMemo& memo) {
    if (!timeframe.is_fixed() || (!calendar.has_grid_marks() && !memo.has_own_hours())) return std::nullopt;
    const bool named = in_session(calendar, ms, memo) || in_extension(calendar, ms, memo);
    const auto by = named ? AnyDayHours{calendar, memo} : hours_on_any_day(calendar, memo);
    if (!named && !on_left_out_date(calendar, symbol, by, ms)) return std::nullopt;
    const auto bar = interval_containing(by.calendar, timeframe, ms, by.memo);
    // The last instant that belongs to the bar lies behind the close.
    if (!bar || !in_extension(by.calendar, bar->last_traded_close_ms - 1, by.memo)) return std::nullopt;
    const auto day = session_day_at(by.calendar, bar->last_traded_close_ms - 1, by.memo);
    std::optional<int64_t> close;
    for (std::size_t part = 0; day && part < day->spans.size(); ++part)
        if (day->spans[part].second < bar->last_traded_close_ms) close = day->spans[part].second;
    if (!close || bar->open_ms >= *close) return std::nullopt;  // or it opens in the break by itself, on hours with a U
    return BarBeforeClose{bar->open_ms, *close, bar->last_traded_close_ms};
}

bool trades_on_by_list(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms, SessionDayMemo& memo,
                       const SessionDates* trading_days) {
    const auto* const listed = trading_days ? dated_session(*trading_days, ms) : nullptr;
    if (!listed || in_session(calendar, ms, memo)
        || next_trading(calendar, symbol, ms, listed->second, memo, trading_days) < listed->second) return false;
    const internal::TradingCalendarScope lists(nullptr, trading_days, &symbol);
    return !lists.corrected_day(ms, symbol.timezone, symbol.session);
}

bool trading_ends_at(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms, SessionDayMemo& memo,
                     const SessionDates* trading_days) {
    if (trades_on_by_list(calendar, symbol, ms, memo, trading_days)) return false;
    // A later date can trade on a day off by hours of its own. No bar is due there, but they say when each part ends.
    const auto by_own_hours = [&](int64_t at) {
        const internal::TradingCalendarScope lists(nullptr, trading_days, &symbol);
        const auto day = lists.corrected_day(at, symbol.timezone, symbol.session);
        return day && day->carried && day->held.value_or(false);
    };
    if (memo.has_own_hours() && by_own_hours(ms - 1)) return !by_own_hours(ms);
    // It can close a day where the hours don't trade, as behind an evening alone.
    const auto* const listed = trading_days ? dated_session(*trading_days, ms - 1) : nullptr;
    const bool closes = listed && listed->second == ms && !dated_session(*trading_days, ms);
    if ((closes || next_trading(calendar, symbol, ms - 1, ms, memo, trading_days) < ms)
        && next_trading(calendar, symbol, ms, ms + 1, memo, trading_days) > ms) return true;
    // Monday's night on Sunday's evening ends as every other one, though the hours are closed there.
    const auto night = night_in_front(calendar, ms - 1, memo);
    return night && !night_in_front(calendar, ms, memo) && !in_session(calendar, ms, memo)
        && !taken_as_they_come(calendar, symbol, ms - 1, night->second);
}

// Whether the last part of a day in these hours ends at `ms`, by the clock alone and whatever the run lists.
static bool closes_by_clock(const std::string& session, const std::string& timezone, int64_t ms) {
    const auto* const calendar = kept_calendar(session, timezone);
    if (!calendar) return false;
    // Each of several entries has the hours of its own dates.
    auto& memo = window_calendar_memo(*calendar);
    const auto hours = names_each_date(*calendar) ? AnyDayHours{*calendar, memo} : hours_on_any_day(*calendar, memo);
    const auto* const day = memo_session_day_containing(hours.calendar, ms - 1, hours.memo.state(hours.calendar));
    return day && day->last_traded_ms == ms;
}

bool closes_usual_day(const SymInfo& symbol, const SessionDates* trading_days, int64_t ms) {
    const internal::TradingCalendarScope lists(nullptr, trading_days, &symbol);
    const auto filed = lists.corrected_day(ms - 1, symbol.timezone, symbol.session);
    return !(filed && filed->carried) && closes_by_clock(symbol.session, symbol.timezone, ms);
}

bool closes_trading_day(const SymInfo& symbol, const SessionDates& trading_days, int64_t ms) {
    const internal::TradingCalendarScope lists(nullptr, &trading_days, &symbol);
    const auto own = lists.corrected_day(ms - 1, symbol.timezone, symbol.session);
    // The hours of a later date can have a part on a day off, and that isn't their last one.
    if (own && (!own->carried || own->held.value_or(false))) return own->bounds.close == ms;
    const auto* const listed = dated_session(trading_days, ms - 1);
    return (listed && listed->second == ms) || closes_by_clock(symbol.session, symbol.timezone, ms);
}

bool closes_into_day_off(const SessionCalendar& calendar, const SymInfo& symbol, const SessionDates& trading_days,
                         int64_t ms, SessionDayMemo& memo) {
    return trading_days.empty() && !symbol.session_holidays.empty() && in_session(calendar, ms, memo)
        && trading_ends_at(calendar, symbol, ms, memo) && closes_trading_day(symbol, trading_days, ms);
}

std::optional<int64_t> print_before_day_off(const SessionCalendar& calendar, const SymInfo& symbol,
                                            const SessionDates& trading_days, const Bar* rows, std::size_t count,
                                            SessionDayMemo& memo) {
    const auto* const end = rows + count;
    std::optional<int64_t> first;
    for (const auto named : symbol.session_holidays) {
        const auto date = native_civil_days(named / 10000, named / 100 % 100, named % 100);
        const auto noon = resolve_civil_minutes(calendar.timezone(), date * 1440 + 720);
        auto off = noon ? session_day_at(calendar, *noon, memo) : std::nullopt;
        if (off && off->ordinal < date) off = session_day_at(calendar, off->next_origin_ms, memo);
        if (!off || off->ordinal != date || off->spans.empty()) continue;
        const auto opens = off->spans.front().first;
        const auto* const row = std::lower_bound(rows, end, opens,
            [](const Bar& bar, int64_t ms) { return bar.timestamp < ms; });
        const bool alone = row != end && row->timestamp == opens
            && (row + 1 == end || row[1].timestamp >= off->spans.back().second);
        if (alone && (!first || opens < *first) && closes_into_day_off(calendar, symbol, trading_days, opens, memo))
            first = opens;
    }
    return first;
}

std::optional<int64_t> print_owed(const SessionCalendar& calendar, const SymInfo& symbol,
                                  const SessionDates& trading_days, int64_t last, int64_t until, bool at_breaks,
                                  SessionDayMemo& memo) {
    const internal::TradingCalendarScope lists(nullptr, &trading_days, &symbol);
    const auto day = lists.closing_day(last, symbol.timezone, symbol.session);
    if (!day) return std::nullopt;
    auto close = day->close;
    if (const auto hours = at_breaks ? session_day_at(calendar, last, memo) : std::nullopt)
        for (const auto& part : hours->spans)
            if (last < part.second) {
                close = std::min(close, part.second);
                break;
            }
    const bool owed = last < close && until <= close && trading_ends_at(calendar, symbol, close, memo, &trading_days)
        && !in_extension(calendar, close, memo) && (at_breaks || closes_trading_day(symbol, trading_days, close));
    return owed ? std::optional(close) : std::nullopt;
}

// Whether a day on the list of all trading days that ends behind `told` lies in `bar`, that of a chart of several days,
// weeks or months. It can trade outside the hours, as a Saturday does or the evening of a day off.
static bool goes_on_by_list(const SessionCalendar& calendar, const NativeInterval& bar, const Timeframe& chart,
                            int64_t told, SessionDayMemo& memo, const SessionDates* trading_days) {
    const bool weeks = weeks_or_months(chart);
    const auto* const day = weeks || counts_days(chart) ? listed_behind(trading_days, told) : nullptr;
    if (!day) return false;
    if (weeks) {
        const auto its = period_of_day(calendar, chart.unit(), chart.count(), date_closed_at(calendar, day->second),
                                       internal::WeekCount::from_1969, memo);
        return its && its->next_open && *its->next_open <= bar.next_period_open_ms;
    }
    const auto date = session_day_ordinal(calendar, day->second - 1, memo);
    const auto behind = session_day_ordinal(calendar, bar.next_period_open_ms, memo);
    return date && behind && *date < *behind;
}

bool trading_over(const SessionCalendar& calendar, const SymInfo& symbol, const NativeInterval& bar,
                  const Timeframe& chart, int64_t last, int64_t told, SessionDayMemo& memo,
                  const SessionDates* trading_days) {
    if (told >= bar.next_period_open_ms) return true;
    if (closes_left_out(calendar, bar) || closes_shown(calendar, bar, memo)) return told >= bar.last_traded_close_ms;
    const bool by_hours = bar.last_traded_close_ms > bar.eligible_open_ms && told >= bar.last_traded_close_ms;
    // What trades on a day off, or in the evening beside it, counts for the next date that trades. A bar of days has
    // nothing of it if that date is in a later one. A bar within the day goes by the clock.
    const auto in_a_later_bar = [&](int64_t ms) {
        if (!chart.is_calendar()) return false;
        // Behind nearly every live row the part of the hours that holds it goes on, and that is of one date.
        const auto goes_on = [&](const auto& part) { return part.start_ms <= last && ms < part.end_ms; };
        const auto* const hours = memo_session_day_containing(calendar, ms, memo.state(calendar));
        if (hours && std::any_of(hours->spans.begin(), hours->spans.end(), goes_on)) return false;
        using Lists = internal::TradingCalendarScope;
        const Lists dates(nullptr, nullptr, &symbol);
        const auto day = Lists::corrected_day(ms, calendar.timezone(), calendar.literal());
        return day && day->carried && day->bounds.close > bar.next_period_open_ms;
    };
    const auto over = [&](const SessionDates* days) {
        const auto next = next_trading(calendar, symbol, told, bar.next_period_open_ms, memo, days);
        if (next < bar.next_period_open_ms && !in_a_later_bar(next)) return false;
        if (by_hours) return true;
        const auto* const listed = listed_behind(days, bar.open_ms);  // the first day in the bar
        return (listed && listed->second <= told)
            || next_trading(calendar, symbol, bar.open_ms, told, memo, days) < told;
    };
    // Without a date that has other hours, or none, the usual ones say all of it.
    const bool dates = !symbol.session_corrections.empty() || !symbol.session_holidays.empty();
    const bool ended = (dates ? over(nullptr) : by_hours)
        || (trading_days && !trading_days->empty() && over(trading_days));
    // Nearly every live row ends while its bar goes on. So what can keep a bar open behind its hours is asked last.
    return ended && !in_extension(calendar, told, memo)
        && !trades_on_by_list(calendar, symbol, told, memo, trading_days)
        && !goes_on_by_list(calendar, bar, chart, told, memo, trading_days);
}

bool print_fills_bar(const SessionCalendar& calendar, const SymInfo& symbol, const NativeInterval& bar,
                     SessionDayMemo& memo, const SessionDates* trading_days) {
    return trading_ends_at(calendar, symbol, bar.open_ms, memo, trading_days)
        && next_trading(calendar, symbol, bar.open_ms, bar.next_period_open_ms, memo, trading_days)
            >= bar.next_period_open_ms;
}

NativeInterval by_usual_hours(const SessionCalendar& calendar, const Timeframe& chart, const Timeframe& input,
                              const NativeInterval& bar, SessionDayMemo& memo) {
    const auto first = session_day_ordinal(calendar, bar.open_ms, memo);
    const auto last = session_day_ordinal(calendar, bar.next_period_open_ms - 1, memo);
    if (!first || !last || !memo.state(calendar).own.within(*first, *last)) return bar;
    SessionDayMemo usual;
    const auto whole = chart_for_input(calendar, chart, input, bar.open_ms, usual);
    return whole && whole->open_ms == bar.open_ms ? *whole : bar;
}

bool utc_calendar(const SessionCalendar& calendar, SessionDayMemo& memo) {
    return memo.state(calendar).utc;
}

int64_t offset_until(const SessionCalendar& calendar, int64_t ms) noexcept {
    try {
        auto& state = window_calendar_memo(calendar).state(calendar);
        return zone_certifies_cycle_at(calendar, state, ms) ? next_clock_change(state, ms) : ms;
    } catch (...) {
        return ms;
    }
}

std::optional<CycleCertificate> cycle_certificate(const SessionCalendar& calendar,
                                                  int64_t ms,
                                                  SessionDayMemo& memo) {
    MemoState& m = memo.state(calendar);
    if (!m.valid) return std::nullopt;
    // The certificate describes calendar membership, independent of grid phase.
    // The zone first, over the reach of every cycle within two days of `ms`:
    // where it holds, the cycle holding `ms` is one of them (it spans a day
    // and at most a step). Nothing is resolved for an instant it refuses.
    if (!zone_certifies_cycle_at(calendar, m, ms)) return std::nullopt;
    const SessionDay* day = memo_session_day_containing(calendar, ms, m);
    if (!day || ms < day->origin_ms || ms >= day->next_origin_ms) return std::nullopt;
    CycleCertificate out;
    out.origin_ms = day->origin_ms;
    out.next_origin_ms = day->next_origin_ms;
    out.ordinal = filed_ordinal(calendar, ms, *day);
    out.moved = day->moved;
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
    const bool marks = calendar.has_grid_marks();
    if (!m.valid || (!marks && m.own.rows.empty())) return {};
    const int64_t width = fixed_bucket_ms(tf);
    if (width <= 0) return {};

    const auto* day = memo_session_day_containing(calendar, chart_open, m);
    if (!day || (!marks && !day->own)) return {};
    if (day->spans.empty() || day->spans.front().start_ms != day->origin_ms) return {};
    const auto opening = fixed_day_core(calendar, *day, day->origin_ms, width);
    if (!opening || opening->open_ms != day->origin_ms) return {};
    const auto next = opening->next_period_open_ms;
    // Only adjacent eligible chart opens share an edge. A lunch break in
    // its own empty grid cell does not end or restart the trading day.
    if (next <= opening->open_ms || next - opening->open_ms >= width ||
        next >= day->last_traded_ms || (chart_open != opening->open_ms && chart_open != next))
        return {};
    const auto following = fixed_day_core(calendar, *day, next, width);
    if (!following || following->eligible_open_ms != next || following->last_traded_close_ms <= next)
        return {};
    // The clipped bar's nominal width reaches into the next cell. That
    // cell also opens the day; if it is the closing cell, both close it.
    return {chart_open == next,
            chart_open == opening->open_ms && following->last_traded_close_ms == day->last_traded_ms};
}

AnyDayHours hours_on_any_day(const SessionCalendar& calendar, SessionDayMemo& memo) {
    auto& open = memo.state(calendar).any_day;
    if (!open) {
        const auto each = calendar.dated() && each_within_one_date(calendar)
            ? parse_session(ListedDates::with_each_date(calendar), calendar.timezone(), as_written) : std::nullopt;
        open = MemoState::AnyDay{each ? *each : calendar.without_day_mask(), {}};
    }
    return {open->calendar, open->memo};
}

bool in_session_by_clock(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    if (calendar.dated() && in_session(calendar, ms)) return true;
    const auto open = hours_on_any_day(calendar, memo);
    const auto* const day = memo_session_day_containing(open.calendar, ms, open.memo.state(open.calendar));
    if (!day || !ms_in_spans(day->spans, ms)) return false;
    // A date that one of several entries names has the hours of that one alone.
    const auto date = day_number(day->trading_date);
    return !calendar.dated() || !ListedDates::lists(calendar.on_day(date), date);
}

// The slot due after the one at `previous` where nobody named the days of the hours and
// one of the two bars lies outside them. `named`: also where somebody did.
static std::optional<NativeInterval> due_on_any_day(const SessionCalendar& calendar, const Timeframe& tf,
                                                    int64_t previous, int64_t next, SessionDayMemo& memo,
                                                    int64_t quiet, bool named = false) {
    if ((in_session(calendar, previous, memo) && in_session(calendar, next, memo))
        || (!named && !calendar.every_schedule([](const auto& hours) { return !hours.declared_days(); })))
        return std::nullopt;
    const auto open = hours_on_any_day(calendar, memo);
    const auto usual = interval_containing(calendar, tf, previous, memo);
    const auto slot = interval_containing(open.calendar, tf, previous, open.memo);
    const auto day = session_day_at(open.calendar, next, open.memo);
    if (!usual || !slot || !day) return std::nullopt;
    // Slots left out before the day of `next` are no gap up to the calendar's own next one.
    const auto from = std::max(slot->next_input_open_ms,
                               std::min(usual->next_input_open_ms, day->origin_ms));
    return interval_containing(open.calendar, tf, after_quiet(open.calendar, tf, from, quiet, open.memo),
                               open.memo);
}

bool follows_on_any_day(const SessionCalendar& calendar, const Timeframe& tf,
                        int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet) {
    const auto due = due_on_any_day(calendar, tf, previous, next, memo, quiet);
    return due && (next == due->open_ms || next == due->eligible_open_ms);
}

static bool opens_by_hours(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    const SessionDay* day = memo_session_day_containing(calendar, ms, memo.state(calendar));
    return day && (ms == day->origin_ms || (!day->spans.empty() && ms == day->spans.front().start_ms));
}

int64_t named_opening(const SessionCalendar& calendar, const Timeframe& tf, int64_t ms, SessionDayMemo& memo) {
    if (tf.is_fixed() || !memo.has_own_hours() || opens_by_hours(calendar, ms, memo)) return ms;
    const auto day = session_day_containing(calendar, ms);
    if (!day || day->spans.empty() || (ms != day->origin_ms && ms != day->spans.front().start_ms)) return ms;
    const int64_t date = day_number(day->trading_date);
    const auto* row = memo.state(calendar).own.within(date, date);
    return row ? resolve_civil_minutes(calendar.timezone(), row->opens).value_or(ms) : ms;
}

bool opens_a_day(const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms, SessionDayMemo& memo) {
    static const auto days = *parse_timeframe("D");
    if (opens_by_hours(calendar, named_opening(calendar, days, ms, memo), memo)) return true;
    using Lists = internal::TradingCalendarScope;
    const Lists dates(nullptr, nullptr, &symbol);
    const auto listed = Lists::corrected_day(ms, calendar.timezone(), calendar.literal());
    if (!listed) return false;
    // Trading on a day off can begin with any part of the hours.
    if (listed->carried) return Lists::early_open(ms, calendar.timezone(), calendar.literal(), listed) == ms;
    return ms == listed->bounds.open;
}

std::optional<NativeInterval> labelled_period(const SessionCalendar& calendar, const Timeframe& tf, int64_t ms,
                                              SessionDayMemo& memo) {
    ms = named_opening(calendar, tf, ms, memo);
    const auto trades = tf.is_fixed() || opens_by_hours(calendar, ms, memo) ? std::optional<int64_t>(ms)
        : memo_next_span_start_at_or_after(calendar, ms, memo.state(calendar));
    return trades ? interval_containing(calendar, tf, *trades, memo) : std::nullopt;
}

bool follow_on_list(const SessionCalendar& calendar, const Timeframe& tf, const SessionDates* trading_days,
                    int64_t previous, int64_t next, SessionDayMemo& memo) {
    if (!trading_days || !single_days(tf)) return false;
    const auto day_of = [&](int64_t row) {
        const auto* const day = listed_behind(trading_days, row);
        const auto slot = day ? labelled_period(calendar, tf, row, memo) : std::nullopt;
        // A row can also lie ahead of that day, on a date that the list leaves out.
        return slot && day->first < slot->next_input_open_ms ? day : nullptr;
    };
    const auto* const before = day_of(previous);
    return before && before + 1 == day_of(next);
}

bool follows_without_gap(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                         int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet,
                         const SessionDates* trading_days) {
    // In Monday's night on Sunday's evening the hours alone see none that is missing.
    if (next < quiet || missing_in_night(calendar, symbol, tf, previous, next, memo, quiet, trading_days)) return false;
    // What follows by the hours does so beside a list of all trading days, too.
    if (trading_days && follows_without_gap(calendar, symbol, tf, previous, next, memo, quiet)) return true;
    const auto slot = labelled_period(calendar, tf, previous, memo);
    const auto due = [&](int64_t at, int64_t said) {
        return next_open_with_bars(calendar, symbol, tf, slot->next_input_open_ms, previous, at, memo, said,
                                   trading_days);
    };
    // The day of the list that lasts at `next` or opens behind it.
    const auto* const day = listed_behind(trading_days, next);
    if (slot && tf.is_fixed()) {
        const auto opens = due(next, quiet);
        if (next == opens) return true;
        // A bar of Monday's night on Sunday's evening shows that none was due on Friday's, where the hours put it.
        // A market that has traded the night there has no second one.
        const auto shows = [&](int64_t evening) { return previous < evening && evening <= opens; };
        if (const auto night = night_in_front(calendar, next, memo)) {
            const auto evening = evening_of_hours(calendar, night->first, memo);
            const bool first = evening && shows(*evening);
            const auto said = first ? std::max(quiet, night->first) : quiet;
            const auto bar = first || night->first <= previous
                ? due_on_any_day(calendar, tf, previous, next, memo, said, true) : std::nullopt;
            if (bar && (next == bar->open_ms || next == bar->eligible_open_ms)) return true;
            const auto missing = bar ? bar->eligible_open_ms : next;
            if (night->first <= missing && missing < next && next < due(next, said)
                && taken_as_they_come(calendar, symbol, missing, night->second)) return true;
        } else if (const auto own = own_night_in_front(calendar, next, memo); own && shows(own->first)) {
            // So does the first bar of a date whose own hours open there.
            if (next == due(next, std::max(quiet, own->second))) return true;
        }
        // Behind an early close no bar is due, but one that comes is taken, also behind a gap.
        const auto beside = [&](int64_t ms) {
            return trades_beside_own_hours(calendar, ms, memo)
                || (trading_days && beside_listed_days(calendar, *trading_days, ms, memo));
        };
        // The slot can open before it trades. The bar in it has either label.
        const auto own = interval_containing(calendar, tf, next, memo);
        if (own && next == own->open_ms
            && (own->eligible_open_ms == due(own->eligible_open_ms, quiet)
                || (previous < next && next < opens && beside(next)))) return true;
        // A listed day can open ahead of the usual hours, or trade on a date that these leave out. Its bars are
        // taken as they come. One that holds the day's opening can have that for its label.
        const auto length = fixed_bucket_ms(tf);
        if (day && previous < next && next <= opens && day->first < next + length
            && (next == day->first || (own && next == own->open_ms) || (next - day->first) % length == 0)) return true;
    } else if (const auto own = slot ? labelled_period(calendar, tf, next, memo) : std::nullopt) {
        // Quiet time can end within a period, and the bar of that one still comes.
        const auto period = interval_containing(calendar, tf, due(next, std::min(quiet, own->open_ms)), memo);
        if (((period && own->open_ms == period->open_ms)
             || follow_on_list(calendar, tf, trading_days, previous, next, memo))
            && (opens_a_day(calendar, symbol, next, memo) || (day && next == day->first && own->open_ms < next)
                || (weeks_or_months(tf) && !opens_a_day(calendar, symbol, previous, memo)))) return true;
    }
    if (follows_on_any_day(calendar, tf, previous, next, memo, quiet)) return true;
    // Monday's night opens on the evening of a Saturday with hours of its own. Hours that name their days know
    // it on Friday's evening alone.
    using Lists = internal::TradingCalendarScope;
    const Lists dates(nullptr, nullptr, &symbol);
    if (!tf.is_fixed() || !Lists::night_behind_own_date(next, calendar.timezone(), calendar.literal())) return false;
    const auto evening = due_on_any_day(calendar, tf, previous, next, memo, quiet, true);
    return evening && (next == evening->open_ms || next == evening->eligible_open_ms);
}

bool in_moved_night(const SessionCalendar& calendar, int64_t ms, SessionDayMemo& memo) {
    return night_in_front(calendar, ms, memo).has_value();
}

int64_t due_as_shown(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf, int64_t expected,
                     int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet,
                     const SessionDates* trading_days) {
    const auto due = [&](int64_t said) {
        return next_open_with_bars(calendar, symbol, tf, expected, previous, next, memo, said, trading_days);
    };
    const auto opens = due(quiet);
    // Whether that is on the evening of the hours, and the night opens on a later one.
    const auto shows = [&](int64_t evening, int64_t later) {
        return previous < evening && evening <= opens && opens < later;
    };
    if (const auto night = night_in_front(calendar, next, memo)) {
        const auto evening = evening_of_hours(calendar, night->first, memo);
        const auto bar = evening && shows(*evening, night->first)
            ? due_on_any_day(calendar, tf, previous, next, memo, std::max(quiet, night->first), true) : std::nullopt;
        return bar ? bar->eligible_open_ms : opens;
    }
    const auto own = own_night_in_front(calendar, next, memo);
    return own && shows(own->first, own->second) ? due(std::max(quiet, own->second)) : opens;
}

// The slot that is due behind the bar at `previous`, if that lies in such a night, in it or behind it. None on a listed
// day off, or beside the hours that the date has of its own: there bars are taken as they come.
static std::optional<NativeInterval> slot_in_night(const SessionCalendar& calendar, const SymInfo& symbol,
                                                   const Timeframe& tf, int64_t previous, SessionDayMemo& memo,
                                                   int64_t quiet) {
    const auto night = tf.is_fixed() ? night_in_front(calendar, previous, memo) : std::nullopt;
    const auto due = night ? due_on_any_day(calendar, tf, previous, previous, memo, quiet, true) : std::nullopt;
    return due && !taken_as_they_come(calendar, symbol, due->eligible_open_ms, night->second) ? due : std::nullopt;
}

std::optional<int64_t> due_in_night(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                                    int64_t previous, SessionDayMemo& memo, int64_t quiet) {
    const auto due = slot_in_night(calendar, symbol, tf, previous, memo, quiet);
    return due ? std::optional(due->eligible_open_ms) : std::nullopt;
}

std::optional<int64_t> missing_in_night(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                                        int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet,
                                        const SessionDates* trading_days) {
    const auto due = slot_in_night(calendar, symbol, tf, previous, memo, quiet);
    // The bar of that slot can have either of its two labels.
    if (!due || next < due->next_period_open_ms) return std::nullopt;
    const auto opens = due->eligible_open_ms;
    // Behind the night the hours say themselves which bar is due.
    return in_session(calendar, opens, memo) || left_out_until(calendar, tf, trading_days, opens, memo)
        ? std::nullopt : std::optional(opens);
}

bool follows_beside_left_out(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& input,
                             const EarlyDays& days, const SessionDates* trading_days, const NativeInterval& last,
                             int64_t next, SessionDayMemo& memo, int64_t quiet) {
    if (!single_days(input) || next < quiet) return false;
    const auto beside = [&](int64_t ms) {
        return row_beside_left_out(calendar, input, days, trading_days, ms, memo);
    };
    const auto row_at = [&](int64_t ms) {
        const auto row = beside(ms);
        return row ? row : interval_containing(calendar, input, ms, memo);
    };
    const auto own = row_at(next);
    if (!own || own->open_ms <= last.open_ms) return false;
    if (!closes_left_out(calendar, last) && !closes_left_out(calendar, *own) && !beside(last.open_ms)) return false;
    // Any instant of a day finds its interval, but not with one opening. The end is the same.
    const auto due = row_at(next_open_with_bars(calendar, symbol, input, last.next_input_open_ms, last.open_ms, next,
                                                memo, std::min(quiet, own->open_ms), trading_days));
    return due && due->next_period_open_ms == own->next_period_open_ms;
}

// Whether a slot lies outside the hours with all of its time.
static bool never_trades(const std::optional<NativeInterval>& slot) {
    return slot && slot->last_traded_close_ms <= slot->eligible_open_ms;
}

std::optional<int64_t> missing_bar(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                                   int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet,
                                   const SessionDates* trading_days) {
    if (const auto night = missing_in_night(calendar, symbol, tf, previous, next, memo, quiet, trading_days))
        return night;
    if (const auto slot = labelled_period(calendar, tf, previous, memo)) {
        const auto due = next_open_with_bars(calendar, symbol, tf, slot->next_input_open_ms, previous, next, memo,
                                             quiet, trading_days);
        if (due < next) return due;
    }
    const auto due = due_on_any_day(calendar, tf, previous, next, memo, quiet);
    if (!due || due->eligible_open_ms >= next
        || left_out_until(calendar, tf, trading_days, due->eligible_open_ms, memo)) return std::nullopt;
    // A bar outside the hours doesn't show that its date trades.
    const auto open = hours_on_any_day(calendar, memo);
    if (never_trades(interval_containing(open.calendar, tf, next, open.memo))) return std::nullopt;
    return due->eligible_open_ms;
}

bool closing_print_follows(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& tf,
                           int64_t previous, int64_t next, SessionDayMemo& memo, int64_t quiet,
                           const SessionDates* trading_days) {
    return trading_ends_at(calendar, symbol, next, memo)
        && !missing_bar(calendar, symbol, tf, previous, next, memo, quiet, trading_days);
}

// Where a window ends within the bar that opens at `missing`: that window, and the same one
// with its end as an extended close, which gives the minutes that are left to the bar
// before. Empty for any other bar, and where the window has none before it.
static std::string short_bar_text(const SessionCalendar& calendar, const Timeframe& tf, int64_t missing,
                                  const std::tm& local, SessionDayMemo& memo) {
    const auto bar = interval_containing(calendar, tf, missing, memo);
    const SessionDay* day = memo_session_day_containing(calendar, missing, memo.state(calendar));
    if (!bar || !day || bar->open_ms != missing || local.tm_sec) return {};
    const int64_t traded = bar->last_traded_close_ms - missing;
    if (traded <= 0 || traded >= fixed_bucket_ms(tf)) return {};
    const int64_t left = traded / kMsPerMinute;
    const int opens = local.tm_hour * 60 + local.tm_min;
    const auto clock = std::to_string(10000 + local.tm_hour * 100 + local.tm_min).substr(1);  // 1345
    const auto& hours = day->own ? *day->own : calendar.on_day(day_number(day->trading_date));
    std::string_view rest = hours.literal();
    for (const SessionWindow& w : hours.windows()) {
        auto window = rest.substr(0, rest.find_first_of(",US:"));
        rest.remove_prefix(std::min(rest.size(), window.size() + 1));
        trim(window);
        // Midnight as a close is 0000 or 2400.
        const int end = w.extended_end_minutes();
        if ((end ? end : 1440) - opens != left
            || left >= session_grid_policy::window_minutes(w.start_minutes(), end, w.start_day_offset(),
                                                           w.end_day_offset())) continue;
        const std::string given(window);
        const auto close = given.find('-') + 1;
        auto extended = std::string(given).replace(close, 4, clock);
        if (given.find('E') == given.npos) extended += 'E' + given.substr(0, 4) + '-' + given.substr(close, 4);
        return " The hours " + given + " end " + std::to_string(left) + (left == 1 ? " minute" : " minutes")
            + " into the missing bar. If trading ends at " + clock.substr(0, 2) + ':' + clock.substr(2)
            + ", write this window as " + extended + '.';
    }
    return {};
}

// A time by the clock of the exchange, as in 2030-01-17 09:00 (America/New_York).
static std::string clock_text(const SessionCalendar& calendar, const std::tm& local) {
    const auto two = [](int n) { return (n < 10 ? "0" : "") + std::to_string(n); };
    return std::to_string(local.tm_year + 1900) + '-' + two(local.tm_mon + 1) + '-' + two(local.tm_mday) + ' '
        + two(local.tm_hour) + ':' + two(local.tm_min) + (local.tm_sec ? ':' + two(local.tm_sec) : "") + " ("
        + calendar.timezone() + ')';
}

std::string behind_close_text(const char* words, const SessionCalendar& calendar, int64_t ms) {
    std::tm local{};
    decompose_ms_local(ms, calendar.timezone(), local);
    return std::string(words) + ": " + clock_text(calendar, local) + " lies behind a close where the hours go on for a "
        "while, so it belongs to the last bar in front of that close. A live run takes the two only as one bar: join "
        "them, or leave this one out";
}

std::string gap_text(const char* words, const SessionCalendar& calendar, const Timeframe& tf,
                     std::optional<int64_t> missing, SessionDayMemo& memo, bool live) {
    if (!missing) return words;
    std::tm local{};
    decompose_ms_local(*missing, calendar.timezone(), local);
    // The trading date, for a bar can open on the evening before. Named by a word in this list a day off joins the ones
    // that the run has. A new list of days off can take their place. With one date named alone every other weekday
    // counts as a trading day.
    const SessionDay* const day = memo_session_day_containing(calendar, *missing, memo.state(calendar));
    const auto date = day ? day->trading_date : CivilDate{local.tm_year + 1900, local.tm_mon + 1, local.tm_mday};
    return std::string(words) + ": the first missing bar opens at " + clock_text(calendar, local)
        + ". If the market was closed, "
        + (live ? "call stream_advance_time with the opening time of your next bar, or " : "")
        + "name the date in the run's session_corrections, beside all other days off and short days, also those of the "
          "same year ahead of your first bar, such as 1 January: a day off as "
        + std::to_string(date.year * 10000 + date.month * 100 + date.day) + "=DAYOFF, a short day with its hours."
        + short_bar_text(calendar, tf, *missing, local, memo);
}

std::string gap_text(const char* words, const char* outside, const SessionCalendar& calendar, const Timeframe& tf,
                     std::optional<int64_t> missing, int64_t came, SessionDayMemo& memo, bool live) {
    if (missing || !never_trades(interval_containing(calendar, tf, came, memo)))
        return gap_text(words, calendar, tf, missing, memo, live);
    std::tm local{};
    decompose_ms_local(came, calendar.timezone(), local);
    return std::string(outside) + ": " + clock_text(calendar, local) + ". If the market was open, give the run hours "
        "that hold this bar, or add the date with its hours to its session_corrections. If not, leave the bar out.";
}

std::string second_bar_text(const char* words, const SessionCalendar& calendar, const SymInfo& symbol, int64_t ms,
                            SessionDayMemo& memo) {
    std::tm local{};
    decompose_ms_local(ms, calendar.timezone(), local);
    return std::string(words) + ": a bar with this time has come already, " + clock_text(calendar, local)
        + (trading_ends_at(calendar, symbol, ms, memo) ? ". Send one bar at a close, your own or the feed's" : "");
}

static std::string clock_text(const SessionCalendar& calendar, int64_t ms) {
    std::tm local{};
    decompose_ms_local(ms, calendar.timezone(), local);
    return clock_text(calendar, local);
}

static bool opens_a_bar(const std::optional<NativeInterval>& slot, int64_t ms) {
    return slot && (ms == slot->open_ms || ms == slot->eligible_open_ms);
}

std::string longer_day_text(const SessionCalendar& calendar, const SymInfo& symbol, const SessionDates& trading_days,
                            int64_t ms, DayHoursSetting setting) {
    using By = internal::TradingDay::By;
    const internal::TradingCalendarScope known(nullptr, &trading_days, &symbol);
    const auto day = internal::trading_day_at(ms, symbol.timezone, symbol.session);
    if (!day || ms < day->closes || day->by == By::own_hours || day->by == By::list) return {};
    const auto close = clock_text(calendar, day->closes);  // 2030-01-17 16:00 (America/New_York)
    if (close.compare(0, 10, clock_text(calendar, ms), 0, 10) != 0) return {};
    const auto civil = native_civil_date(day->date);
    // That day's hours as they are written, with its last close open. On which evening a Monday's night lies, plain hours
    // don't say, and a date of its own has it on the one before: that is left open, too.
    const bool is_monday = ((day->date + 4) % 7 + 7) % 7 == 1;
    const int until = std::atoi((close.substr(11, 2) + close.substr(14, 2)).c_str());
    const auto& literal = schedule_at(calendar, day->closes - 1).literal();
    const auto written = literal.substr(0, literal.find(':'));
    std::string hours;
    for (std::size_t at = 0; at < written.size();) {
        const auto end = std::min(written.find_first_of(window_separators, at), written.size());
        const auto part = written.substr(at, end - at);
        const auto usual = part.substr(0, part.find('E'));  // without what goes on for a while behind its close
        const auto digits = usual.find('-') + 1;
        const auto clock = [&](std::size_t from) { return std::atoi(part.substr(from, 4).c_str()) % 2400; };
        if (clock(digits) == until || clock(part.rfind('-') + 1) == until)
            hours += usual.substr(0, digits) + "<close>" + usual.substr(digits + 4);
        else
            hours += is_monday && clock(0) >= clock(digits) && part.find('F') == part.npos ? "<its night>" : part;
        if (end < written.size()) hours += written[end];
        at = end + 1;
    }
    const auto date = std::to_string(civil.year * 10000 + civil.month * 100 + civil.day);
    return ". If the market trades longer on " + date.substr(0, 4) + '-' + date.substr(4, 2) + '-' + date.substr(6)
        + ", give the run that day's hours: " + setting(date, hours);
}

std::string unfit_print_text(bool prints) {
    return std::string(". A closing print has to fit the feed's own bars: leave it out, ")
        + (prints ? "and the setting closing_prints as well, " : "") + "or send shorter bars";
}

std::string beside_bars_text(const SessionCalendar& calendar, const SymInfo& symbol, const Timeframe& timeframe,
                             int64_t ms, bool prints, SessionDayMemo& memo) {
    const auto slot = interval_containing(calendar, timeframe, ms, memo);
    if (!slot || opens_a_bar(slot, ms)) return {};
    return ": it opens at " + clock_text(calendar, ms) + ", and by the run's hours the bars around it open at "
        + clock_text(calendar, slot->open_ms) + " and at " + clock_text(calendar, slot->next_input_open_ms)
        + (trading_ends_at(calendar, symbol, ms, memo) ? unfit_print_text(prints) : "");
}

std::string hours_from_full_hour(const SessionCalendar& calendar) {
    auto text = calendar.literal();
    if (text.find('-') != 4 || text.compare(2, 2, "00") == 0 || text.find_first_of("AF|#") != text.npos) return {};
    int closed = 0;
    for (const SessionWindow& window : calendar.windows()) {
        if (window.start_day_offset() || window.end_day_offset() || window.start_minutes() < closed) return {};
        closed = window.end_minutes();
    }
    const auto days = std::min(text.find(':'), text.size());
    std::replace(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(days), ',', 'U');
    return text.insert(9, 'A' + text.substr(0, 2) + "00");  // behind the first close
}

std::string misplaced_bar_text(const char* words, const SessionCalendar& calendar, const SymInfo& symbol,
                               const Timeframe& timeframe, int64_t previous, int64_t ms, bool prints,
                               SessionDayMemo& memo, int64_t told) {
    const auto opened = " opened at " + clock_text(calendar, previous);
    const auto opens = std::string(words) + ": it opens at " + clock_text(calendar, ms);
    if (ms <= previous) return opens + ", ahead of the run's newest bar, which" + opened;
    if (ms < told) return opens + ", ahead of the time that the run was told already, " + clock_text(calendar, told);
    const auto beside = beside_bars_text(calendar, symbol, timeframe, ms, prints, memo);
    if (beside.empty()) return opens + ", and the run's newest bar" + opened;
    // A feed can count its bars from the full hour ahead of the opening.
    const auto counted = trading_ends_at(calendar, symbol, ms, memo) ? std::string() : hours_from_full_hour(calendar);
    const auto hours = counted.empty() ? std::nullopt : parse_session(counted, calendar.timezone(), as_written);
    SessionDayMemo its;
    const auto fits = [&](int64_t at) { return opens_a_bar(interval_containing(*hours, timeframe, at, its), at); };
    if (!hours || !fits(previous) || !fits(ms)) return words + beside;
    return words + beside + ". If all of the feed's bars open so, write the hours as " + counted
        + ", which count them from the full hour";
}

}  // inline namespace native_calendar_v2
}  // namespace pineforge::native_calendar
