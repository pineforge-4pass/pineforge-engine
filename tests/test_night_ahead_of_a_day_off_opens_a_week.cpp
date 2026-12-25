#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart of weeks or months from a file, with the exchange's own days beside it (strategy_set_native_security_feed).
// On hours with a night the one ahead of a day off opens the day behind it: where a Monday is off, its week opens on
// the evening before that Monday. A file can stamp its days with their date alone, and then that evening lies between
// Friday's stamp and Tuesday's. Friday belongs to the week before all the same, and the chart's week to the one that
// opens: "a week closes with its last day and opens with its first one" (docs/pages/timeframes.md). So a request for
// several weeks or months, or for a month beside weeks, closes with the exchange's last day of that time. It does so
// whatever stamps the two files have, and whether the run is told of the day off or not: the days on file show it.
//
// So it does with an auxiliary feed that has the same days, each at its opening (strategy_set_aux_security_feed). There
// Tuesday's row lies on Friday's evening, inside the exchange's bar of the Friday, and Friday stays in its own week.
// Data that begin behind a day off have their first weeks together, too, though by the usual hours the first row opens
// ahead of the first bar on file.
//
// Nobody can foresee a storm. Behind a Monday on which the exchange stayed shut without notice, Tuesday opens on
// Monday's evening as ever, while the week's bar bears the usual opening. Then the days have the same stamps as behind
// a Friday off whose night is Monday's: one on Thursday's evening and the next on Monday's. The chart's own weeks tell
// whose the first one is, because the week before closes with it, or the new one opens with it.
//
// A day that opens on its own date, as a share's, has that date whatever the prices say. The files can come from two
// sources, so that no price of one agrees with the other. In Chicago's summer 19:00 is midnight in UTC. There a stamp
// can be both a date and an opening, and the other stamps of its file tell which one it is.
//
// One thing no file tells: whether a night inside a week, stamped as an opening, is that of the last day of a month or
// of the first one of the next, if a day off between them was named by nobody. Such a month is left out here.
// The exchange's days close half a point above the chart's bars; behind such a Monday they close alike. The dates and
// the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first = on(3, 3), last = on(5, 30);

struct Market {
    const char *hours, *zone, *type;
    int behind_utc;     // in hours, up to the second Sunday of March
    bool summer_time;   // whether the clock goes an hour ahead on that Sunday, at two in the morning
    int opens, closes;  // in minutes from midnight of the date; a night opens ahead of it
    bool friday;        // whether a Monday's night is Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const {
        const Stamp clock = date * 1440 + minutes, change = on(3, 9) * 1440 + 120;
        return (clock + (behind_utc - (summer_time && clock >= change ? 1 : 0)) * 60) * 60'000;
    }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 2 : 0), opens); }
};
constexpr Market markets[]{{"1500-0500,0845-1345", "Etc/GMT-8", "futures", -8, false, -540, 825, true},
                           {"1700-1600:23456", "America/Chicago", "futures", 6, true, -420, 960, false},
                           {"1800-1700", "America/New_York", "futures", 5, true, -360, 1020, false},
                           {"1900-0745,0830-1320:23456", "America/Chicago", "futures", 6, true, -300, 800, false},
                           {"1900-1320:23456", "America/Chicago", "futures", 6, true, -300, 800, false},
                           {"0930-1600", "America/New_York", "stock", 5, true, 570, 960, false}};

enum class Told { nothing, dates, list };
constexpr const char* told_names[]{"nobody told", "told by the dates", "told by the list of all days"};
enum class Stamped { opening, date, utc_date, weekday, utc_weekday };
constexpr const char* stamped_names[]{"their openings", "midnight of their first day", "that midnight in UTC",
                                      "midnight of their first weekday", "that weekday's midnight in UTC"};

struct Run {
    const Market* market;
    std::vector<Stamp> off;
    Told told;
    bool weeks;  // or a chart of months
    Stamped chart, days;
    bool flat;      // whether every day opens at the same price
    bool foreseen;  // whether those who wrote the files knew of the day off beforehand
    bool apart;     // whether the two files agree in no price, not in an opening one either
    bool fed;       // whether an auxiliary feed has the same days, each at its opening

    bool trades(Stamp date) const {
        return weekday(date) < 5 && std::find(off.begin(), off.end(), date) == off.end();
    }
    // A day opens with the night ahead of the first weekday behind the last day that traded, or if nobody knew of the
    // day off, with its own night.
    Stamp opening(Stamp date) const {
        auto named = date;
        for (auto before = date - 1; foreseen && market->opens < 0 && !trades(before); --before)
            if (weekday(before) < 5) named = before;
        return market->opening(named);
    }
};

