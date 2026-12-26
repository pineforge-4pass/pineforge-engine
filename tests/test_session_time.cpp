#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <system_error>

#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#if defined(__linux__)
#include <dlfcn.h>
#endif

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                        \
        if (!(expr)) {                                                          \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                     \
        } else {                                                                \
            ++tests_passed;                                                     \
        }                                                                       \
    } while (0)

#if defined(__linux__)
// This executable's own mktime, which the engine's calls reach too. While
// forced_mktime_errno is nonzero every call fails with that errno and is
// counted; otherwise libc's mktime answers.
static thread_local int forced_mktime_errno = 0;
static thread_local int forced_mktime_failures = 0;

using MktimeFunction = std::time_t (*)(std::tm*);

static MktimeFunction libc_mktime() noexcept {
    static const auto real = reinterpret_cast<MktimeFunction>(::dlsym(RTLD_NEXT, "mktime"));
    return real;
}

extern "C" std::time_t mktime(std::tm* fields) noexcept {
    if (forced_mktime_errno != 0) {
        ++forced_mktime_failures;
        errno = forced_mktime_errno;
        return static_cast<std::time_t>(-1);
    }
    // A result of -1 is also a valid Unix second, told from a failure by errno
    // alone: finding libc's mktime must leave errno as the caller set it.
    const int entry_errno = errno;
    const MktimeFunction real = libc_mktime();
    if (real == nullptr) {
        errno = ENOSYS;
        return static_cast<std::time_t>(-1);
    }
    errno = entry_errno;
    return real(fields);
}
#endif

static void test_time_hourly_bucket_utc() {
    std::printf("test_time_hourly_bucket_utc\n");
    int64_t bar = 1775572200000LL;  // 2026-04-07 14:30 UTC
    int64_t t = pine_time(bar, "60", "", "UTC", "60");
    CHECK(!is_na(t));
    // Hour bucket in UTC: 14:00 UTC
    CHECK(t == 1775570400000LL);
}

static void test_time_session_ny_inside() {
    std::printf("test_time_session_ny_inside\n");
    int64_t bar = 1775572200000LL;  // 14:30 UTC = 10:30 America/New_York (EDT)
    int64_t t = pine_time(bar, "60", "0800-1600", "America/New_York", "60");
    CHECK(!is_na(t));
}

static void test_time_session_ny_outside() {
    std::printf("test_time_session_ny_outside\n");
    int64_t bar = 1775601000000LL;  // 22:30 UTC = 18:30 NY — outside 0800-1600
    int64_t t = pine_time(bar, "60", "0800-1600", "America/New_York", "60");
    CHECK(is_na(t));
}

static void test_time_weekday_filter_mon_fri_only() {
    std::printf("test_time_weekday_filter_mon_fri_only\n");
    // Sunday 2026-04-12 — session hours in NY but :23456 excludes Sat/Sun
    int64_t bar_sat = 1776009600000LL;  // 2026-04-12 16:00 UTC
    int64_t t = pine_time(bar_sat, "60", "0800-1600:23456", "America/New_York", "60");
    CHECK(is_na(t));
}

static void test_time_close_hourly() {
    std::printf("test_time_close_hourly\n");
    int64_t bar = 1775572200000LL;
    int64_t tc = pine_time_close(bar, "60", "", "UTC", "60");
    CHECK(!is_na(tc));
    int64_t to = pine_time(bar, "60", "", "UTC", "60");
    // Intraday time_close is the EXACT bar-close boundary (open + duration),
    // == the next bar's open — NOT the last ms of the bar. So minute()/hour()
    // of a boundary-aligned bar match TV (see session_time.cpp compute_tf_close_ms).
    CHECK(tc == to + 3600000);
}

// --- 2-arg time(tf, tz): a timezone passed in the session slot ---

static void test_time_tz_in_session_slot_equiv() {
    std::printf("test_time_tz_in_session_slot_equiv\n");
    // time("D", "America/New_York") binds the tz into the session slot. That is
    // an invalid session, which TV ignores entirely — it does NOT adopt the
    // string as the timezone. The daily boundary rolls at the chart/exchange
    // (UTC) timezone, exactly as a plain time("D") does. It must not be na, and
    // must NOT match the 3-arg explicit-tz form (which still rolls at NY).
    int64_t bar = 1775572200000LL;  // 2026-04-07 14:30 UTC = 10:30 NY (EDT)
    int64_t two_arg = pine_time(bar, "D", "America/New_York", "", "15");
    int64_t plain   = pine_time(bar, "D", "", "", "15");                // time("D") → UTC/chart
    int64_t three_arg = pine_time(bar, "D", "", "America/New_York", "15");  // explicit tz → NY
    CHECK(!is_na(two_arg));          // was na before PR#66; still not na
    CHECK(two_arg == plain);         // invalid session tz-string ignored → rolls at UTC/chart
    CHECK(two_arg != three_arg);     // explicit-tz 3-arg form still uses the given tz
}

static void test_time_tz_in_session_daily_change() {
    std::printf("test_time_tz_in_session_daily_change\n");
    // The tz-string session is ignored, so the daily boundary rolls at UTC.
    // Bars in the same UTC-day share the daily time; the next UTC-day differs —
    // this is what makes ta.change(time("D", tz)) fire once per day.
    int64_t bar_a = 1775572200000LL;               // 2026-04-07 14:30 UTC
    int64_t bar_b = bar_a + 3600000LL;             // +1h → 15:30 UTC, same UTC-day
    int64_t bar_next = bar_a + 24LL * 3600000LL;   // +24h, next UTC-day
    int64_t ta = pine_time(bar_a, "D", "America/New_York", "", "15");
    int64_t tb = pine_time(bar_b, "D", "America/New_York", "", "15");
    int64_t tn = pine_time(bar_next, "D", "America/New_York", "", "15");
    CHECK(ta == tb);   // same day: no change
    CHECK(ta != tn);   // new day: change fires
}

static void test_time_real_session_2arg_still_filters() {
    std::printf("test_time_real_session_2arg_still_filters\n");
    // A genuine 2-arg session (no tz) must still filter — the reinterpretation
    // only triggers for tz-looking strings, never "0800-1600".
    int64_t bar_in  = 1775572200000LL;  // 14:30 UTC — inside 0800-1600 UTC
    int64_t bar_out = 1775601000000LL;  // 22:30 UTC — outside
    CHECK(!is_na(pine_time(bar_in,  "60", "0800-1600", "", "60")));
    CHECK( is_na(pine_time(bar_out, "60", "0800-1600", "", "60")));
}

