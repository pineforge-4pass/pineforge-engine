#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart of the run's own weeks with the exchange's daily bars beside it. A request for two weeks, four weeks or a
// month is made of those days there. "No request shows a price from behind the chart bar's end" (docs/pages/mtf.md).
// That goes for the week with which such a period ends, too, where a day off lies at its edge or in it:
//
// On hours with a night apart from the day, Tuesday's bar opens on Friday's evening if the Monday between them is off,
// and by the hours that evening is Monday's. Nobody has told the run of the day off. But the chart's week is stamped at
// midnight of Tuesday, and "that stamp says that the weekday before it was off" (docs/pages/timeframes.md). So a month
// that ends with this Monday has Friday's price for its last one.
//
// A file can also stamp each day at its close. The run has a list of all trading days, and a Thursday is off in the
// last week of two, of four and of a month. Two or four weeks in which every day traded have the price of their last
// Friday all the same.
//
// Each request stands in the script's text, and the script makes it once more while it runs. The dates and the prices
// are made up: each day trades at its number, counted from 1 on over all days of the week.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month; }

constexpr std::array<const char*, 3> timeframes{"1M", "2W", "4W"};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) price = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

using Shown = std::array<double, 2 * timeframes.size()>;  // of the requests in the text, then of those made in the run

struct Script final : source::PineStrategyHost {
    std::vector<Shown> shown;  // by the chart bar

