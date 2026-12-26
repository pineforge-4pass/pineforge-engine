#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Tables that list a market's hours by the day of the calendar cut its night at midnight: 0000-0400,0800-1300,1800-0000.
// Somebody who copies them has other days than the exchange, and by itself the text says just that. So the run says so
// at its start in the warning `session_cut_at_midnight` (docs/pages/report-schema.md), over history and live, for a C++
// program as well, and for the hours of another symbol that the script requests. Its words tell for which day the evening
// counts here, and `write` is the line for a market whose evening belongs to the next day.
//
// Each such line is typed here as it stands, and no more is changed: then the made-up market has its own days, on a chart
// of days and in the requests for a day, a week and a month, and the warning is gone. The words are held against the days
// of the chart, too. The run says nothing of hours that say themselves where a night belongs, of a market that never
// rests, on the types forex and cfd, whose day can end at midnight, and of the hours that a script writes into time().
//
// The markets, the dates and the prices are made up. Each row trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp monday = native_calendar::native_civil_days(2030, 7, 1);  // the first trading day, day 0
constexpr int last_day = 46;                                              // a Friday in August

struct Market {
    std::vector<std::pair<int, int>> parts;  // of a trading day, in hours of its date. The first one is its evening
    bool friday;                             // Monday's evening is that of the Friday, and not that of the Sunday
};
const Market night{{{-6, 4}, {8, 13}}, true}, two_parts{{{-6, 4}, {8, 10}, {11, 13}}, true}, one_rest{{{-7, 16}}, false};

struct Row {
    Bar bar;
    int day;     // for which it counts
    int date;    // on which it trades
    int behind;  // the date of the day part that it trades in, or that lies in front of it
};

std::vector<Row> rows_of(const Market& market) {
    std::vector<Row> all;
    const auto opens = market.parts.size() > 1 ? market.parts[1].first : 0;
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4) continue;
        for (const auto& part : market.parts) {
            const bool earlier = &part == &market.parts.front() && market.friday && day % 7 == 0;
            for (int at = part.first; at < part.second; ++at) {
                const auto time = (monday + day) * 24 + at - (earlier ? 48 : 0);
                const auto price = static_cast<double>(all.size() + 1);
                all.push_back({{price, price, price, price, 1, time * hour}, day, static_cast<int>(time / 24 - monday),
                               static_cast<int>((time - opens) / 24 - monday)});
            }
        }
    }
    return all;
}

using Days = std::vector<std::pair<double, double>>;  // the opening price and the closing price of each

Days days_by(const std::vector<Row>& rows, int Row::* date) {
    Days days;
    const Row* before = nullptr;
    for (const Row& row : rows) {
        if (!before || row.*date != before->*date) days.push_back({row.bar.open, 0});
        days.back().second = row.bar.close;
        before = &row;
    }
    return days;
}

struct Script final : source::PineStrategyHost {
    enum { nothing, its_own_symbol, another_symbol } asks = nothing;
    std::string in_time;           // the hours that the script writes into time() itself
    Days bars;                     // of the chart
    std::vector<double> shown[4];  // by the requests, on each of these bars

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        const char* const units[]{"1D", "1W", "1M"};
        for (int i = 0; i < 3 && asks == its_own_symbol; ++i)
            register_security_eval(i, units[i], input_tf_, false, false);
        if (asks == another_symbol) register_security_eval(3, "TEST:B", "1D", input_tf_, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) known_[id] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        bars.push_back({bar.open, bar.close});
        for (int i = 0; i < 4; ++i) shown[i].push_back(known_[i]);
        if (!in_time.empty())
            (void)pineforge::pine_time(bar.timestamp, "D", in_time, "", session_timeframe(), syminfo_.timezone,
                                       syminfo_.session);
    }

private:
    double known_[4]{};
};

struct Word {
    std::string hint, session, write, symbol;
};
bool failed = false;

void fail(const std::string& where, const std::string& what) {
    failed = true;
    std::cerr << "FAIL [" << where << "]: " << what << '\n';
}

// What the run says of such hours. It says it once.
std::optional<Word> word_of(const std::string& where, const BacktestEngine& run) {
    std::optional<Word> found;
    for (const auto& warning : live::parse_json(strategy_get_run_warnings(const_cast<BacktestEngine*>(&run))).items) {
        if (warning.at("code").text() != "session_cut_at_midnight") continue;
        if (found) fail(where, "the warning comes twice");
        const auto& args = warning.at("args");
        const auto* const symbol = args.find("symbol");
        found = Word{args.at("hint").text(), args.at("session").text(), args.at("write").text(),
                     symbol ? symbol->text() : ""};
        if (args.members.size() != (symbol ? 4U : 3U)) fail(where, "the warning has other arguments");
    }
    return found;
}

