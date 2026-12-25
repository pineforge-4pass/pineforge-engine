// The instant of a wall-clock minute, by which the calendar finds each opening and each close. It
// is the first one at which the zone's clock shows that minute, or a later one where a clock
// change skips it. libc's clock says it here, asked minute by minute. Every minute within a day of
// each change from 2005 to 2029 is asked for, on the way forward and then on the way back: before
// the change, in the time that it skips or repeats, and behind it.
#include <pineforge/native_calendar.hpp>

#include "../src/timezone.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t day = 24 * 60;

// How far the zone in force is ahead of UTC at a minute of UTC, in minutes.
std::int64_t offset_at(std::int64_t instant) {
    const auto at = static_cast<std::time_t>(instant * 60);
    std::tm local{};
    localtime_r(&at, &local);
    return local.tm_gmtoff / 60;
}

// The answer for each wall-clock minute from `from` to `until`.
std::vector<std::int64_t> first_readings(std::int64_t from, std::int64_t until) {
    std::vector<std::int64_t> instants;
    auto instant = from - 26 * 60; // no zone is so far ahead
    for (auto minute = from; minute <= until; ++minute) {
        while (instant + offset_at(instant) < minute) ++instant;
        instants.push_back(instant * 60000);
    }
    return instants;
}

bool walk(const std::string& zone) {
    const tz_util::ScopedTimezone guard(zone);
    const auto last = native_calendar::native_civil_days(2030, 1, 1) * day;
    int forward = 0, back = 0, compared = 0, wrong = 0;
    for (auto at = native_calendar::native_civil_days(2005, 1, 1) * day; at < last; at += day) {
        const auto before = offset_at(at);
        if (before == offset_at(at + day)) continue;
        auto change = at;
        while (offset_at(change) == before) ++change;
        const auto behind = offset_at(change);
        ++(behind > before ? forward : back);

        const auto from = change + std::min(before, behind) - day;
        const auto until = change + std::max(before, behind) + day;
        const auto expected = first_readings(from, until);
        const auto compare = [&](std::int64_t minute) {
            const auto wanted = expected[static_cast<std::size_t>(minute - from)];
            const auto got = wall_minute_ms(minute, zone);
            ++compared;
            if (got == wanted || ++wrong > 5) return;
            std::cerr << "FAIL: " << zone << ", " << minute - change - before << " minutes from the change at "
                      << change * 60 << ": " << got << ", not " << wanted << '\n';
        };
        for (auto minute = from; minute <= until; ++minute) compare(minute);
        for (auto minute = until; minute >= from; --minute) compare(minute);
    }
    std::cout << zone << ": the clock goes forward " << forward << " times and back " << back << " times, "
              << compared << " minutes, " << wrong << " wrong\n";
    return forward + back > 0 && wrong == 0;
}
} // namespace

int main() {
    bool ok = true;
    // Markets first. Then changes of half an hour and of two hours, offsets with half an hour,
    // four changes in a year, changes for good, and a day that a zone left out.
    for (const char* zone : {"America/New_York", "America/Chicago", "America/Sao_Paulo", "Europe/London",
                             "Europe/Berlin", "Australia/Sydney", "Australia/Lord_Howe", "Antarctica/Troll",
                             "America/St_Johns", "Africa/Casablanca", "Europe/Moscow", "America/Caracas",
                             "Pacific/Apia"})
        ok = walk(zone) && ok;
    return ok ? 0 : 1;
}
