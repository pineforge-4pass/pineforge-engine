#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A search for the next or the last time that trades passes a closed one in a single step
// (TradingCalendarScope::past_closed). Nothing that it leaves out may trade, on any hours and beside any
// list of days, and a weekend may not take more than a few steps. The dates and hours are made up; the
// clocks of New York change on the second Sunday.

namespace {
using namespace pineforge;
using Days = internal::TradingCalendarScope;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 5 * minute;
constexpr Stamp midnight(int day) { return native_calendar::native_civil_days(2031, 3, day) * 1440 * minute; }
constexpr Stamp from = midnight(1), until = midnight(24);

struct Market {
    const char *name, *session, *zone;
};
constexpr Market markets[]{{"a stock", "0930-1600", "America/New_York"},
                           {"a stock with a break", "0930-1130,1300-1500", "Asia/Shanghai"},
                           {"a future", "1800-1700:23456", "America/New_York"},
                           {"a currency", "1700-1700", "America/New_York"},
                           {"every day", "24x7", "UTC"},
                           {"a night apart", "1500-0500,0845-1345", "Asia/Taipei"},
                           {"a night apart, days named", "2100-0230,0900-1500:23456", "Asia/Shanghai"},
                           {"Wednesdays", "0930-1600:4", "UTC"}};
enum Lists { None, DaysOff, OwnHours, AllDays };
constexpr const char* list_names[]{"no list", "days off", "days off and hours of single dates",
                                   "days off and all trading days"};

using Rule = bool (*)(std::int64_t, const std::string&, const std::string&);

// For each instant of the grid whether nothing trades there.
std::vector<char> closed_times(const SymInfo& symbol, Rule rests) {
    std::vector<char> closed;
    for (auto at = from; at < until; at += step)
        closed.push_back(!session_trades_at(symbol.session, symbol.timezone, at)
                         || rests(at, symbol.timezone, symbol.session));
    return closed;
}

// All trading days in this time, each from its first to its last part.
SessionDates all_days(const SymInfo& symbol) {
    const Days scope(nullptr, nullptr, &symbol);
    const auto closed = closed_times(symbol, &Days::rests);
    SessionDates days;
    std::int64_t number = 0;
    Stamp open = 0, close = 0;
    for (std::size_t i = 0; i < closed.size(); ++i) {
        if (closed[i]) continue;
        const auto at = from + static_cast<Stamp>(i) * step;
        const auto own = internal::session_trading_day_index(at, symbol.timezone, symbol.session);
        if (close && own != number) {
            days.emplace_back(open, close);
            open = 0;
        }
        if (!open) open = at;
        number = own;
        close = at + step;
    }
    if (close) days.emplace_back(open, close);
    return days;
}

bool check(const Market& market, Lists lists, Rule rests, const char* rule) {
    SymInfo symbol;
    symbol.timezone = market.zone;
    symbol.session = market.session;
    if (lists != None) symbol.session_holidays = {20310307, 20310312, 20310313};
    SessionDates days;
    if (lists == AllDays) days = all_days(symbol);
    if (lists == OwnHours) symbol.session_corrections = {{20310318, "0930-1300"}, {20310311, "1030-1200,1300-1430"}};
    const Days scope(nullptr, lists == AllDays ? &days : nullptr, &symbol);
    const auto closed = closed_times(symbol, rests);
    const auto count = static_cast<std::int64_t>(closed.size());
    const auto say = [&]() -> std::ostream& {
        return std::cerr << "FAIL " << market.name << " [" << market.session << "], " << list_names[lists] << ", "
                         << rule << ": ";
    };
    bool ok = true;
    for (const std::int64_t way : {1, -1}) {
        // The nearest instant that trades, or the end of the grid, seen from each one.
        std::vector<std::int64_t> trades(closed.size());
        for (std::int64_t i = way > 0 ? count - 1 : 0, next = way > 0 ? count : -1; i >= 0 && i < count; i -= way) {
            if (!closed[static_cast<std::size_t>(i)]) next = i;
            trades[static_cast<std::size_t>(i)] = next;
        }
        for (std::int64_t i = 0; i < count && ok; ++i) {
            if (!closed[static_cast<std::size_t>(i)]) continue;
            const auto at = from + i * step;
            const auto next = Days::past_closed(at, way * step, symbol.timezone, symbol.session);
            const auto passed = (next - at) / step * way;
            const auto room = (trades[static_cast<std::size_t>(i)] - i) * way;
            if (passed >= 1 && passed <= room && (next - at) % step == 0) continue;
            // Behind the grid nothing is known.
            const auto end = trades[static_cast<std::size_t>(i)];
            if (passed > room && (end < 0 || end >= count)) continue;
            say() << "from " << at << (way > 0 ? " ahead" : " back") << " expected at most " << room
                  << " steps of five minutes to the next trading, got " << passed << '\n';
            ok = false;
        }
        // From Friday, the 21st, at noon in UTC to Monday. The other lists can end minutes there.
        if (lists == None || lists == DaysOff) {
            int steps = 0;
            auto at = way > 0 ? midnight(21) + 720 * minute : midnight(24) - step;
            const auto stop = way > 0 ? midnight(24) : midnight(21) + 720 * minute;
            for (; way > 0 ? at < stop : at > stop; ++steps) {
                const auto place = static_cast<std::size_t>((at - from) / step);
                at = closed[place] ? Days::past_closed(at, way * step, symbol.timezone, symbol.session) : at + way * step;
                if (!closed[place]) --steps;
            }
            if (steps > 20) {
                say() << "expected at most 20 steps over the closed times of a weekend"
                      << (way > 0 ? " ahead" : " back") << ", got " << steps << '\n';
                ok = false;
            }
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const auto lists : {None, DaysOff, OwnHours, AllDays}) {
            ok &= check(market, lists, &Days::day_off, "day_off");
            ok &= check(market, lists, &Days::rests, "rests");
        }
    return ok ? 0 : 1;
}
