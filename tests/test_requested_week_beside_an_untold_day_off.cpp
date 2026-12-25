#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// In hours with a night in front of the day the night ahead of a day off opens the day behind it. A file of days that
// stamps the openings has the same stamp then as one for the day off itself: if a Friday is off, Monday's bar is
// stamped on Thursday's evening, and by the hours that is Friday's. Only the user knows which of the two it is. "If a
// Friday was off, a week that the run makes from such bars can else end with Monday's bar and show its price too
// early, and so can a month" (docs/pages/timeframes.md). So the run warns once where a chart or a request makes weeks
// or months of such bars and the two dates lie in different ones (weekday_without_bars_counted).
//
// In hours that trade the night through an exchange can join a holiday with the next trading date. Then "the bar that
// ends on Monday has the stamp of Thursday's evening, as Friday's own bar would" (the same page). A Friday's own bar
// looks alike where the Monday behind it is off and nothing trades on it. So the run warns there, too.
//
// It is silent for any other day off, if a list tells the days, where the stamps name their dates, where a night apart
// from the day lies on Sunday's evening for a Monday, and for weeks that have a file of their own. The dates and the
// prices are made up.
//
// expectation corrected: with the hours 1700-1600 no warning -> one where the two dates lie in different weeks or
// months, because the page says it of these hours, too.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first_date = on(2, 3), last_date = on(4, 25);                   // a Monday and a Friday

// On which evening a date opens behind a weekend or a day off: on that of the last date that traded, on the one right
// before it, or on the one before the day off, which the exchange joins with it.
enum class Opens { behind_the_last_date, right_before, with_the_day_off };
struct Market {
    const char *hours, *zone;
    int ahead_of_utc;     // in minutes
    int evening, closes;  // in minutes of a date
    bool apart;           // whether the night is over before the day opens
    Opens opens;
};
constexpr Market markets[]{
    {"1500-0500,0845-1345", "Etc/GMT-8", 480, 900, 825, true, Opens::behind_the_last_date},
    {"1700-0100,0900-1500:23456", "UTC", 0, 1020, 900, true, Opens::behind_the_last_date},
    {"1900-0745,0830-1320:23456", "Etc/GMT+6", -360, 1140, 800, true, Opens::right_before},
    {"1700-1600", "Etc/GMT+6", -360, 1020, 960, false, Opens::right_before},
    {"1700-1600", "Etc/GMT+6", -360, 1020, 960, false, Opens::with_the_day_off}};

enum Told { nothing, days_off, all_days };
enum Stamped { openings, closes, midnight };
constexpr const char* told_names[]{"nobody told", "told of the days off", "told of all trading days"};
constexpr const char* stamp_names[]{"openings", "closes", "midnight"};

struct Case {
    const Market& market;
    const char *chart, *asked;  // the second one is empty for a script without a request
    bool made;                  // whether the request is made while the script runs
    std::vector<Stamp> off;
    Told told = nothing;
    Stamped stamped = openings;
    bool weeks_on_file = false;
};

struct Script final : source::PineStrategyHost {
    explicit Script(const Case& run) : run_(run) {
        set_syminfo_type("futures");
        set_syminfo_timezone(run.market.zone);
        set_syminfo_session(run.market.hours);
        runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        explicit Made(source::PineRuntimeSecurityCursor given) : cursor(std::move(given)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [](const Bar&, bool) {}, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (*run_.asked && !run_.made) register_security_eval(0, run_.asked, input_tf_, true, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar&) override {
        if (!*run_.asked || !run_.made) return;
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, run_.asked, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(run_.asked, true, false, false));
        });
        service.advance(handle, runtime_security_frontier());
    }

    const Case& run_;
};

// The first date of the week or the month that holds this one. A day is one by itself.
Stamp period_of(char unit, Stamp date) {
    if (unit == 'W') return date - weekday(date);
    return unit == 'M' ? date - native_calendar::native_civil_date(date).day + 1 : date;
}

std::string text(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    const auto two = [](int number) { return (number < 10 ? "-0" : "-") + std::to_string(number); };
    return std::to_string(day.year) + two(day.month) + two(day.day);
}