static void test_time_gmt_in_session_slot() {
    std::printf("test_time_gmt_in_session_slot\n");
    // GMT/UTC specifiers in the session slot are also recognized as timezones.
    int64_t bar = 1775572200000LL;
    CHECK(!is_na(pine_time(bar, "D", "GMT+0", "", "15")));
    CHECK(!is_na(pine_time(bar, "D", "UTC", "", "15")));
}

// --- syminfo_tz: default zone for a tz-less session (Pine: exchange tz) ---

static void test_time_session_default_tz_is_syminfo() {
    std::printf("test_time_session_default_tz_is_syminfo\n");
    // time(tf, "0930-1600") with no tz argument: Pine reads the session in
    // syminfo.timezone. 12:00Z is 08:00 EDT (outside NY RTH) but inside
    // 0930-1600 read as UTC; 19:30Z is 15:30 EDT (inside) but outside in UTC.
    int64_t bar_1200z = 1775563200000LL;  // 2026-04-07 12:00 UTC = 08:00 EDT
    int64_t bar_1930z = 1775590200000LL;  // 2026-04-07 19:30 UTC = 15:30 EDT
    // Historical default (empty syminfo_tz) == UTC, byte-identical.
    CHECK(!is_na(pine_time(bar_1200z, "15", "0930-1600", "", "15")));
    CHECK( is_na(pine_time(bar_1930z, "15", "0930-1600", "", "15")));
    CHECK(!is_na(pine_time(bar_1200z, "15", "0930-1600", "", "15", "")));
    CHECK(!is_na(pine_time(bar_1200z, "15", "0930-1600", "", "15", "UTC")));
    // syminfo.timezone = America/New_York flips both bars.
    CHECK( is_na(pine_time(bar_1200z, "15", "0930-1600", "", "15", "America/New_York")));
    CHECK(!is_na(pine_time(bar_1930z, "15", "0930-1600", "", "15", "America/New_York")));
    // time_close follows the same rule.
    CHECK( is_na(pine_time_close(bar_1200z, "15", "0930-1600", "", "15", "America/New_York")));
    CHECK(!is_na(pine_time_close(bar_1930z, "15", "0930-1600", "", "15", "America/New_York")));
    // The intraday open value itself is unaffected (UTC bucket).
    CHECK(pine_time(bar_1930z, "15", "0930-1600", "", "15", "America/New_York") == bar_1930z);
}

static void test_time_session_explicit_tz_beats_syminfo() {
    std::printf("test_time_session_explicit_tz_beats_syminfo\n");
    int64_t bar_1200z = 1775563200000LL;  // 08:00 EDT / 12:00 UTC / 21:00 Tokyo
    // Explicit "UTC" wins over syminfo NY: 12:00 is inside 0930-1600.
    CHECK(!is_na(pine_time(bar_1200z, "15", "0930-1600", "UTC", "15", "America/New_York")));
    // Explicit NY wins over syminfo UTC: 08:00 EDT is outside.
    CHECK( is_na(pine_time(bar_1200z, "15", "0930-1600", "America/New_York", "15", "UTC")));
}

static void test_time_session_syminfo_tz_dst_aware() {
    std::printf("test_time_session_syminfo_tz_dst_aware\n");
    // Session "0930-1600" in America/New_York across the 2025-11-02 fall-back:
    // the UTC start of the window steps from 13:30Z (EDT) to 14:30Z (EST).
    int64_t fri_1345z = 1761918300000LL;  // 2025-10-31 13:45 UTC = 09:45 EDT → inside
    int64_t mon_1345z = 1762177500000LL;  // 2025-11-03 13:45 UTC = 08:45 EST → outside
    int64_t mon_1445z = 1762181100000LL;  // 2025-11-03 14:45 UTC = 09:45 EST → inside
    CHECK(!is_na(pine_time(fri_1345z, "15", "0930-1600", "", "15", "America/New_York")));
    CHECK( is_na(pine_time(mon_1345z, "15", "0930-1600", "", "15", "America/New_York")));
    CHECK(!is_na(pine_time(mon_1445z, "15", "0930-1600", "", "15", "America/New_York")));
    // Under the old UTC default all three were "inside" — DST-invariant in UTC.
    CHECK(!is_na(pine_time(fri_1345z, "15", "0930-1600", "", "15")));
    CHECK(!is_na(pine_time(mon_1345z, "15", "0930-1600", "", "15")));
}

static void test_time_syminfo_tz_does_not_move_calendar_open() {
    std::printf("test_time_syminfo_tz_does_not_move_calendar_open\n");
    // syminfo_tz does not move the D open of a call WITHOUT a session: that
    // keeps rolling where it did (UTC in these tz-only forms). A session
    // argument's D bar is the session's own, in the session's timezone -- the
    // explicit tz, else syminfo.timezone -- so a tz-less "0000-2359" rolls at
    // New York's midnight exactly as the explicit one does (TradingView:
    // time("D", "0000-2400") on OANDA:XAUUSD, lab tv w11-sess2400-xau15 field
    // d and w12-tfd-xau15 field b; lane W12-ENG-TIME moved this pin from the
    // UTC midnight).
    int64_t bar = 1775572200000LL;  // 2026-04-07 14:30 UTC = 10:30 EDT
    int64_t plain    = pine_time(bar, "D", "", "", "15");
    int64_t with_sym = pine_time(bar, "D", "", "", "15", "America/New_York");
    int64_t sess_sym = pine_time(bar, "D", "0000-2359", "", "15", "America/New_York");
    int64_t explicit_ny = pine_time(bar, "D", "0000-2359", "America/New_York", "15");
    CHECK(plain == 1775520000000LL);      // 2026-04-07 00:00 UTC
    CHECK(with_sym == plain);
    CHECK(sess_sym == explicit_ny);
    CHECK(explicit_ny == 1775534400000LL);  // 2026-04-07 00:00 EDT
    CHECK(pine_time_close(bar, "D", "", "", "15", "America/New_York")
          == pine_time_close(bar, "D", "", "", "15"));
    // tz-looking string in the session slot is still dropped (invalid session),
    // not adopted, regardless of syminfo_tz.
    CHECK(pine_time(bar, "D", "America/New_York", "", "15", "America/New_York") == plain);
}

static void test_calendar_preserves_minus_one_second() {
    std::printf("test_calendar_preserves_minus_one_second\n");
    // UTC+1 second: at Unix 0 the local clock is 00:00:01 on Jan 1, 1970.
    // The local day's midnight was one second before the Unix epoch.
    const int64_t open = timeframe_time(0, "D", "", "TST-00:00:01", "15");
    CHECK(open == -1000);

    // DST is UTC+1h and ends at Jan 1 01:00 DST, i.e. Unix 0.
    // The repeated Jan 1 00:59:59 is Unix -1 under DST and +3599 under standard
    // time. Civil resolution must report the fold and pick its earlier instant.
    const auto fold = native_calendar::resolve_civil(
        "STD0DST-1,M7.1.0/2,J1/1", 1970, 1, 1, 0, 59, 59);
    CHECK(fold && fold->kind == native_calendar::CivilKind::Fold);
    CHECK(fold && fold->epoch_ms == -1000);
}

