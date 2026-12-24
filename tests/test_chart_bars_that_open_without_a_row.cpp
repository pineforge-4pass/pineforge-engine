#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A chart of weeks or months that the run joins from shorter rows opens each bar on its first weekday, also if no row
// came on that day: "The chart bar opens on that day all the same, so a trade at its opening has that date"
// (weekday_without_bars_counted in docs/pages/report-schema.md). Only the user knows whether the market was closed. So
// a run that was told of no day off says it once, with the number of such chart bars and the first such weekday. It is
// silent if a list tells the days off, if the first weekday has rows, on hours that leave that weekday out, and of the
// first chart bar, inside which the data can begin. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month; }
constexpr Stamp first_date = on(2, 3), last_date = on(5, 30);  // a Monday and a Friday

struct Market {
    const char *hours, *zone;
    int ahead_of_utc;        // in minutes
    int opens, closes;       // in minutes of a date
    int before;              // the dates that the opening lies ahead of its own
    int first_weekday;       // that the hours name, Monday is 0
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", -300, 570, 960, 0, 0},
                           {"0930-1600:3456", "Etc/GMT+5", -300, 570, 960, 0, 1},
                           {"1800-1700", "Etc/GMT+5", -300, 1080, 1020, 1, 0},
                           {"1500-0500,0845-1345", "Etc/GMT-8", 480, 900, 825, 1, 0}};

enum Told { nothing, days_off, all_days };
constexpr const char* told_names[]{"nobody told", "told of the days off", "told of all trading days"};

struct Reader final : source::PineStrategyHost {
    std::vector<Stamp> opened;

    explicit Reader(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
    }
    void on_source_bar(const Bar& bar) override { opened.push_back(bar.timestamp); }
};

bool check(const Market& market, const std::string& rows_tf, const std::string& chart, const std::vector<Stamp>& off,
           Told told) {
    const auto at = [&](Stamp date, int minutes) { return (date * 1440 - market.ahead_of_utc + minutes) * 60'000; };
    const auto named = [&](Stamp date) { return weekday(date) < 5 && weekday(date) >= market.first_weekday; };
    const auto trades = [&](Stamp date) { return named(date) && std::find(off.begin(), off.end(), date) == off.end(); };
    // On hours with a night in front of the day Monday's is Friday's.
    const auto opening = [&](Stamp date) {
        date -= market.before;
        while (market.opens == 900 && weekday(date) > 4) --date;
        return at(date, market.opens);
    };
    const auto period = [&](Stamp date) { return chart == "1W" ? (date + 3) / 7 : Stamp{month_of(date)}; };
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Stamp> without;  // the first weekday of each chart bar that has no row on it, but for the first bar
    Stamp current = period(first_date);
    for (auto date = first_date; date <= last_date; ++date) {
        if (!named(date)) continue;
        const bool begins = std::exchange(current, period(date)) != period(date);
        if (!trades(date)) {
            if (begins) without.push_back(date);
            continue;
        }
        const auto price = static_cast<double>(rows.size() + 100);
        const auto add = [&](Stamp stamp) { rows.push_back({price, price, price, price, 1, stamp}); };
        if (rows_tf == "1D") add(at(date, 0));
        else for (const int minutes : {0, 60, 120}) add(opening(date) + minutes * 60'000);
        list.emplace_back(opening(date), at(date, market.closes));
    }
    std::string name = std::string("[") + market.hours + ", " + rows_tf + " on " + chart + ", off:";
    for (const auto date : off) {
        const auto day = native_calendar::native_civil_date(date);
        name += " " + std::to_string(day.day) + '.' + std::to_string(day.month) + '.';
    }
    name += std::string(", ") + told_names[told] + "] ";
    Reader reader(market);
    bool ready = told != all_days || reader.set_symbol_calendar(list);
    for (const auto date : told == days_off ? off : std::vector<Stamp>{}) {
        const auto day = native_calendar::native_civil_date(date);
        ready = ready && reader.add_session_holiday(static_cast<int>(day.year * 10000 + day.month * 100 + day.day));
    }
    if (ready) reader.run(rows.data(), static_cast<int>(rows.size()), rows_tf, chart);
    if (!ready || !reader.last_error().empty() || reader.opened.size() < 3) {
        std::cerr << "NOT COMPARED " << name << "got " << reader.opened.size() << " bars, '" << reader.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (const auto date : told == nothing ? without : std::vector<Stamp>{}) {
        if (std::find(reader.opened.begin(), reader.opened.end(), opening(date)) != reader.opened.end()) continue;
        ok = false;
        std::cerr << "FAIL " << name << "no chart bar opens " << date - first_date << " days behind the first date\n";
    }
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&reader));
    const bool says = said.find("weekday_without_bars_counted") != std::string::npos;
    std::string wanted;
    if (told == nothing && !without.empty()) {
        const auto day = native_calendar::native_civil_date(without.front());
        const auto two = [](int number) { return (number < 10 ? "-0" : "-") + std::to_string(number); };
        wanted = "\"days\":" + std::to_string(without.size()) + ",\"first_day\":\"" + std::to_string(day.year)
            + two(day.month) + two(day.day) + '"';
    }
    if (says == !wanted.empty() && said.find(wanted) != std::string::npos
        && (wanted.empty() || said.find("\"requested_tf\":\"" + chart + '"') != std::string::npos)) return ok;
    std::cerr << "FAIL " << name << "expected " << (wanted.empty() ? "no warning" : "a warning with " + wanted)
              << ", got " << said << '\n';
    return false;
}
}  // namespace

int main() {
    // A Monday inside a month, the first weekday of April and of March, a Monday and the Tuesday behind it with another
    // Monday, a Wednesday, the first date of the data, and none.
    const std::vector<std::vector<Stamp>> days{{on(3, 17)}, {on(4, 1)}, {on(3, 3)}, {on(3, 17), on(3, 18), on(5, 5)},
                                               {on(3, 19)}, {on(2, 3)}, {}};
    bool ok = true;
    for (const auto& market : markets)
        for (const char* rows_tf : {"60", "1D"})
            for (const char* chart : {"1W", "1M"})
                for (const auto& off : days)
                    for (const Told told : {nothing, days_off, all_days})
                        ok &= check(market, rows_tf, chart, off, told);
    return ok ? 0 : 1;
}
