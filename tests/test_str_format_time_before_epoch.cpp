#include <pineforge/str_utils.hpp>

#include <cstdio>
#include <string>

int main() {
    constexpr auto civil = "yyyy-MM-dd HH:mm:ss";
    constexpr long long day = 86'400'000;
    constexpr long long hour = 3'600'000;
    const struct {
        const char* name;
        long long ms;
        const char* pattern;
        const char* zone;
        const char* expected;
    } cases[] = {
        {"last millisecond UTC", -1, civil, "UTC", "1969-12-31 23:59:59"},
        {"previous second UTC", -1500, civil, "UTC", "1969-12-31 23:59:58"},
        {"last millisecond New York", -1, civil, "America/New_York", "1969-12-31 18:59:59"},
        {"previous second New York", -1500, civil, "America/New_York", "1969-12-31 18:59:58"},
        {"whole negative UTC", -1000, civil, "UTC", "1969-12-31 23:59:59"},
        {"whole negative New York", -1000, civil, "America/New_York", "1969-12-31 18:59:59"},
        {"epoch", 0, civil, "UTC", "1970-01-01 00:00:00"},
        {"whole positive UTC", 1000, civil, "UTC", "1970-01-01 00:00:01"},
        {"whole positive New York", 1000, civil, "America/New_York", "1969-12-31 19:00:01"},
        {"positive UTC", 1500, civil, "UTC", "1970-01-01 00:00:01"},
        {"positive New York", 1500, civil, "America/New_York", "1969-12-31 19:00:01"},
        // expectation corrected: "59.SSS EEE ww 365 -1 +0000" -> the fields, because
        // each of these letters is one, recorded on TradingView at this moment.
        {"fields of the last millisecond", -1, "ss.SSS EEE ww DDD Z", "UTC",
         "59.999 Wed 01 365 +0000"},
        // expectation corrected: "7 51 1969-W52" -> weeks that begin on Sunday, the
        // one with 1 January the first of its year, as recorded on TradingView.
        // Sunday, 28 December, begins week 1 of 1970.
        {"week boundary", -3 * day - 1, "u W w Y", "UTC", "7 5 1 1970"},
        // October 26, 1969: New York went from EDT to EST at 06:00 UTC.
        {"offset transition", -67 * day + 6 * hour - 1, "HH:mm:ss Z z", "America/New_York",
         "01:59:59 -0400 EDT"},
        // A day before 15 October 1582 counts by the calendar of that time, in which every
        // fourth year is a leap year (recorded on TradingView). These days are worked out by
        // that rule. 17 May 1200 is the 138th day of a leap year there, and a Wednesday in
        // both calendars.
        {"a day of the old calendar", -281'093 * day, "yyyy-MM-dd EEE D", "UTC",
         "1200-05-17 Wed 138"},
        {"the same in a zone", -281'093 * day - 9 * hour, "yyyy-MM-dd", "Asia/Tokyo", "1200-05-17"},
        {"its leap day in a hundredth year", -244'646 * day, civil, "UTC", "1300-02-29 00:00:00"},
        {"the year before the first", -719'393 * day, "yyyy-MM-dd G", "UTC", "0001-05-17 BC"},
        {"the last day of the old calendar", -141'427 * day - 1, "yyyy-MM-dd EEE", "UTC",
         "1582-10-04 Thu"},
        {"the first day of the new one", -141'427 * day, "yyyy-MM-dd EEE", "UTC", "1582-10-15 Fri"},
    };
    int failures = 0;
    for (const auto& c : cases) {
        const auto got = pineforge::pine_str_format_time(c.ms, c.pattern, c.zone);
        if (got != c.expected) {
            std::printf("FAIL %s: [%s] expected [%s]\n", c.name, got.c_str(), c.expected);
            ++failures;
        } else {
            std::printf("PASS %s\n", c.name);
        }
    }
    return failures != 0;
}
