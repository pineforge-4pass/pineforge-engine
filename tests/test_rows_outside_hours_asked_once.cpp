#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/timezone.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <utility>
#include <vector>

// A chart of days, weeks or months that the run joins from shorter bars leaves out the rows outside the
// hours (internal::rows_in_hours). One question tells a whole window of the hours, and one the pause
// behind it, also beside a list of all trading days. So rows of one minute need no more questions than
// rows of five.
//
// The rows go round the clock over two weekends. The chart "goes by the clock on every date"
// (docs/pages/mtf.md), so a weekend has the usual hours, too. The list opens one day earlier than the
// hours and closes one later, and there it comes first. It closes another one earlier, and the rows up to
// the usual close stay. Where the hours have several entries, each date that one of them names has the
// hours of that one. The dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Days = std::vector<std::pair<Stamp, Stamp>>;
using Scope = tz_util::ZoneRestoreScope;

constexpr Stamp minute = 60'000;
constexpr Stamp monday = 1'901'232'000'000;  // 1 April 2030, 00:00 UTC
constexpr int dates = 14;

struct Market {
    const char* hours;
    int opens, closes, on_fridays;  // in minutes from the midnight of a trading date, the last one a close, too
    bool several = false;           // it has more than one entry
};

Days days_of(const Market& market) {
    Days days;
    for (int date = 0; date < dates; ++date) {
        if (date % 7 > 4) continue;
        const int from = market.opens - (date == 2 ? 30 : 0);
        const int until = market.closes + (date == 3 ? 20 : date == 8 ? -120 : 0);
        days.emplace_back(monday + (date * 1440 + from) * minute, monday + (date * 1440 + until) * minute);
    }
    return days;
}

bool counts(const Market& market, const Days& listed, int time) {
    const Stamp at = monday + time * minute;
    if (std::any_of(listed.begin(), listed.end(),
                    [at](const auto& day) { return day.first <= at && at < day.second; })) return true;
    // A night can lie on the evening before its date.
    for (const int date : {time / 1440, time / 1440 + 1}) {
        const int closes = date % 7 == 4 ? market.on_fridays : market.closes;
        if (date * 1440 + market.opens <= time && time < date * 1440 + closes) return true;
    }
    return false;
}

struct Played {
    std::vector<Stamp> kept, expected;
    std::uint64_t asked = 0;  // searches through the list of days, and calendars looked up
};
Played play(const Market& market, const Days& listed, int width) {
    const Scope scope;  // as in a run
    Played played;
    std::vector<Bar> rows;
    for (int time = 0; time < dates * 1440; time += width) {
        rows.push_back({100, 100, 100, 100, 1, monday + time * minute});
        if (counts(market, listed, time)) played.expected.push_back(rows.back().timestamp);
    }
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = market.hours;
    const SessionDates days(listed);
    const auto hours = native_calendar::parse_session(market.hours, "UTC", native_calendar::as_written);
    if (!hours) return played;
    const auto before = Scope::days_searched_for_test + Scope::calendar_lookups_for_test;
    const auto stay = internal::rows_in_hours(rows.data(), rows.size(), width * 60, symbol, days, *hours,
                                              /*closing_prints=*/false);
    played.asked = Scope::days_searched_for_test + Scope::calendar_lookups_for_test - before;
    if (stay) {
        std::vector<Bar> kept(stay->count);
        stay->copy(rows.data(), kept.data());
        for (const Bar& bar : kept) played.kept.push_back(bar.timestamp);
    }
    return played;
}
}  // namespace

int main() {
    const Market markets[]{{"0930-1600", 570, 960, 960},
                           {"1700-1600:23456", -420, 960, 960},
                           {"0930-1600:2345|0930-1300:6", 570, 960, 780, true}};
    bool ok = true;
    for (const Market& market : markets)
        for (const bool listed : {false, true}) {
            if (listed && market.several) continue;
            const Days days = listed ? days_of(market) : Days{};
            const char* const beside = listed ? " beside a list" : "";
            const auto five = play(market, days, 5), one = play(market, days, 1);
            for (const Played* played : {&five, &one}) {
                if (played->kept == played->expected) continue;
                const auto differs = std::mismatch(played->kept.begin(), played->kept.end(),
                                                   played->expected.begin(), played->expected.end());
                const auto minutes = [&](const auto& at, const auto& end) {
                    return at == end ? -1 : (*at - monday) / minute;
                };
                std::cerr << "FAIL " << market.hours << beside << ", rows of " << (played == &five ? 5 : 1)
                          << ": expected " << played->expected.size() << " rows, got " << played->kept.size()
                          << ". The first that differs lies " << minutes(differs.second, played->expected.end())
                          << " minutes behind the first Monday's midnight, got "
                          << minutes(differs.first, played->kept.end()) << '\n';
                ok = false;
            }
            if (market.several || (five.asked > 0 && one.asked <= five.asked)) continue;
            std::cerr << "FAIL " << market.hours << beside << ": " << five.asked
                      << " questions for rows of five minutes, expected no more for rows of one, got " << one.asked
                      << '\n';
            ok = false;
        }
    return ok ? 0 : 1;
}
