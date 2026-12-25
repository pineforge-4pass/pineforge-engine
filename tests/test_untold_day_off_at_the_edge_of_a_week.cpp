#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// In hours with a night in front of the day, the night ahead of a day off can open the day behind it. A file of days
// that stamps the openings has the same stamp then as one for the day off itself: if a Friday is off, Monday's bar is
// stamped on Thursday's evening, and by the hours that is Friday's. Another file opens each day by the usual hours,
// also behind a day off, and then the bar of Thursday's evening is Friday's. Beside a chart of weeks or months nothing
// but the prices tells the two apart: "a week closes with its last day and opens with its first one"
// (docs/pages/timeframes.md). So each chart bar has its own days, whether the run is told of the day off or not, and
// whether a chart bar has the date of its first day that traded or that of a Monday or a first of the month. The days
// go on behind the chart, and the last chart bar has none of those.
//
// "Where that tells nothing, or the two files' prices differ, the bar goes with the later week or month, so none shows
// a price from behind its end." So with other prices on the chart a Friday in front of a Monday off, of which nobody
// has told the run, goes with the week behind it where that week has the Monday's date. The run warns of that once,
// and also where a month ends inside a week: a requested month goes by the hours there, and no price beside it tells
// anything. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month; }
constexpr Stamp first_date = on(2, 3), last_date = on(5, 23);

struct Market {
    const char *hours, *zone;
    int ahead_of_utc;     // in minutes
    int evening, closes;  // in minutes of a date
    bool on_friday;       // whether a Monday opens on Friday's evening, or on Sunday's
};
constexpr Market markets[]{{"1500-0500,0845-1345", "Etc/GMT-8", 480, 900, 825, true},
                           {"1700-0100,0900-1500:23456", "UTC", 0, 1020, 900, true},
                           {"1900-0745,0830-1320:23456", "Etc/GMT+6", -360, 1140, 800, false},
                           {"1700-1600", "Etc/GMT+6", -360, 1020, 960, false}};

enum Told { nothing, the_days, all_days };
constexpr const char* told_names[]{"nobody told", "told by the dates", "told by the list of all days"};

struct Case {
    const Market& market;
    bool usual_hours;  // whether they open the day behind a day off, or the evening of the last day that traded
    bool own_prices;   // whether the chart's prices are other ones than those of the days
    bool weeks;        // or months
    std::vector<Stamp> off;
    Told told;
    bool first_traded;  // whether a chart bar has the date of its first day that traded, or of the first weekday
};

struct Reader final : source::PineStrategyHost {
    std::vector<std::vector<Stamp>> days;  // of each chart bar
    std::vector<Stamp> newest;             // without lookahead

    explicit Reader(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
    }
    void configure_security_evaluators() override {
        const std::string date = "1D";
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, date, input_tf_);
        register_security_eval(1, date, input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto date = first_date + static_cast<Stamp>(bar.close) - 1;
        if (id == 0) held_.push_back(date);
        else day_ = date;
    }
    void on_source_bar(const Bar&) override {
        days.push_back(std::move(held_));
        held_.clear();
        newest.push_back(day_);
    }

private:
    std::vector<Stamp> held_;
    Stamp day_ = 0;
};

std::string text(const std::vector<Stamp>& dates) {
    std::string all;
    for (const auto one : dates) {
        const auto date = native_calendar::native_civil_date(one);
        all += (all.empty() ? "" : " ") + std::to_string(date.day) + '.' + std::to_string(date.month) + '.';
    }
    return all.empty() ? "nothing" : all;
}

// By its stamp a day can have the date that the hours give it, or any weekday ahead of the next one's. The run warns if
// a chart bar begins in between and the prices tell nothing, or if a month does and the hours are wrong or can be. It
// names the last of those weekdays. Nothing if it has no reason to.
std::string warned_day(const Case& run, const std::vector<Stamp>& days, const std::vector<Stamp>& evenings,
                       const std::vector<Stamp>& begins) {
    if (!run.market.on_friday || run.told != nothing) return {};
    const auto by_hours = [&](std::size_t i) {
        auto date = evenings[i] + 1;
        while (weekday(date) > 4) ++date;
        return date;
    };
    for (std::size_t i = 0; i + 1 < days.size(); ++i) {
        const auto from = by_hours(i);
        auto last = by_hours(i + 1) - 1;
        while (weekday(last) > 4) --last;
        if (last <= from || from >= begins.back()) continue;
        const auto next = std::upper_bound(begins.begin(), begins.end(), from);
        const bool chart_bar = next != begins.end() && *next <= last, month = month_of(from) != month_of(last);
        const bool behind_chart = chart_bar && *next == begins.back();
        if (chart_bar ? run.own_prices || (month && !behind_chart && days[i] > from) : month) {
            const auto date = native_calendar::native_civil_date(last);
            const auto two = [](int number) { return (number < 10 ? "-0" : "-") + std::to_string(number); };
            return std::to_string(date.year) + two(date.month) + two(date.day);
        }
    }
    return {};
}

