#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A file can stamp each of its daily bars where the day ends, as at 16:00 beside 0930-1600: "A share's bar
// stamped at 16:00 is that of the day which ends there" (docs/pages/mtf.md). So a chart of several days or of
// months that the run joins from such a file has the same days in each of its bars as one from the same days
// stamped at 09:30. Friday's stamp doesn't make the Saturday behind it a trading day, whether the run is told
// nothing, one day off or all trading days, and no Monday is said to have no bar. A Saturday that trades counts,
// as recorded on TradingView for days stamped at their opening (test_weekend_dates_in_several_days.cpp), and
// for the month of its own date. In a request for days on such a chart each bar has the opening of its day for
// its time, as from the days stamped at 09:30, that Saturday's, too. The dates and the prices are made up: a day
// trades at its number.
//
// A file can also stamp each day where it closes, but a day ahead. "Between two sessions" a stamp is that of "the one
// that opens next" (the same page). So a Monday that closes at 13:00 has its bar on the Sunday at 13:00, and is a day
// of its own like all the others. This form of a file is made up, too: no market is known to have it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }  // Monday is 0

// `minutes` count from midnight in New York: four hours behind UTC from 11 March on, five before it.
constexpr Stamp local(Stamp date, int minutes) {
    return (date * 1440 + minutes + (date >= on(3, 11) ? 240 : 300)) * 60'000;
}

// The year begins with a Monday, and the bars with its 31st weekday, so a bar of 2, 3 or 5 days opens there.
// March ends with a Saturday.
constexpr Stamp first = on(2, 12), day_off = on(3, 8), saturday = on(3, 31), last = on(4, 13);
constexpr Stamp short_monday = on(3, 19);  // and the first one, in a file that is stamped a day ahead

enum Told { nothing, one_day_off, all_days };
constexpr const char* told_names[]{"nothing told", "the day off told", "all trading days listed"};
enum Stamped { at_opening, at_close, a_day_ahead };

struct Run {
    const char* hours;
    std::string chart;
    Told told;
    bool weekend;   // whether the Saturday trades
    Stamped stamped;

    bool trades(Stamp date) const {
        return date == saturday ? weekend : weekday(date) < 5 && date != day_off;
    }
    // Names the chart bar of a date: by its month, else by its place among the dates of the year that trade.
    Stamp period(Stamp date) const {
        if (chart == "1M") return native_calendar::native_civil_date(date).month;
        Stamp place = 0;
        for (Stamp day = on(1, 1); day < date; ++day) place += trades(day);
        return place / (chart[0] - '0');
    }
    int closes(Stamp date) const {
        return stamped == a_day_ahead && (date == first || date == short_monday) ? 780 : 960;
    }
    std::string name() const {
        constexpr const char* names[]{"at 09:30", "at 16:00", "a day ahead of their close"};
        return "[" + chart + " of days stamped " + names[stamped] + " beside " + hours + ", "
            + told_names[told] + (weekend ? ", with a Saturday]" : "]");
    }
};

struct Chart final : source::PineStrategyHost {
    std::vector<std::pair<int, int>> bars;  // the numbers of the first and the last day in each chart bar
    std::vector<Stamp> stamps;              // of each day, as a request for "D" shows it

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& day, bool complete) override {
        if (complete) stamps[static_cast<std::size_t>(day.open) - 1] = day.timestamp;
    }
    void on_source_bar(const Bar& bar) override {
        bars.emplace_back(static_cast<int>(bar.open), static_cast<int>(bar.close));
    }
};

bool check(const Run& run) {
    std::vector<Bar> rows;
    std::vector<std::pair<int, int>> wanted;
    std::vector<std::pair<Stamp, Stamp>> listed;
    for (Stamp date = first; date <= on(6, 29); ++date) {
        if (!run.trades(date)) continue;
        listed.emplace_back(local(date, 570), local(date, run.closes(date)));
        if (date > last) continue;
        const int number = static_cast<int>(rows.size()) + 1;
        const double price = number;
        const auto stamp = run.stamped == at_opening ? listed.back().first
            : run.stamped == at_close ? listed.back().second : local(date - 1, run.closes(date));
        rows.push_back({price, price, price, price, 1, stamp});
        Stamp before = date - 1;
        while (!run.trades(before)) --before;
        if (date == first || run.period(date) != run.period(before)) wanted.emplace_back(number, number);
        wanted.back().second = number;
    }
    wanted.pop_back();  // the file can end inside its last chart bar
    const auto last_day = static_cast<std::size_t>(wanted.back().second);

    Chart chart;
    chart.stamps.assign(rows.size(), 0);
    chart.set_syminfo_type("stock");  // a date without a bar doesn't count then, if nothing is told
    chart.set_syminfo_timezone("America/New_York");
    chart.set_syminfo_session(run.hours);
    const bool taken = run.told == nothing
        || (run.told == all_days ? chart.set_symbol_calendar(listed) : chart.add_session_holiday(20290308));
    if (taken) chart.run(rows.data(), static_cast<int>(rows.size()), "1D", run.chart);
    if (!taken || chart.last_run_status() || !chart.last_error().empty() || chart.bars.empty()) {
        std::cerr << "NOT COMPARED " << run.name() << ": expected chart bars without an error, got "
                  << chart.bars.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    const auto days_of = [](const auto& bars, std::size_t i) {
        return i < bars.size() ? "the days " + std::to_string(bars[i].first) + " to " + std::to_string(bars[i].second)
                               : std::string("none");
    };
    for (std::size_t i = 0; ok && i < wanted.size(); ++i) {
        const auto want = days_of(wanted, i), got = days_of(chart.bars, i);
        if (want == got) continue;
        ok = false;
        std::cerr << "FAIL " << run.name() << ", chart bar " << i + 1 << " of " << wanted.size() << ": expected "
                  << want << ", got " << got << '\n';
    }
    for (std::size_t i = 0; i < last_day; ++i) {
        const auto got = chart.stamps[i], opened = listed[i].first;
        if (got == opened) continue;
        ok = false;
        std::cerr << "FAIL " << run.name() << ", the request for days, day " << i + 1 << ": expected its opening "
                  << opened << ", got " << got << '\n';
        break;
    }
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&chart));
    if (said.find("weekday_without_bars_counted") != std::string::npos) {
        ok = false;
        std::cerr << "FAIL " << run.name() << ": expected no weekday without a bar, got " << said << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* hours : {"0930-1600", "0930-1600:23456"})
        for (const char* chart : {"2D", "3D", "5D", "1M"})
            for (const Told told : {nothing, one_day_off, all_days})
                for (const bool weekend : {false, true})
                    for (const Stamped stamped : {at_opening, at_close, a_day_ahead})
                        ok &= check({hours, chart, told, weekend, stamped});
    return ok ? 0 : 1;
}
