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

// The chart of a share in New York has bars from 04:00 to 20:00, its hours are 09:30 to 16:00, and nobody told the run
// when late trading ends. At 16:00 a live run knows no later bar yet. So it gives session.islastbar to the bar that
// gets there, and its backtest gives it to the last late one (docs/pages/live-surface.md): a script that closes its
// trades with the flag would close them hours apart in the two. Such a live run doesn't begin. Where the script asks
// for the flag later, or the first late bar comes with the feed, it goes on and says so once, at the bar that has the
// flag (docs/pages/report-schema.md). Main begins every one of these runs and says nothing. The dates and the prices
// are made up.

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
constexpr Hours regular{570, 960}, whole{240, 1200};
enum class Told { nothing, extended_hours, whole_session, regular_kind, extended_kind, all_days, own_hours };
enum class Asks { always, in_a_request, behind_the_start, never };
enum class Run { live, loaded, history };

struct Row {
    std::vector<Hours> dates{whole, whole, whole};  // when each trading day of the history has bars
    Hours feed = whole;                             // the same for the two days behind it
    Told told = Told::nothing;
    Asks asks = Asks::always;
    Run run = Run::live;
};

struct Script final : source::PineStrategyHost {
    bool taken = true;  // every setting
    int ended = 0;      // so many bars had the flag

    explicit Script(const Row& row) : asks_(row.asks), feed_from_(at(day_of(row.dates.size()), 0)) {
        const auto tell = [this](const char* name, const char* value) { taken &= set_syminfo_string(name, value); };
        set_syminfo_timezone("America/New_York");
        set_syminfo_session(row.told == Told::whole_session ? "0400-2000" : "0930-1600");
        if (row.told == Told::extended_hours) tell("extended_hours", "0400-2000");
        if (row.told == Told::regular_kind) tell("session_kind", "regular");
        if (row.told == Told::extended_kind || row.told == Told::whole_session) tell("session_kind", "extended");
        if (row.told == Told::whole_session) tell("regular_hours", "0930-1600");
        SessionDates listed;
        for (std::size_t i = 0; i < row.dates.size() + 2; ++i) {
            const int day = day_of(i);
            if (row.told == Told::own_hours) taken &= add_session_correction(20350108 + day, "0930-2000");
            listed.emplace_back(at(day, whole.opens), at(day, whole.closes));
        }
        if (row.told == Told::all_days) taken &= set_symbol_calendar(std::move(listed));
    }
    // It keeps nothing that a later bar needs.
    bool save_script_state(save::Writer&) const override { return true; }
    bool load_script_state(save::Reader&) override { return true; }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_ == Asks::in_a_request) register_security_eval(0, input_tf_, input_tf_, false);
    }
    void evaluate_security(int, const Bar&, bool) override { ask(); }
    void on_source_bar(const Bar& bar) override {
        if (asks_ == Asks::always || (asks_ == Asks::behind_the_start && bar.timestamp >= feed_from_)) ask();
    }
    void ask() {
        if (session_islastbar_) ++ended;
    }

    const Asks asks_;
    const Stamp feed_from_;
};

std::vector<Bar> bars_of(const Row& row) {
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < row.dates.size() + 2; ++i) {
        const Hours& hours = i < row.dates.size() ? row.dates[i] : row.feed;
        for (int time = hours.opens; time < hours.closes; time += 15)
            bars.push_back({100, 100, 100, 100, 1, at(day_of(i), time)});
    }
    return bars;
}

struct Got {
    std::string refusal;  // the code, its arguments and the words, if the run didn't begin
    std::string said;     // at the end: which bar had the flag, and the words
    Stamp bar = 0;        // the one with which it said so
    std::string broken;   // any other error
};

std::string said_by(Script& script) {
    std::string text;
    const auto list = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    for (const auto& warning : list.items) {
        if (warning.at("code").text() != "day_ended_at_regular_close") continue;
        const auto& args = warning.at("args");
        text += args.at("first_day").text() + ' ' + args.at("first_time").text() + ", " + args.at("hint").text();
    }
    return text;
}

Got play(const Row& row) {
    const auto bars = bars_of(row);
    int known = 0;
    while (bars[static_cast<std::size_t>(known)].timestamp < at(day_of(row.dates.size()), 0)) ++known;
    Script begun(row), loaded(row);
    Got got;
    if (!begun.taken || !loaded.taken) {
        got.broken = "a setting was refused";
        return got;
    }
    if (row.run == Run::history) {
        begun.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        got.said = said_by(begun);
        got.broken = begun.last_error();
        return got;
    }
    if (!begun.stream_begin(bars.data(), known, "15", "15")) {
        auto* const handle = static_cast<BacktestEngine*>(&begun);
        got.refusal = std::string(strategy_get_last_error_code(handle)) + ' ' + strategy_get_last_error_args(handle)
            + ' ' + strategy_get_last_error(handle);
        return got;
    }
    Script* script = &begun;
    if (row.run == Run::loaded) {
        save::FileWriter file({"this build", "these settings", 0, 0});
        save::save_run(begun, file);
        const std::string bytes = file.finish();
        save::FileReader state(bytes);
        save::load_run(loaded, bars.data(), known, "15", "15", state);
        state.done();
        script = &loaded;
    }
    got.said = said_by(*script);
    for (auto i = static_cast<std::size_t>(known); i < bars.size(); ++i) {
        if (!script->stream_push_bar(bars[i])) {
            got.broken = script->last_error();
            return got;
        }
        const auto now = said_by(*script);
        if (now != got.said) got.bar = bars[i].timestamp;
        got.said = now;
    }
    return got;
}
}  // namespace

