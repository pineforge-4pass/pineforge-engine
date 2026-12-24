#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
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

// With hours such as 1500-0500,0845-1345 a day begins with the night ahead of it, a Monday's on Friday's evening. The
// midnight of another place can lie in between, at 14:00. A file dated by it can stamp each day an hour ahead of its
// night, or behind its close: both files have a bar at each of these stamps, on a Friday, too. "The days off on the
// list of all trading days tell it ... So does the first bar, if it lies ahead of the first day on that list, for it
// can only be that day's. If the last one lies behind the last day on it, each has ended at its stamp. Else shorter
// bars tell it by their prices, or the exchange's own weeks and months" (docs/pages/mtf.md). Then a request for two
// days, a week, two weeks or a month reads what it reads from the same days at their openings, with lookahead and
// without, whether the script's text names it or the script makes it while it runs. So it is on a chart of these days
// and on one that the run joins from them, whose bars open at the same times then, and also where that midnight lies an
// hour earlier in the other half of the year. Three days end early, two of them by hours of their own as well, and the
// stamp behind such a close is still one ahead of the next night. The run is silent.
//
// "Where nothing does, each day counts for the date of its stamp, and the run warns of it" (the same page). Its two
// ways out are played here, too: the same days at their openings, and shorter bars beside them. The dates and the
// prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first_date = on(2, 3), last_date = on(6, 27);  // from a Monday to a Friday
constexpr Stamp friday_off = on(4, 11), monday_off = on(5, 5);
constexpr Stamp early_close = on(2, 19);   // a Wednesday that ends an hour earlier, by the list
constexpr Stamp clocks_change = on(3, 9);  // a Sunday
// Two Fridays that end an hour earlier, by the list and by hours of their own. The first one ends a month, too.
constexpr std::pair<Stamp, int> early_fridays[]{{on(2, 28), 20310228}, {on(3, 28), 20310328}};
constexpr bool ends_early(Stamp date) {
    return date == early_close || date == early_fridays[0].first || date == early_fridays[1].first;
}

// All times are minutes from midnight.
struct Market {
    const char *hours, *zone;
    int behind_utc;
    int opens, night_ends;  // the night, from the evening of the last trading date before
    int day_opens, closes;
    int stamp;  // where the file has its days, in the break ahead of the evening
    const char* short_hours;  // of a day that ends an hour earlier

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
};
constexpr Market markets[]{
    {"1500-0500,0845-1345", "Etc/GMT-8", -480, 900, 300, 525, 825, 840, "1500-0500,0845-1245"},
    {"1500-0500,0845-1345:23456", "Etc/GMT-8", -480, 900, 300, 525, 825, 840, "1500-0500,0845-1245"},
    {"1700-0100,0900-1500", "UTC", 0, 1020, 60, 540, 900, 960, "1700-0100,0900-1400"}};

enum class Stamped { opening, ahead, ended };
constexpr const char* stamp_names[]{"at their openings", "ahead of their nights", "behind their closes"};

// What can tell where each day lies: a list of all trading days, or other bars of the symbol. In the list with evenings
// off a day behind a day off opens on the evening of that one. In the others it opens on the last trading date's.
enum class Told {
    nothing, list_from_the_first_day, list_up_to_the_last_day, longer_list, list_with_evenings_off, weeks, months,
    shorter_bars
};
constexpr Told all_told[]{Told::nothing, Told::list_from_the_first_day, Told::list_up_to_the_last_day,
                          Told::longer_list, Told::list_with_evenings_off, Told::weeks, Told::months,
                          Told::shorter_bars};
constexpr const char* told_names[]{"nothing", "a list from the first day on", "a list up to the last day",
                                   "a list that begins earlier and ends later",
                                   "such a list with nights on the evenings of days off", "weeks on file",
                                   "months on file", "shorter bars"};
constexpr bool is_list(Told told) {
    return Told::list_from_the_first_day <= told && told <= Told::list_with_evenings_off;
}
bool tells(Told told, Stamped stamped) {
    if (told == Told::list_from_the_first_day) return stamped == Stamped::ahead;
    if (told == Told::list_up_to_the_last_day) return stamped == Stamped::ended;
    return told != Told::nothing && told != Told::longer_list;
}

