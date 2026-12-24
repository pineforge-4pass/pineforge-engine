#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Two weeks open with the first of them, and so do two months. So on a bar of the first week time("2W") is time("W"),
// and on one of the first month time("2M") is time("M").
//
// The exchange's daily file (strategy_set_native_security_feed) can have no bar of a Monday, although nobody has told
// the run of a day off, and it can end on the Tuesday behind it. The chart's own bars show the days behind the file. A
// late bar behind the close of the last day of both lies in none of them. The hours alone tell its week and its month
// then, and both open on that Monday. time("2W") and time("2M") named the Tuesday there.
//
// Monday, 2 March 2026, begins two weeks and two months. The prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp day_zero = native_calendar::native_civil_days(2026, 2, 16);  // a Monday, which begins two weeks as well
constexpr Stamp at(int day, int minutes) { return ((day_zero + day) * 1440 + minutes) * minute; }
constexpr int day_off = 14, last_on_file = 15;         // the 2nd and the 3rd of March
constexpr int opens = 570, closes = 960;               // the hours, 0930-1600
constexpr int early = 240, late = 1200, length = 30;   // the rows go on around them

struct Read {
    int day, minutes;
    Stamp week, weeks, month, months;
};

struct Script final : source::PineStrategyHost {
    std::vector<Read> reads;
    void on_source_bar(const Bar& bar) override {
        const auto open = [&](const char* unit) {
            return pine_time(bar.timestamp, unit, "", "", script_tf_, syminfo_.timezone, syminfo_.session);
        };
        const auto minutes = bar.timestamp / minute - day_zero * 1440;
        reads.push_back({static_cast<int>(minutes / 1440), static_cast<int>(minutes % 1440), open("W"), open("2W"),
                         open("M"), open("2M")});
    }
};

std::string told(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto minutes = ms / minute - day_zero * 1440;
    return "day " + std::to_string(minutes / 1440) + ", minute " + std::to_string(minutes % 1440);
}

// `later`: the number of dates that the chart has behind the file, up to the Friday of that week.
bool check(int later) {
    std::vector<Bar> rows, official;
    std::size_t expected = 0;
    for (int day = 0, behind = 0; behind <= later; ++day) {
        if (day % 7 > 4 || day == day_off) continue;
        if (day >= last_on_file) ++behind;
        const double price = 100 + static_cast<double>(day);
        for (int minutes = early; minutes < late; minutes += length, ++expected)
            rows.push_back({price, price, price, price, 1, at(day, minutes)});
        if (day <= last_on_file) official.push_back({price, price, price, price, 1, at(day, opens)});
    }
    Script script;
    script.set_syminfo_type("stock");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0930-1600");
    const bool taken = script.set_native_security_feed("1D", official.data(), static_cast<int>(official.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "30", "30");
    const std::string name = "the chart ends " + std::to_string(later) + " dates behind the file";
    if (!taken || !script.last_error().empty() || script.reads.size() != expected) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << expected << " bars without an error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    std::string first;
    const auto compare = [&](const Read& read, const char* what, Stamp want, Stamp got) {
        if (want != got && !wrong++)
            first = "day " + std::to_string(read.day) + ", minute " + std::to_string(read.minutes) + ", " + what
                + ": expected " + told(want) + ", got " + told(got);
    };
    for (const Read& read : script.reads) {
        if (read.minutes < opens) continue;  // the day before can still last
        const bool in_march = read.day >= day_off;
        if (read.day == last_on_file + later && read.minutes >= closes) {
            compare(read, "time(\"W\")", at(day_off, opens), read.week);
            compare(read, "time(\"M\")", at(day_off, opens), read.month);
        }
        if (in_march || read.day < 7) compare(read, "time(\"2W\")", read.week, read.weeks);
        if (in_march) compare(read, "time(\"2M\")", read.month, read.months);
    }
    if (wrong) std::cerr << "FAIL [" << name << "] " << wrong << " values, the first one on " << first << '\n';
    return !wrong;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int later : {0, 2}) ok = check(later) && ok;
    return ok ? 0 : 1;
}