struct Told {
    std::string hours, kind, other, other_kind;  // of the chart's symbol, and of the other one if it is asked for
};

void tell(Script& script, const Told& told) {
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(told.hours);
    if (!told.kind.empty()) script.set_syminfo_type(told.kind);
}

void run(const std::string& where, Script& script, const Told& told, const std::vector<Row>& rows, const char* chart) {
    tell(script, told);
    std::vector<Bar> bars;
    for (const Row& row : rows) bars.push_back(row.bar);
    if (script.asks == Script::another_symbol) {
        // The other symbol's own days: whole ones, stamped at their openings and without their ends.
        std::vector<Bar> days;
        std::vector<Stamp> ends;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (!i || rows[i].day != rows[i - 1].day) {
                days.push_back(rows[i].bar);
                ends.push_back(rows[i].bar.timestamp + 24 * hour);
            }
            days.back().close = days.back().high = rows[i].bar.close;
        }
        bool taken = script.set_symbol_facts("TEST:B", "timezone", "UTC")
            && script.set_symbol_facts("TEST:B", "session", told.other)
            && script.set_symbol_feed("TEST:B", "1D", days.data(), ends.data(), static_cast<int>(days.size()));
        if (!told.other_kind.empty()) taken = taken && script.set_symbol_facts("TEST:B", "type", told.other_kind);
        if (!taken) fail(where, "the other symbol isn't taken: " + script.last_error());
    }
    script.run(bars.data(), static_cast<int>(bars.size()), "60", chart);
    if (!script.last_error().empty()) fail(where, "the run stops: " + script.last_error());
}

void check_days(const std::string& where, const Days& got, const Days& want) {
    if (got.size() != want.size())
        return fail(where, std::to_string(got.size()) + " days, expected " + std::to_string(want.size()));
    for (std::size_t i = 0; i < want.size(); ++i)
        if (got[i] != want[i])
            return fail(where, "day " + std::to_string(i + 1) + " goes from " + std::to_string(got[i].first) + " to "
                                   + std::to_string(got[i].second) + ", expected " + std::to_string(want[i].first)
                                   + " to " + std::to_string(want[i].second));
}

// The requests show the last day, week and month that is over. What is over with the last row depends on the ones that
// aren't there.
void check_requests(const std::string& where, const Script& script, const std::vector<Row>& rows, int first, int count) {
    const auto unit_of = [](int day, int unit) {
        return unit == 1 ? day / 7 : unit == 2 ? native_calendar::native_civil_date(monday + day).month : day;
    };
    constexpr const char* names[]{"a day", "a week", "a month", "a day of the other symbol"};
    for (int unit = first; unit < first + count; ++unit) {
        if (script.shown[unit].size() != rows.size()) return fail(where, "the chart lacks bars");
        double over = 0;
        for (std::size_t i = 0; i + 1 < rows.size(); ++i) {
            if (unit_of(rows[i].day, unit) != unit_of(rows[i + 1].day, unit)) over = rows[i].bar.close;
            if (script.shown[unit][i] == over) continue;
            fail(where, std::string("the request for ") + names[unit] + " shows " + std::to_string(script.shown[unit][i])
                            + " on row " + std::to_string(i + 1) + ", expected " + std::to_string(over));
            break;
        }
    }
}

struct Scene {
    const char *what, *hours, *write;
    const Market& market;
    const char* kind = "";
};
const std::vector<Scene> cut{
    {"the order of the clock, and no type told", "0000-0400,0800-1300,1800-0000", "1800-0400,0800-1300", night},
    {"the day written first, and no type told", "0800-1300,1800-0000,0000-0400", "1800-0400,0800-1300", night},
    {"a future", "0000-0400,0800-1300,1800-0000", "1800-0400,0800-1300", night, "futures"},
    {"midnight as 2400", "0000-0400,0800-1300,1800-2400", "1800-0400,0800-1300", night},
    {"midnight as 2359", "0000-0400,0800-1300,1800-2359", "1800-0400,0800-1300", night},
    {"with blanks", " 0000-0400, 0800-1300, 1800-0000", "1800-0400,0800-1300", night},
    {"joined by U", "0000-0400U0800-1300U1800-0000", "1800-0400,0800-1300", night},
    {"named days", "0000-0400,0800-1300,1800-0000:23456", "1800-0400,0800-1300:23456", night},
    {"the Saturday named for its half of a night", "0000-0400,0800-1300,1800-0000:234567", "1800-0400,0800-1300", night},
    {"a day in two parts", "0000-0400,0800-1000,1100-1300,1800-0000", "1800-0400,0800-1000,1100-1300", two_parts},
    {"a day in two parts, written first", "0800-1000,1100-1300,1800-0000,0000-0400", "1800-0400,0800-1000,1100-1300",
     two_parts},
    {"one rest a day", "0000-1600,1700-0000", "1700-1600", one_rest},
    {"the Sunday named for its evening", "0000-1600,1700-0000:123456", "1700-1600", one_rest},
};

