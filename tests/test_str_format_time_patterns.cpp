#include <pineforge/str_utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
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
    // 2024-02-01 00:07:09 UTC and 2024-07-01 00:07:09 UTC.
    {"full_utc_winter", 1706746029000LL, "yyyy-MM-dd'T'HH:mm:ssZ", "UTC",
     "2024-02-01T00:07:09+0000", 24},
    {"full_utc_summer", 1719792429000LL, "yyyy-MM-dd'T'HH:mm:ssZ", "UTC",
     "2024-07-01T00:07:09+0000", 24},
    {"full_gmt_plus_three_winter", 1706746029000LL, "yyyy-MM-dd'T'HH:mm:ssZ", "GMT+3",
     "2024-02-01T03:07:09+0300", 24},
    {"full_gmt_plus_three_summer", 1719792429000LL, "yyyy-MM-dd'T'HH:mm:ssZ", "GMT+3",
     "2024-07-01T03:07:09+0300", 24},
    {"full_utc_minus_five_thirty_winter", 1706746029000LL, "yyyy-MM-dd'T'HH:mm:ssZ",
     "UTC-05:30", "2024-01-31T18:37:09-0530", 24},
    {"full_utc_minus_five_thirty_summer", 1719792429000LL, "yyyy-MM-dd'T'HH:mm:ssZ",
     "UTC-05:30", "2024-06-30T18:37:09-0530", 24},
    {"full_new_york_winter", 1706746029000LL, "yyyy-MM-dd'T'HH:mm:ssZ",
     "America/New_York", "2024-01-31T19:07:09-0500", 24},
    {"full_new_york_summer", 1719792429000LL, "yyyy-MM-dd'T'HH:mm:ssZ",
     "America/New_York", "2024-06-30T20:07:09-0400", 24},

    {"offset_utc_winter", 1706746029000LL, "Z", "UTC", "+0000", 5},
    {"offset_utc_summer", 1719792429000LL, "Z", "UTC", "+0000", 5},
    {"offset_gmt_plus_three_winter", 1706746029000LL, "Z", "GMT+3", "+0300", 5},
    {"offset_gmt_plus_three_summer", 1719792429000LL, "Z", "GMT+3", "+0300", 5},
    {"offset_utc_minus_five_thirty_winter", 1706746029000LL, "Z", "UTC-05:30",
     "-0530", 5},
    {"offset_utc_minus_five_thirty_summer", 1719792429000LL, "Z", "UTC-05:30",
     "-0530", 5},
    {"offset_new_york_winter", 1706746029000LL, "Z", "America/New_York", "-0500", 5},
    {"offset_new_york_summer", 1719792429000LL, "Z", "America/New_York", "-0400", 5},

    {"quoted_date_tokens_utc_winter", 1706746029000LL,
     "yyyy 'yyyy' MM 'MM' dd 'dd' 'T' HH:mm:ss Z", "UTC",
     "2024 yyyy 02 MM 01 dd T 00:07:09 +0000", 38},
    {"doubled_apostrophe_utc_winter", 1706746029000LL, "HH 'o''clock' mm", "UTC",
     "00 o'clock 07", 13},
};

constexpr struct {
    long long ms;
    const char* zone;
} moments[] = {
    {981173106007LL, "UTC"},               // 2001-02-03 04:05:06.007
    {1735592889045LL, "America/New_York"}, // 2024-12-30 16:08:09.045
    {1688149800000LL, "Asia/Kolkata"},     // 2023-07-01 00:00
    {1625416240500LL, "America/New_York"}, // 2021-07-04 12:30:40.500
    {-1LL, "UTC"},                         // 1969-12-31 23:59:59.999
    {1262332800000LL, "GMT+3"},            // 2010-01-01 11:00
};