bool check(const Case& run) {
    const auto& market = run.market;
    const auto at = [&](Stamp date, int minutes) { return (date * 1440 - market.ahead_of_utc + minutes) * 60'000; };
    const auto trades = [&](Stamp date) {
        return weekday(date) < 5 && std::find(run.off.begin(), run.off.end(), date) == run.off.end();
    };
    std::vector<Bar> rows, weeks;
    std::vector<Stamp> evenings;  // on which each day opens
    std::vector<std::pair<Stamp, Stamp>> list;
    for (auto date = first_date; date <= last_date; ++date) {
        if (!trades(date)) continue;
        auto evening = date - 1;
        while (market.opens == Opens::behind_the_last_date && !trades(evening)) --evening;
        if (market.opens == Opens::with_the_day_off)
            for (auto before = evening; !trades(before); --before)
                if (weekday(before) < 5) evening = before - 1;
        const auto price = static_cast<double>(date - first_date + 100);
        const auto opened = at(evening, market.evening), closed = at(date, market.closes);
        const Stamp stamps[]{opened, closed, at(date, 0)};
        rows.push_back({price, price, price, price, 1, stamps[run.stamped]});
        evenings.push_back(evening);
        list.emplace_back(opened, closed);
        const auto week = at(period_of('W', date), 0);
        if (weeks.empty() || weeks.back().timestamp != week) weeks.push_back({price, price, price, price, 1, week});
        weeks.back().high = weeks.back().close = price;
    }
    // The two dates that the first such bar can have.
    std::optional<std::pair<Stamp, Stamp>> open;
    const char unit = *run.asked ? *run.asked : run.chart[1];
    const auto by_hours = [&](std::size_t i) {
        auto date = evenings[i] + 1;
        while (weekday(date) > 4) ++date;
        return date;
    };
    const bool silent = (market.apart && market.opens == Opens::right_before) || run.told != nothing
        || run.stamped != openings || (run.weeks_on_file && unit == 'W');
    for (std::size_t i = 0; !silent && !open && i + 1 < evenings.size(); ++i) {
        const auto date = by_hours(i);
        auto last = by_hours(i + 1) - 1;
        while (weekday(last) > 4) --last;
        if (last > date && unit != 'D' && period_of(unit, last) != period_of(unit, date)) open.emplace(date, last);
    }

    auto name = std::string("[") + market.hours + (market.opens == Opens::with_the_day_off ? ", days off joined" : "")
        + ", days at their " + stamp_names[run.stamped] + ", chart "
        + run.chart + (*run.asked ? std::string(", asks for \"") + run.asked + '"' : "")
        + (run.made ? " while it runs" : "") + (run.weeks_on_file ? ", weeks on file" : "") + ", off:";
    for (const auto date : run.off) name += ' ' + text(date);
    name += std::string(", ") + told_names[run.told] + "] ";
    Script script(run);
    bool ready = !run.weeks_on_file
        || script.set_native_security_feed("W", weeks.data(), static_cast<int>(weeks.size()));
    if (run.told == all_days) ready = ready && script.set_symbol_calendar(list);
    for (const auto date : run.told == days_off ? run.off : std::vector<Stamp>{}) {
        const auto day = native_calendar::native_civil_date(date);
        ready = ready && script.add_session_holiday(static_cast<int>(day.year * 10000 + day.month * 100 + day.day));
    }
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "1D", run.chart);
    if (!ready || !script.last_error().empty()) {
        std::cerr << "NOT PLAYED " << name << "'" << script.last_error() << "'\n";
        return false;
    }
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const bool says = said.find("weekday_without_bars_counted") != std::string::npos;
    const auto wanted = open ? "can be that of " + text(open->first) + " or of " + text(open->second) : std::string();
    if (says == open.has_value() && said.find(wanted) != std::string::npos
        && (!open || said.find("\"first_day\":\"" + text(open->second) + '"') != std::string::npos)) return true;
    std::cerr << "FAIL " << name << "expected " << (open ? "a warning that a bar " + wanted : "no warning")
              << ", got " << said << '\n';
    return false;
}
}  // namespace

int main() {
    // A Friday, the same with the Monday behind it, a Monday with which a month ends, a Wednesday inside a week and a
    // month, and none.
    const std::vector<std::vector<Stamp>> days{{on(3, 14)}, {on(3, 14), on(3, 17)}, {on(3, 31)}, {on(3, 12)}, {}};
    bool ok = true;
    for (const auto& market : markets)
        for (const auto& off : days)
            for (const char* const asked : {"D", "W", "M"})
                for (const bool made : {false, true}) {
                    for (const char* const chart : {"1D", "2D"}) ok &= check({market, chart, asked, made, off});
                    for (const Told told : {days_off, all_days}) ok &= check({market, "1D", asked, made, off, told});
                    for (const Stamped stamped : {closes, midnight})
                        for (const char* const chart : {"1D", "2D"})
                            ok &= check({market, chart, asked, made, off, nothing, stamped});
                    ok &= check({market, "1D", asked, made, off, nothing, openings, true});
                }
    // A chart of weeks that the run joins has such a week itself.
    for (const auto market : {0u, 1u, 4u}) ok &= check({markets[market], "1W", "", false, days.front()});
    return ok ? 0 : 1;
}