static void test_zoned_calendar_period_boundaries() {
    // Civil calendar expectations, independent of the engine's mktime path.
    // Each pair of bars straddles a clock change within the same D, W and M.
    const auto utc = [](int month, int day, int hour, int minute = 0) -> int64_t {
        return ((native_calendar::native_civil_days(2026, month, day) * 24 + hour) * 60
                + minute) * 60000;
    };
    const char* ny = "America/New_York";
    struct Period { const char* tf; int64_t open, close; };
    const auto measure = [&](int64_t bar, const Period& period) {
        for (int args : {5, 6}) {
            // A different exchange zone in the sixth slot must not override NY.
            const int64_t open = args == 5 ? timeframe_time(bar, period.tf, "", ny, "15")
                : timeframe_time(bar, period.tf, "", ny, "15", "Asia/Tokyo");
            const int64_t close = args == 5 ? timeframe_time_close(bar, period.tf, "", ny, "15")
                : timeframe_time_close(bar, period.tf, "", ny, "15", "Asia/Tokyo");
            const bool ok = open == period.open && close == period.close;
            std::printf("%s NY args=%d tf=%s bar=%lld open=%lld want=%lld close=%lld want=%lld\n",
                        ok ? "PASS" : "FAIL", args, period.tf, static_cast<long long>(bar),
                        static_cast<long long>(open), static_cast<long long>(period.open),
                        static_cast<long long>(close), static_cast<long long>(period.close));
            CHECK(ok);
        }
    };
    const Period march[] = {{"D", utc(3, 8, 5), utc(3, 9, 4)},
                            {"W", utc(3, 2, 5), utc(3, 9, 4)},
                            {"M", utc(3, 1, 5), utc(4, 1, 4)}};
    const Period november[] = {{"D", utc(11, 1, 4), utc(11, 2, 5)},
                               {"W", utc(10, 26, 4), utc(11, 2, 5)},
                               {"M", utc(11, 1, 4), utc(12, 1, 5)}};
    for (const auto& p : march)
        for (int hour : {6, 7}) measure(utc(3, 8, hour, 30), p);
    for (const auto& p : november)
        for (int hour : {5, 6}) measure(utc(11, 1, hour, 30), p);
    for (int day : {3, 20}) measure(utc(3, day, 14, 30), march[2]);
}

#if defined(__linux__)
static void test_calendar_boundary_mktime_failure_is_coded() {
    std::printf("test_calendar_boundary_mktime_failure_is_coded\n");
    CHECK(libc_mktime() != nullptr);
    if (libc_mktime() == nullptr)
        return;
    const int64_t bar = 1775572200000LL;  // 2026-04-07 14:30 UTC = 10:30 America/New_York (EDT)
    // The day boundary asks mktime for midnight and then for the two later
    // hours it retries; the week and month boundaries ask once. When every
    // conversion fails no retry is left, and each raises the same failure.
    const struct {
        const char* tf;
        int conversions;
    } rows[] = {{"D", 3}, {"W", 1}, {"M", 1}};
    for (const auto& row : rows) {
        const int64_t open = timeframe_time(bar, row.tf, "", "America/New_York", "15");
        CHECK(!is_na(open));
        bool failed = false;
        forced_mktime_failures = 0;
        forced_mktime_errno = EOVERFLOW;
        try {
            (void)timeframe_time(bar, row.tf, "", "America/New_York", "15");
        } catch (const std::system_error& error) {
            failed = true;
            CHECK(error.code() == std::error_code(EOVERFLOW, std::generic_category()));
            // The code the failure itself carries: classify_run_failure also
            // answers engine_unclassified_error for an exception with no code.
            const auto* info = dynamic_cast<const RunFailureInfo*>(&error);
            CHECK(info && info->run_failure_code() == RunFailureCode::engine_unclassified_error);
            CHECK(std::strstr(error.what(), "mktime") != nullptr);
        }
        forced_mktime_errno = 0;
        CHECK(failed);
        CHECK(forced_mktime_failures == row.conversions);
        // Once mktime converts again the same call answers as it did.
        CHECK(timeframe_time(bar, row.tf, "", "America/New_York", "15") == open);
    }
}
#endif

static void test_named_zone_dst_day_open() {
    std::printf("test_named_zone_dst_day_open\n");
    // 2025-03-09 16:00 UTC = 12:00 EDT.  That day's New York midnight
    // was 00:00 EST, or 05:00 UTC.
    const int64_t bar = 1741536000000LL;
    CHECK(calendar_day_open_local_ms(bar, "America/New_York") == 1741496400000LL);
}

struct Time240Row {
    int64_t first_sample_ms;
    int64_t last_sample_ms;
    int64_t open_ms;
};

template <typename Rows, typename CheckOpen>
static int check_time_240_samples(const Rows& rows, int64_t step_ms, CheckOpen check_open) {
    int samples = 0;
    for (const Time240Row& row : rows) {
        int visited = 0;
        for (int64_t t = row.first_sample_ms; t <= row.last_sample_ms; t += step_ms) {
            check_open(t, row.open_ms);
            ++visited;
        }
        CHECK(visited == (row.last_sample_ms - row.first_sample_ms) / step_ms + 1);
        samples += visited;
    }
    return samples;
}

