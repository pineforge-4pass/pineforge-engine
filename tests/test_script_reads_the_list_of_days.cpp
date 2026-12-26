#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/trading_day.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// What a script reads of a trading day comes from the list of trading days (src/trading_day.hpp): so does what the run
// is told of a date with hours of its own, and of a day off that counts for it. Here the list is lent, and its days are
// such as no text of hours gives, so an answer that is worked out anywhere else shows. Wednesday and Thursday are off,
// and what trades on the Wednesday's evening counts for Friday.
//
// Made-up hours and dates.

namespace {
using namespace pineforge;
using internal::TradingDay;
using Stamp = std::int64_t;
using Scope = internal::TradingCalendarScope;

const std::string zone = "Asia/Dubai";  // four hours ahead of UTC all year
constexpr Stamp before_may = native_calendar::native_civil_days(2032, 4, 30);

constexpr Stamp date(int day) { return before_may + day; }
// A clock on a day of May 2032. The 3rd is a Monday.
constexpr Stamp at(int day, int clock) {
    return (date(day) * 1440 + clock / 100 * 60 + clock % 100 - 240) * 60'000;
}

struct Piece {
    int day, from, to;
};
TradingDay made(int day, const std::vector<Piece>& pieces, TradingDay::By by = TradingDay::By::file) {
    TradingDay all;
    all.date = date(day);
    for (const auto& [on, from, to] : pieces)
        all.parts.push_back({at(on, from), at(on, to), at(on, to), at(on, from), TradingDay::Part::Begins::anew});
    all.opens = all.parts.front().from;
    all.closes = all.parts.back().to;
    all.by = by;
    return all;
}
const std::vector<TradingDay> days{made(3, {{3, 713, 1130}, {3, 1305, 1947}}), made(4, {{4, 1101, 2331}}),
                                   made(7, {{5, 2105, 2359}, {7, 900, 1111}}, TradingDay::By::own_hours),
                                   made(10, {{10, 33, 2359}}), made(11, {{11, 815, 1420}})};

class Lent final : public internal::TradingDaySource {
public:
    std::optional<TradingDay> at(Stamp ms) const override {
        return last([ms](const TradingDay& day) { return day.opens <= ms; });
    }
    std::optional<TradingDay> of(Stamp date) const override {
        return last([date](const TradingDay& day) { return day.date == date; });
    }
    std::optional<TradingDay> behind(Stamp date) const override {
        for (const auto& day : days)
            if (day.date > date) return day;
        return std::nullopt;
    }
    std::optional<TradingDay> before(Stamp date) const override {
        return last([date](const TradingDay& day) { return day.date < date; });
    }
    int number(const TradingDay& day) const override { return static_cast<int>(day.date - before_may); }

private:
    template <class Is>
    static std::optional<TradingDay> last(const Is& is) {
        std::optional<TradingDay> found;
        for (const auto& day : days)
            if (is(day)) found = day;
        return found;
    }
};

bool ok = true;
void hold(const std::string& hours, Stamp ms, const char* what, Stamp got, Stamp want) {
    if (got == want) return;
    ok = false;
    std::cerr << "FAIL [" << hours << "] at " << ms << ", " << what << ": expected " << want << ", got " << got << '\n';
}

void reads_the_list(const std::string& hours) {
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = hours;
    symbol.session_kind = "extended";  // each bar of the chart counts, whatever the text says
    symbol.session_holidays = {20320505, 20320506};
    symbol.session_corrections = {{20320507, "0900-1000"}};
    const Scope scope(nullptr, nullptr, &symbol);
    const Lent list;
    const internal::TradingDayScope lends(list, zone, hours);
    // The run is told of the days off and of Friday's hours.
    const auto& friday = days[2];
    for (const auto& part : friday.parts)
        for (const Stamp ms : {part.from, part.to - 1}) {
            const auto told = Scope::corrected_day(ms, zone, hours);
            hold(hours, ms, "the date that the run is told", told ? told->date : 0, friday.date);
            hold(hours, ms, "the opening that the run is told", told ? told->bounds.open : 0, friday.opens);
            hold(hours, ms, "the close that the run is told", told ? told->bounds.close : 0, friday.closes);
        }
}

// A script that asks for the opening of three days, with hours of its own for Saturday, the 8th.
class Script final : public source::PineStrategyHost {
public:
    std::vector<Stamp> opened;