constexpr const char* requested[]{"2D", "W", "2W", "M"};
// Each of them with lookahead, on the even places, and without: first those of the script's text, then those that are
// made while it runs.
constexpr int in_text = 2 * static_cast<int>(std::size(requested));
constexpr std::size_t week_ahead = 2;
using Looks = std::array<double, 2 * in_text>;

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) price = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Looks> looks;  // by chart bar
    std::vector<Stamp> times;  // the same

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    double made(int id) {
        const std::string timeframe = requested[id / 2];
        const auto place = static_cast<std::uint64_t>(in_text + id);
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, id % 2 == 0, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < in_text; ++id)
            register_security_eval(id, requested[id / 2], input_tf_, id % 2 == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 == 0) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        for (int id = 0; id < in_text; ++id) known_[static_cast<std::size_t>(in_text + id)] = made(id);
        looks.push_back(known_);
        times.push_back(bar.timestamp);
    }

    Looks known_{};
};

struct Files {
    std::vector<Bar> days, weeks, months, shorter;
    SessionDates list;
};

// Only beside a list are there days off and early closes, so without one nobody has to name them.
Files files(const Market& market, Stamped stamped, bool changes, Told told) {
    const bool listed = is_list(told);
    Files made;
    Stamp week = -1, month = -1, before = first_date - 17;
    double number = 0;
    for (Stamp date = first_date - 14; date <= last_date + 14; ++date) {
        if (weekday(date) > 4 || (listed && (date == friday_off || date == monday_off))) continue;
        const Stamp traded = std::exchange(before, date), weekday_before = date - (weekday(date) == 0 ? 3 : 1);
        const Stamp night = told == Told::list_with_evenings_off ? weekday_before : traded;
        const Stamp opens = market.at(night, market.opens);
        const bool left_out = (told == Told::list_from_the_first_day && date < first_date)
            || (told == Told::list_up_to_the_last_day && date > last_date);
        if (listed && !left_out)
            made.list.emplace_back(opens, market.at(date, market.closes - (ends_early(date) ? 60 : 0)));
        if (date < first_date || date > last_date) continue;
        const auto in_the_break = [&](Stamp its) {
            return market.at(its, market.stamp - (changes && its > clocks_change ? 60 : 0));
        };
        ++number;
        const auto priced = [&](Stamp stamp) { return Bar{number, number, number, number, 1, stamp}; };
        made.days.push_back(priced(stamped == Stamped::opening ? opens
                                       : in_the_break(stamped == Stamped::ahead ? night : date)));
        const auto add = [&](std::vector<Bar>& bars, Stamp& held, Stamp now) {
            if (std::exchange(held, now) != now) bars.push_back(priced(opens));
            bars.back().high = bars.back().close = number;
        };
        add(made.weeks, week, (date - first_date) / 7);
        add(made.months, month, native_calendar::native_civil_date(date).month);
        if (told != Told::shorter_bars) continue;
        for (int at = market.opens; at < 1440 + market.night_ends; at += 30)
            made.shorter.push_back(priced(market.at(night, at)));
        for (int at = market.day_opens; at < market.closes; at += 30)
            made.shorter.push_back(priced(market.at(date, at)));
    }
    return made;
}

struct Result {
    std::vector<Looks> looks;
    std::vector<Stamp> times;
    std::string said, error;
    bool warns() const { return said.find("\"days_stamped_at_a_close\"") != std::string::npos; }
};
Result run(const Market& market, Stamped stamped, bool changes, Told told, const char* chart) {
    const auto given = files(market, stamped, changes, told);
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    Script script(market);
    bool taken = told == Told::nothing ? true
        : told == Told::weeks ? script.set_native_security_feed("1W", given.weeks.data(), count(given.weeks))
        : told == Told::months ? script.set_native_security_feed("1M", given.months.data(), count(given.months))
        : told == Told::shorter_bars
            ? script.set_aux_security_feed(given.shorter.data(), count(given.shorter), "30")
            : script.set_symbol_calendar(given.list);
    if (is_list(told))
        for (const auto& friday : early_fridays)
            taken = script.add_session_correction(friday.second, market.short_hours) && taken;
    if (taken) script.run(given.days.data(), count(given.days), "1D", chart);
    std::string error = taken ? script.last_error() : "the run has refused what tells it";
    if (error.empty() && script.looks.empty()) error = "no chart bar has run";
    return {script.looks, script.times, strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)), error};
}

