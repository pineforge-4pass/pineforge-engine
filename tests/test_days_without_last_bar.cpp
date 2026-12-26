#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/save/run.hpp>
#include <pineforge/save/strategy.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// One day of a share stops trading ahead of its end, as where the exchange closed early, and nobody named it. No bar of
// that day has session.islastbar then, so a script that closes its trades with the flag keeps them. The run says on how
// many days that is so, of how many, and where the first of them stops (days_without_last_bar,
// docs/pages/report-schema.md): over history at the end, and live with the first bar behind such a day. It is silent
// about a day that somebody has named. On a chart of the regular hours alone where no day at all is named, the bars
// tell a history when each day ended, and only a live run has such days. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Day 0 is Monday, 8 January 2035. The clock is that of New York, five hours behind UTC, in minutes from midnight.
constexpr Stamp at(int day, int minutes) {
    return ((native_calendar::native_civil_days(2035, 1, 8) + day) * 1440 + 300 + minutes) * 60'000;
}
// The trading days are Mondays to Fridays.
constexpr int day_of(std::size_t trading_day) { return static_cast<int>(trading_day / 5 * 7 + trading_day % 5); }

struct Hours {
    int opens, closes;
};
constexpr Hours whole{240, 1200}, up_to_17{240, 1020}, by_day{570, 960}, up_to_13{570, 780};
constexpr Hours over_midnight{-420, 960}, up_to_noon{-420, 720};
// Where the run has the early and the late trading from: from `session`, with the regular hours beside it; or from
// `extended_hours`, with the kind of the chart or without; or from the kind alone, or from nowhere.
enum class Told { whole_session, extended_hours, extended_hours_alone, extended_kind, nothing, night };
enum class Named { nothing, whole_hours, regular_hours, day_off, all_days, another_day };  // the short day, or another
enum class Asks { always, in_a_request, never };

struct Row {
    std::vector<Hours> dates{whole, whole, up_to_17, whole, whole};  // when each trading day has bars
    Told told = Told::whole_session;
    Named named = Named::nothing;
    Asks asks = Asks::always;
    std::string chart = "15";
    std::size_t history = 0;  // a live run begins behind so many dates; 0 is a run over history
    bool loaded = false;      // the live run is saved there and goes on in another program
    bool by_profile = false;  // the run has the days off of a market profile
};

struct Script final : source::PineStrategyHost {
    bool taken = true;           // every setting
    std::vector<Stamp> flagged;  // the bars with the flag

    explicit Script(const Row& row) : asks_(row.asks) {
        const auto tell = [this](const char* name, const char* value) { taken &= set_syminfo_string(name, value); };
        const bool all = row.told == Told::whole_session;
        set_syminfo_timezone("America/New_York");
        set_syminfo_session(row.told == Told::night ? "1700-1600" : all ? "0400-2000" : "0930-1600");
        const bool by_kind = all || row.told == Told::extended_hours || row.told == Told::extended_kind
            || row.told == Told::night;
        tell("session_kind", by_kind ? "extended" : "regular");
        if (all) tell("regular_hours", "0930-1600");
        if (row.told == Told::extended_hours || row.told == Told::extended_hours_alone)
            tell("extended_hours", "0400-2000");
        if (row.named == Named::whole_hours) taken &= add_session_correction(20350110, "0400-1700");
        if (row.named == Named::regular_hours) taken &= add_session_correction(20350110, "0930-1300");
        if (row.named == Named::day_off) taken &= add_session_holiday(20350110);
        if (row.named == Named::another_day) taken &= add_session_holiday(20350219);
        if (row.by_profile) set_syminfo_metadata("days_off_until", 20351231);
        SessionDates listed;
        for (std::size_t i = 0; i < row.dates.size(); ++i)
            listed.emplace_back(at(day_of(i), whole.opens), at(day_of(i), whole.closes));
        if (row.named == Named::all_days) taken &= set_symbol_calendar(std::move(listed));
    }
    // It keeps nothing that a later bar needs.
    bool save_script_state(save::Writer&) const override { return true; }
    bool load_script_state(save::Reader&) override { return true; }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_ == Asks::in_a_request) register_security_eval(0, input_tf_, input_tf_, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { ask(bar); }
    void on_source_bar(const Bar& bar) override {
        if (asks_ == Asks::always) ask(bar);
    }
    void ask(const Bar& bar) {
        if (session_islastbar_) flagged.push_back(bar.timestamp);
    }

    const Asks asks_;
};

std::vector<Bar> bars_of(const Row& row) {
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < row.dates.size(); ++i)
        for (int time = row.dates[i].opens; time < row.dates[i].closes; time += 15)
            bars.push_back({100, 100, 100, 100, 1, at(day_of(i), time)});
    return bars;
}

struct Got {
    std::string said, hint;  // at the end: the facts that the run names, and the words
    Stamp with = 0;          // the live bar with which it said so
    int without = 0;         // so many days had no bar with the flag, but for the last one
    std::string broken;      // an error
};