// Recorded on TradingView, 23 December 2026. A row is the letter, the number
// of the moment and what one place, two places and so on give.
constexpr const char* recorded_letters[] = {
    "y1|2001|01|2001|2001|02001|",
    "y2|2024|24|2024|2024|02024|",
    "y3|2023|23|2023|2023|02023|",
    "y4|2021|21|2021|2021|02021|",
    "y5|1969|69|1969|1969|01969|",
    "y6|2010|10|2010|2010|02010|",
    "Y1|2001|01|2001|2001|02001|",
    "Y2|2025|25|2025|2025|02025|",
    "Y3|2023|23|2023|2023|02023|",
    "Y4|2021|21|2021|2021|02021|",
    "Y5|1970|70|1970|1970|01970|",
    "Y6|2010|10|2010|2010|02010|",
    "G1|AD|AD|AD|AD|AD|",
    "G2|AD|AD|AD|AD|AD|",
    "G3|AD|AD|AD|AD|AD|",
    "G4|AD|AD|AD|AD|AD|",
    "G5|AD|AD|AD|AD|AD|",
    "G6|AD|AD|AD|AD|AD|",
    "M1|2|02|Feb|February|February|",
    "M2|12|12|Dec|December|December|",
    "M3|7|07|Jul|July|July|",
    "M4|7|07|Jul|July|July|",
    "M5|12|12|Dec|December|December|",
    "M6|1|01|Jan|January|January|",
    "L1|2|02|Feb|February|February|",
    "L2|12|12|Dec|December|December|",
    "L3|7|07|Jul|July|July|",
    "L4|7|07|Jul|July|July|",
    "L5|12|12|Dec|December|December|",
    "L6|1|01|Jan|January|January|",
    "w1|5|05|005|0005|00005|",
    "w2|1|01|001|0001|00001|",
    "w3|26|26|026|0026|00026|",
    "w4|28|28|028|0028|00028|",
    "w5|1|01|001|0001|00001|",
    "w6|1|01|001|0001|00001|",
    "W1|1|01|001|0001|00001|",
    "W2|5|05|005|0005|00005|",
    "W3|1|01|001|0001|00001|",
    "W4|2|02|002|0002|00002|",
    "W5|5|05|005|0005|00005|",
    "W6|1|01|001|0001|00001|",
    "D1|34|34|034|0034|00034|",
    "D2|365|365|365|0365|00365|",
    "D3|182|182|182|0182|00182|",
    "D4|185|185|185|0185|00185|",
    "D5|365|365|365|0365|00365|",
    "D6|1|01|001|0001|00001|",
    "d1|3|03|003|0003|00003|",
    "d2|30|30|030|0030|00030|",
    "d3|1|01|001|0001|00001|",
    "d4|4|04|004|0004|00004|",
    "d5|31|31|031|0031|00031|",
    "d6|1|01|001|0001|00001|",
    "F1|1|01|001|0001|00001|",
    "F2|5|05|005|0005|00005|",
    "F3|1|01|001|0001|00001|",
    "F4|1|01|001|0001|00001|",
    "F5|5|05|005|0005|00005|",
    "F6|1|01|001|0001|00001|",
    "E1|Sat|Sat|Sat|Saturday|Saturday|",
    "E2|Mon|Mon|Mon|Monday|Monday|",
    "E3|Sat|Sat|Sat|Saturday|Saturday|",
    "E4|Sun|Sun|Sun|Sunday|Sunday|",
    "E5|Wed|Wed|Wed|Wednesday|Wednesday|",
    "E6|Fri|Fri|Fri|Friday|Friday|",
    "u1|6|06|006|0006|00006|",
    "u2|1|01|001|0001|00001|",
    "u3|6|06|006|0006|00006|",
    "u4|7|07|007|0007|00007|",
    "u5|3|03|003|0003|00003|",
    "u6|5|05|005|0005|00005|",
    "a1|AM|AM|AM|AM|AM|",
    "a2|PM|PM|PM|PM|PM|",
    "a3|AM|AM|AM|AM|AM|",
    "a4|PM|PM|PM|PM|PM|",
    "a5|PM|PM|PM|PM|PM|",
    "a6|AM|AM|AM|AM|AM|",
    "H1|4|04|004|0004|00004|",
    "H2|16|16|016|0016|00016|",
    "H3|0|00|000|0000|00000|",
    "H4|12|12|012|0012|00012|",
    "H5|23|23|023|0023|00023|",
    "H6|11|11|011|0011|00011|",
    "k1|4|04|004|0004|00004|",
    "k2|16|16|016|0016|00016|",
    "k3|24|24|024|0024|00024|",
    "k4|12|12|012|0012|00012|",
    "k5|23|23|023|0023|00023|",
    "k6|11|11|011|0011|00011|",
    "K1|4|04|004|0004|00004|",
    "K2|4|04|004|0004|00004|",
    "K3|0|00|000|0000|00000|",
    "K4|0|00|000|0000|00000|",
    "K5|11|11|011|0011|00011|",
    "K6|11|11|011|0011|00011|",
    "h1|4|04|004|0004|00004|",
    "h2|4|04|004|0004|00004|",
    "h3|12|12|012|0012|00012|",
    "h4|12|12|012|0012|00012|",
    "h5|11|11|011|0011|00011|",
    "h6|11|11|011|0011|00011|",
    "m1|5|05|005|0005|00005|",
    "m2|8|08|008|0008|00008|",
    "m3|0|00|000|0000|00000|",
    "m4|30|30|030|0030|00030|",
    "m5|59|59|059|0059|00059|",
    "m6|0|00|000|0000|00000|",
    "s1|6|06|006|0006|00006|",
    "s2|9|09|009|0009|00009|",
    "s3|0|00|000|0000|00000|",
    "s4|40|40|040|0040|00040|",
    "s5|59|59|059|0059|00059|",
    "s6|0|00|000|0000|00000|",
    "S1|7|07|007|0007|00007|",
    "S2|45|45|045|0045|00045|",
    "S3|0|00|000|0000|00000|",
    "S4|500|500|500|0500|00500|",
    "S5|999|999|999|0999|00999|",
    "S6|0|00|000|0000|00000|",
    "z1|GMT|GMT|GMT|Greenwich Mean Time|Greenwich Mean Time|",
    "z2|EST|EST|EST|Eastern Standard Time|Eastern Standard Time|",
    "z3|IST|IST|IST|India Standard Time|India Standard Time|",
    "z4|EDT|EDT|EDT|Eastern Daylight Time|Eastern Daylight Time|",
    "z5|GMT|GMT|GMT|Greenwich Mean Time|Greenwich Mean Time|",
    "z6|GMT+03:00|GMT+03:00|GMT+03:00|GMT+03:00|GMT+03:00|",
    "Z1|+0000|+0000|+0000|+0000|+0000|",
    "Z2|-0500|-0500|-0500|-0500|-0500|",
    "Z3|+0530|+0530|+0530|+0530|+0530|",
    "Z4|-0400|-0400|-0400|-0400|-0400|",
    "Z5|+0000|+0000|+0000|+0000|+0000|",
    "Z6|+0300|+0300|+0300|+0300|+0300|",
    "X1|Z|Z|Z|",
    "X2|-05|-0500|-05:00|",
    "X3|+05|+0530|+05:30|",
    "X4|-04|-0400|-04:00|",
    "X5|Z|Z|Z|",
    "X6|+03|+0300|+03:00|",
};

