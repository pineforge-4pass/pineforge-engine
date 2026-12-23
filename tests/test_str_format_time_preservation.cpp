#include "str_format_failure.hpp"
#include <pineforge/str_utils.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <cstdio>
#include <exception>
#include <string>

namespace {

struct FormatTimeCase {
    const char* name;
    std::int64_t timestamp_ms;
    const char* pattern;
    const char* timezone;
    const char* expected;
    std::size_t expected_length;
};

constexpr FormatTimeCase cases[] = {
    // expectation corrected: the letters or a mix of them -> the fields, because
    // a run of one letter is one field, as recorded on TradingView, 23 December
    // 2026. This is Thursday, 1 February 2024, 00:07:09 UTC.
    {"run_ZZ", 1706746029000LL, "ZZ", "UTC", "+0000", 5},
    {"run_ZZZ", 1706746029000LL, "ZZZ", "UTC", "+0000", 5},
    {"run_z", 1706746029000LL, "z", "UTC", "GMT", 3},
    {"run_zzz", 1706746029000LL, "zzz", "UTC", "GMT", 3},
    {"run_yy", 1706746029000LL, "yy", "UTC", "24", 2},
    {"run_M", 1706746029000LL, "M", "UTC", "2", 1},
    {"run_d", 1706746029000LL, "d", "UTC", "1", 1},
    {"run_H", 1706746029000LL, "H", "UTC", "0", 1},
    {"run_m", 1706746029000LL, "m", "UTC", "7", 1},
    {"run_s", 1706746029000LL, "s", "UTC", "9", 1},
    {"repeated_year", 1706746029000LL, "yyyyyyyy", "UTC", "00002024", 8},
    {"repeated_month", 1706746029000LL, "MMMM", "UTC", "February", 8},
    {"repeated_minute", 1706746029000LL, "mmmm", "UTC", "0007", 4},
    {"three_runs_mMMm", 1706746029000LL, "mMMm", "UTC", "7027", 4},
    {"two_runs_MMmm", 1706746029000LL, "MMmm", "UTC", "0207", 4},

    // expectation corrected: a C library directive -> the sign and the fields,
    // because "%'x'Y" gives "%x2024", recorded on TradingView: a percent is an
    // ordinary sign and Y is the year of the week.
    {"percent_Y", 1706746029000LL, "%Y", "UTC", "%2024", 5},
    {"percent_m", 1706746029000LL, "%m", "UTC", "%7", 2},
    {"percent_z", 1706746029000LL, "%z", "UTC", "%GMT", 4},
    {"percent_Z", 1706746029000LL, "%Z", "GMT", "%+0000", 6},
    {"percent_s", 1706746029000LL, "%s", "GMT", "%9", 2},
    {"percent_s_utc", 1706746029000LL, "%s", "UTC", "%9", 2},
    {"percent_twice", 1706746029000LL, "%%", "UTC", "%%", 2},
    {"percent_underscore", 1706746029000LL, "%_6Y", "UTC", "%_62024", 7},
    {"percent_digits", 1706746029000LL, "%010Y", "UTC", "%0102024", 8},
    {"percent_EY", 1706746029000LL, "%EY", "UTC", "%Thu2024", 8},
    {"percent_yyyy", 1706746029000LL, "%yyyy", "UTC", "%2024", 5},
    {"percent_MM", 1706746029000LL, "%MM", "UTC", "%02", 3},
    {"percent_mm", 1706746029000LL, "%mm", "UTC", "%07", 3},

    // Recorded on TradingView, 23 December 2026.
    {"empty_format", 1706746029000LL, "", "UTC", "", 0},

    // Measured TradingView strings, including their lengths.
    {"tv_measured_quoted_percent", 1706746029000LL, "'%Y'", "UTC", "%Y", 2},
    {"tv_measured_quoted_percent_with_offset", 1706746029000LL, "yyyy '%Y' Z", "UTC",
     "2024 %Y +0000", 13},

    // Engine-generic consequences of literal quoting, not TradingView measurements.
    {"engine_generic_quoted_percent_month", 1706746029000LL, "'%m'", "UTC", "%m", 2},
    {"engine_generic_quoted_percent_pair", 1706746029000LL, "'%%'", "UTC", "%%", 2},
    {"engine_generic_quoted_percent_lone", 1706746029000LL, "'%'", "UTC", "%", 1},
    {"engine_generic_quoted_percent_mixed", 1706746029000LL, "HH '%H' mm", "UTC",
     "00 %H 07", 8},

    // expectation corrected: 26 further years -> one year of 108 digits, because
    // the last 108 letters are one run and so one field, as recorded above.
    {"long_pattern_growth", 1706746029000LL,
     "%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy"
     "%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy"
     "%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy"
     "%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy%yyyy"
     "yyyyyyyy" "yyyyyyyy" "yyyyyyyy" "yyyyyyyy"
     "yyyyyyyy" "yyyyyyyy" "yyyyyyyy" "yyyyyyyy"
     "yyyyyyyy" "yyyyyyyy" "yyyyyyyy" "yyyyyyyy"
     "yyyyyyyy", "UTC",
     "%2024%2024%2024%2024%2024%2024%2024%2024"
     "%2024%2024%2024%2024%2024%2024%2024%2024"
     "%2024%2024%2024%2024%2024%2024%2024%2024"
     "%2024%2024%2024%2024%2024%2024%2024%"
     "00000000" "00000000" "00000000" "00000000"
     "00000000" "00000000" "00000000" "00000000"
     "00000000" "00000000" "00000000" "00000000"
     "00000000" "2024", 264},

    // Eighty groups with a blank after each: 400 output bytes. Without the
    // blanks they are one run.
    {"red_first_growth_past_256", 1706746029000LL,
     "yyyy yyyy yyyy yyyy yyyy yyyy yyyy yyyy "
     "yyyy yyyy yyyy yyyy yyyy yyyy yyyy yyyy "
     "yyyy yyyy yyyy yyyy yyyy yyyy yyyy yyyy "
     "yyyy yyyy yyyy yyyy yyyy yyyy yyyy yyyy "
     "yyyy yyyy yyyy yyyy yyyy yyyy yyyy yyyy "
     "yyyy yyyy yyyy yyyy yyyy yyyy yyyy yyyy "
     "yyyy yyyy yyyy yyyy yyyy yyyy yyyy yyyy "
     "yyyy yyyy yyyy yyyy yyyy yyyy yyyy yyyy "
     "yyyy yyyy yyyy yyyy yyyy yyyy yyyy yyyy "
     "yyyy yyyy yyyy yyyy yyyy yyyy yyyy yyyy ", "UTC",
     "2024 2024 2024 2024 2024 2024 2024 2024 "
     "2024 2024 2024 2024 2024 2024 2024 2024 "
     "2024 2024 2024 2024 2024 2024 2024 2024 "
     "2024 2024 2024 2024 2024 2024 2024 2024 "
     "2024 2024 2024 2024 2024 2024 2024 2024 "
     "2024 2024 2024 2024 2024 2024 2024 2024 "
     "2024 2024 2024 2024 2024 2024 2024 2024 "
     "2024 2024 2024 2024 2024 2024 2024 2024 "
     "2024 2024 2024 2024 2024 2024 2024 2024 "
     "2024 2024 2024 2024 2024 2024 2024 2024 ", 400},

    // Recorded on TradingView, 23 December 2026.
    {"percent_before_quote", 1706746029000LL, "%'x'Y", "UTC", "%x2024", 6},

    // From the documentation of Java's DecimalFormat, which writes the numbers
    // there: at most 309 digits. This is 400 places and then the month.
    {"most_digits", 1706746029000LL,
     "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy"
     "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy"
     "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy"
     "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy"
     "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy"
     "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy"
     "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy"
     "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy"
     "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy"
     "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyMM", "UTC",
     "00000000000000000000000000000000000000000000000000"
     "00000000000000000000000000000000000000000000000000"
     "00000000000000000000000000000000000000000000000000"
     "00000000000000000000000000000000000000000000000000"
     "00000000000000000000000000000000000000000000000000"
     "00000000000000000000000000000000000000000000000000"
     "00000202402", 311},

    // Engine arithmetic, not TradingView truth: the date, the clock and Z show
    // the offset's full effect. The former %z of these rows is Z now.
    {"engine_generic_arithmetic_not_tv_half_hour", 1706746029000LL,
     "yyyy-MM-dd HH:mm:ss Z", "UTC+09:30", "2024-02-01 09:37:09 +0930", 25},
    {"engine_generic_arithmetic_not_tv_negative_fractional_hour", 1706746029000LL,
     "yyyy-MM-dd HH:mm:ss Z", "UTC-03:45", "2024-01-31 20:22:09 -0345", 25},
#if defined(__GLIBC__)
    // glibc POSIX-TZ parsing is unproved on macOS here.
    {"engine_generic_arithmetic_not_tv_offset_seconds", 1706746029000LL,
     "yyyy-MM-dd HH:mm:ss Z", "XST-0:00:30", "2024-02-01 00:07:39 +0000", 25},
#endif
};

constexpr struct {
    const char* name;
    const char* pattern;
} invalid_patterns[] = {
    // Recorded on TradingView (text reading).
    {"unmatched_quote", "'yyyy Z"},
    // Recorded on TradingView (text reading).
    {"unmatched_tail", "yyyy 'T' HH 'tail"},
    // Recorded on TradingView, 23 December 2026.
    {"unknown_letter", "Q"},
    // Recorded on TradingView, 23 December 2026.
    {"letter_without_quotes", "yyyy-MM-ddTHH:mm"},
    // expectation corrected: the C library's texts -> a refusal, because c and O
    // are no pattern letters and such a letter stops the run, as recorded above.
    {"percent_c", "%c"},
    {"percent_Od", "%Od"},
};

bool check_format_time(const FormatTimeCase& test_case) {
    try {
        const std::string actual = pineforge::str_format_time(
            test_case.timestamp_ms, test_case.pattern, test_case.timezone);
        if (actual != test_case.expected || actual.size() != test_case.expected_length) {
            std::fprintf(stderr,
                         "FAIL: %s pattern=\"%s\" timezone=\"%s\" "
                         "got=\"%s\" (length %zu) expected=\"%s\" (length %zu)\n",
                         test_case.name, test_case.pattern, test_case.timezone,
                         actual.c_str(), actual.size(), test_case.expected,
                         test_case.expected_length);
            return false;
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s exception=\"%s\"\n", test_case.name, error.what());
        return false;
    } catch (...) {
        std::fprintf(stderr, "FAIL: %s unknown exception\n", test_case.name);
        return false;
    }
    std::printf("PASS: %s\n", test_case.name);
    return true;
}

} // namespace

