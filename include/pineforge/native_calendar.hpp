#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Isolated calendar / interval values for a later native host. This component
// does not match orders, emit strategy callbacks, aggregate OHLCV, or run a
// NativeRunSpec. Legacy helpers in session_time.cpp / timeframe.cpp stay
// unchanged and are not native authority.
namespace pineforge::native_calendar {
inline namespace native_calendar_v2 {

// ---------------------------------------------------------------------------
// Timeframe
// ---------------------------------------------------------------------------
//
// Grammar: optional count (>= 1, no leading zeros) then a unit suffix.
// A suffix without a count means one of its unit.
//   S / nS          "S", "1S", "15S"
//   n   minutes     "1", "5", "60", "240"
//   D / nD          "D", "1D", "2D"
//   W / nW          "W", "1W", "2W"
//   M / nM          "M", "1M", "3M"
// The text is kept: "1D" is not rewritten to "D". Both name one timeframe.
//
// Rejected before any conversion: empty, whitespace, leading zeros ("01",
// "01D"), unknown suffix including "1H"/"4H", overflowed digit strings,
// count whose unit duration is not representable as int64 milliseconds.

enum class TimeframeUnit { Second, Minute, Day, Week, Month };

// Parsed timeframe. Default, moved-from, and any object that is not the
// result of a successful parse is invalid. Fields are immutable; there is
// no public constructor that can inject a zero count or a mismatched
// literal. Copy preserves validity; move leaves the source invalid.
class Timeframe {
public:
    Timeframe() = default;
    Timeframe(const Timeframe&) = default;
    Timeframe& operator=(const Timeframe&) = default;
    Timeframe(Timeframe&& other) noexcept { *this = std::move(other); }
    Timeframe& operator=(Timeframe&& other) noexcept {
        if (this == &other) return *this;
        unit_ = other.unit_;
        count_ = other.count_;
        literal_ = std::move(other.literal_);
        valid_ = other.valid_;
        other.valid_ = false;
        other.count_ = 0;
        other.literal_.clear();
        return *this;
    }

    bool valid() const noexcept { return valid_ && count_ >= 1 && unit_ok(unit_); }
    TimeframeUnit unit() const noexcept { return unit_; }
    int count() const noexcept { return count_; }
    const std::string& literal() const noexcept { return literal_; }
    bool is_fixed() const noexcept {
        return unit_ == TimeframeUnit::Second || unit_ == TimeframeUnit::Minute;
    }
    bool is_calendar() const noexcept { return valid() && !is_fixed(); }

private:
    friend std::optional<Timeframe> parse_timeframe(std::string_view);
    friend bool operator==(const Timeframe&, const Timeframe&) noexcept;
    static bool unit_ok(TimeframeUnit u) noexcept {
        switch (u) {
        case TimeframeUnit::Second:
        case TimeframeUnit::Minute:
        case TimeframeUnit::Day:
        case TimeframeUnit::Week:
        case TimeframeUnit::Month:
            return true;
        }
        return false;
    }
    Timeframe(TimeframeUnit unit, int count, std::string literal)
        : unit_(unit), count_(count), literal_(std::move(literal)), valid_(true) {}
    TimeframeUnit unit_ = TimeframeUnit::Minute;
    int count_ = 0;
    std::string literal_;
    bool valid_ = false;
};

inline bool operator==(const Timeframe& a, const Timeframe& b) noexcept {
    return a.valid() == b.valid() && a.unit_ == b.unit_ && a.count_ == b.count_
           && a.literal_ == b.literal_;
}

std::optional<Timeframe> parse_timeframe(std::string_view text);

// Pairing is a classification only. Equal-TF passthrough versus grouping is
// the host's choice; this component does not drop 2D/2W/M/3M and does not
// collapse count the way calendar_period_for(last letter) does.
enum class TimeframePairing {
    Passthrough,            // the same timeframe, however it is written ("1D" and "D")
    SameUnitMultiple,       // same unit, script.count % input.count == 0, script >= input
    FixedDivisible,         // both fixed, script ms % input ms == 0 (e.g. 15S -> 1)
    FixedToCalendar,        // second/minute -> D/W/M
    CalendarToCalendar,     // D/nD -> W/M, W/nW -> M
    ScriptFiner,            // script strictly finer than input
    IndivisibleFixed,       // fixed remainder != 0 (5 -> 7) or same-unit non-multiple
    Invalid = 8,            // one or both timeframes are not valid parsed values
                            // (7 was the refusal of monthly input in a stream)
};

struct TimeframeCompatibility {
    TimeframePairing pairing = TimeframePairing::Invalid;
    int64_t group_factor = 0;  // script/input count or ms ratio; 0 if not a ratio pairing
};

TimeframeCompatibility compatibility(const Timeframe& input, const Timeframe& script);

// Whether the pairing's script bars are buckets the kernel gathers from the
// input (a same-unit or fixed multiple, a fixed or calendar input under a
// calendar script bar -- a multiple of one included), rather than the input
// bars themselves (the same timeframe, Passthrough). False for a finer or
// indivisible script and an invalid pair, which a run cannot hold.
bool pairing_aggregates(const TimeframeCompatibility& pairing) noexcept;

// A stream takes every pairing that a batch run takes, monthly input included.
// The answer is compatibility()'s own.
TimeframeCompatibility stream_compatibility(const Timeframe& input, const Timeframe& script);

// ---------------------------------------------------------------------------
// Session / calendar definition
// ---------------------------------------------------------------------------
//
// Currently valid session syntax, parsed once into an immutable value:
//   empty or "24x7"                         all-day every day, origin 00:00
//   HHMM-HHMM                               one window; 2400 is a legal end
//   A comma and U join a window to the grid before it. S stops the count: a bar
//   that the break cuts goes on behind it. A comma between a night and a day part
//   starts a new grid where more of the night lies before midnight than behind it
//   and the break after it is no longer than the day part (1500-0500,0845-1345).
//   The calendar's own text shows a comma that joins as U, or as ",U" where its
//   days stay (below). Read as written (as_written), every comma starts a new grid.
//   A gives a grid anchor, E an extended range. F counts days back from the
//   trading date. A vertical bar separates alternative weekday masks. Dated
//   parts start at the named date.
//   start == end                            24h wrap from that clock (1700-1700)
//   end < start                             overnight wrap (1800-1700, 2200-0200)
//   :1234567                                day mask, 1=Sun .. 7=Sat, after the windows
//
// Overnight / day-mask interpretation (generic; no stock/forex recognizer):
//   A wrapped or 24h-from-nonzero window is one session-day. The day mask
//   applies to that session-day's trading date — the local civil date of
//   last_traded_close_ms - 1ms — not to each timestamp's weekday. Sunday
//   18:00 of an 1800-1700 session with mask :23456 (Mon-Fri) is therefore
//   Monday's session, not a Sunday reject.
//   With multiple windows, the mask instead tests the civil day each window opens.
//   Split by a comma and without a mask, the evening before each trading date is
//   in the session too: Friday's and Sunday's both belong to Monday.
//   A window over midnight ends on its trading date, wherever it stands in its
//   entry: 0845-1345,1500-0500 are the hours 1500-0500,0845-1345, also in windows().
//   Only the first such window moves, and none if it or one in front of it counts
//   days by F (a bare F on it says what it says without one), or if one behind it
//   starts earlier than the entry's first. literal() stays as it was written.
//
// Several entries (weekday alternatives, dated parts): an entry names TRADING
// dates. The hours of an instant are those of the listed trading date whose
// session opened last. A night before a break opens on the listed date before
// its own: Monday's can open on Friday. Without a break, or joined by U without
// named days, it opens on the civil date before. An F with a number says the day
// itself: 1000F2-1800F2,1000F1-1800F1,0700-2200 opens a Monday on its Saturday.
// The session day of a listed date lasts until the next listed date's opening.
// So a date without trading has no interval of its own there, as it has by hours
// of one entry.
//
// Normalized schedule: the first window's start O fixes civil cycles
// [O(date), O(date+1)). Recurring instances of every window (including wrap
// and equal-start full-day) are built on that date and its neighbors,
// intersected with the cycle, clipped at both cycle ends, then unioned.
// A start earlier than O can contribute coverage on BOTH sides of the cycle
// boundary (overlapping 1300-1600,0900-1500); merely shifting every earlier
// start one day is not sufficient. That split is schedule normalization,
// not OHLC splitting. Origin stays the first window's start; permuting later
// windows cannot change the union, while another first window can change
// origin and trading-date assignment.
//
// Except for the masked multi-window case below, and where F makes all windows count from a later date:
// Trading date is the civil date of the final nominal UNMASKED recurring
// coverage endpoint minus one instant, computed in civil minutes before
// weekday masks and before UTC DST-gap collapse. A rejected mask or empty
// resolved window never moves that date onto the next live cycle; there is
// no cycle-end-next-day fallback. Inverse lookup matches this date only, so
// an empty Sunday cannot alias Monday. Empty resolved/allowed coverage has
// no membership or synthesis; D/W/M bounds still contain the query
// (open <= query < next_period_open). A DST gap that maps both ends of one
// instance to the same epoch omits that instance only.
// For masked multi-window cycles extending past midnight, a masked nominal date rolls to the next allowed
// trading date; D/W/M intervals include all its cycles.
// The trading-day origin is the first window's start, independent of its grid.
//
// Fold tie-break (civil -> epoch): a repeated local civil time maps to the
// earlier UTC occurrence (first time through). Adjacent intervals that share
// a civil boundary reuse that same epoch, so conversion cannot invent a gap
// or overlap. A missing local time (DST gap) maps to the first representable
// instant at or after the declared civil. Conversion does not copy tm_isdst
// from a query instant and does not use a UTC-day offset cache as authority.

class SessionCalendar;
std::optional<SessionCalendar> parse_session(std::string_view session,
                                             std::string_view timezone);

// For hours whose writer means a new grid by every comma.
struct AsWritten {};
inline constexpr AsWritten as_written{};
std::optional<SessionCalendar> parse_session(std::string_view session,
                                             std::string_view timezone, AsWritten);

// Single calendar-owned timezone acceptance boundary. Empty is accepted and
// means UTC for this component (native full-spec nonempty scheduling TZ is
// separate). Also used by public resolve_civil. Not for hot interval loops.
//
// Accepted:
//   IANA/TZif names and aliases installed under libc's effective zoneinfo
//     root (not a search of trees libc will not read):
//     charset [A-Za-z0-9/_+-], no absolute path, no `.` / `..` components;
//     realpath stays in that root and the file is a whole TZif file.
//     Leading `:` is a tzfile reference only.
//     macOS: /var/db/timezone/zoneinfo (TZDIR ignored; tzset(3) does not
//     use it). glibc: nonempty TZDIR is exclusive (relative allowed;
//     missing/non-directory fails closed). Unset/empty TZDIR uses
//     /usr/share/zoneinfo.
//   UTC, GMT, Etc/UTC, Etc/GMT
//   UTC/GMT conventional offsets (TV sign):
//     (UTC|GMT)[+-](H|HH|HMM|HHMM|H:MM|HH:MM) hours 0–23, minutes 0–59;
//     digit length is bounded before conversion so overflow cannot escape.
//   POSIX TZ, including DST rule forms:
//     std offset [dst[offset][,start[/time],end[/time]]]
//     A slash before any comma is a tzfile path; slash after a comma is
//     POSIX rule time (M3.2.0/2), not an IANA name.
// Rejected before libc setenv/mktime: unknown names, UTC+24:00 / UTC+01:99,
// overflowed digit strings, whitespace/control/NUL, absolute paths, `..`
// traversal, other zoneinfo files (zone.tab, +VERSION), TZif files cut short.
bool timezone_accepted(std::string_view timezone);

// Observational identity for the native runner (setup/identity time only).
// Shares the acceptance/normalization/effective-root resolver. Does not hash.
// Semantics version 1. nullopt = backing facts could not be established;
// the runner must refuse. Does not relax timezone_accepted.
enum class TimezoneSourceKind : std::uint32_t {
    Utc = 1,
    FixedOffset = 2,
    PosixExplicit = 3,
    PosixDefaultDst = 4,
    Tzfile = 5,
};

struct TimezoneIdentityDescriptor {
    static constexpr std::uint32_t kSemanticsVersion = 1;
    std::uint32_t semantics_version = 0;
    TimezoneSourceKind kind = TimezoneSourceKind::Utc;
    std::string input;
    std::string effective_definition;
    // Where this machine keeps the zone data, and which files under it were
    // read. DIAGNOSTICS: both are absolute paths of the host that resolved
    // the zone, so no digest folds either member (the timezone-content identity change).
    std::string zoneinfo_root;
    std::vector<std::string> resource_paths;
    // The CONTENT of `resource_paths`, as one value: FNV-1a 64 over the
    // resource count, then each file's byte length and its bytes, in the
    // order listed. This is the zone fact a run's identity folds, so two
    // machines carrying the same tzdata release agree on it whatever their
    // zoneinfo root is called, while a tzdata update that rewrites the zone's
    // rules moves it. Set by `timezone_identity_descriptor`, which returns
    // nullopt when a named resource cannot be read back.
    std::uint64_t resource_digest = 0;
    bool valid() const noexcept;
};

std::optional<TimezoneIdentityDescriptor>
timezone_identity_descriptor(std::string_view timezone);

inline constexpr std::string_view window_separators = ",US";

class alignas(int) SessionWindow {
public:
    SessionWindow() = default;
    bool valid() const noexcept {
        if (start_minutes_ < 0 || start_minutes_ >= 1440) return false;
        if (end_minutes_ < 0 || end_minutes_ > 1440) return false;
        return anchor_minutes_ >= 0 && anchor_minutes_ < 1440
            && extended_start_ >= 0 && extended_start_ < 1440
            && extended_end_ >= 0 && extended_end_ <= 1440;
    }
    int start_minutes() const noexcept { return start_minutes_; }
    int end_minutes() const noexcept { return end_minutes_; }
    int start_day_offset() const noexcept { return start_day_offset_; }
    int end_day_offset() const noexcept { return end_day_offset_; }
    bool wraps() const noexcept { return end_minutes_ < start_minutes_; }
    bool full_day() const noexcept { return end_minutes_ == start_minutes_; }
    char separator_before() const noexcept { return separator_before_; }
    bool joins_previous() const noexcept { return separator_before_ == 'U'; }
    int anchor_minutes() const noexcept { return anchor_minutes_; }
    int extended_end_minutes() const noexcept { return extended_end_; }

private:
    friend std::optional<SessionCalendar> parse_session(std::string_view, std::string_view, AsWritten);
    SessionWindow(int start, int end, int anchor, int extended_start, int extended_end,
                  char separator, int start_day_offset, int end_day_offset)
        : start_minutes_(start), end_minutes_(end), anchor_minutes_(anchor),
          extended_start_(extended_start), extended_end_(extended_end),
          separator_before_(separator), start_day_offset_(start_day_offset),
          end_day_offset_(end_day_offset) {}
    std::int16_t start_minutes_ = -1;
    std::int16_t end_minutes_ = -1;
    std::int16_t anchor_minutes_ = -1;
    std::int16_t extended_start_ = -1;
    std::int16_t extended_end_ = -1;
    char separator_before_ = '\0';  // The first window has no separator.
    int start_day_offset_ = 0;
    int end_day_offset_ = 0;
};

// Parsed session. Default and moved-from objects are invalid. Windows, mask,
// origin and flags are immutable after a successful parse. 2400 is stored as
// end_minutes 1440; cyclic coverage is computed internally and is not a
// public field that can be set to 25:00.
class SessionCalendar {
public:
    SessionCalendar() = default;
    SessionCalendar(const SessionCalendar&) = default;
    SessionCalendar& operator=(const SessionCalendar&) = default;
    SessionCalendar(SessionCalendar&& other) noexcept { *this = std::move(other); }
    SessionCalendar& operator=(SessionCalendar&& other) noexcept {
        if (this == &other) return *this;
        timezone_ = std::move(other.timezone_);
        literal_ = std::move(other.literal_);
        parts_ = std::move(other.parts_);
        day_mask_ = other.day_mask_;
        origin_minutes_ = other.origin_minutes_;
        all_day_ = other.all_day_;
        restarts_periods_each_year_ = other.restarts_periods_each_year_;
        valid_ = other.valid_;
        other.valid_ = false;
        other.day_mask_ = 0;
        other.origin_minutes_ = 0;
        other.all_day_ = false;
        other.timezone_.clear();
        other.literal_.clear();
        other.parts_.clear();
        return *this;
    }

    bool valid() const noexcept;
    const std::string& timezone() const noexcept { return timezone_; }
    const std::string& literal() const noexcept { return literal_; }
    std::size_t part_capacity_bytes() const noexcept { return parts_.capacity() * sizeof(Part); }
    const std::vector<SessionWindow>& windows() const noexcept {
        static const std::vector<SessionWindow> empty;
        if (parts_.empty()) return empty;
        return parts_.front().windows;
    }
    // The entry of a trading date, not of an instant's civil date.
    const SessionCalendar& on_day(int64_t day) const noexcept {
        if (!dated()) return *this;
        const auto weekday = static_cast<unsigned>(((day % 7 + 11) % 7) + 1);
        for (std::size_t i = 0; i < parts_.size(); ++i) {
            const auto until = parts_[i].until;
            if (day >= until) continue;
            // One schedule retains its own mask. Alternatives at the same
            // date boundary select one set of windows by trading weekday.
            if (parts_[i].schedule && (i + 1 == parts_.size() || parts_[i + 1].until != until))
                return *parts_[i].schedule;
            for (; i < parts_.size() && parts_[i].until == until; ++i) {
                const auto& choice = parts_[i].schedule;
                if (choice && (choice->day_mask() & (1u << weekday))) return *choice;
            }
            break;
        }
        static const SessionCalendar closed;
        return closed;
    }
    const std::vector<SessionWindow>& windows(int64_t day) const noexcept {
        return on_day(day).windows();
    }
    bool dated() const noexcept { return parts_.size() > 1 || (!parts_.empty() && parts_.front().schedule); }
    template<class Predicate>
    bool every_schedule(Predicate matches) const {
        if (!dated()) return matches(*this);
        for (const auto& part : parts_)
            if (part.schedule && !matches(*part.schedule)) return false;
        return true;
    }
    bool has_grid_marks() const noexcept {
        if (dated() || windows().size() > 1) return true;
        if (windows().empty()) return false;
        const auto& w = windows().front();
        return w.anchor_minutes() != w.start_minutes() || w.extended_end_minutes() != w.end_minutes();
    }
    std::size_t max_window_count() const noexcept {
        std::size_t count = dated() ? 0 : windows().size();
        for (const auto& part : parts_) {
            if (part.schedule && part.schedule->windows().size() > count)
                count = part.schedule->windows().size();
        }
        return count;
    }
    static constexpr std::uint8_t weekdays() noexcept { return 0x7C; }
    std::uint8_t trading_days() const noexcept;
    std::uint8_t day_mask() const noexcept { return trading_days(); }
    std::uint8_t declared_days() const noexcept { return day_mask_; }
    SessionCalendar without_day_mask() const {
        auto result = *this;
        if (valid_) result.day_mask_ = 0xFE;
        for (auto& part : result.parts_)
            if (part.schedule)
                part.schedule = std::make_shared<const SessionCalendar>(part.schedule->without_day_mask());
        return result;
    }
    // Periods of several weeks or months begin anew in each year: weeks with its
    // first Monday, where the days before it belong to the last period of the year
    // before, and months with its January.
    bool restarts_periods_each_year() const noexcept { return restarts_periods_each_year_; }
    SessionCalendar restarting_periods_each_year() const {
        auto result = *this;
        result.restarts_periods_each_year_ = true;
        return result;
    }
    int origin_minutes() const noexcept { return origin_minutes_; }
    bool all_day() const noexcept { return all_day_; }

private:
    friend std::optional<SessionCalendar> parse_session(std::string_view, std::string_view, AsWritten);
    friend struct ListedDates;  // finds the trading dates the entries list
    SessionCalendar(std::string timezone,
                    std::string literal,
                    std::vector<SessionWindow> windows,
                    std::uint8_t day_mask,
                    int origin_minutes,
                    bool all_day)
        : timezone_(std::move(timezone)),
          literal_(std::move(literal)),
          day_mask_(day_mask),
          origin_minutes_(origin_minutes),
          all_day_(all_day),
          valid_(true) {
        if (!windows.empty()) parts_.push_back({std::move(windows), {}, 0});
    }
    std::string timezone_;
    std::string literal_;
    // Plain windows or a sequence of immutable schedules with exclusive end dates.
    struct Part {
        std::vector<SessionWindow> windows;
        std::shared_ptr<const SessionCalendar> schedule;
        int64_t until;
    };
    std::vector<Part> parts_;
    std::uint8_t day_mask_ = 0;
    bool restarts_periods_each_year_ = false;
    int origin_minutes_ = 0;
    bool all_day_ = false;
    bool valid_ = false;
};

std::optional<SessionCalendar> parse_session(std::string_view session,
                                             std::string_view timezone);

bool in_session(const SessionCalendar& calendar, int64_t ms);

// ---------------------------------------------------------------------------
// Civil conversion
// ---------------------------------------------------------------------------
// A proleptic-Gregorian civil date: month 1-12, day 1-31.
struct NativeCivilDate {
    int64_t year = 1970;
    int month = 1;
    int day = 1;
};

// The civil date `days` days after 1970-01-01 (before it when negative):
// Howard Hinnant's civil_from_days, integer arithmetic exact for every day
// count whose year fits int64_t. The one copy of this arithmetic: the
// calendar, the time-of-day helpers, the report's month keys and a host's
// own day keys all read it.
constexpr NativeCivilDate native_civil_date(int64_t days) noexcept {
    const int64_t z = days + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;                                   // [0, 146096]
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;  // [0, 399]
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);            // from March 1
    const int64_t mp = (5 * doy + 2) / 153;                                 // 0 = March
    const int64_t month = mp < 10 ? mp + 3 : mp - 9;
    return NativeCivilDate{yoe + era * 400 + (month <= 2 ? 1 : 0),
                           static_cast<int>(month),
                           static_cast<int>(doy - (153 * mp + 2) / 5 + 1)};
}

// Its inverse: the days from 1970-01-01 to (year, month 1-12, day)
// (Hinnant's days_from_civil). Out-of-range months and days are not refused;
// the arithmetic continues through them.
constexpr int64_t native_civil_days(int64_t year, int month, int day) noexcept {
    year -= month <= 2;
    const int64_t era = (year >= 0 ? year : year - 399) / 400;
    const int64_t yoe = year - era * 400;                                        // [0, 399]
    const int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;  // [0, 365]
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;                  // [0, 146096]
    return era * 146097 + doe - 719468;
}

enum class CivilKind { Unique, Gap, Fold };

struct CivilResolution {
    int64_t epoch_ms = 0;
    CivilKind kind = CivilKind::Unique;
};

// Resolve (timezone, civil) to a Unix-ms epoch. Invalid calendar dates and
// out-of-range fields return nullopt. Fold -> earlier UTC; gap -> first
// representable instant >= declared. Independent of prior queries.
std::optional<CivilResolution> resolve_civil(std::string_view timezone,
                                             int year,
                                             int month,
                                             int day,
                                             int hour,
                                             int minute,
                                             int second = 0);

// ---------------------------------------------------------------------------
// Period keys (stable, independent of the first supplied sample)
// ---------------------------------------------------------------------------
//
// Session-day ordinal: Howard Hinnant days_from_civil of the session-day's
// trading date. Day 0 is 1970-01-01. Dates before that are negative.
// nD keys restart on January 1 of that trading date's year.
//
// Session-week origin: Monday 1969-12-29, the Monday of the week containing
// 1970-01-01. Week index 0 is that week. nW key = floor(week_index / n) * n.
// A calendar that restarts its periods each year keys nW by its first week and nM
// by its first month.
// An overnight session whose trading date is Monday opens at the previous
// civil day's first-window start (Sunday 18:00 for 1800-1700) — derived from
// the windows, not from a forex special case.
//
// Session-month ordinal: year * 12 + (month - 1) of the trading date.
// 3M groups Jan-Mar, Apr-Jun, Jul-Sep, Oct-Dec (January remainder 0).
// Dates before year 0 continue with floor division toward -inf.
//
// Incomplete leading input does not move these anchors.

std::optional<int64_t> session_day_ordinal(const SessionCalendar& calendar, int64_t ms);
std::optional<int64_t> session_week_ordinal(const SessionCalendar& calendar, int64_t ms);
std::optional<int64_t> session_month_ordinal(const SessionCalendar& calendar, int64_t ms);
std::optional<int64_t> period_key(const SessionCalendar& calendar, const Timeframe& tf, int64_t ms);

// ---------------------------------------------------------------------------
// Session day as a value
// ---------------------------------------------------------------------------
//
// The session day an instant falls in, resolved once: the cycle
// [origin_ms, next_origin_ms) that holds it, the session-day ordinal every
// instant of that cycle keys to, and the cycle's in-session spans in epoch ms
// ([first, second), ascending and disjoint; none on a masked or empty day).
// Where the session cycles tile the timeline, for every instant t the day
// holds(), in_session(calendar, t) is in_session_at(t) and
// session_day_ordinal(calendar, t) is `ordinal`, so a caller asking about many
// instants of one day resolves the day once rather than once per instant.
// A clock change that moves the local date breaks the tiling: America/Sitka
// and America/Juneau in October 1867 under "2330-2300" hold instants (30 and
// 45, all out of session) whose own session_day_at(t) carries another
// ordinal, so a caller that needs exact ordinals there re-resolves each
// instant. For the queried instant itself both answers hold even when
// holds() is false (a clock-change fold the cycles do not tile).
//
// With several entries a session day runs from the opening of its listed date
// to the next listed date's, so it can hold whole dates without hours.

struct NativeSessionDay {
    int64_t origin_ms = 0;
    int64_t next_origin_ms = 0;
    int64_t ordinal = 0;
    std::vector<std::pair<int64_t, int64_t>> spans;