static void test_time_240_session_1700_steps_across_clock_changes() {
    // Bars step four elapsed hours from 17:00 even across a clock change.
    // The next local 17:00 ends the last bar, cutting it short if needed.
    std::printf("test_time_240_session_1700_steps_across_clock_changes\n");

    // measured on TradingView with owned scripts (2026-12-02)
    // Session "1700-1700", zone America/New_York, a 24x7 one-minute feed, every 10th minute.
    static constexpr Time240Row march[] = {
        {1741392000000LL, 1741398600000LL, 1741384800000LL},  // 2025-03-08T00:00Z .. 2025-03-08T01:50Z (12 samples) -> 2025-03-07T22:00Z
        {1741399200000LL, 1741413000000LL, 1741399200000LL},  // 2025-03-08T02:00Z .. 2025-03-08T05:50Z (24 samples) -> 2025-03-08T02:00Z
        {1741413600000LL, 1741427400000LL, 1741413600000LL},  // 2025-03-08T06:00Z .. 2025-03-08T09:50Z (24 samples) -> 2025-03-08T06:00Z
        {1741428000000LL, 1741434600000LL, 1741428000000LL},  // 2025-03-08T10:00Z .. 2025-03-08T11:50Z (12 samples) -> 2025-03-08T10:00Z
        {1741471200000LL, 1741485000000LL, 1741471200000LL},  // 2025-03-08T22:00Z .. 2025-03-09T01:50Z (24 samples) -> 2025-03-08T22:00Z
        {1741485600000LL, 1741499400000LL, 1741485600000LL},  // 2025-03-09T02:00Z .. 2025-03-09T05:50Z (24 samples) -> 2025-03-09T02:00Z
        {1741500000000LL, 1741513800000LL, 1741500000000LL},  // 2025-03-09T06:00Z .. 2025-03-09T09:50Z (24 samples) -> 2025-03-09T06:00Z
        {1741514400000LL, 1741521000000LL, 1741514400000LL},  // 2025-03-09T10:00Z .. 2025-03-09T11:50Z (12 samples) -> 2025-03-09T10:00Z
        {1741557600000LL, 1741564200000LL, 1741554000000LL},  // 2025-03-09T22:00Z .. 2025-03-09T23:50Z (12 samples) -> 2025-03-09T21:00Z
    };

    // measured on TradingView with owned scripts (2026-12-02)
    // Session "1700-1700", zone America/New_York, a 24x7 one-minute feed, every 10th minute.
    static constexpr Time240Row november[] = {
        {1761955200000LL, 1761958200000LL, 1761944400000LL},  // 2025-11-01T00:00Z .. 2025-11-01T00:50Z (6 samples) -> 2025-10-31T21:00Z
        {1761958800000LL, 1761972600000LL, 1761958800000LL},  // 2025-11-01T01:00Z .. 2025-11-01T04:50Z (24 samples) -> 2025-11-01T01:00Z
        {1761973200000LL, 1761987000000LL, 1761973200000LL},  // 2025-11-01T05:00Z .. 2025-11-01T08:50Z (24 samples) -> 2025-11-01T05:00Z
        {1761987600000LL, 1761997800000LL, 1761987600000LL},  // 2025-11-01T09:00Z .. 2025-11-01T11:50Z (18 samples) -> 2025-11-01T09:00Z
        {1762034400000LL, 1762044600000LL, 1762030800000LL},  // 2025-11-01T22:00Z .. 2025-11-02T00:50Z (18 samples) -> 2025-11-01T21:00Z
        {1762045200000LL, 1762059000000LL, 1762045200000LL},  // 2025-11-02T01:00Z .. 2025-11-02T04:50Z (24 samples) -> 2025-11-02T01:00Z
        {1762059600000LL, 1762073400000LL, 1762059600000LL},  // 2025-11-02T05:00Z .. 2025-11-02T08:50Z (24 samples) -> 2025-11-02T05:00Z
        {1762074000000LL, 1762084200000LL, 1762074000000LL},  // 2025-11-02T09:00Z .. 2025-11-02T11:50Z (18 samples) -> 2025-11-02T09:00Z
        {1762120800000LL, 1762127400000LL, 1762120800000LL},  // 2025-11-02T22:00Z .. 2025-11-02T23:50Z (12 samples) -> 2025-11-02T22:00Z
    };

    // measured on TradingView with owned scripts (2026-12-02)
    // Session "1700-1700", zone America/New_York, a 24x7 one-minute feed, every 10th minute.
    static constexpr Time240Row march_control[] = {
        {1741996800000LL, 1741999800000LL, 1741986000000LL},  // 2025-03-15T00:00Z .. 2025-03-15T00:50Z (6 samples) -> 2025-03-14T21:00Z
        {1742000400000LL, 1742014200000LL, 1742000400000LL},  // 2025-03-15T01:00Z .. 2025-03-15T04:50Z (24 samples) -> 2025-03-15T01:00Z
        {1742014800000LL, 1742028600000LL, 1742014800000LL},  // 2025-03-15T05:00Z .. 2025-03-15T08:50Z (24 samples) -> 2025-03-15T05:00Z
        {1742029200000LL, 1742039400000LL, 1742029200000LL},  // 2025-03-15T09:00Z .. 2025-03-15T11:50Z (18 samples) -> 2025-03-15T09:00Z
        {1742076000000LL, 1742086200000LL, 1742072400000LL},  // 2025-03-15T22:00Z .. 2025-03-16T00:50Z (18 samples) -> 2025-03-15T21:00Z
        {1742086800000LL, 1742100600000LL, 1742086800000LL},  // 2025-03-16T01:00Z .. 2025-03-16T04:50Z (24 samples) -> 2025-03-16T01:00Z
        {1742101200000LL, 1742115000000LL, 1742101200000LL},  // 2025-03-16T05:00Z .. 2025-03-16T08:50Z (24 samples) -> 2025-03-16T05:00Z
        {1742115600000LL, 1742125800000LL, 1742115600000LL},  // 2025-03-16T09:00Z .. 2025-03-16T11:50Z (18 samples) -> 2025-03-16T09:00Z
        {1742162400000LL, 1742169000000LL, 1742158800000LL},  // 2025-03-16T22:00Z .. 2025-03-16T23:50Z (12 samples) -> 2025-03-16T21:00Z
    };
    const auto check_open = [](int64_t t, int64_t open_ms) {
        CHECK(pine_time(t, "240", "1700-1700", "America/New_York", "1") == open_ms);
    };
    CHECK(check_time_240_samples(march, 600000, check_open) == 168);
    CHECK(check_time_240_samples(november, 600000, check_open) == 168);
    CHECK(check_time_240_samples(march_control, 600000, check_open) == 168);
}