void read_warning(Script& script, Got& got) {
    got.said = got.hint = {};
    const auto list = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    for (const auto& warning : list.items) {
        if (warning.at("code").text() != "days_without_last_bar") continue;
        auto args = warning.at("args");
        got.hint += args.at("hint").text();
        args.members.erase("hint");
        got.said += args.dump();
    }
}

Got play(const Row& row) {
    const auto bars = bars_of(row);
    Script begun(row), loaded(row);
    Script* script = &begun;
    Got got;
    if (!begun.taken || !loaded.taken) {
        got.broken = "a setting was refused";
        return got;
    }
    if (!row.history) {
        begun.run(bars.data(), static_cast<int>(bars.size()), "15", row.chart);
        read_warning(begun, got);
    } else {
        int known = 0;
        while (bars[static_cast<std::size_t>(known)].timestamp < at(day_of(row.history), 0)) ++known;
        if (!begun.stream_begin(bars.data(), known, "15", row.chart)) {
            got.broken = begun.last_error();
            return got;
        }
        if (row.loaded) {
            save::FileWriter file({"this build", "these settings", 0, 0});
            save::save_run(begun, file);
            const std::string bytes = file.finish();
            save::FileReader state(bytes);
            save::load_run(loaded, bars.data(), known, "15", row.chart, state);
            state.done();
            loaded.flagged = begun.flagged;
            script = &loaded;
        }
        read_warning(*script, got);
        for (auto i = static_cast<std::size_t>(known); i < bars.size() && got.broken.empty(); ++i) {
            const auto before = got.said;
            // Where a day stops early a live run waits for a bar, unless it hears that nothing traded.
            if (!script->stream_advance_time(bars[i].timestamp) || !script->stream_push_bar(bars[i]))
                got.broken = "a live bar was refused";
            read_warning(*script, got);
            if (got.said != before) got.with = bars[i].timestamp;
        }
    }
    if (!script->last_error().empty()) got.broken = script->last_error();
    for (std::size_t i = 0; i + 1 < row.dates.size(); ++i) {
        const auto opens = at(day_of(i), row.dates[i].opens), closes = at(day_of(i), row.dates[i].closes);
        bool has_one = false;
        for (const auto stamp : script->flagged) has_one |= opens <= stamp && stamp < closes;
        got.without += !has_one;
    }
    return got;
}
}  // namespace