// Recorded on TradingView, 23 December 2026: whole patterns at the same moments.
constexpr struct {
    const char* pattern;
    const char* texts[6];
} recorded_patterns[] = {
    {"h:mm a", {"4:05 AM", "4:08 PM", "12:00 AM", "12:30 PM", "11:59 PM", "11:00 AM"}},
    {"EEE, d MMM yyyy HH:mm:ss z",
     {"Sat, 3 Feb 2001 04:05:06 GMT", "Mon, 30 Dec 2024 16:08:09 EST",
      "Sat, 1 Jul 2023 00:00:00 IST", "Sun, 4 Jul 2021 12:30:40 EDT",
      "Wed, 31 Dec 1969 23:59:59 GMT", "Fri, 1 Jan 2010 11:00:00 GMT+03:00"}},
    {"dd/MM/yy", {"03/02/01", "30/12/24", "01/07/23", "04/07/21", "31/12/69", "01/01/10"}},
    {"MMM d", {"Feb 3", "Dec 30", "Jul 1", "Jul 4", "Dec 31", "Jan 1"}},
    {"yyyy-MM-dd'T'HH:mm:ss'Z'",
     {"2001-02-03T04:05:06Z", "2024-12-30T16:08:09Z", "2023-07-01T00:00:00Z",
      "2021-07-04T12:30:40Z", "1969-12-31T23:59:59Z", "2010-01-01T11:00:00Z"}},
    {"'o''clock' HH",
     {"o'clock 04", "o'clock 16", "o'clock 00", "o'clock 12", "o'clock 23", "o'clock 11"}},
    {"''yy", {"'01", "'24", "'23", "'21", "'69", "'10"}},
    {"[HH] #1 100% ~",
     {"[04] #1 100% ~", "[16] #1 100% ~", "[00] #1 100% ~",
      "[12] #1 100% ~", "[23] #1 100% ~", "[11] #1 100% ~"}},
    {"yyyyMMdd", {"20010203", "20241230", "20230701", "20210704", "19691231", "20100101"}},
    {"HHmmss", {"040506", "160809", "000000", "123040", "235959", "110000"}},
    {"EEEE d. MMMM",
     {"Saturday 3. February", "Monday 30. December", "Saturday 1. July",
      "Sunday 4. July", "Wednesday 31. December", "Friday 1. January"}},
    {"YYYY-'W'ww-u",
     {"2001-W05-6", "2025-W01-1", "2023-W26-6", "2021-W28-7", "1970-W01-3", "2010-W01-5"}},
};