static void test_time_240_midnight_24x7_steps_across_clock_changes() {
    // Even when the clock changes, bars step four elapsed hours from local midnight.
    // The next midnight starts a new bar even if the last one was short.
    std::printf("test_time_240_midnight_24x7_steps_across_clock_changes\n");

    // measured on TradingView with owned scripts (2026-12-02)
    // Session "0000-0000:1234567", zone America/New_York, a 24x7 one-minute feed, every 10th minute.
    static constexpr Time240Row march[] = {
        {1741392000000LL, 1741395000000LL, 1741381200000LL},  // 2025-03-08T00:00Z .. 2025-03-08T00:50Z (6 samples) -> 2025-03-07T21:00Z
        {1741395600000LL, 1741409400000LL, 1741395600000LL},  // 2025-03-08T01:00Z .. 2025-03-08T04:50Z (24 samples) -> 2025-03-08T01:00Z
        {1741410000000LL, 1741423800000LL, 1741410000000LL},  // 2025-03-08T05:00Z .. 2025-03-08T08:50Z (24 samples) -> 2025-03-08T05:00Z
        {1741424400000LL, 1741438200000LL, 1741424400000LL},  // 2025-03-08T09:00Z .. 2025-03-08T12:50Z (24 samples) -> 2025-03-08T09:00Z
        {1741438800000LL, 1741452600000LL, 1741438800000LL},  // 2025-03-08T13:00Z .. 2025-03-08T16:50Z (24 samples) -> 2025-03-08T13:00Z
        {1741453200000LL, 1741467000000LL, 1741453200000LL},  // 2025-03-08T17:00Z .. 2025-03-08T20:50Z (24 samples) -> 2025-03-08T17:00Z
        {1741467600000LL, 1741481400000LL, 1741467600000LL},  // 2025-03-08T21:00Z .. 2025-03-09T00:50Z (24 samples) -> 2025-03-08T21:00Z
        {1741482000000LL, 1741495800000LL, 1741482000000LL},  // 2025-03-09T01:00Z .. 2025-03-09T04:50Z (24 samples) -> 2025-03-09T01:00Z
        {1741496400000LL, 1741510200000LL, 1741496400000LL},  // 2025-03-09T05:00Z .. 2025-03-09T08:50Z (24 samples) -> 2025-03-09T05:00Z
        {1741510800000LL, 1741524600000LL, 1741510800000LL},  // 2025-03-09T09:00Z .. 2025-03-09T12:50Z (24 samples) -> 2025-03-09T09:00Z
        {1741525200000LL, 1741539000000LL, 1741525200000LL},  // 2025-03-09T13:00Z .. 2025-03-09T16:50Z (24 samples) -> 2025-03-09T13:00Z
        {1741539600000LL, 1741553400000LL, 1741539600000LL},  // 2025-03-09T17:00Z .. 2025-03-09T20:50Z (24 samples) -> 2025-03-09T17:00Z
        {1741554000000LL, 1741567800000LL, 1741554000000LL},  // 2025-03-09T21:00Z .. 2025-03-10T00:50Z (24 samples) -> 2025-03-09T21:00Z
        {1741568400000LL, 1741578600000LL, 1741568400000LL},  // 2025-03-10T01:00Z .. 2025-03-10T03:50Z (18 samples) -> 2025-03-10T01:00Z
        {1741579200000LL, 1741593000000LL, 1741579200000LL},  // 2025-03-10T04:00Z .. 2025-03-10T07:50Z (24 samples) -> 2025-03-10T04:00Z
        {1741593600000LL, 1741607400000LL, 1741593600000LL},  // 2025-03-10T08:00Z .. 2025-03-10T11:50Z (24 samples) -> 2025-03-10T08:00Z
        {1741608000000LL, 1741621800000LL, 1741608000000LL},  // 2025-03-10T12:00Z .. 2025-03-10T15:50Z (24 samples) -> 2025-03-10T12:00Z
        {1741622400000LL, 1741636200000LL, 1741622400000LL},  // 2025-03-10T16:00Z .. 2025-03-10T19:50Z (24 samples) -> 2025-03-10T16:00Z
        {1741636800000LL, 1741650600000LL, 1741636800000LL},  // 2025-03-10T20:00Z .. 2025-03-10T23:50Z (24 samples) -> 2025-03-10T20:00Z
    };

    // measured on TradingView with owned scripts (2026-12-02)
    // Session "0000-0000:1234567", zone America/New_York, a 24x7 one-minute feed, every 10th minute.
    static constexpr Time240Row november[] = {
        {1761955200000LL, 1761969000000LL, 1761955200000LL},  // 2025-11-01T00:00Z .. 2025-11-01T03:50Z (24 samples) -> 2025-11-01T00:00Z
        {1761969600000LL, 1761983400000LL, 1761969600000LL},  // 2025-11-01T04:00Z .. 2025-11-01T07:50Z (24 samples) -> 2025-11-01T04:00Z
        {1761984000000LL, 1761997800000LL, 1761984000000LL},  // 2025-11-01T08:00Z .. 2025-11-01T11:50Z (24 samples) -> 2025-11-01T08:00Z
        {1761998400000LL, 1762012200000LL, 1761998400000LL},  // 2025-11-01T12:00Z .. 2025-11-01T15:50Z (24 samples) -> 2025-11-01T12:00Z
        {1762012800000LL, 1762026600000LL, 1762012800000LL},  // 2025-11-01T16:00Z .. 2025-11-01T19:50Z (24 samples) -> 2025-11-01T16:00Z
        {1762027200000LL, 1762041000000LL, 1762027200000LL},  // 2025-11-01T20:00Z .. 2025-11-01T23:50Z (24 samples) -> 2025-11-01T20:00Z
        {1762041600000LL, 1762055400000LL, 1762041600000LL},  // 2025-11-02T00:00Z .. 2025-11-02T03:50Z (24 samples) -> 2025-11-02T00:00Z
        {1762056000000LL, 1762069800000LL, 1762056000000LL},  // 2025-11-02T04:00Z .. 2025-11-02T07:50Z (24 samples) -> 2025-11-02T04:00Z
        {1762070400000LL, 1762084200000LL, 1762070400000LL},  // 2025-11-02T08:00Z .. 2025-11-02T11:50Z (24 samples) -> 2025-11-02T08:00Z
        {1762084800000LL, 1762098600000LL, 1762084800000LL},  // 2025-11-02T12:00Z .. 2025-11-02T15:50Z (24 samples) -> 2025-11-02T12:00Z
        {1762099200000LL, 1762113000000LL, 1762099200000LL},  // 2025-11-02T16:00Z .. 2025-11-02T19:50Z (24 samples) -> 2025-11-02T16:00Z
        {1762113600000LL, 1762127400000LL, 1762113600000LL},  // 2025-11-02T20:00Z .. 2025-11-02T23:50Z (24 samples) -> 2025-11-02T20:00Z
        {1762128000000LL, 1762141800000LL, 1762128000000LL},  // 2025-11-03T00:00Z .. 2025-11-03T03:50Z (24 samples) -> 2025-11-03T00:00Z
        {1762142400000LL, 1762145400000LL, 1762142400000LL},  // 2025-11-03T04:00Z .. 2025-11-03T04:50Z (6 samples) -> 2025-11-03T04:00Z
        {1762146000000LL, 1762159800000LL, 1762146000000LL},  // 2025-11-03T05:00Z .. 2025-11-03T08:50Z (24 samples) -> 2025-11-03T05:00Z
        {1762160400000LL, 1762174200000LL, 1762160400000LL},  // 2025-11-03T09:00Z .. 2025-11-03T12:50Z (24 samples) -> 2025-11-03T09:00Z
        {1762174800000LL, 1762188600000LL, 1762174800000LL},  // 2025-11-03T13:00Z .. 2025-11-03T16:50Z (24 samples) -> 2025-11-03T13:00Z
        {1762189200000LL, 1762203000000LL, 1762189200000LL},  // 2025-11-03T17:00Z .. 2025-11-03T20:50Z (24 samples) -> 2025-11-03T17:00Z
        {1762203600000LL, 1762213800000LL, 1762203600000LL},  // 2025-11-03T21:00Z .. 2025-11-03T23:50Z (18 samples) -> 2025-11-03T21:00Z
    };
    const auto check_open = [](int64_t t, int64_t open_ms) {
        CHECK(pine_time(t, "240", "0000-0000:1234567", "America/New_York", "1") == open_ms);
    };
    CHECK(check_time_240_samples(march, 600000, check_open) == 432);
    CHECK(check_time_240_samples(november, 600000, check_open) == 432);
}

