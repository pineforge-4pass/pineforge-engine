#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// On a chart of days the chart's own timeframe is the bar itself. So time(""), time("D") and time("1D"), which is what
// timeframe.period gives, are its `time`, and a step to another bar gives the `time` of that one. As recorded on
// TradingView, `time == time(timeframe.period)` holds on every daily bar.
//
// The run joins such a chart from hourly bars here, with the exchange's own days beside it. A file can stamp these days
// at midnight. Ahead of a share's opening that stamp is the `time` of the chart bar, and the three calls follow it. The
// closes go by the day.
//
// A chart run from daily rows that are stamped at midnight has these stamps for its `time`, too. There the calls name
// the opening of the bar's own day (test_rows_stamped_beside_their_day), and all three say the same.
//
// A day off can trade all the same, and that belongs to the trading day behind it (docs/pages/upgrading-2.0.md). One
// chart bar holds the two dates then, and the date behind the day off has no bar of its own. So a step ahead of that
// bar comes to the day behind both.
//
// A date can open two hours early, as the list of all trading days or its own hours say. The joined bar begins there,
// and the usual hours count that time for the day before.
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr const char* market_zone = "America/New_York";

struct Market {
    const char *hours, *type;
    int opens, closes;  // in minutes from midnight; a night opens ahead of it
};
constexpr Market share{"0930-1600", "stock", 570, 960}, future{"1800-1700", "futures", -360, 1020};

// All dates lie in the winter, five hours behind UTC. The 13th of January is a Monday, the 7th of February a Friday.
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp local(Stamp date, int minutes) { return (date * 1440 + minutes + 300) * minute; }
constexpr Stamp first = on(1, 13), last = on(2, 7), early_date = on(1, 22);

enum class Off { none, quiet, traded };
constexpr const char* off_names[]{"no day off", "a Thursday off without trading", "a Monday off that trades"};
constexpr Stamp off_dates[]{0, on(1, 30), on(1, 20)};
enum class Told { nothing, dates, list };
constexpr const char* told_names[]{"nobody told", "told by the date", "told by the list of all days"};
enum class Stamped { opening, midnight, utc_midnight };
constexpr const char* stamped_names[]{"at their openings", "at midnight", "at midnight in UTC"};

struct Day {
    Stamp begins, date;  // its first date and the trading date, two of them over a day off that trades
    Stamp opens, closes;
};

std::vector<Day> trading_days(const Market& market, Off off, bool early) {
    const auto left_out = off_dates[static_cast<int>(off)];
    std::vector<Day> days;
    for (auto date = first; date <= last; ++date) {
        if ((date - first) % 7 > 4 || date == left_out) continue;
        const auto begins = off == Off::traded && date == left_out + 1 ? left_out : date;
        const int opens = market.opens - (early && date == early_date ? 120 : 0);
        days.push_back({begins, date, local(begins, opens), local(date, market.closes)});
    }
    return days;
}

constexpr const char* own_timeframes[]{"", "D", "1D"};

struct Step {
    const char *words, *timeframe;
    int bars_back, timeframe_bars_back;
    bool close;
};
constexpr Step steps[]{{"time(\"D\", timeframe_bars_back = 1)", "D", 0, 1, false},
                       {"time(\"D\", timeframe_bars_back = 2)", "D", 0, 2, false},
                       {"time(\"D\", timeframe_bars_back = -1)", "D", 0, -1, false},
                       {"time(\"D\", bars_back = 1)", "D", 1, 0, false},
                       {"time(\"D\", bars_back = -1)", "D", -1, 0, false},
                       {"time(\"\", bars_back = 1)", "", 1, 0, false},
                       {"time(\"\", bars_back = 2)", "", 2, 0, false},
                       {"time(\"\", bars_back = -1)", "", -1, 0, false},
                       {"time_close(\"D\", timeframe_bars_back = 1)", "D", 0, 1, true},
                       {"time_close(\"D\", timeframe_bars_back = -1)", "D", 0, -1, true},
                       {"time_close(\"\", bars_back = -1)", "", -1, 0, true}};

struct Look {
    Stamp time, closes;  // `time` and time_close("D")
    std::array<Stamp, std::size(own_timeframes)> plain;
    std::array<Stamp, std::size(steps)> stepped;
};