bool check(const Case& run) {
    const auto& market = run.market;
    const auto at = [&](Stamp date, int minutes) { return (date * 1440 - market.ahead_of_utc + minutes) * 60'000; };
    const auto trades = [&](Stamp date) {
        return weekday(date) < 5 && std::find(run.off.begin(), run.off.end(), date) == run.off.end();
    };
    const auto evening_of = [&](Stamp date) {
        auto before = date - 1;
        while (market.on_friday && !(run.usual_hours ? weekday(before) < 5 : trades(before))) --before;
        return before;
    };
    // The first weekday of the week or the month that holds a date.
    const auto first_weekday = [&](Stamp date) {
        const int month = month_of(date);
        while (run.weeks ? weekday(date) > 0 : month_of(date - 1) == month) --date;
        while (weekday(date) > 4) ++date;
        return date;
    };
    // Whether the last day in front of a chart bar goes with that bar, because nothing tells whose it is.
    const auto takes_day_before = [&](Stamp first) {
        return market.on_friday && run.usual_hours && run.own_prices && run.told == nothing && !run.first_traded
            && !trades(first);
    };
    const Stamp chart_ends = run.weeks ? on(4, 25) : on(4, 30);
    std::vector<Bar> bars, days;
    std::vector<std::vector<Stamp>> own;           // the days of each chart bar
    std::vector<Stamp> dates, evenings, begins;    // of the days; the date of each chart bar, and the one behind them
    std::vector<std::pair<Stamp, Stamp>> list;
    for (auto date = first_date, held = Stamp{-1}; date <= last_date; ++date) {
        if (!trades(date)) continue;
        const auto price = static_cast<double>(date - first_date + 1);
        dates.push_back(date);
        evenings.push_back(evening_of(date));
        const auto opened = at(evenings.back(), market.evening);
        days.push_back({price, price, price, price, 1, opened});
        list.emplace_back(opened, at(date, market.closes));
        if (date > chart_ends) continue;
        const auto shown = price + (run.own_prices ? 0.25 : 0);
        const auto first = first_weekday(date);
        if (std::exchange(held, first) != first) {
            begins.push_back(run.first_traded ? date : first);
            bars.push_back({shown, shown, shown, shown, 1, at(begins.back(), 0)});
            own.emplace_back();
            if (takes_day_before(first)) {
                auto& earlier = own[own.size() - 2];
                own.back().push_back(earlier.back());
                earlier.pop_back();
            }
        }
        bars.back().high = bars.back().close = shown;
        own.back().push_back(date);
    }
    begins.push_back(run.weeks ? on(4, 28) : on(5, 1));
    const std::string chart = run.weeks ? "1W" : "1M";
    const auto name = std::string("[") + market.hours + ", days open "
        + (run.usual_hours ? "by the usual hours" : "on the last evening") + (run.own_prices ? ", other prices, " : ", ")
        + chart + " stamped at midnight of the first " + (run.first_traded ? "day that traded" : "weekday") + ", off: "
        + text(run.off) + ", " + told_names[run.told] + "] ";
    Reader reader(market);
    bool ready = reader.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D");
    if (run.told == all_days) ready = ready && reader.set_symbol_calendar(list);
    for (const auto one : run.told == the_days ? run.off : std::vector<Stamp>{}) {
        const auto date = native_calendar::native_civil_date(one);
        ready = ready && reader.add_session_holiday(static_cast<int>(date.year * 10000 + date.month * 100 + date.day));
    }
    if (ready) reader.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    if (!ready || !reader.last_error().empty() || reader.days.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << bars.size() << " bars without an error, got "
                  << reader.days.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < bars.size(); ++bar) {
        if (reader.days[bar] == own[bar] && reader.newest[bar] == own[bar].back()) continue;
        ok = false;
        std::cerr << "FAIL " << name << "chart bar " << bar + 1 << ": expected the days " << text(own[bar])
                  << " and without lookahead the last of them, got " << text(reader.days[bar]) << " and "
                  << text({reader.newest[bar]}) << '\n';
    }
    const auto warned = warned_day(run, dates, evenings, begins);
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&reader));
    const bool says = said.find("weekday_without_bars_counted") != std::string::npos;
    if (says == warned.empty() || (says && said.find("\"first_day\":\"" + warned + '"') == std::string::npos)) {
        ok = false;
        std::cerr << "FAIL " << name << "expected "
                  << (warned.empty() ? "no warning" : "a warning with the first day " + warned) << ", got " << said
                  << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    // Days off at the end of a week, at the beginning of one and of a month, two in a row, inside a week, at the end of
    // the chart of weeks and of the one of months, and none.
    const std::vector<std::vector<Stamp>> days_off{{on(3, 14)}, {on(3, 31)}, {on(3, 17), on(3, 18)}, {on(3, 12)},
                                                   {on(4, 25)}, {on(4, 30)}, {}};
    bool ok = true;
    for (const auto& market : markets)
        for (const bool usual_hours : {false, true})
            for (const bool own_prices : {false, true})
                for (const bool weeks : {true, false})
                    for (const auto& off : days_off)
                        for (const Told told : {nothing, the_days, all_days})
                            for (const bool first_traded : {true, false})
                                ok &= check({market, usual_hours, own_prices, weeks, off, told, first_traded});
    return ok ? 0 : 1;
}