static void test_time_240_session_1700_switch_day_afternoons() {
    std::printf("test_time_240_session_1700_switch_day_afternoons\n");
    // measured on TradingView with owned scripts (2026-12-05)
    static constexpr Time240Row afternoons[] = {
        {1741435200000LL, 1741441500000LL, 1741428000000LL},  // 2025-03-08T12:00Z .. 2025-03-08T13:45Z (8 bars) -> 2025-03-08T10:00Z
        {1741442400000LL, 1741455900000LL, 1741442400000LL},  // 2025-03-08T14:00Z .. 2025-03-08T17:45Z (16 bars) -> 2025-03-08T14:00Z
        {1741456800000LL, 1741470300000LL, 1741456800000LL},  // 2025-03-08T18:00Z .. 2025-03-08T21:45Z (16 bars) -> 2025-03-08T18:00Z
        {1741521600000LL, 1741527900000LL, 1741514400000LL},  // 2025-03-09T12:00Z .. 2025-03-09T13:45Z (8 bars) -> 2025-03-09T10:00Z
        {1741528800000LL, 1741542300000LL, 1741528800000LL},  // 2025-03-09T14:00Z .. 2025-03-09T17:45Z (16 bars) -> 2025-03-09T14:00Z
        {1741543200000LL, 1741553100000LL, 1741543200000LL},  // 2025-03-09T18:00Z .. 2025-03-09T20:45Z (12 bars) -> 2025-03-09T18:00Z
        {1741554000000LL, 1741556700000LL, 1741554000000LL},  // 2025-03-09T21:00Z .. 2025-03-09T21:45Z (4 bars) -> 2025-03-09T21:00Z
        {1761998400000LL, 1762001100000LL, 1761987600000LL},  // 2025-11-01T12:00Z .. 2025-11-01T12:45Z (4 bars) -> 2025-11-01T09:00Z
        {1762002000000LL, 1762015500000LL, 1762002000000LL},  // 2025-11-01T13:00Z .. 2025-11-01T16:45Z (16 bars) -> 2025-11-01T13:00Z
        {1762016400000LL, 1762029900000LL, 1762016400000LL},  // 2025-11-01T17:00Z .. 2025-11-01T20:45Z (16 bars) -> 2025-11-01T17:00Z
        {1762030800000LL, 1762033500000LL, 1762030800000LL},  // 2025-11-01T21:00Z .. 2025-11-01T21:45Z (4 bars) -> 2025-11-01T21:00Z
        {1762084800000LL, 1762087500000LL, 1762074000000LL},  // 2025-11-02T12:00Z .. 2025-11-02T12:45Z (4 bars) -> 2025-11-02T09:00Z
        {1762088400000LL, 1762101900000LL, 1762088400000LL},  // 2025-11-02T13:00Z .. 2025-11-02T16:45Z (16 bars) -> 2025-11-02T13:00Z
        {1762102800000LL, 1762116300000LL, 1762102800000LL},  // 2025-11-02T17:00Z .. 2025-11-02T20:45Z (16 bars) -> 2025-11-02T17:00Z
        {1762117200000LL, 1762119900000LL, 1762117200000LL},  // 2025-11-02T21:00Z .. 2025-11-02T21:45Z (4 bars) -> 2025-11-02T21:00Z
    };
    const auto check_open = [](int64_t t, int64_t open_ms) {
        CHECK(pine_time(t, "240", "1700-1700", "America/New_York", "15") == open_ms);
    };
    CHECK(check_time_240_samples(afternoons, 900000, check_open) == 160);
}

static void test_session_argument_refusals() {
    constexpr int64_t midnight = 1775520000000LL;  // Tuesday 2026-04-07 UTC
    constexpr int64_t minute = 60000;
    constexpr int64_t morning = midnight + 10 * 60 * minute;
    constexpr int64_t bar = midnight + (13 * 60 + 30) * minute;
    const auto refuses = [&](const char* session, const char* text, bool close = false) {
        try {
            if (close)
                pine_time_close(bar, "15", session, "UTC", "15");
            else
                pine_time(bar, "15", session, "UTC", "15");
        } catch (const std::invalid_argument& error) {
            const auto* failure = dynamic_cast<const RunFailureInfo*>(&error);
            return failure && failure->run_failure_code() == RunFailureCode::pine_invalid_argument
                   && std::string(error.what()) == text;
        }
        return false;
    };
    // Rule instances, measured on TradingView with owned scripts (2026-12-07; the table in issue #1432):
    // forms b, c and d stop the run on bar 0 with TradingView's text (the refusals below), and forms a
    // and e run (the two-window list and the trailing comma, after them).
    const char* space = "0930-1200 1300-1600";
    const char* space_error = "bad session - 0930-1200 1300-1600";
    CHECK(refuses(space, space_error));
    CHECK(refuses("0930-1200+1300-1600", "bad session - 0930-1200+1300-1600"));
    CHECK(refuses("0930-1200x,1300-1600", "incorrect entry syntax - 0930-1200x"));
    CHECK(refuses(space, space_error, true));

    const char* both = "0930-1200,1300-1600";
    CHECK(pine_time(bar, "15", both, "UTC", "15") == bar);
    CHECK(pine_time_close(bar, "15", both, "UTC", "15") == bar + 15 * minute);
    CHECK(is_na(pine_time(bar, "15", "0930-1200,", "UTC", "15")));
    CHECK(pine_time(morning, "15", "0930-1200,", "UTC", "15") == morning);
    // Keep rows (engine controls, not TradingView measurements): an unchecked clock (0060), a 24x7 entry
    // inside a list, session.ismarket on a refused text and day suffixes read as they did before the check.
    CHECK(pine_time(morning, "D", "0060-1200", "UTC", "15") == midnight + 60 * minute);
    CHECK(is_na(pine_time(bar, "15", "0930-1200,24x7", "UTC", "15")));
    CHECK(pine_time(morning, "15", "0930-1200,24x7", "UTC", "15") == morning);
    CHECK(!pine_session_ismarket(space, "UTC", bar));
    CHECK(pine_session_ismarket(space, "UTC", morning));
    CHECK(pine_time(bar, "15", "0930-1600:23456", "UTC", "15") == bar);
    CHECK(pine_time(bar, "15", "0930-1600:8", "UTC", "15") == bar);
}

