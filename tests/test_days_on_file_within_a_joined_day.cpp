#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// An exchange can count the short session of a day off for the trading date behind it, as many do for futures. The run
// is told so by an entry for that date, whose hours begin on the evening ahead of the day off, or by the list of all
// trading days, which has one day for both. The file of days can have a bar for each of the two all the same. "A day
// off that trades is a trading date like the others if it has a bar of its own there and the next trading date has one,
// too" (docs/pages/timeframes.md). So a requested day is one of these bars. Without lookahead it shows with its own
// last row, and with lookahead from its first one on.
//
// The file can stamp each bar at 21:00 UTC. In summer this is the close of the hours, 1700-1600 in Chicago, and
// "between two sessions" a stamp stands for "the one that opens next" (docs/pages/mtf.md). In winter it lies an hour
// ahead of the close. So a file that has days of both shows that it is cut there, and "each of its bars lasts from its
// stamp to the next one, and no hours and no list end it sooner" (the same page).
//
// Two weeks are made of such days, "each for the date of its first row. On a day off that the run knows, this is the
// next trading date. But if a single week or month on file closes with that day, several of them hold it with that one"
// (the same page). So trading on a Friday off begins the next two weeks beside a file of days alone, and it ends these
// two beside one that has weeks as well. There the single week that closes with it is over with its last row, and "with
// lookahead on" a request "sees the period that holds the chart bar's start" (the same page). None of this depends on
// whether the run is told of other days off.
//
// The days off are a Monday, and a Friday that is joined with a Monday. The k-th row trades at k. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// An hour of a date in Chicago. Summer time begins on Sunday, 10 March.
constexpr Stamp at(Stamp date, int hours) {
    return date * whole_day + (hours + (date * 24 + hours < on(3, 10) * 24 + 2 ? 6 : 5)) * hour;
}

struct DayOff {
    Stamp date;
    int written, next;  // this date and the one behind it, as an entry has them
    const char* hours;  // of that later date
};
constexpr DayOff days_off[]{{on(5, 27), 20300527, 20300528, "1700F2-1200F1,1700-1600"},
                            {on(6, 21), 20300621, 20300624, "1700F4-1200F3,1700-1600"}};

enum class Told { by_an_entry, by_the_list };
enum class Filed { at_the_openings, at_the_closes, cut };
enum class Asked { days, weeks, two_weeks_of_days, two_weeks_beside_weeks };

struct Data {
    std::vector<Bar> rows, days, weeks;
    std::vector<Bar> pairs;  // every two weeks, which the file doesn't have
    std::vector<std::pair<Stamp, Stamp>> listed;
};

// The row goes into the last one of these bars, or it begins the next one.
void add(std::vector<Bar>& bars, const Bar& row, bool begins, Stamp stamp) {
    if (begins) {
        bars.push_back(row);
        bars.back().timestamp = stamp;
        return;
    }
    Bar& bar = bars.back();
    bar.high = bar.close = row.close;
    bar.volume += row.volume;
}

Data data_of(Filed filed, Asked asked) {
    Data data;
    Stamp last_cut = 0, last_week = -1, last_pair = -1;
    bool joins = false;
    for (Stamp date = filed == Filed::cut ? on(2, 4) : on(5, 13); date <= on(7, 5); ++date) {
        if (weekday(date) > 4) continue;
        const bool off = std::any_of(std::begin(days_off), std::end(days_off),
                                     [&](const DayOff& one) { return one.date == date; });
        const Stamp opens = at(date - 1, 17), closes = at(date, off ? 12 : 16);
        for (Stamp time = opens; time < closes; time += hour) {
            const auto number = static_cast<double>(data.rows.size() + 1);
            data.rows.push_back({number, number, number, number, 1 + static_cast<double>(data.rows.size() % 5), time});
            const Bar& row = data.rows.back();
            const Stamp cut = (time - 21 * hour) / whole_day, stamp = cut * whole_day + 21 * hour;
            // The year's first Monday is 7 January, and with it the first two weeks begin.
            const Stamp week = (cut + 1 - on(1, 7)) / 7;
            const bool next_week = off && weekday(date) == 4 && asked == Asked::two_weeks_of_days;
            const Stamp pair = (week + (next_week ? 1 : 0)) / 2;
            add(data.days, row, cut != last_cut, filed == Filed::at_the_openings ? opens : stamp);
            add(data.weeks, row, week != last_week, stamp);
            add(data.pairs, row, pair != last_pair, stamp);
            last_cut = cut;
            last_week = week;
            last_pair = pair;
        }
        if (joins) data.listed.back().second = closes;
        else data.listed.emplace_back(opens, closes);
        joins = off;
    }
    return data;
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double value = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) value = bar.close; },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