int main() {
    // What a program can do about it stands in both, with a share in New York as the example.
    const std::string refused =
        "symbol_metadata_rejected {\"field\":\"session\"} the chart has late bars, and nobody said when late trading"
        " ends. The script asks for session.islastbar: a live run would give it at the regular close of each day, its"
        " backtest with the last late bar, and what the script closes there would close hours apart in the two. So the"
        " run doesn't begin. Say when late trading ends, for a share in New York with --market-profile"
        " us-shares-extended or \"extended_hours\": \"0400-2000\". If these are odd bars of a regular chart, set"
        " session_kind to regular";
    const std::string words =
        " 15:45, the day has ended here for this run; its backtest ends it with the last late bar, if one comes. Say"
        " when late trading ends, for a share in New York with --market-profile us-shares-extended, and begin a new"
        " run";
    constexpr int doesnt_begin = -1, nothing = -2;
    struct Case {
        const char* name;
        std::function<void(Row&)> change;
        int says;  // the trading day at whose regular close the run says it, or one of these two
    };
    const std::vector<Case> cases{
        {"late bars on every date", [](Row&) {}, doesnt_begin},
        {"the same on a chart that is called an extended one", [](Row& row) { row.told = Told::extended_kind; },
         doesnt_begin},
        {"a request asks for the flag", [](Row& row) { row.asks = Asks::in_a_request; }, doesnt_begin},
        {"late bars on one date of 20", [](Row& row) {
            row.dates.assign(20, regular);
            row.dates[9] = whole;
        }, doesnt_begin},

        // The history has three days, so the feed begins with trading day 3.
        {"the script asks for the flag behind the start", [](Row& row) { row.asks = Asks::behind_the_start; }, 3},
        {"the same in a run that was saved and loaded", [](Row& row) {
            row.asks = Asks::behind_the_start;
            row.run = Run::loaded;
        }, 3},
        // On day 3 the run has ended the day by the time of its first late bar.
        {"the first late bars come with the feed", [](Row& row) { row.dates.assign(3, regular); }, 4},

        {"late bars on one date of 21", [](Row& row) {
            row.dates.assign(21, regular);
            row.dates[9] = whole;
            row.feed = regular;
        }, nothing},
        // A load begins with one row of the history.
        {"a run that was saved and loaded, the first row a late one, on one date of 21", [](Row& row) {
            row.dates.assign(21, regular);
            row.dates[0] = {975, 1200};
            row.feed = regular;
            row.run = Run::loaded;
        }, nothing},
        {"early bars alone", [](Row& row) {
            row.dates.assign(3, {240, 960});
            row.feed = {240, 960};
        }, nothing},
        {"a print at the close on every date", [](Row& row) {
            row.dates.assign(3, {570, 975});
            row.feed = regular;
        }, nothing},
        {"the script never asks for the flag", [](Row& row) { row.asks = Asks::never; }, nothing},
        {"extended_hours 0400-2000", [](Row& row) { row.told = Told::extended_hours; }, nothing},
        {"session 0400-2000 with regular_hours 0930-1600", [](Row& row) { row.told = Told::whole_session; }, nothing},
        {"session_kind regular", [](Row& row) { row.told = Told::regular_kind; }, nothing},
        {"a list of all trading days, each up to 20:00", [](Row& row) { row.told = Told::all_days; }, nothing},
        {"hours of its own up to 20:00 for each date", [](Row& row) {
            row.told = Told::own_hours;
            row.dates.assign(3, {570, 1200});
            row.feed = {570, 1200};
        }, nothing},
        {"over history", [](Row& row) { row.run = Run::history; }, nothing},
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
            std::cerr << "NOT COMPARED [" << one.name << "]: expected no other error, got '" << got.broken << "'\n";
            ok = false;
            continue;
        }
        const auto compare = [&](const char* what, const auto& want, const auto& found) {
            if (want == found) return;
            std::cerr << "FAIL [" << one.name << "] " << what << ": expected '" << want << "', got '" << found << "'\n";
            ok = false;
        };
        const bool says = one.says >= 0;
        compare("why it doesn't begin", one.says == doesnt_begin ? refused : std::string(), got.refusal);
        compare("what it says", says ? "2035-01-" + std::to_string(8 + one.says) + words : std::string(), got.said);
        compare("the bar with which it says so", says ? at(one.says, 945) : Stamp{0}, got.bar);
    }
    return ok ? 0 : 1;
}