static void test_session_kind_as_argument() {
    constexpr int64_t minute = 60000;
    constexpr int64_t open = 1775568600000LL;  // Tuesday 2026-04-07 09:30 New York, 13:30 UTC
    const std::string zone = "America/New_York", hours = "0930-1600";
    const auto start = [&](int64_t at, const char* tf, const std::string& session, const std::string& own) {
        return pine_time(at, tf, session, "", "15", zone, own);
    };
    // Measured on TradingView with owned scripts (2026-12-22), on a chart with regular hours and on
    // one with extended hours; the date here is made up. Minutes from 09:30: four bars before the
    // regular hours, four inside them and four from 16:00 on.
    for (const int at : {-330, -90, -45, -15, 0, 15, 60, 375, 390, 405, 450, 615}) {
        const int64_t bar = open + at * minute;
        const bool inside = at >= 0 && at < 390;
        // "regular" gives what the written hours give, and no time outside them.
        for (const std::string session : {hours, std::string("regular")}) {
            CHECK(inside ? start(bar, "", session, hours) == bar : is_na(start(bar, "", session, hours)));
            CHECK(inside ? start(bar, "60", session, hours) == open + at / 60 * 60 * minute
                         : is_na(start(bar, "60", session, hours)));
            CHECK(inside ? start(bar, "D", session, hours) == open : is_na(start(bar, "D", session, hours)));
            CHECK(is_na(pine_time_close(bar, "60", session, "", "15", zone, hours)) == !inside);
        }
        // "extended" gives what an empty text gives: a time on every bar.
        CHECK(start(bar, "", "extended", hours) == bar);
        for (const char* tf : {"60", "D"}) {
            CHECK(!is_na(start(bar, tf, "extended", hours)));
            CHECK(start(bar, tf, "extended", hours) == start(bar, tf, "", hours));
            CHECK(pine_time_close(bar, tf, "extended", "", "15", zone, hours)
                  == pine_time_close(bar, tf, "", "", "15", zone, hours));
        }
        // "24x7" stands for every hour of every day, whatever hours the symbol has. Its day opens at
        // New York's midnight, as recorded on TradingView, 570 minutes before 09:30, and lasts 1,440.
        CHECK(start(bar, "", "24x7", hours) == bar);
        CHECK(start(bar, "D", "24x7", hours) == open - 570 * minute);
        CHECK(pine_time_close(bar, "D", "24x7", "", "15", zone, hours) == open + 870 * minute);
    }
    // Derived, not measured: a symbol without hours trades around the clock.
    CHECK(start(open - 90 * minute, "15", "regular", "") == open - 90 * minute);
}

static void test_marked_session_clocks() {
    constexpr int64_t minute = 60000;
    constexpr int64_t day = 1440 * minute;
    constexpr int64_t first = 1577836800000LL;  // Wednesday, 2020-01-01
    const std::string joined = "0930-1200A0900U1300-1600";
    const auto open = first + 570 * minute;
    const auto end = first + 600 * minute;
    CHECK(pine_time_close(open, "60", "", "", "60", "UTC", joined) == end);
    CHECK(pineforge::detail::symbol_session_time_close(open, "60", joined, "UTC", "60") == end);
    CHECK(pine_time_close(open, "60", joined, "UTC", "60") == end);
    CHECK(pine_time(open, "60", joined, "UTC", "60") == open);

    // A chart bar can open in a break that counts in the grid and trade only behind it. It ends
    // where its cell ends, or at the extended close where that still reaches into it. Recorded on
    // TradingView on three markets, 14 of 14 bars; the hours here are made up. 0 stands for na.
    const auto closes = [&](const char* hours, const char* tf, int at, int until) {
        const auto got = pineforge::detail::symbol_session_time_close(first + at * minute, tf, hours, "UTC", tf);
        CHECK(until == 0 ? is_na(got) : got == first + until * minute);
    };
    constexpr char counted[] = "1000-1200U1245-1500";
    constexpr char extended[] = "1000-1200E1000-1205U1245-1500";
    closes(counted, "60", 660, 720);
    closes(counted, "60", 720, 780);
    closes(counted, "60", 780, 840);
    closes(counted, "45", 735, 780);
    closes(extended, "60", 660, 725);
    closes(extended, "60", 720, 725);
    closes(extended, "30", 750, 780);
    closes("1000-1200U1245-1500:4", "60", 720, 780);  // a Wednesday
    // No bar opens there: before the day, behind it, in a break that doesn't count, on a day off.
    closes(counted, "60", 570, 0);
    closes(counted, "60", 900, 0);
    closes("1000-1200A1000,1245-1500", "60", 720, 0);
    closes("1000-1200U1245-1500:23", "60", 720, 0);
    // The hours that a script hands over have no bar in a break.
    CHECK(is_na(pine_time_close(first + 720 * minute, "60", counted, "UTC", "60")));

    // A feed can have a bar at 13:45. "Written as extended hours, 0845-1345E0845-1346, the minute
    // belongs to the bar before it" (docs/pages/mtf.md), so both end at 13:46.
    constexpr char longer[] = "0845-1345E0845-1346";
    closes(longer, "15", 810, 826);
    closes(longer, "15", 825, 826);
    closes(longer, "1", 825, 826);
    closes(longer, "15", 826, 0);
    // So they do by the word for the same hours, where the symbol names them.
    {
        SymInfo symbol;
        symbol.timezone = "UTC";
        symbol.session = symbol.regular_hours = longer;
        const internal::TradingCalendarScope named(nullptr, nullptr, &symbol);
        const auto by_word = [&](int at) {
            return pine_time_close(first + at * minute, "15", "regular", "", "15", symbol.timezone, symbol.session);
        };
        CHECK(by_word(795) == first + 810 * minute);
        CHECK(by_word(810) == first + 826 * minute);
        CHECK(by_word(825) == first + 826 * minute);
        CHECK(is_na(by_word(826)));
    }

    const std::string dates = "0800-1100#20200101/" + joined + "#20200102/1030-1700";
    CHECK(pine_session_ismarket(dates, "UTC", first - day + 500 * minute));
    CHECK(!pine_session_ismarket(dates, "UTC", first + 500 * minute));
    CHECK(pine_session_ispremarket(dates, "UTC", first + day + 600 * minute));
    CHECK(pine_session_ispostmarket(dates, "UTC", first + 975 * minute));
    CHECK(!pine_session_ispostmarket(dates, "UTC", first + day + 975 * minute));
    CHECK(pine_time_close(open, "60", dates, "UTC", "60") == end);
    CHECK(pine_time_close(first + day + 645 * minute, "D", dates, "UTC", "60")
          == first + day + 1020 * minute);
}