    explicit Script(const std::string& hours) {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        ok &= add_session_correction(20320508, "1500-0500,0845-1345");
    }

private:
    void on_source_bar(const Bar& bar) override {
        opened.push_back(pine_time(bar.timestamp, "3D", "", "", script_tf_, syminfo_.timezone, syminfo_.session));
    }
};

// The same hours in one entry and by weekday say the same of a Saturday that has hours of its own: from Friday's
// evening on it is that date, and Monday opens on its evening.
void reads_both_spellings_alike() {
    const std::string one = "1500-0500,0845-1345:23456",
                      by_weekday = "1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2";
    const auto asked = [](const std::string& hours, Stamp ms) {
        SymInfo symbol;
        symbol.timezone = zone;
        symbol.session = hours;
        symbol.session_corrections = {{20320508, "1500-0500,0845-1345"}};
        const Scope scope(nullptr, nullptr, &symbol);
        const auto told = Scope::corrected_day(ms, zone, hours);
        const auto monday = Scope::behind_own_dates(ms, at(7, 1500), zone, hours, date(10));
        return told ? std::vector<Stamp>{told->date, told->bounds.open, told->bounds.close, told->carried, monday}
                    : std::vector<Stamp>{0, 0, 0, 0, monday};
    };
    const char* const what[]{"the date that the run is told", "its opening", "its close", "whether it is carried",
                             "the opening of Monday"};
    for (Stamp ms = at(6, 0); ms < at(12, 0); ms += 30 * 60'000) {
        const auto want = asked(one, ms), got = asked(by_weekday, ms);
        for (std::size_t place = 0; place < want.size(); ++place)
            hold(by_weekday, ms, what[place], got[place], want[place]);
    }
    // So it counts once in bars of three days. This one ends such a bar, and Monday begins the next one.
    std::vector<Bar> bars;
    std::vector<bool> by_day;
    const auto trade = [&bars, &by_day](int day, int from, int until, bool in_the_day) {
        for (Stamp ms = at(day, from); ms < at(day, until); ms += 60 * 60'000) {
            bars.push_back({1, 1, 1, 1, 1, ms});
            by_day.push_back(in_the_day);
        }
    };
    int evening = 0;  // the last date of April
    for (const int day : {3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14}) {
        trade(evening, 1500, 2900, false);
        trade(day, 845, 1345, true);
        evening = day;
    }
    Script in_one(one), in_several(by_weekday);
    for (auto* const script : {&in_one, &in_several}) {
        script->run(bars.data(), static_cast<int>(bars.size()), "60", "60");
        if (script->opened.size() == bars.size()) continue;
        ok = false;
        std::cerr << "FAIL a run of " << bars.size() << " bars gave " << script->opened.size() << ": "
                  << script->last_error() << '\n';
        return;
    }
    for (std::size_t bar = 0; bar < bars.size(); ++bar)
        if (by_day[bar])
            hold(by_weekday, bars[bar].timestamp, "time(\"3D\")", in_several.opened[bar], in_one.opened[bar]);
}

// A Monday that trades on its weekend, too. If the Saturday has hours of its own it opens on the Sunday, and in the
// evening behind the Saturday nobody trades.
void opens_on_the_sunday_behind_a_saturday() {
    const std::string hours = "0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2";
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = hours;
    symbol.session_corrections = {{20320508, "1000-1800"}};
    const Scope scope(nullptr, nullptr, &symbol);
    const auto opens = Scope::behind_own_dates(at(10, 900), at(8, 1000), zone, hours, date(10));
    hold(hours, at(10, 900), "the opening of Monday", opens, at(9, 1000));
    // A daily bar on file can carry its date alone, as at midnight in UTC.
    hold(hours, at(10, 400), "the opening of Monday's bar on file",
         session_period_open_ms(at(10, 400), zone, hours, CalendarPeriod::DAY), at(9, 1000));
}
}  // namespace

int main() {
    // Within one date, over a night, a night apart from the day, and hours by weekday.
    for (const char* hours : {"0930-1600:23456", "1700-1600:23456", "1500-0500,0845-1345:23456",
                              "0800-2100:3456|1100F2-1700F2,0800-2100:2"})
        reads_the_list(hours);
    reads_both_spellings_alike();
    opens_on_the_sunday_behind_a_saturday();
    return ok ? 0 : 1;
}
