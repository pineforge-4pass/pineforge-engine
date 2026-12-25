#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A stream takes daily bars that are stamped at midnight. With hours such as 1500-0500,0845-1345 Friday's
// night still trades at Saturday's midnight. That night belongs to Monday, so no bar is missing when
// Monday's comes behind Friday's. Midnight in UTC can lie in the evening of the day before, as in New York
// in winter beside 0400-2000: Saturday's is 19:00 on Friday. Each stamp speaks of its own date all the same,
// so no bar is missing there either. A trading day that is really missing is still "an in-session gap", and
// a day off that the run lists is none. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int day) { return native_calendar::native_civil_days(2030, 6, day); }
constexpr int first = 3, last = 21;  // of June: a Monday, a Friday
constexpr int none = 0;

struct Script final : source::PineStrategyHost {
    int bars = 0;
    void on_source_bar(const Bar&) override { ++bars; }
};

struct Market {
    const char *hours, *zone;
    int midnight;  // of the date by the stamps, in hours of UTC
    Stamp stamp(int day) const { return (on(day) * 24 + midnight) * 3'600'000; }
};
// The first three trade at each of these midnights.
constexpr Market markets[]{{"1500-0500,0845-1345:23456", "Etc/GMT-8", -8},
                           {"2100-0230,0900-1500:23456", "Etc/GMT-8", -8},
                           {"0400-2000", "Etc/GMT+5", 0},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -8},
                           {"0900-1500:23456", "Etc/GMT-8", -8}};
constexpr std::size_t trading_then = 3;

// The bar of June `missing` doesn't come. With `listed` the run knows that day as a day off.
bool check(const Market& market, int missing, bool listed) {
    std::vector<Bar> rows;
    int refused = none;  // the first bar behind a day that is missing
    for (int day = first; day <= last; ++day) {
        if ((on(day) + 3) % 7 >= 5 || day == missing) continue;
        if (missing != none && !listed && refused == none && day > missing) refused = day;
        const double price = 100 + day;
        rows.push_back({price, price, price, price, 1, market.stamp(day)});
    }
    Script script;
    script.set_syminfo_timezone(market.zone);
    script.set_syminfo_session(market.hours);
    const std::string name = std::string(market.hours) + (missing == none ? std::string(", every day")
        : (listed ? ", listed as a day off: " : ", missing: ") + std::to_string(missing) + " June");
    if ((listed && !script.add_session_holiday(20300600 + missing))
        || !script.stream_begin(rows.data(), 3, "1D", "1D")) {
        std::cerr << "NOT COMPARED " << name << ": expected a stream, got '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t taken = 3;
    while (taken < rows.size() && script.stream_push_bar(rows[taken])) ++taken;
    const auto stamp_of = [&](std::size_t row) { return row < rows.size() ? rows[row].timestamp : 0; };
    const Stamp want = refused == none ? 0 : market.stamp(refused), got = stamp_of(taken);
    const std::string error = script.last_error();
    if (got == want && (error.find("in-session gap") != std::string::npos) == (refused != none)
        && script.bars == static_cast<int>(taken)) return true;
    std::cerr << "FAIL " << name << ": expected the first refused bar at " << want << " (0: none), got " << got
              << " behind " << script.bars << " bars, '" << error << "'\n";
    return false;
}
}  // namespace

int main() {
    constexpr int monday = 10, wednesday = 12, friday = 14;
    bool ok = true;
    for (const Market& market : markets) {
        ok &= check(market, none, false);
        for (const int day : {monday, friday}) ok &= check(market, day, true);
    }
    // Where the market trades at midnight a missing day shows.
    for (std::size_t i = 0; i < trading_then; ++i)
        for (const int day : {monday, wednesday, friday}) ok &= check(markets[i], day, false);
    return ok ? 0 : 1;
}