// Tuesday to Friday open on the evening before. So a Monday trades up to 12:00 and again from 21:00 on, for the
// Tuesday. Behind that opening no bar of the Monday is early or late, whether or not the hours of such trading are
// told. The hours are made up.
static void test_evening_of_the_next_date() {
    constexpr int64_t hour = 3600000;
    constexpr int64_t monday = 1578268800000LL;  // 2020-01-06
    const std::string hours = "2100F-2300F,0800-1200:3456|0800-1200:2";
    // P session.ispremarket, M session.ismarket, Q session.ispostmarket.
    const auto words = [&](int at, const char* extended) {
        const auto ms = monday + at * hour;
        std::string told;
        if (session_in_premarket(hours, "UTC", ms, "60", extended)) told += 'P';
        if (session_in_market(hours, "UTC", ms, "60")) told += 'M';
        if (session_in_postmarket(hours, "UTC", ms, "60", extended)) told += 'Q';
        return told;
    };
    for (const char* extended : {"", "0600-2330"}) {
        CHECK(words(7, extended) == "P");
        CHECK(words(11, extended) == "M");
        CHECK(words(19, extended) == "Q");
        CHECK(words(21, extended) == "M");
        CHECK(words(23, extended).empty());
    }
}

// The parts of a day can be written in any order. What is early and what is late goes by the clock where no part
// crosses midnight, and a day with a night of its own has neither. Every quarter of an hour of a week from a Monday on.
// The hours of Hong Kong are its own, the others are made up.
static void test_parts_written_in_any_order() {
    constexpr int64_t quarter = 900000;
    constexpr int64_t monday = 1578240000000LL;  // 2020-01-06, midnight in Hong Kong
    constexpr char zone[] = "Asia/Hong_Kong";
    // P and Q as above, - for neither. With `market` also M.
    const auto week = [&](const char* hours, const char* extended, bool market = false) {
        std::string told;
        for (int at = 0; at < 7 * 96; ++at) {
            const auto ms = monday + at * quarter;
            const bool early = session_in_premarket(hours, zone, ms, "15", extended);
            const bool late = session_in_postmarket(hours, zone, ms, "15", extended);
            CHECK(!(early && late));
            told += early ? 'P' : late ? 'Q' : market && session_in_market(hours, zone, ms, "15") ? 'M' : '-';
        }
        return told;
    };
    // One word up to each time of a weekday, in quarters from midnight on.
    const auto weekdays = [](const std::vector<std::pair<char, int>>& words) {
        std::string day;
        for (const auto& [word, until] : words) day.append(until - day.size(), word);
        std::string told;
        for (int date = 0; date < 7; ++date) told += date < 5 ? day : std::string(96, '-');
        return told;
    };
    const auto hong_kong = weekdays({{'-', 16}, {'P', 38}, {'M', 48}, {'-', 52}, {'M', 64}, {'Q', 80}, {'-', 96}});
    for (const char* extended : {"", "0400-2000"}) {
        CHECK(week("0930-1200,1300-1600:23456", extended, true) == hong_kong);
        CHECK(week("1300-1600,0930-1200:23456", extended, true) == hong_kong);
    }
    // The same without the days, for three parts, for weekdays and dates with hours of their own, beside a part up to
    // midnight and one that is joined.
    for (const auto& [mixed, ordered] : {
             std::pair{"1300-1600,0930-1200", "0930-1200,1300-1600"},
             std::pair{"1330-1500,0900-1015,1030-1130", "0900-1015,1030-1130,1330-1500"},
             std::pair{"1300-1600,0930-1200:2345|0930-1200:6", "0930-1200,1300-1600:2345|0930-1200:6"},
             std::pair{"0930-1200:6|1300-1600,0930-1200:2345", "0930-1200:6|0930-1200,1300-1600:2345"},
             std::pair{"0930-1200#20200108/1300-1500,0930-1130", "0930-1200#20200108/0930-1130,1300-1500"},
             std::pair{"2000-0000,0900-1600", "0900-1600,2000-0000"},
             std::pair{"1230-1500U1000-1130", "1000-1130U1230-1500"},
         }) {
        const auto told = week(ordered, "0400-2000");
        CHECK(told.find('P') != std::string::npos);
        CHECK(week(mixed, "0400-2000") == told);
    }
    CHECK(week("2100-2300,0900-1500", "0600-2330")
          == weekdays({{'-', 24}, {'P', 36}, {'-', 92}, {'Q', 94}, {'-', 96}}));
    for (const char* night : {"1900-0745,0830-1320", "0830-1320,1900-0745"})
        for (const char* extended : {"", "0400-2000"})
            CHECK(week(night, extended).find_first_not_of('-') == std::string::npos);
}

int main() {
    test_parts_written_in_any_order();
    test_evening_of_the_next_date();
    test_marked_session_clocks();
    test_time_hourly_bucket_utc();
    test_time_session_ny_inside();
    test_time_session_ny_outside();
    test_time_weekday_filter_mon_fri_only();
    test_time_close_hourly();
    test_session_argument_refusals();
    test_session_kind_as_argument();
    test_time_tz_in_session_slot_equiv();
    test_time_tz_in_session_daily_change();
    test_time_real_session_2arg_still_filters();
    test_time_gmt_in_session_slot();
    test_time_session_default_tz_is_syminfo();
    test_time_session_explicit_tz_beats_syminfo();
    test_time_session_syminfo_tz_dst_aware();
    test_time_syminfo_tz_does_not_move_calendar_open();
    test_calendar_preserves_minus_one_second();
    test_zoned_calendar_period_boundaries();
    test_named_zone_dst_day_open();
    test_time_240_session_1700_steps_across_clock_changes();
    test_time_240_midnight_24x7_steps_across_clock_changes();
    test_time_240_session_1700_switch_day_afternoons();
#if defined(__linux__)
    test_calendar_boundary_mktime_failure_is_coded();
#endif

    std::printf("session_time: %d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