constexpr const char* sites[]{"without lookahead", "with lookahead", "without lookahead, made while it runs",
                              "with lookahead, made while it runs"};

// The close that each of these requests shows on each chart bar, 0 where it shows nothing.
struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, std::size(sites)>> reads;

    explicit Script(std::string asked) : timeframe_(std::move(asked)) {
        runtime_contexts().enable_history();
        set_syminfo_type("futures");
        set_syminfo_timezone("America/Chicago");
        set_syminfo_session("1700-1600");
    }

private:
    std::string timeframe_;
    std::array<double, std::size(sites)> shown_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframe_, input_tf_, false, false);
        register_security_eval(1, timeframe_, input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) shown_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (const bool ahead : {false, true}) {
            const std::uint64_t place = ahead ? 3 : 2;
            const auto handle = service.get_or_create({100 + place, timeframe_, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe_, ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown_[place] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(shown_);
    }
};

// `others`: whether the run is told of one more day off, which has no bar on file.
bool check(Filed filed, Told told, Asked asked = Asked::days, bool others = true) {
    const auto data = data_of(filed, asked);
    const std::string name = std::string(asked == Asked::days ? "days"
                                         : asked == Asked::weeks ? "weeks"
                                         : asked == Asked::two_weeks_of_days ? "two weeks, made of days"
                                                                             : "two weeks, beside weeks on file")
        + (filed == Filed::at_the_openings ? ", bars stamped at their openings"
           : filed == Filed::at_the_closes ? ", bars stamped at 21:00 UTC in summer"
                                           : ", bars cut at 21:00 UTC all the year")
        + (told == Told::by_an_entry ? ", told by entries" : ", told by the list")
        + (others ? "" : ", of these days off alone");
    Script script(asked == Asked::days ? "D" : asked == Asked::weeks ? "W" : "2W");
    bool ready = script.set_native_security_feed("D", data.days.data(), static_cast<int>(data.days.size()));
    if (asked == Asked::weeks || asked == Asked::two_weeks_beside_weeks)
        ready = script.set_native_security_feed("W", data.weeks.data(), static_cast<int>(data.weeks.size())) && ready;
    if (told == Told::by_the_list) {
        ready = script.set_symbol_calendar(data.listed) && ready;
    } else {
        for (const DayOff& one : days_off)
            ready = script.add_session_holiday(one.written) && script.add_session_correction(one.next, one.hours)
                && ready;
        if (others) ready = script.add_session_holiday(20301225) && ready;  // behind the data
    }
    if (ready) script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", "60");
    if (!ready || !script.last_error().empty() || script.reads.size() != data.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << data.rows.size() << " chart bars, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    // Each bar closes with the number of its last row.
    const auto& bars = asked == Asked::days ? data.days : asked == Asked::weeks ? data.weeks : data.pairs;
    bool ok = true;
    for (std::size_t site = 0; site < std::size(sites); ++site) {
        std::size_t over = 0, holds = 0, early = 0, late = 0;
        std::string first;
        // The data end with the last bar.
        for (std::size_t bar = 0; bar + 1 < data.rows.size(); ++bar) {
            const auto number = static_cast<double>(bar + 1);
            while (bars[over].close <= number) ++over;  // so many bars are over with this row
            while (bars[holds].close < number) ++holds;
            const double expected = site % 2 ? bars[holds].close : over ? bars[over - 1].close : 0;
            const double got = script.reads[bar][site];
            if (got == expected) continue;
            if (!early && !late)
                first = "row " + std::to_string(bar + 1) + ": expected the bar that closes at "
                    + std::to_string(static_cast<int>(expected)) + ", got " + std::to_string(static_cast<int>(got));
            ++(got > expected ? early : late);
        }
        if (first.empty()) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] " << sites[site] << ", " << first << "; " << early << " bars too early and "
                  << late << " too late\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Filed filed : {Filed::at_the_openings, Filed::at_the_closes, Filed::cut})
        for (const Told told : {Told::by_an_entry, Told::by_the_list}) ok = check(filed, told) && ok;
    for (const Asked asked : {Asked::weeks, Asked::two_weeks_of_days, Asked::two_weeks_beside_weeks})
        for (const bool others : {true, false}) ok = check(Filed::cut, Told::by_an_entry, asked, others) && ok;
    return ok ? 0 : 1;
}