const std::string by_calendar = "are cut at midnight, so each calendar day counts as a trading day.",
                  by_day = "are cut at midnight, so the evening counts for the day in front of it.";

void check_line(const Scene& scene) {
    const std::string where = scene.what;
    const auto rows = rows_of(scene.market);
    const bool day_first = std::string(scene.hours).substr(0, 4) == "0800";
    for (const bool typed : {false, true}) {
        const auto hours = std::string(typed ? scene.write : scene.hours);
        const auto here = where + ", " + hours;
        Script days, script;
        script.asks = Script::its_own_symbol;
        run(here + ", a chart of days", days, {hours, scene.kind, "", ""}, rows, "1D");
        run(here + ", a chart of hours", script, {hours, scene.kind, "", ""}, rows, "60");
        for (const Script* const one : {&days, &script}) {
            const auto word = word_of(here, *one);
            if (typed) {
                if (word) fail(here, "the line that the run gave is warned of itself");
                continue;
            }
            if (!word) {
                fail(here, "the run says nothing");
                continue;
            }
            const auto begins = "Your hours " + (day_first ? by_day : by_calendar);
            if (word->hint.compare(0, begins.size(), begins) != 0 || word->session != scene.hours || !word->symbol.empty()
                || word->write != scene.write || word->hint.find(": write `" + word->write + "`.") == std::string::npos)
                fail(here, "the run says '" + word->hint + "' of '" + word->session + "' and writes '" + word->write
                               + "', expected '" + scene.write + "'");
        }
        // As the words have it, or, by the line that they give, as the exchange has it. The data end inside the last of
        // the cut days, so that one has no bar.
        auto want = days_by(rows, typed ? &Row::day : day_first ? &Row::behind : &Row::date);
        if (!typed) want.pop_back();
        check_days(here + ", a chart of days", days.bars, want);
        if (typed) check_requests(here, script, rows, 0, 3);
    }
}

struct Silent {
    const char *what, *hours;
    const char* kind = "";
};
const std::vector<Silent> silent{
    {"round the clock", "24x7"},
    {"round the clock from midnight", "0000-0000"},
    {"round the clock up to 2400", "0000-2400"},
    {"round the clock in two parts", "0000-1200,1200-0000"},
    {"round the clock with ends a minute early", "0000-0759,0800-1759,1800-2359:1234567"},
    {"one part", "0800-1300"},
    {"no evening", "0000-0400,0800-1300"},
    {"nothing behind midnight", "0800-1300,1800-0000"},
    {"the whole night", "1800-0400,0800-1300"},
    {"the whole night written last", "0800-1300,1800-0400"},
    {"the evening written first", "1800-0000,0000-0400,0800-1300"},
    {"one rest a day, the evening written first", "1700-0000,0000-1600"},
    {"an evening that names its day", "0000-0400,0800-1300,1800F-2400F"},
    {"weekdays with hours of their own", "0800-1300,1800-0000:2|0000-0400,0800-1300,1800-0000:3456|0000-0400:7"},
    {"dates with hours of their own", "0000-0400,0800-1300,1800-0000#20300715/1800-0400,0800-1300"},
    {"forex", "0000-0400,0800-1300,1800-0000", "forex"},
    {"a cfd", "0000-2200,2300-0000", "cfd"},
};

void check_silent() {
    const auto rows = rows_of(night);
    for (const Silent& scene : silent) {
        Script script;
        run(scene.what, script, {scene.hours, scene.kind, "", ""}, rows, "60");
        if (const auto word = word_of(scene.what, script))
            fail(scene.what, "the run says '" + word->hint + "' of " + scene.hours);
    }
    // Written so, the days are the exchange's own already.
    Script days;
    run("the evening written first", days, {"1800-0000,0000-0400,0800-1300", "", "", ""}, rows, "1D");
    check_days("the evening written first", days.bars, days_by(rows, &Row::day));
    // TradingView reads the hours in a script's call the same way.
    Script script;
    script.in_time = "0000-0400,0800-1300,1800-0000";
    run("time() of the script", script, {"24x7", "", "", ""}, rows, "60");
    if (word_of("time() of the script", script)) fail("time() of the script", "the run warns of the call's own hours");
}