    bool holds(int64_t ms) const noexcept { return origin_ms <= ms && ms < next_origin_ms; }
    bool in_session_at(int64_t ms) const noexcept {
        for (const auto& span : spans) {
            if (span.first <= ms && ms < span.second) return true;
        }
        return false;
    }
};

std::optional<NativeSessionDay> session_day_at(const SessionCalendar& calendar, int64_t ms);

// ---------------------------------------------------------------------------
// Interval
// ---------------------------------------------------------------------------
//
// open_ms                  where this interval begins by the hours (session origin or fixed-grid anchor
//                          from the declared first-window origin, with the exceptions below).
//                          A split-session reopen can fall after this
//                          anchor (hourly grid 12:30 vs 13:00 lunch reopen).
// eligible_open_ms         first in-session instant of this interval; equal to
//                          open_ms when trading begins with the interval.
// last_traded_close_ms     exclusive end of trading in this interval
// next_period_open_ms      where the next interval of this (unit, count)
//                          begins, also one on a closed grid slot
// next_input_open_ms       next actual eligible input opening at or after
//                          last_traded_close_ms; skips declared closed time
//                          (13:00, not a closed 12:30). Not a resolution-
//                          stepped cursor; it jumps to the next normalized
//                          span. Off-session observed ticks are a later host
//                          concern and are not forced through this field.
//
// RTH Friday 16:00 last-traded close is not Monday 09:30. Those are separate
// fields. Fixed buckets add elapsed UTC seconds/minutes from the session-day
// origin and clip to the union of windows. Calendar periods use civil
// session-day / week / month boundaries and every session window.
// The A mark leads that origin. On "0930-1200A0900U1300-1600" the grid starts at
// 09:00, but the first bucket is clipped to the 09:30 stamp. A new grid starts at
// its window's open. On "1800-1700" the day and its grid start at 18:00,
// and the closed hour before belongs to the day behind; "1800-1700A1700" counts
// from 17:00. On "1700-1700" both start at 17:00, also where nothing trades before
// 18:00. The grid starts again with every session day, so fixed buckets end
// no later than the next one's origin, and with a lead no later than its stamp.
//
// A timestamp in a declared closed gap still belongs to the period whose
// [open, next period open) covers it; last_traded_close may then precede it.

struct NativeInterval {
    int64_t open_ms = 0;
    int64_t eligible_open_ms = 0;
    int64_t last_traded_close_ms = 0;
    int64_t next_period_open_ms = 0;
    int64_t next_input_open_ms = 0;
};

// A host-supplied calendar partition. The calendar still resolves eligible
// trading spans and input successors; the host supplies only adjacent opens.
// No partition means the existing nominal calendar, including its nD grid.
struct PeriodBounds {
    int64_t open_ms = 0;
    int64_t next_open_ms = 0;
};

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms,
                                                  const PeriodBounds& partition);

// Uses tf as both the period unit and the input unit.
std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& tf,
                                                  int64_t ms);

std::optional<NativeInterval> interval_containing(const SessionCalendar& calendar,
                                                  const Timeframe& script_tf,
                                                  const Timeframe& input_tf,
                                                  int64_t ms);

}  // inline namespace native_calendar_v2
}  // namespace pineforge::native_calendar