int main() {
    // expectation corrected: "..., or take a market profile, which has them all" -> "a market profile that has them",
    // because most markets have none, and that of US shares has its short days from 2019 on alone
    // (share/pineforge/market-profiles).
    // expectation corrected: "no last bar either, unless the exchange closed early" -> "unless it knows the early
    // close", because TradingView counts a short day of a US share before July 2019 as a whole one, and whoever named
    // it had a last bar that TradingView doesn't have.
    // expectation corrected: "your days off" -> all of them, also those ahead of the data, because beside a named one
    // every other weekday counts as a trading day, and the first week and month begin with them. Beside a market
    // profile nothing of them, because a list of one's own takes the place of the profile's.
    const auto words = [](bool by_profile) {
        return std::string("a day whose bars stop ahead of its end has none with session.islastbar, so what a script"
                           " closes there stays open. TradingView gives such a day no last bar either, unless it knows"
                           " the early close, as that of a US share from July 2019 on. Name all short days of that kind"
                           " with their hours in session_corrections, such as 20251128=0930-1300")
            + (by_profile ? "" : ", and all days off in session_holidays, also those of the same year ahead of your"
                                 " first bar, such as 1 January, or take a market profile that has them"
                                 " (--market-profile)")
            + "; any other one only if you want the exchange's own hours";
    };
    // Trading day 2 is Wednesday, 10 January. The last day of the data can still go on, so it doesn't count.
    const std::string one_of_four = R"({"days":1,"first_day":"2035-01-10","first_time":"16:45","of_days":4})";
    const std::string live_day = R"({"first_day":"2035-01-10","first_time":"16:45"})";
    struct Case {
        const char* name;
        std::function<void(Row&)> change;
        std::string says;  // nothing if empty
        int without;       // so many days have no bar with the flag
        int with_day;      // a live run says it with the first bar of this trading day; 0 is ahead of all live bars
    };
    const auto regular_hours_alone = [](Row& row) {
        row.told = Told::nothing;
        row.dates = {by_day, by_day, up_to_13, by_day, by_day};
    };
    const std::vector<Case> cases{
        {"session 0400-2000 with regular_hours 0930-1600", [](Row&) {}, one_of_four, 1, 0},
        {"session 0930-1600 with extended_hours 0400-2000",
         [](Row& row) { row.told = Told::extended_hours; }, one_of_four, 1, 0},
        {"the same, and the bars tell that the chart has early and late trading",
         [](Row& row) { row.told = Told::extended_hours_alone; }, one_of_four, 1, 0},
        {"the bars tell when late trading ends, too", [](Row& row) { row.told = Told::nothing; }, one_of_four, 1, 0},
        {"a thin share", [](Row& row) { row.dates = {whole, {600, 1185}, {240, 1110}, {570, 960}, whole}; },
         R"({"days":3,"first_day":"2035-01-09","first_time":"19:30","of_days":4})", 3, 0},
        {"a day that stops ahead of the regular hours", [](Row& row) {
            row.told = Told::extended_hours;
            row.dates[2] = {240, 555};
        }, R"({"days":1,"first_day":"2035-01-10","first_time":"09:00","of_days":4})", 1, 0},
        {"a request alone asks for the flag", [](Row& row) { row.asks = Asks::in_a_request; }, one_of_four, 1, 0},
        {"a chart of hours joined from the same bars", [](Row& row) { row.chart = "60"; },
         R"({"days":1,"first_day":"2035-01-10","first_time":"16:00","of_days":4})", 1, 0},
        {"the regular hours alone, and a day off is named", [&](Row& row) {
            regular_hours_alone(row);
            row.named = Named::another_day;
        }, R"({"days":1,"first_day":"2035-01-10","first_time":"12:45","of_days":4})", 1, 0},
        {"the same, and the day off is one of a market profile", [&](Row& row) {
            regular_hours_alone(row);
            row.named = Named::another_day;
            row.by_profile = true;
        }, R"({"days":1,"first_day":"2035-01-10","first_time":"12:45","of_days":4})", 1, 0},
        {"the regular hours alone, and no day is named", regular_hours_alone, {}, 0, 0},

        {"the day comes with the feed", [](Row& row) { row.history = 2; }, live_day, 1, 3},
        {"the day comes with the feed, the regular hours alone, and no day is named", [&](Row& row) {
            regular_hours_alone(row);
            row.history = 2;
        }, R"({"first_day":"2035-01-10","first_time":"12:45"})", 1, 3},
        {"the day ends a live run's history", [](Row& row) { row.history = 3; }, live_day, 1, 3},
        {"the same in a run that was saved there and loaded", [](Row& row) {
            row.history = 3;
            row.loaded = true;
        }, live_day, 1, 3},
        // It is said once.
        {"such a day in a live run's history and another one behind it", [](Row& row) {
            row.dates = {whole, up_to_17, whole, up_to_17, whole};
            row.history = 3;
        }, R"({"days":1,"first_day":"2035-01-09","first_time":"16:45","of_days":2})", 2, 0},

        // Late trading ends as much sooner as the day does, at 17:00.
        {"the day is named with its regular hours", [](Row& row) {
            row.told = Told::extended_hours;
            row.named = Named::regular_hours;
        }, {}, 0, 0},
        {"the day is named with its whole hours", [](Row& row) { row.named = Named::whole_hours; }, {}, 0, 0},
        {"the same, and its bars stop at 16:00", [](Row& row) {
            row.named = Named::whole_hours;
            row.dates[2].closes = 960;
        }, {}, 1, 0},
        {"the day is named as a day off", [](Row& row) { row.named = Named::day_off; }, {}, 1, 0},
        {"the list of all trading days has the day up to 20:00", [](Row& row) { row.named = Named::all_days; },
         {}, 1, 0},
        {"the kind alone is told", [](Row& row) { row.told = Told::extended_kind; }, one_of_four, 1, 0},
        {"the script never asks for the flag", [](Row& row) { row.asks = Asks::never; }, {}, 4, 0},
        {"the data end on that day", [](Row& row) { row.dates.resize(3); }, {}, 0, 0},
        // There the data tell the last bar of a day, here on a Friday that stops at noon.
        {"hours over midnight", [](Row& row) {
            row.told = Told::night;
            row.dates.assign(7, over_midnight);
            row.dates[4] = up_to_noon;
        }, {}, 0, 0},
    };
    bool ok = true;
    for (const auto& one : cases) {
        Row row;
        one.change(row);
        Got got;
        try {
            got = play(row);
        } catch (const std::exception& error) {
            got.broken = error.what();
        }
        if (!got.broken.empty()) {
            std::cerr << "NOT COMPARED [" << one.name << "]: expected no error, got '" << got.broken << "'\n";
            ok = false;
            continue;
        }
        const auto compare = [&](const char* what, const auto& want, const auto& found) {
            if (want == found) return;
            std::cerr << "FAIL [" << one.name << "] " << what << ": expected '" << want << "', got '" << found << "'\n";
            ok = false;
        };
        compare("what it says", one.says, got.said);
        compare("the words", one.says.empty() ? std::string() : words(row.by_profile), got.hint);
        const auto opens = row.dates[static_cast<std::size_t>(one.with_day)].opens;
        compare("the bar with which it says so",
                one.with_day ? at(day_of(static_cast<std::size_t>(one.with_day)), opens) : Stamp{0}, got.with);
        compare("the days without the flag", one.without, got.without);
    }
    return ok ? 0 : 1;
}