// TradingView's str.format_time() with "z|zzzz" in January and July 2024.
constexpr struct {
    const char* zone;
    const char* january;
    const char* july;
} zone_names[] = {
    {"America/Chicago", "CST|Central Standard Time", "CDT|Central Daylight Time"},
    {"America/Santiago", "GMT-03:00|Chile Summer Time", "GMT-04:00|Chile Standard Time"},
    {"Eire", "GMT|Greenwich Mean Time", "IST|Irish Standard Time"},
    {"Africa/Cairo", "EET|Eastern European Standard Time", "EEST|Eastern European Summer Time"},
    {"America/Nuuk", "GMT-02:00|Greenland Standard Time", "GMT-01:00|Greenland Summer Time"},
    {"Africa/Casablanca", "GMT+01:00|Casablanca Daylight Time", "GMT+01:00|Casablanca Daylight Time"},
    {"Antarctica/Troll", "GMT|Greenwich Mean Time", "GMT|Troll Daylight Time"},
    {"Antarctica/DumontDUrville", "GMT+10:00|Dumont d’Urville Time", "GMT+10:00|Dumont d’Urville Time"},
    {"America/Adak", "HAST|Hawaii-Aleutian Standard Time", "HADT|Hawaii-Aleutian Daylight Time"},
    {"Canada/Yukon", "MST|Yukon Time", "MST|Yukon Time"},
    {"Mexico/BajaSur", "MST|Mexican Pacific Standard Time", "MST|Mexican Pacific Standard Time"},
    {"Turkey", "GMT+03:00|Istanbul Standard Time", "GMT+03:00|Istanbul Standard Time"},
    {"US/Eastern", "EST|Eastern Standard Time", "EDT|Eastern Daylight Time"},
    {"Etc/Zulu", "UTC|Coordinated Universal Time", "UTC|Coordinated Universal Time"},
    {"UTC", "GMT|Greenwich Mean Time", "GMT|Greenwich Mean Time"},
    {"GMT+0", "GMT|Greenwich Mean Time", "GMT|Greenwich Mean Time"},
    {"GMT-0", "GMT|Greenwich Mean Time", "GMT|Greenwich Mean Time"},
    {"UTC+0", "GMT|Greenwich Mean Time", "GMT|Greenwich Mean Time"},
    {"UTC-5", "GMT-05:00|GMT-05:00", "GMT-05:00|GMT-05:00"},
    {"UTC+10", "GMT+10:00|GMT+10:00", "GMT+10:00|GMT+10:00"},
    {"GMT-3", "GMT-03:00|GMT-03:00", "GMT-03:00|GMT-03:00"},
    {"GMT+0530", "GMT+05:30|GMT+05:30", "GMT+05:30|GMT+05:30"},
    // An Etc name counts its sign the other way: Etc/GMT-4 is four hours east of Greenwich.
    {"Etc/GMT-4", "GMT+04:00|GMT+04:00", "GMT+04:00|GMT+04:00"},
    {"Etc/GMT+5", "GMT-05:00|GMT-05:00", "GMT-05:00|GMT-05:00"},
    {"CET", "CET|Central European Standard Time", "CEST|Central European Summer Time"},
    {"EET", "EET|Eastern European Standard Time", "EEST|Eastern European Summer Time"},
    {"EST5EDT", "EST|Eastern Standard Time", "EDT|Eastern Daylight Time"},
    {"Zulu", "UTC|Coordinated Universal Time", "UTC|Coordinated Universal Time"},
};