std::string scene_of(const Market& market, Stamped stamped, bool changes, Told told, const char* chart) {
    return std::string("[") + market.hours + ", a chart of " + chart + ", days "
        + stamp_names[static_cast<int>(stamped)] + (changes ? ", an hour earlier from March on" : "") + ", "
        + told_names[static_cast<int>(told)] + "] ";
}

// The measure: the same days at their openings. The first week has the days 1 to 5, and with lookahead a chart of days
// shows its price from the first one on.
bool right_from_openings(const Result& want, const std::string& scene, const char* chart) {
    if (!want.error.empty()) {
        std::cerr << "NOT COMPARED " << scene << '\'' << want.error << "'\n";
        return false;
    }
    bool ok = true;
    if (std::string(chart) == "1D")
        for (std::size_t day = 0; day < 6; ++day)
            if (const double price = day < 5 ? 5 : 10; want.looks[day][week_ahead] != price) {
                ok = false;
                std::cerr << "FAIL " << scene << "\"W\" with lookahead, chart bar " << day + 1 << ": expected " << price
                          << ", got " << want.looks[day][week_ahead] << '\n';
            }
    if (!want.warns()) return ok;
    std::cerr << "FAIL " << scene << "expected no warning, got " << want.said << '\n';
    return false;
}

bool check(const Market& market, Stamped stamped, bool changes, Told told, const char* chart, const Result& want) {
    const auto scene = scene_of(market, stamped, changes, told, chart);
    const auto got = run(market, stamped, changes, told, chart);
    if (!got.error.empty() || want.looks.size() != got.looks.size()) {
        std::cerr << "NOT COMPARED " << scene << want.looks.size() << " and " << got.looks.size() << " chart bars, '"
                  << got.error << "'\n";
        return false;
    }
    const bool told_apart = tells(told, stamped);
    // Days that lie ahead of their nights are read a day early where nothing tells it.
    const bool right = told_apart || stamped == Stamped::ended;
    bool same = true;
    for (std::size_t bar = 0; right && bar < got.looks.size() && same; ++bar)
        for (std::size_t id = 0; id < got.looks[bar].size(); ++id) {
            if (got.looks[bar][id] == want.looks[bar][id]) continue;
            same = false;
            std::cerr << "FAIL " << scene << '"' << requested[id % in_text / 2] << '"'
                      << (id % 2 == 0 ? " with lookahead" : "") << (id < in_text ? "" : ", made while it runs")
                      << ", chart bar " << bar + 1 << ": expected " << want.looks[bar][id]
                      << " as from days at their openings, got " << got.looks[bar][id] << '\n';
        }
    // A chart of days keeps the stamps of its file. One that the run joins from them opens with their trading.
    if (right && std::string(chart) != "1D" && got.times != want.times) {
        same = false;
        const auto apart = std::mismatch(got.times.begin(), got.times.end(), want.times.begin());
        std::cerr << "FAIL " << scene << "chart bar " << apart.first - got.times.begin() + 1 << ": expected to open at "
                  << *apart.second << " as from days at their openings, got " << *apart.first << '\n';
    }
    const bool named = got.said.find("stamped between a session's close and the next evening") != std::string::npos;
    if (got.warns() == !told_apart && named == !told_apart) return same;
    std::cerr << "FAIL " << scene << "expected " << (told_apart ? "no warning" : "a warning about these stamps")
              << ", got " << got.said << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Told told : all_told)
            for (const char* const chart : {"1D", "2D", "1W"}) {
                const auto want = run(market, Stamped::opening, false, told, chart);
                ok = right_from_openings(want, scene_of(market, Stamped::opening, false, told, chart), chart) && ok;
                for (const Stamped stamped : {Stamped::ahead, Stamped::ended})
                    for (const bool changes : {false, true})
                        ok = check(market, stamped, changes, told, chart, want) && ok;
            }
    return ok ? 0 : 1;
}