// The number of the bar that holds a date. Several weeks count from the first Monday of the year, the 6th of January,
// and one bar of two or four weeks begins with the chart. Several months count from January.
Stamp bar_of(const std::string& timeframe, Stamp date) {
    const Stamp count = timeframe.front() - '0';
    if (timeframe.back() == 'M') return (native_calendar::native_civil_date(date).month - 1) / count;
    return (date - first) / (7 * count);
}

// The last day of the bar that holds a date.
Stamp last_of(const Run& run, const std::string& timeframe, Stamp date) {
    const auto bar = bar_of(timeframe, date);
    auto end = date;
    for (auto next = date; bar_of(timeframe, next) == bar; ++next)
        if (run.trades(next)) end = next;
    return end;
}

// The day whose close a request shows on a chart bar that goes from one date to the other. 0 is none.
Stamp expected(const Run& run, const std::string& asked, bool ahead, Stamp from, Stamp to) {
    if (ahead) return std::min(last_of(run, asked, from), last);
    while (to >= first && (!run.trades(to) || last_of(run, asked, to) != to)) --to;
    return to < first ? 0 : to;
}

constexpr const char* ways[]{"in the script's text, lookahead", "in the script's text",
                             "made while it runs, lookahead", "made while it runs"};

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) shown = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 4>> looks;  // by chart bar: the close that each way shows

    Script(const Market& market, std::string timeframe) : asked_(std::move(timeframe)) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
        runtime_contexts().enable_history();
    }

private:
    double made(bool ahead) {
        auto& service = runtime_contexts();
        const std::uint64_t place = ahead ? 2 : 3;
        const auto handle = service.get_or_create({place, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {true, false}) register_security_eval(ahead ? 0 : 1, asked_, input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 0) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(true), made(false)}); }

    const std::string asked_;
    std::array<double, 2> known_{};
};

std::string text(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return std::to_string(day.day) + '.' + std::to_string(day.month) + '.';
}

std::string day_of(double shown) {
    const auto whole = static_cast<Stamp>(shown);
    if (whole < 100) return "nothing";
    return text(first + whole - 100) + (shown == static_cast<double>(whole) ? " by the chart's own bars" : "");
}