int main() {
    const char* const previous_tz = std::getenv("TZ");
    const bool had_previous_tz = previous_tz != nullptr;
    const std::string previous_tz_value = previous_tz == nullptr ? "" : previous_tz;
    if (::setenv("TZ", "America/New_York", 1) != 0) {
        std::fprintf(stderr, "FAIL: cannot set process timezone\n");
        return 1;
    }
    ::tzset();
    int failed = 0;
    for (const auto& test_case : cases) {
        if (!check_format_time(test_case)) {
            ++failed;
        }
    }
    for (const auto& test : invalid_patterns) {
        const auto got = format_failure([&] {
            pineforge::str_format_time(1704067200000LL, test.pattern, "UTC");
        });
        const std::string expected = std::string("Error before the first bar: Invalid `format` "
            "value for the str.format_time() function: `") + test.pattern + "`.";
        if (got != expected) {
            std::fprintf(stderr, "FAIL: %s expected=\"%s\" got=\"%s\"\n",
                         test.name, expected.c_str(), got.c_str());
            ++failed;
        }
    }
    if (had_previous_tz) {
        ::setenv("TZ", previous_tz_value.c_str(), 1);
    } else {
        ::unsetenv("TZ");
    }
    ::tzset();
    std::printf("%zu cases, %d failed\n", sizeof(cases) / sizeof(cases[0])
                + sizeof(invalid_patterns) / sizeof(invalid_patterns[0]), failed);
    return failed == 0 ? 0 : 1;
}