bool same(const std::string& actual, const std::string& expected, const std::string& what) {
    if (actual == expected) return true;
    std::fprintf(stderr, "FAIL: %s got \"%s\", expected \"%s\"\n",
                 what.c_str(), actual.c_str(), expected.c_str());
    return false;
}

int check_recorded() {
    int failed = 0;
    for (const std::string row : recorded_letters) {
        const auto& moment = moments[row[1] - '1'];
        const auto most = static_cast<std::size_t>(std::count(row.begin(), row.end(), '|')) - 1;
        std::string actual = row.substr(0, 3);
        for (std::size_t places = 1; places <= most; ++places)
            actual += pineforge::str_format_time(
                moment.ms, std::string(places, row[0]), moment.zone) + "|";
        failed += !same(actual, row, "letter");
    }
    for (const auto& row : recorded_patterns)
        for (std::size_t i = 0; i < std::size(moments); ++i)
            failed += !same(pineforge::str_format_time(moments[i].ms, row.pattern, moments[i].zone),
                            row.texts[i], row.pattern);
    constexpr auto january = 1705320000000LL; // 2024-01-15 12:00 UTC
    constexpr auto july = 1721044800000LL;    // 2024-07-15 12:00 UTC
    for (const auto& row : zone_names) {
        failed += !same(pineforge::str_format_time(january, "z|zzzz", row.zone),
                        row.january, std::string(row.zone) + " January");
        failed += !same(pineforge::str_format_time(july, "z|zzzz", row.zone),
                        row.july, std::string(row.zone) + " July");
    }
    return failed;
}

bool check_format_time(const FormatTimeCase& test_case) {
    const std::string actual = pineforge::str_format_time(
        test_case.timestamp_ms, test_case.pattern, test_case.timezone);
    const bool text_matches = actual == test_case.expected;
    const bool length_matches = actual.size() == test_case.expected_length;
    if (!text_matches || !length_matches) {
        std::fprintf(stderr,
                     "FAIL: %s timestamp_ms=%lld pattern=\"%s\" timezone=\"%s\"\n"
                     "  got \"%s\" (length %zu), expected \"%s\" (length %zu)\n",
                     test_case.name, static_cast<long long>(test_case.timestamp_ms),
                     test_case.pattern, test_case.timezone, actual.c_str(), actual.size(),
                     test_case.expected, test_case.expected_length);
        return false;
    }
    std::printf("PASS: %s\n", test_case.name);
    return true;
}

} // namespace

int main() {
    int failed = check_recorded();
    for (const auto& test_case : cases) {
        if (!check_format_time(test_case)) {
            ++failed;
        }
    }
    std::printf("%zu cases, %d failed\n", sizeof(cases) / sizeof(cases[0]), failed);
    return failed == 0 ? 0 : 1;
}