bool check(const Run& run, const std::string& asked) {
    const std::string chart = run.weeks ? "1W" : "1M";
    const auto& market = *run.market;
    const double own = run.foreseen ? 0 : 0.5;  // the chart's closes above the round price
    std::vector<Bar> bars, days, feed;
    std::vector<std::pair<Stamp, Stamp>> dates, list;  // the first and the last date of a chart bar; all days
    for (auto date = first; date <= last; ++date) {
        if (!run.trades(date)) continue;
        auto begins = date;
        while (begins > first && bar_of(chart, begins - 1) == bar_of(chart, date)) --begins;
        while (weekday(begins) > 4) ++begins;
        // A week opens on its first weekday if nobody knew that this one is off.
        const auto stamp = [&](Stamped how, bool of_chart = false) -> Stamp {
            if (how == Stamped::opening) return of_chart && !run.foreseen ? market.opening(begins) : run.opening(date);
            if (how == Stamped::date) return market.at(date, 0);
            if (how == Stamped::utc_date) return date * 86'400'000;
            return how == Stamped::weekday ? market.at(begins, 0) : begins * 86'400'000;
        };
        const auto price = static_cast<double>(date - first + 100);
        const auto open = run.flat ? 100 : price;
        days.push_back({open, price + 1, 99, price + 0.5, 1, stamp(run.days)});
        if (run.fed) feed.push_back({price, price + 1, 99, price, 1, run.opening(date)});
        list.emplace_back(run.opening(date), market.at(date, market.closes));
        if (dates.empty() || bar_of(chart, dates.back().first) != bar_of(chart, date)) {
            bars.push_back({open + (run.apart ? 0.25 : 0), price, 99, price, 1, stamp(run.chart, true)});
            dates.emplace_back(date, date);
        }
        bars.back().high = price + 1;
        bars.back().close = price + own;
        dates.back().second = date;
    }

    std::string name = std::string("[") + market.hours + ", " + chart + " at "
        + stamped_names[static_cast<int>(run.chart)] + ", 1D at " + stamped_names[static_cast<int>(run.days)]
        + (run.fed ? ", a feed of days" : "");
    name += ", off:";
    for (const auto date : run.off) name += ' ' + text(date);
    name += std::string(run.foreseen ? ", " : " without notice, ") + told_names[static_cast<int>(run.told)]
        + (run.flat ? ", all open alike" : run.apart ? ", no price alike" : "") + "] \"" + asked + '"';

    Script script(market, asked);
    bool ready = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    if (run.fed) ready = ready && script.set_aux_security_feed(feed.data(), static_cast<int>(feed.size()), "1D");
    if (run.told == Told::list) ready = ready && script.set_symbol_calendar(list);
    for (const auto date : run.told == Told::dates ? run.off : std::vector<Stamp>{}) {
        const auto day = native_calendar::native_civil_date(date);
        ready = ready && script.add_session_holiday(static_cast<int>(day.year * 10000 + day.month * 100 + day.day));
    }
    if (ready) script.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    if (!ready || !script.last_error().empty() || script.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars without an error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    const double above = asked == chart ? own : 0.5;  // the chart's own timeframe reads the chart's bars
    bool ok = true;
    for (std::size_t way = 0; way < std::size(ways); ++way) {
        std::size_t wrong = 0;
        std::string example;
        for (std::size_t bar = 0; bar < bars.size(); ++bar) {
            const auto [from, to] = dates[bar];
            const auto date = expected(run, asked, way % 2 == 0, from, to);
            const auto wanted = date ? static_cast<double>(date - first + 100) + above : 0;
            const auto shown = script.looks[bar][way];
            if (shown == wanted || wrong++) continue;
            example = "on the bar up to " + text(to) + " expected " + day_of(wanted) + ", got " + day_of(shown);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << ' ' << ways[way] << ": wrong on " << wrong << " of " << bars.size()
                  << " bars, " << example << '\n';
    }
    return ok;
}
}  // namespace

int main(int argc, char**) {
    const std::vector<std::vector<Stamp>> days_off{
        {on(3, 17)}, {on(3, 14)}, {on(3, 14), on(3, 17)}, {on(4, 4), on(4, 28)}, {on(3, 31)},
        {on(4, 30)}, {on(5, 1)}, {on(4, 30), on(5, 1)}, {first}, {}};
    // All scenes together take minutes. So each eleventh plays, in which all hours meet all days off and all stamps.
    // With an argument on the command line every one plays.
    const int step = argc > 1 ? 1 : 11;
    int scene = 0;
    bool ok = true;
    for (const auto& market : markets) {
        const bool whole = &market == &markets[0];  // the first one with a list and with equal openings, too
        for (const auto& off : days_off)
            for (const auto told : {Told::nothing, Told::dates, Told::list})
                for (const auto chart : {Stamped::opening, Stamped::date, Stamped::utc_date, Stamped::weekday,
                                         Stamped::utc_weekday})
                    for (const auto days : {Stamped::utc_date, Stamped::date, Stamped::opening})
                        for (const int kind : {0, 1, 2, 3, 4, 5}) {
                            const bool flat = kind == 1, foreseen = kind != 2;
                            const bool apart = kind == 3 || kind == 5, fed = kind > 3;
                            if ((!whole && flat) || (whole && apart)
                                || (told == Told::list && (!whole || !foreseen))) continue;
                            // The list opens each day itself, and a file of openings has the stamps of the feed.
                            if (fed && (told == Told::list || chart != Stamped::opening || days == Stamped::opening))
                                continue;
                            Run run{&market, off, told, true, chart, days, flat, foreseen, apart, fed};
                            const auto off_on = [&](int month, int day) {
                                return std::find(off.begin(), off.end(), on(month, day)) != off.end();
                            };
                            // No price tells it, and nobody else does, that the first week opens with Tuesday.
                            if (off_on(3, 3) && apart && !fed && told == Told::nothing) continue;
                            if (scene++ % step) continue;
                            // Whether a month ends inside a week at a day off, so that no file tells it: at a night
                            // that nobody explains, or by the usual hours if nobody knew of that day.
                            const bool in_doubt = foreseen
                                ? told == Told::nothing && days == Stamped::opening && market.opens < 0
                                    && (off_on(3, 31) || off_on(4, 30))
                                : off_on(3, 31);
                            for (const char* const asked : {"1W", "2W", "4W"}) ok &= check(run, asked);
                            if (!in_doubt) ok &= check(run, "1M");
                            run.weeks = false;
                            ok &= check(run, "2M");
                        }
    }
    return ok ? 0 : 1;
}