// A script on a chart whose hours are right requests a symbol whose hours are cut.
void check_another_symbol() {
    const auto rows = rows_of(night);
    const std::string right = "1800-0400,0800-1300", clock = "0000-0400,0800-1300,1800-0000",
                      day_first = "0800-1300,1800-0000,0000-0400";
    for (const auto& [hours, words] : {std::pair{clock, by_calendar}, std::pair{day_first, by_day}}) {
        const auto where = "another symbol without a type, " + hours;
        Script script;
        script.asks = Script::another_symbol;
        run(where, script, {right, "", hours, ""}, rows, "60");
        const auto word = word_of(where, script);
        const auto begins = "The hours of TEST:B " + words;
        if (!word || word->hint.compare(0, begins.size(), begins) != 0 || word->session != hours || word->write != right
            || word->symbol != "TEST:B" || word->hint.find(": write `" + right + "`.") == std::string::npos) {
            fail(where, word ? "the run says '" + word->hint + "' of " + word->session : "the run says nothing");
            continue;
        }
        Script typed;
        typed.asks = Script::another_symbol;
        run(where + ", the line typed", typed, {right, "", word->write, ""}, rows, "60");
        if (word_of(where, typed)) fail(where, "the line that the run gave is warned of itself");
        check_requests(where + ", the line typed", typed, rows, 3, 1);
    }
    Script quotes;
    quotes.asks = Script::another_symbol;
    run("another symbol on forex", quotes, {right, "", clock, "forex"}, rows, "60");
    if (word_of("another symbol on forex", quotes)) fail("another symbol on forex", "the run warns");
    // Of both the run says it once, for its own symbol.
    Script both;
    both.asks = Script::another_symbol;
    run("both symbols", both, {clock, "", day_first, ""}, rows, "60");
    const auto word = word_of("both symbols", both);
    if (!word || word->session != clock || !word->symbol.empty()) fail("both symbols", "the run doesn't name its own");
}

// A live run says it at its start, ahead of the first new bar.
void check_live() {
    std::vector<Bar> bars;
    for (const Row& row : rows_of(night)) bars.push_back(row.bar);
    for (const std::string hours : {"0000-0400,0800-1300,1800-0000", "0800-1300,1800-0000,0000-0400"}) {
        const auto where = "live, " + hours;
        std::string write = hours;
        for (const bool typed : {false, true}) {
            Script script;
            tell(script, {write, "", "", ""});
            if (!script.stream_begin(bars.data(), 60, "60", "60")) fail(where, "it stops: " + script.last_error());
            const auto word = word_of(where, script);
            if (typed == word.has_value()) fail(where, typed ? "the line is warned of itself" : "the run says nothing");
            if (word) write = word->write;
            if (!script.stream_end(false)) fail(where, "it stops: " + script.last_error());
        }
        if (write != "1800-0400,0800-1300") fail(where, "the line is " + write);
    }
}

// A program straight on the engine. Its settings show a U where a comma joins two parts on one grid
// (docs/pages/native-engine.md, "Session strings").
struct Program final : NativeStrategyHost {
    std::vector<int> days;  // how many bars each day holds
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext&) override {
        days.push_back(static_cast<int>(bar.volume));
    }
};

void check_program() {
    const std::string where = "a C++ program";
    std::vector<Bar> bars;
    for (const Row& row : rows_of(night)) bars.push_back(row.bar);
    std::string hours = "0000-0400,0800-1300,1800-0000";
    for (const bool typed : {false, true}) {
        NativeRunSpec spec;
        spec.identity = {"hours-cut-at-midnight", 1};
        spec.input_tf = spec.script_tf = "60";
        spec.tickerid = "TEST:NIGHT";
        spec.timezone = "UTC";
        spec.session = hours;
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = spec.price_tick = 1;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        NativeTimeframeSubscription daily;
        daily.tf = "1D";
        spec.subscriptions.push_back(daily);
        Program program;
        if (program.configure_native(spec).status != NativeSetupStatus::Applied) return fail(where, "isn't taken");
        program.run(bars.data(), static_cast<int>(bars.size()));
        if (!program.last_error().empty()) fail(where, "it stops: " + program.last_error());
        const auto word = word_of(where, program);
        if (typed) {
            if (word) fail(where, "the line that the run gave is warned of itself");
            if (program.days != std::vector<int>(static_cast<std::size_t>(last_day / 7 * 5 + 5), 15))
                fail(where, "not every day has its fifteen bars, or there are not 35 days but "
                                + std::to_string(program.days.size()));
            continue;
        }
        if (!word || word->write != "1800-0400,0800-1300" || word->session != "0000-0400U0800-1300U1800-0000")
            return fail(where, word ? "the run writes " + word->write + " for " + word->session : "the run says nothing");
        hours = word->write;
    }
}
}  // namespace

int main() {
    for (const Scene& scene : cut) check_line(scene);
    check_silent();
    check_another_symbol();
    check_live();
    check_program();
    return failed ? 1 : 0;
}