    Script(const char* hours, const char* zone) {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    Shown now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const char* const timeframe : timeframes) register_security_eval(id++, timeframe, input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < timeframes.size(); ++i) {
            const auto handle = service.get_or_create({i + 1, timeframes[i], service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframes[i], false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[timeframes.size() + i] = dynamic_cast<const Made&>(service.published(handle)).price;
        }
        shown.push_back(now_);
    }
};

struct Scene {
    std::string name;
    const char *hours, *zone;
    int behind_utc, evening, closes;  // in minutes; a day opens on the evening before it, or before the days off
    Stamp first, last, off;           // a Monday, a Friday and the day off
    bool on_last_evening;             // whether a day opens on the evening of the last one that traded
    bool days_at_closes, told;
    enum Week { midnight, midnight_by_utc, opening } week;  // of its first day that traded
};

bool check(const Scene& scene) {
    const auto at = [&](Stamp date, int minutes) { return (date * 1440 + scene.behind_utc + minutes) * minute; };
    const auto trades = [&](Stamp date) { return weekday(date) < 5 && date != scene.off; };
    std::vector<Bar> days, weeks;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Stamp> newest;  // the last day of each chart bar
    for (Stamp date = scene.first; date <= scene.last; ++date) {
        if (!trades(date)) continue;
        const auto price = static_cast<double>(date - scene.first + 1);
        Stamp evening = date - 1;
        while (scene.on_last_evening && !trades(evening)) --evening;
        const Stamp opens = at(evening, scene.evening), closes = at(date, scene.closes);
        list.emplace_back(opens, closes);
        days.push_back({price, price, price, price, 1, scene.days_at_closes ? closes : opens});
        if (newest.empty() || date - newest.back() > weekday(date)) {
            weeks.push_back({price, price, price, price, 1, scene.week == Scene::opening ? opens
                                 : scene.week == Scene::midnight ? at(date, 0) : date * 1440 * minute});
            newest.push_back(date);
        }
        weeks.back().high = weeks.back().close = price;
        newest.back() = date;
    }
    Script script(scene.hours, scene.zone);
    const bool taken = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()))
        && (!scene.told || script.set_symbol_calendar(list));
    if (taken) script.run(weeks.data(), static_cast<int>(weeks.size()), "1W", "1W");
    if (!taken || !script.last_error().empty() || script.shown.size() != weeks.size()) {
        std::cerr << "NOT COMPARED [" << scene.name << "] " << script.shown.size() << " of " << weeks.size()
                  << " chart bars, '" << script.last_error() << "'\n";
        return false;
    }
    // Several weeks count from the first Monday of the year. The price of the last bar of them that is over with a
    // chart bar, or 0 if a day was off in it or the data begin inside it.
    auto monday = native_calendar::native_civil_days(native_calendar::native_civil_date(scene.first).year, 1, 1);
    while (weekday(monday)) ++monday;
    const auto whole_weeks = [&](std::size_t bar, Stamp held) {
        const Stamp ends = ((newest[bar] - monday) / 7 + 1) / held * held - 1, begins = ends + 1 - held;
        const Stamp given = (newest.front() - monday) / 7, off = (scene.off - monday) / 7;
        const bool whole = begins >= given && (off < begins || off > ends);
        return whole ? weeks[static_cast<std::size_t>(ends - given)].close : 0;
    };
    bool ok = true;
    for (std::size_t request = 0; request < script.shown.front().size(); ++request) {
        const std::size_t asks = request % timeframes.size();
        for (std::size_t bar = 0; bar < weeks.size(); ++bar) {
            const double got = script.shown[bar][request], end = weeks[bar].close;
            // The last month that is over: the one behind it begins with the next day that trades, or later.
            Stamp over = newest[bar];
            const auto next_day = [&](Stamp date) {
                do ++date; while (!trades(date));
                return date;
            };
            while (over >= scene.first && (!trades(over) || month_of(next_day(over)) == month_of(over))) --over;
            const double month = over < scene.first ? 0 : static_cast<double>(over - scene.first + 1);
            const bool of_month = asks == 0 && !scene.days_at_closes;
            const double whole = asks > 0 && scene.days_at_closes ? whole_weeks(bar, asks == 1 ? 2 : 4) : 0;
            if (of_month ? got == month : whole > 0 ? got == whole : got <= end) continue;
            ok = false;
            std::cerr << "FAIL [" << scene.name << "] \"" << timeframes[asks] << '"'
                      << (request < timeframes.size() ? "" : ", made while it runs") << ", chart bar " << bar + 1
                      << ", whose last day is number " << end << ": expected "
                      << (of_month ? "the month up to number " + std::to_string(month)
                              : whole > 0 ? "the weeks up to number " + std::to_string(whole) : "no later day")
                      << ", got " << got << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    const auto on = [](int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); };
    bool ok = true;
    // The last day of March is a Monday, and it is off.
    for (const auto week : {Scene::midnight, Scene::midnight_by_utc})
        for (const bool east : {true, false})
            ok &= check({std::string("a night apart, ") + (east ? "1500-0500,0845-1345" : "1700-0100,0900-1500")
                             + ", weeks stamped at midnight" + (week == Scene::midnight ? "" : " by UTC"),
                         east ? "1500-0500,0845-1345" : "1700-0100,0900-1500:23456", east ? "Etc/GMT-8" : "Etc/GMT+1",
                         east ? -480 : 60, east ? 900 : 1020, east ? 825 : 900, on(2031, 2, 3), on(2031, 4, 25),
                         on(2031, 3, 31), true, false, false, week});
    // The Friday behind this Thursday ends November, and its week is the 48th of the year.
    for (const auto week : {Scene::opening, Scene::midnight, Scene::midnight_by_utc})
        for (const int closes : {960, 1020})
            ok &= check({std::string("days stamped at their closes, ") + (closes == 960 ? "1700-1600" : "1800-1700")
                             + ", weeks stamped at " + (week == Scene::opening ? "the opening" : "midnight")
                             + (week == Scene::midnight_by_utc ? " by UTC" : ""),
                         closes == 960 ? "1700-1600" : "1800-1700", "Etc/GMT+6", 360, closes + 60, closes,
                         on(2024, 9, 30), on(2024, 12, 20), on(2024, 11, 28), false, true, true, week});
    return ok ? 0 : 1;
}
