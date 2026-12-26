#include "timezone.hpp"
#include <pineforge/detail/heap_files.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/run_failure.hpp>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <new>
#include <sstream>
#include <stdexcept>
#include <system_error>

#include <fcntl.h>
#include <unistd.h>

namespace pineforge {
namespace tz_util {
namespace {

// The environment lock (timezone.hpp). In the engine's own sources every
// setenv, putenv, unsetenv and getenv, and every libc call that reads TZ, runs
// with it held; the one read outside it is the placement-audit build's log path
// at exit. Recursive: a read or a second guard under a guard cannot deadlock.
std::recursive_mutex& timezone_mutex() {
    static std::recursive_mutex mutex;
    return mutex;
}

// glibc reads TZ, and TZDIR for a zone file, the first time any thread
// converts a time -- gmtime_r and localtime_r included -- and for those two
// never again. That first read is made inside libc, by a caller that need not
// hold the environment lock (the engine converts UTC instants with gmtime_r
// outside it). So the first guard that is about to write the environment asks
// for one conversion here: gmtime_r takes libc's own zone lock, and when it
// returns libc's zone state exists, read either by this call or by the one it
// waited for, before the environment is written. No later gmtime_r or
// localtime_r reads the environment. Called with the environment lock held,
// which is what guards `settled`.
void settle_libc_zone_state() noexcept {
    static bool settled = false;
    if (settled) return;
    const std::time_t epoch = 0;
    std::tm fields{};
    (void)::gmtime_r(&epoch, &fields);
    settled = true;
}

// Room for one TZ value kept across guards (below): a zone name, a POSIX
// rule or a file path. A guard that meets a longer one keeps nothing and
// restores as it ends.
constexpr std::size_t kKeptZoneSize = 256;

// The restore a ZoneRestoreScope owes (timezone.hpp): the value to put back,
// which is what TZ held before the scope's thread first switched it and left
// the switch in force, or what the caller has set TZ to since, and the zone
// that thread left in force last. One per engine image, read and written
// with the environment lock held. While `owed` is set it belongs to the one
// thread whose tl_restore_owed is set, and no other thread writes it.
struct OwedRestore {
    bool owed = false;
    bool caller_had_zone = false;
    char caller_zone[kKeptZoneSize] = {};
    char engine_zone[kKeptZoneSize] = {};
};
OwedRestore owed_restore;

// Nested engine calls take independent database snapshots. Only the
// outermost call owes the restore of TZ.
thread_local const ZoneRestoreScope* tl_zone_scope = nullptr;
thread_local bool tl_restore_owed = false;

// The ScopedTimezone objects alive. A guard holds the environment lock for
// its whole life, so they all belong to the thread that holds the lock, and a
// guard that finds one alive is nested under it. Read and written with the
// lock held.
int live_guards = 0;

// libc asks malloc for all that it reads of a zone. When it gets nothing it says so to
// nobody, and local time is UTC from there on. So a run at its memory limit has more room
// than any zone takes before TZ changes.
constexpr std::size_t kZoneRoom = 64 * 1024;

// Whether libc could not read the zone that TZ names, so that the next guard has it read again.
// Read and written with the environment lock held, like all that follows.
bool zone_unread = false;

// Whether a guard of this thread has had libc look at TZ since the thread's scope opened. Ahead of
// that the caller can have set TZ without tzset(), as os.environ does in Python, and then libc
// still has the zone from before.
thread_local bool tl_zone_read = false;

// A call that the zone needs has failed with this error.
[[noreturn]] void zone_failure(int error, const char* call) {
    if (error == ENOMEM)
        throw coded<std::bad_alloc>(RunFailureCode::out_of_memory, {}, std::bad_alloc{});
    throw coded<std::system_error>(
        RunFailureCode::engine_unclassified_error, {},
        std::system_error(error, std::generic_category(), call));
}

#if defined(__GLIBC__)
// Behind tzset(): whether libc has the zone that TZ names. A zone that it could not read is UTC
// all year, under the letters that its name begins with, such as America, or under no name at
// all. Only /etc/localtime is under the name UTC then, so there the room to read it decides.
bool has_zone(const char* zone) noexcept {
    if (::timezone != 0 || ::daylight != 0) return true;
    const char* const name = ::tzname[0];
    if (name == nullptr) return true;
    if (*name == '\0') return false;
    if (*zone == ':') ++zone;
    if (std::strncmp(zone, "UTC", 3) == 0 || std::strncmp(zone, "GMT", 3) == 0) return true;
    if (*zone == '/') return std::strcmp(name, "UTC") != 0 || detail::HeapFiles::make_sure(kZoneRoom);
    return std::strncmp(zone, name, std::strlen(name)) != 0;
}

// libc reads a zone again only when TZ has another value than the last time, even if it could
// not read it then. So TZ has another one for a moment. This takes no memory: the environment
// gets back the very text that was in it, which glibc never frees.
void forget_zone() noexcept {
    static char other[] = "TZ=UTC0";
    char* const zone = std::getenv("TZ");
    if (zone == nullptr || ::putenv(other) != 0) return;
    ::tzset();
    ::putenv(zone - std::strlen("TZ="));
}

// What this process lacks for libc to read a zone, as the system's number for it: memory or a
// free file descriptor. 0 where it lacks neither.
int zone_shortage() noexcept {
    if (!detail::HeapFiles::make_sure(kZoneRoom)) return ENOMEM;
    const int file = ::open("/", O_PATH | O_CLOEXEC);
    if (file < 0) return errno == EMFILE || errno == ENFILE ? errno : 0;
    ::close(file);
    return 0;
}
#endif

// Has libc read the zone that TZ names. When glibc can't read it, it tells nobody. So the engine
// looks for what is missing and throws it, and the next one to call tzset() gets the zone. Where
// nothing is missing by now, libc reads it once more, and a name that no file has stays UTC.
void read_zone([[maybe_unused]] const char* zone) {
    ::tzset();
    tl_zone_read = true;
    zone_unread = false;
#if defined(__GLIBC__)
    if (has_zone(zone)) return;
    zone_unread = true;
    forget_zone();
    if (const int error = zone_shortage()) zone_failure(error, "open(timezone) failed");
    ::tzset();
    zone_unread = false;
#endif
}

// Puts TZ back to `zone` (null: unset) and has libc read it, with the
// environment lock held. A failure leaves the zone switched, or libc with
// UTC, and says so on standard error.
void restore_zone(const char* zone) noexcept {
    detail::HeapFiles::prepare(kZoneRoom);
    const int restored = zone != nullptr ? ::setenv("TZ", zone, 1) : ::unsetenv("TZ");
    if (restored == 0) {
        try {
            if (zone != nullptr) read_zone(zone);
            else ::tzset();
            return;
        } catch (...) {
            // The line below says it.
        }
    }
    if (zone == nullptr) zone = "<unset>";
    ::flockfile(stderr);
    std::fputs("pineforge: could not restore the time zone '", stderr);
    for (; *zone; ++zone) {
        const auto byte = static_cast<unsigned char>(*zone);
        if (byte >= 32 && byte < 127) std::fputc(byte, stderr);
        else std::fprintf(stderr, "\\x%02x", static_cast<unsigned>(byte));
    }
    std::fputs("'\n", stderr);
    ::funlockfile(stderr);
}

// Asked by a guard no other guard is alive under, with the environment lock
// held, right after it switched TZ from `previous` (null: unset) to
// `installed`: whether a ZoneRestoreScope of the calling thread makes the
// restore, so that the guard leaves TZ switched as it ends. False outside
// every scope, while the restore owed is another thread's, and for a value
// kKeptZoneSize has no room for: the guard then restores `previous` itself,
// and nothing recorded here changes.
bool restore_left_to_scope(const char* previous, const char* installed) noexcept {
    if (!tl_zone_scope) return false;
    OwedRestore& debt = owed_restore;
    if (debt.owed && !tl_restore_owed) return false;
    const std::size_t previous_size = previous != nullptr ? std::strlen(previous) : 0;
    const std::size_t installed_size = std::strlen(installed);
    if (previous_size >= kKeptZoneSize || installed_size >= kKeptZoneSize) return false;
    // TZ held the caller's own value unless it held the zone this thread left
    // in force: at the thread's first switch, and whenever the caller has set
    // TZ since. That value is the one to put back.
    if (!debt.owed || previous == nullptr || std::strcmp(previous, debt.engine_zone) != 0) {
        debt.caller_had_zone = previous != nullptr;
        std::memcpy(debt.caller_zone, previous != nullptr ? previous : "", previous_size + 1);
    }
    std::memcpy(debt.engine_zone, installed, installed_size + 1);
    debt.owed = true;
    tl_restore_owed = true;
    return true;
}

// std::stoi of a UTC offset's hours or minutes. A timezone the script builds
// at run time can fail it (too many digits): the same exception type and text
// as ever, coded pine_invalid_argument. Valid input takes exactly the path it
// always took.
int timezone_offset_part(std::string_view text) {
    const auto first = text.find_first_not_of('0');
    if (first == text.npos) return 0;
    // One digit beyond the widest int is enough for stoi to reproduce
    // the platform's exact overflow exception and message.
    constexpr auto digits = std::numeric_limits<int>::digits10 + 2;
    try {
        return std::stoi(std::string(text.substr(first, digits)));
    } catch (const std::invalid_argument& error) {
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_invalid_argument,
            {{"argument", "timezone"}, {"rule", "unparseable"}}, error.what());
    } catch (const std::out_of_range& error) {
        throw coded<std::out_of_range>(
            RunFailureCode::pine_invalid_argument,
            {{"argument", "timezone"}, {"rule", "unparseable"}}, error.what());
    }
}

bool all_digits(std::string_view s) {
    if (s.empty()) return false;
    for (unsigned char ch : s) {
        if (!std::isdigit(ch)) return false;
    }
    return true;
}

}  // namespace

bool timezone_failure_is_resource(const std::exception& error) noexcept {
    return dynamic_cast<const std::bad_alloc*>(&error) != nullptr
        || dynamic_cast<const std::length_error*>(&error) != nullptr
        || dynamic_cast<const std::system_error*>(&error) != nullptr
        || run_failure_code_class(classify_run_failure(error).code) == RunFailureClass::resource;
}

const std::string& resolve_script_timezone(const std::string& timezone, const char* function) {
    // Calendar accepts these spellings before any zone-file lookup. They
    // neither consult nor evict the accepted-name memo.
    if (timezone.empty() || timezone == "UTC" || timezone == "Etc/UTC"
        || timezone == "GMT" || timezone == "Etc/GMT") {
        return timezone;
    }
    // Match the local-calendar memo's fixed eight-slot shape. Store only
    // accepted names that fit; longer names are validated on every call.
    struct AcceptedTimezone {
        char name[48];
        std::size_t size;
        std::uint64_t last_read;
    };
    thread_local AcceptedTimezone accepted[8] = {};
    thread_local std::uint64_t clock = 0;
    for (auto& slot : accepted) {
        if (slot.size != 0 && slot.size == timezone.size()
            && std::memcmp(slot.name, timezone.data(), slot.size) == 0) {
            slot.last_read = ++clock;
            return timezone;
        }
    }
    // A failed lookup propagates before any memo write; only an absent or
    // invalid zone name is diagnosed as an incorrect argument.
    if (!native_calendar::timezone_lookup_accepted(timezone)) {
        const std::string english = std::string("Incorrect `timezone` value for the ") + function
            + "() function: \"" + timezone
            + "\". The value must be a string in either UTC/GMT notation "
              "(e.g. \"UTC-5\", \"GMT+0530\") or an IANA time zone database name "
              "(e.g. \"America/New_York\").";
        pine_timezone_stop(function, timezone.c_str(), english.c_str());
    }
    if (timezone.size() <= sizeof(accepted[0].name)) {
        auto* slot = &accepted[0];
        for (auto& candidate : accepted) {
            if (candidate.size == 0) {
                slot = &candidate;
                break;
            }
            if (candidate.last_read < slot->last_read) slot = &candidate;
        }
        std::memcpy(slot->name, timezone.data(), timezone.size());
        slot->size = timezone.size();
        slot->last_read = ++clock;
    }
    return timezone;
}

static const std::string& normalized_zone(const std::string& tz, std::string& normalized) {
    static const std::string utc = "UTC";
    if (tz.empty() || tz == "UTC" || tz == "Etc/UTC" || tz == "GMT" ||
        tz == "Etc/GMT") {
        return utc;
    }

    std::size_t prefix = std::string::npos;
    if (tz.rfind("GMT", 0) == 0) {
        prefix = 3;
    } else if (tz.rfind("UTC", 0) == 0) {
        prefix = 3;
    }
    if (prefix == std::string::npos || prefix >= tz.size()) {
        return tz;
    }

    char offset_sign = tz[prefix];
    if (offset_sign != '+' && offset_sign != '-') {
        return tz;
    }

    const auto body = std::string_view(tz).substr(prefix + 1);
    std::string_view hour_s;
    std::string_view minute_s;
    std::size_t colon = body.find(':');
    if (colon != std::string::npos) {
        hour_s = body.substr(0, colon);
        minute_s = body.substr(colon + 1);
    } else if (body.size() > 2) {
        hour_s = body.substr(0, body.size() - 2);
        minute_s = body.substr(body.size() - 2);
    } else {
        hour_s = body;
        minute_s = "0";
    }

    if (!all_digits(hour_s) || !all_digits(minute_s)) {
        return tz;
    }

    int hours = timezone_offset_part(hour_s);
    int minutes = timezone_offset_part(minute_s);
    if (hours > 23 || minutes > 59) {
        return tz;
    }
    if (hours == 0 && minutes == 0) {
        return utc;
    }

    char posix_sign = (offset_sign == '+') ? '-' : '+';
    std::ostringstream out;
    out.exceptions(std::ios_base::badbit); // else a failed allocation cuts the text short
    out << "UTC" << posix_sign << hours;
    if (minutes != 0) {
        out << ':' << (minutes < 10 ? "0" : "") << minutes;
    }
    normalized = out.str();
    return normalized;
}

std::string normalize_timezone_for_posix(const std::string& tz) {
    std::string normalized;
    return normalized_zone(tz, normalized);
}

// Hold this engine image's environment lock for the lifetime of the guard,
// including the caller's localtime_r / mktime decomposition. Independently
// linked engine images have separate locks; cross-image parallel atomicity
// remains open.
//
// Compare with the actual process environment so a preceding TZ switch by
// another engine image cannot leave an image-local last-zone cache stale.
// Skip setenv/tzset only when TZ already equals the normalized target: that
// is also what a guard finds under an outer guard of the same zone, and after
// an earlier guard of its thread's ZoneRestoreScope left that zone in force,
// so it writes nothing and its destructor restores nothing. The first guard of
// a scope, and each one that stands alone, still has libc look at TZ. That
// costs the comparison of two short texts where libc has the zone already.
ScopedTimezone::ScopedTimezone(const std::string& tz)
    : lock_(timezone_mutex()) {

    std::string normalized;
    const auto& target = normalized_zone(tz, normalized);

    const char* active_tz = std::getenv("TZ");
    const bool in_force = active_tz != nullptr && target == active_tz;
    const bool looked = live_guards != 0 || (tl_zone_scope != nullptr && tl_zone_read);
    if (in_force && looked && !zone_unread) {
        ++live_guards;
        return;  // lock stays held until destruction
    }

    if (active_tz != nullptr && !in_force) {
        previous_tz_.emplace(active_tz);
    }
    detail::HeapFiles::prepare(kZoneRoom);
    settle_libc_zone_state();
    // POSIX setenv leaves the environment unchanged on failure. In particular,
    // ENOMEM would otherwise make the caller read the previous zone.
    if (!in_force && ::setenv("TZ", target.c_str(), 1) != 0)
        zone_failure(errno, "setenv(TZ) failed");
    // Without the zone the run would go on in UTC and say nothing.
    try {
        read_zone(target.c_str());
    } catch (...) {
        if (!in_force) restore_zone(previous_tz_ ? previous_tz_->c_str() : nullptr);
        throw;
    }
    // This guard restores as it ends. Only a guard nested under no other may
    // leave that to a ZoneRestoreScope of its thread: the guard above a nested
    // one goes on converting in its own zone when the nested one has ended.
    changed_ = !in_force
        && (live_guards != 0
            || !restore_left_to_scope(previous_tz_ ? previous_tz_->c_str() : nullptr,
                                      target.c_str()));
    ++live_guards;
}

// The restore is made before lock_ is released (a member, destroyed after
// this body), so it is under the same lock as the switch it undoes and as
// every environment read of this image. A guard that switched nothing, or
// whose switch a ZoneRestoreScope undoes, has nothing to restore and leaves
// the environment alone.
ScopedTimezone::~ScopedTimezone() noexcept {
    --live_guards;
    if (!changed_) return;
    restore_zone(previous_tz_ ? previous_tz_->c_str() : nullptr);
}

ZoneRestoreScope::ZoneRestoreScope() noexcept : previous_(tl_zone_scope) {
    tl_zone_scope = this;
    tl_zone_read = false;
}

#ifndef NDEBUG
thread_local std::uint64_t ZoneRestoreScope::full_steps_for_test = 0;
thread_local std::uint64_t ZoneRestoreScope::calendar_lookups_for_test = 0;
thread_local std::uint64_t ZoneRestoreScope::timeframes_read_for_test = 0;
thread_local std::uint64_t ZoneRestoreScope::days_searched_for_test = 0;
thread_local std::uint64_t ZoneRestoreScope::buckets_asked_for_test = 0;
thread_local std::uint64_t ZoneRestoreScope::clocks_read_for_test = 0;
thread_local std::uint64_t ZoneRestoreScope::live_days_for_test = 0;
thread_local std::uint64_t ZoneRestoreScope::dates_worked_out_for_test = 0;
#endif

std::uint64_t ZoneRestoreScope::calendar_generation() noexcept {
    if (!tl_zone_scope) return 0;
    auto& generation = tl_zone_scope->generation_;
    if (!generation) {
        static std::atomic<std::uint64_t> next{1};
        generation = next.fetch_add(1, std::memory_order_relaxed);
    }
    return generation;
}

void ZoneRestoreScope::forget_calendars() noexcept {
    for (auto* scope = tl_zone_scope; scope; scope = scope->previous_)
        scope->generation_ = 0;
}

std::string_view ZoneRestoreScope::database_root() {
    const auto* scope = tl_zone_scope;
    if (scope && scope->root_) return *scope->root_;
    const char* dir = environment_value("TZDIR");
    if (!dir) dir = "";
    if (!scope) return dir;
    // Own the spelling across libc environment writes. Canonicalization
    // and filesystem checks still take place at the original call sites.
    return scope->root_.emplace(dir);
}

// The thread's outermost scope makes the restore its guards left to it, under
// the environment lock like every other write. TZ is put back only while it
// still holds the zone this thread left in force: any other value is one the
// caller set after the thread's last switch, and it stands.
ZoneRestoreScope::~ZoneRestoreScope() noexcept {
    tl_zone_scope = previous_;
    if (previous_ || !tl_restore_owed) return;
    tl_restore_owed = false;
    const std::lock_guard<std::recursive_mutex> lock(timezone_mutex());
    OwedRestore& debt = owed_restore;
    debt.owed = false;
    const char* const active_tz = std::getenv("TZ");
    if (active_tz == nullptr || std::strcmp(active_tz, debt.engine_zone) != 0) return;
    restore_zone(debt.caller_had_zone ? debt.caller_zone : nullptr);
}

const char* environment_value(const char* name) noexcept {
    const std::lock_guard<std::recursive_mutex> lock(timezone_mutex());
    return std::getenv(name);
}

}  // namespace tz_util

std::string normalize_timezone_for_posix(const std::string& tz) {
    return tz_util::normalize_timezone_for_posix(tz);
}

} // namespace pineforge
