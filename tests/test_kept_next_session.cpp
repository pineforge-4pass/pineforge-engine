#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A file can cut its days at a midnight, so a short one, such as a Sunday's evening, counts with the session that opens
// behind its stamp. Every row of a request asks for that session. By the hours the answer is the same each week, so it
// is kept for the same time of another week, unless a clock change lies near. A list of all trading days can have
// another answer, and that one isn't kept: the next question can come with other days, or with none.
//
// So each answer that can be a kept one is held here against the same question asked anew. There is one place for each
// half of a day in the week. Asked in the order of time, it has the answer of half an hour before, which fits no other
// time. Asked week by week for the same time of the week, it has that of the week before, or the one that the same
// stamp got with the list just before.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Days = internal::TradingCalendarScope;

constexpr Stamp half_hour = 1'800'000, day_ms = 86'400'000;
constexpr Stamp first = native_calendar::native_civil_days(2029, 1, 1) * day_ms;  // a Monday
constexpr std::size_t week = 336;                                                  // in half hours
constexpr Stamp at(std::size_t place) { return first + static_cast<Stamp>(place) * half_hour; }

// Every day that trades by the hours, but for each 23rd. So each weekday is left out now and then.
SessionDates list_of(const std::string& zone, const std::string& hours, Stamp until) {
    SessionDates list;
    std::size_t traded = 0;
    for (auto day = Days::usual_day(first - 7 * day_ms, zone, hours); day && day->from < until + 7 * day_ms;
         day = Days::usual_day(day->until, zone, hours))
        if (day->trades && ++traded % 23) list.emplace_back(day->from, day->close);
    return list;
}

bool check(const std::string& zone, const std::string& hours, std::size_t weeks) {
    const auto count = weeks * week;
    const auto list = list_of(zone, hours, at(count));
    const auto ask = [&](std::size_t place, bool listed) {
        return internal::TradingPeriod::with_next_session(at(place), at(place), zone, hours, listed ? &list : nullptr);
    };
    std::vector<Stamp> anew[2];
    for (const bool listed : {false, true})
        for (std::size_t place = 0; place < count; ++place) anew[listed].push_back(ask(place, listed));
    for (std::size_t time = 0; time < week; ++time)
        for (auto place = time; place < count; place += week)
            for (const bool listed : {true, false}) {
                const auto kept = ask(place, listed);
                if (kept == anew[listed][place]) continue;
                std::cerr << "FAIL [" << hours << " in " << zone << (listed ? ", with a list" : "") << "] stamp "
                          << at(place) << ": expected the session at " << anew[listed][place] << ", got " << kept
                          << '\n';
                return false;
            }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* const hours : {"24x7", "1700-1700", "1800-1700", "1500-0500,0845-1345:23456", "0930-1600"}) {
        // Two years have four clock changes in either zone. Without any, a quarter shows each time of the week as well.
        for (const char* const zone : {"America/Chicago", "Europe/London"}) ok &= check(zone, hours, 104);
        for (const char* const zone : {"UTC", "Etc/GMT-8"}) ok &= check(zone, hours, 13);
    }
    return ok ? 0 : 1;
}