struct Script final : source::PineStrategyHost {
    explicit Script(const Market& market) : market_(market) {
        set_syminfo_timezone(market_zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
    }
    std::vector<Look> looks;

    void on_source_bar(const Bar& bar) override {
        const auto at = bar.timestamp;
        Look look{at, pine_time_close(at, "D", "", "", session_timeframe(), market_zone, market_.hours), {}, {}};
        for (std::size_t i = 0; i < std::size(own_timeframes); ++i)
            look.plain[i] = pine_time(at, own_timeframes[i], "", "", session_timeframe(), market_zone, market_.hours);
        for (std::size_t i = 0; i < std::size(steps); ++i)
            look.stepped[i] = pine_time_offset(at, steps[i].bars_back, steps[i].timeframe, "", "",
                                               steps[i].timeframe_bars_back, steps[i].close);
        looks.push_back(look);
    }

private:
    const Market& market_;
};

std::string text(Stamp at) {
    if (is_na(at)) return "na";
    const auto minutes = at / minute - 300;
    const auto date = native_calendar::native_civil_date(minutes / 1440);
    const auto clock = std::to_string(minutes % 60);
    return std::to_string(date.day) + '.' + std::to_string(date.month) + ". " + std::to_string(minutes / 60 % 24) + ':'
        + (clock.size() < 2 ? "0" : "") + clock;
}

bool check(const Market& market, bool joined, Off off, Told told, Stamped stamped, bool early = false) {
    const auto days = trading_days(market, off, early);
    const auto left_out = off_dates[static_cast<int>(off)];
    std::vector<Bar> rows, file;
    for (const auto& day : days) {
        const auto price = static_cast<double>(day.date - first + 100);
        for (auto date = day.begins; date <= day.date; ++date) {
            const auto opens = date == day.begins ? day.opens : local(date, market.opens);
            for (auto at = opens; at < local(date, market.closes); at += 60 * minute)
                rows.push_back({price, price, price, price, 1, at});
        }
        file.push_back({price, price, price, price, 7, stamped == Stamped::opening ? day.opens
            : stamped == Stamped::midnight ? local(day.date, 0) : day.date * 1440 * minute});
    }

    const std::string name = std::string("[") + market.hours + (joined ? ", joined, " : ", own rows, ")
        + off_names[static_cast<int>(off)] + (early ? ", an early Wednesday, " : ", ")
        + told_names[static_cast<int>(told)] + ", days on file " + stamped_names[static_cast<int>(stamped)] + "] ";
    Script script(market);
    bool ready = !joined || script.set_native_security_feed("D", file.data(), static_cast<int>(file.size()));
    if (told == Told::dates && early) ready = ready && script.add_session_correction(20310122, "0730-1600");
    if (told == Told::dates && off != Off::none) {
        const auto date = native_calendar::native_civil_date(left_out);
        ready = ready && script.add_session_holiday(static_cast<int>(date.year * 10000 + date.month * 100 + date.day));
    }
    if (told == Told::list) {
        std::vector<std::pair<Stamp, Stamp>> list;
        for (const auto& day : days) list.emplace_back(day.opens, day.closes);
        ready = ready && script.set_symbol_calendar(list);
    }
    const auto& given = joined ? rows : file;
    if (ready) script.run(given.data(), static_cast<int>(given.size()), joined ? "60" : "1D", "1D");
    const auto& looks = script.looks;
    // Beside a share's file with other stamps the chart's bars have to show these, or the case isn't met.
    bool shows_file = false;
    for (std::size_t bar = 0; bar < std::min(looks.size(), days.size()); ++bar)
        shows_file |= looks[bar].time != days[bar].opens;
    if (!ready || !script.last_error().empty() || looks.size() != days.size()
        || (&market == &share && shows_file != (stamped != Stamped::opening))) {
        std::cerr << "NOT COMPARED " << name << "expected " << days.size() << " bars and no error, got " << looks.size()
                  << " and '" << script.last_error() << "'; bars with the file's stamp: " << shows_file << '\n';
        return false;
    }

    bool ok = true;
    const auto compare = [&](std::size_t bar, const std::string& what, Stamp shown, Stamp wanted) {
        if (shown == wanted) return;
        ok = false;
        std::cerr << "FAIL " << name << what << " on the bar of " << text(days[bar].opens) << ": expected "
                  << text(wanted) << ", got " << text(shown) << '\n';
    };
    for (std::size_t bar = 0; bar < days.size(); ++bar) {
        for (std::size_t i = 0; i < std::size(own_timeframes); ++i)
            compare(bar, std::string("time(\"") + own_timeframes[i] + "\")", looks[bar].plain[i],
                    joined ? looks[bar].time : days[bar].opens);
        compare(bar, "time_close(\"D\")", looks[bar].closes, days[bar].closes);
        for (std::size_t i = 0; joined && i < std::size(steps); ++i) {
            const auto& step = steps[i];
            const int ahead = -step.bars_back - step.timeframe_bars_back;
            // Ahead of its day off a run knows only what it was told.
            if (ahead > 0 && told == Told::nothing && off != Off::none) continue;
            const auto to = static_cast<std::ptrdiff_t>(bar) + ahead;
            if (to < 0 || to >= static_cast<std::ptrdiff_t>(days.size())) continue;
            const auto& there = looks[static_cast<std::size_t>(to)];
            compare(bar, step.words, looks[bar].stepped[i], step.close ? there.closes : there.time);
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto stamped : {Stamped::opening, Stamped::midnight, Stamped::utc_midnight}) {
        for (const auto off : {Off::none, Off::quiet, Off::traded})
            for (const auto told : {Told::nothing, Told::dates, Told::list}) {
                // Without a word on it a day off that trades is a trading day like the others.
                if (off == Off::traded && told == Told::nothing) continue;
                ok &= check(share, true, off, told, stamped);
            }
        for (const auto told : {Told::dates, Told::list}) ok &= check(share, true, Off::none, told, stamped, true);
        ok &= check(future, true, Off::none, Told::nothing, stamped);
        for (const auto* const market : {&share, &future})
            ok &= check(*market, false, Off::none, Told::nothing, stamped);
    }
    return ok ? 0 : 1;
}
