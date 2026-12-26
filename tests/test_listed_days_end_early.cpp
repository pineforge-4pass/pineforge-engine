// A run can be given all of its trading days (symbol_calendar_days). Behind the last one the dates count by the usual
// hours again: a day off as a trading day, and a short day up to its usual close. So where the list ends ahead of the
// data, a day, a week or a month behind it can come out wrong. The run says it once, with both dates, and whoever hands
// in the list to the end has the right week (the_way_out). A live run says it when it passes the end of its list.
//
// docs/pages/report-schema.md has the rule. The hours, the dates and the prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/save/run.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2035, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// From a Monday to a Friday. The market is shut on the third Monday, and the list ends on the Friday before it.
constexpr Stamp first_date = on(1, 8), last_date = on(1, 26), day_off = on(1, 22), listed_until = on(1, 19);

int yyyymmdd(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return static_cast<int>(day.year * 10000 + day.month * 100 + day.day);
}
std::string text(Stamp date) {
    const auto number = std::to_string(yyyymmdd(date));
    return number.substr(0, 4) + '-' + number.substr(4, 2) + '-' + number.substr(6);
}

// In minutes of a date. A day over midnight opens on the date before.
struct Market {
    const char* hours;
    int opens, closes;
};
const Market by_day{"0900-1500", 540, 900}, over_midnight{"1700-1600", -420, 960};

enum class Ask { request, opening, change };
struct Question {
    Ask what;
    const char* timeframe;
};

struct Script;
struct Case {
    std::string name;
    Stamp last_bar = 0;  // whose date the run names, 0: it says nothing
    Stamp listed = listed_until;  // the last day of the list, 0: there is none
    std::vector<Question> asks{{Ask::request, "W"}};
    std::string rows = "60", chart = "60";
    Market market = by_day;
    Stamp until = last_date;
    int stops = 1440;            // when the last date's rows end, in minutes from its midnight on
    bool late_print = false;     // one more row behind the last date's close
    bool at_midnight = false;    // rows of days carry their dates alone, and not their openings
    std::function<bool(Script&)> tell{};
    Stamp live_from = 0;         // the first date that comes live
    bool by_trades = false;      // one at the opening of each row
    bool saved = false;          // and halfway through its rows the run is saved, and a new one goes on
    Stamp week_opens = 0;        // the date of time("W") on the last bar, 0: not looked at
};

struct Script final : source::PineStrategyHost {
    explicit Script(const Case& played) : run_(played) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(run_.market.hours);
        runtime_contexts().enable_history();
    }
    double week = 0;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const auto& asked : run_.asks)
            if (asked.what == Ask::request) register_security_eval(id++, asked.timeframe, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    bool save_script_state(save::Writer&) const override { return true; }
    bool load_script_state(save::Reader&) override { return true; }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        for (const auto& asked : run_.asks) {
            if (asked.what == Ask::opening)
                week = pine_time(bar.timestamp, asked.timeframe, "", "", script_tf_, zone, hours);
            if (asked.what == Ask::change)
                (void)tf_change(prev_bar_timestamp_, bar.timestamp, asked.timeframe, zone, hours);
        }
    }

    const Case& run_;
};

std::vector<Bar> rows_of(const Case& run) {
    const bool daily = run.rows == "D";
    std::vector<Bar> rows;
    const auto add = [&](Stamp date, int at) {
        const double price = 100 + static_cast<double>(rows.size() % 7);
        rows.push_back({price, price + 1, price - 1, price, 10, (date * 1440 + at) * 60'000});
    };
    for (Stamp date = first_date; date <= run.until; ++date) {
        if (weekday(date) > 4 || date == day_off) continue;
        const int until = date == run.until ? std::min(run.stops, run.market.closes) : run.market.closes;
        for (int at = run.at_midnight ? 0 : run.market.opens; at < until; at += daily ? 1440 : 60) add(date, at);
    }
    if (run.late_print) add(run.until, run.market.closes + 60);
    return rows;
}

bool list_days(Script& script, const Case& run) {
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = first_date - 14; date <= run.listed; ++date)
        if (weekday(date) <= 4 && date != day_off)
            list.emplace_back((date * 1440 + run.market.opens) * 60'000, (date * 1440 + run.market.closes) * 60'000);
    return script.set_symbol_calendar(list);
}

// Plays these rows live, from the first one of run.live_from on. The run that goes on is in `script` then.
bool play_live(const Case& run, const std::vector<Bar>& rows, std::unique_ptr<Script>& script) {
    const auto opens = (run.live_from * 1440 + (run.at_midnight ? 0 : run.market.opens)) * 60'000;
    const auto known = static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(),
        [&](const Bar& row) { return row.timestamp < opens; }));
    const auto halfway = (known + rows.size()) / 2;
    if (!script->stream_begin(rows.data(), static_cast<int>(known), run.rows, run.chart)) return false;
    for (auto next = known; next < rows.size(); ++next) {
        if (run.saved && next == halfway) {
            save::FileWriter file({"this build", "these settings", 0, script->stream_state_hash()});
            save::save_run(*script, file);
            const std::string bytes = file.finish();
            save::FileReader state(bytes);
            script = std::make_unique<Script>(run);
            if (!list_days(*script, run)) return false;
            save::load_run(*script, rows.data(), static_cast<int>(known), run.rows, run.chart, state);
        }
        const Bar& row = rows[next];
        if (run.by_trades ? !script->stream_push_tick({row.timestamp, 0, row.close, 1}) : !script->stream_push_bar(row))
            return false;
    }
    return true;
}

bool check(const Case& run) {
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << run.name << "] " << what << '\n';
        return false;
    };
    const auto rows = rows_of(run);
    auto script = std::make_unique<Script>(run);
    if ((run.listed && !list_days(*script, run)) || (run.tell && !run.tell(*script)))
        return fail("NOT PLAYED, the run doesn't take what it is told");
    bool played = true;
    try {
        if (run.live_from) played = play_live(run, rows, script);
        else script->run(rows.data(), static_cast<int>(rows.size()), run.rows, run.chart);
    } catch (const std::exception& error) {
        return fail(std::string("NOT PLAYED, ") + error.what());
    }
    if (!played || !script->last_error().empty()) return fail("NOT PLAYED, '" + script->last_error() + "'");
    const auto week = static_cast<double>((run.week_opens * 1440 + run.market.opens) * 60'000);
    if (run.week_opens && script->week != week)
        return fail("expected a week from " + std::to_string(week) + " on, got " + std::to_string(script->week));
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(script.get()));
    const std::string code = "\"code\":\"listed_days_end_early\"";
    const auto place = said.find(code);
    if (place != std::string::npos && said.find(code, place + 1) != std::string::npos)
        return fail("the run says it twice: " + said);
    if (!run.last_bar) return place == std::string::npos || fail("expected silence, got " + said);
    const std::string bar = text(run.last_bar), day = text(run.listed);
    const std::string wanted = "{\"args\":{\"hint\":\"The list of trading days ends on " + day
        + ", and the data go on to " + bar + ". From there on the run goes by the usual hours: a day off counts as a"
          " trading day and a short day lasts to its usual close, so a day, a week, a month or another bar of several"
          " days can come out wrong. Hand in the list to the end of the data, and for a live run with the days that are"
          " still to come\",\"last_bar\":\"" + bar + "\",\"last_day\":\"" + day + "\"}," + code + '}';
    return said.find(wanted) != std::string::npos
        || fail("expected " + wanted + ", got " + (said.size() > 2 ? said : "no warning"));
}

std::vector<Case> cases() {
    std::vector<Case> all;
    const auto add = [&](const std::string& name, Stamp last_bar) -> Case& {
        all.emplace_back();
        all.back().name = name;
        all.back().last_bar = last_bar;
        return all.back();
    };
    // Where the list ends.
    add("a week ahead of the data", last_date);
    add("a day ahead of the data", last_date).listed = last_date - 1;
    add("with the data", 0).listed = last_date;
    add("behind the data", 0).listed = last_date + 14;
    auto& inside = add("within the last day", 0);
    inside.listed = last_date;
    inside.stops = 720;
    auto& late = add("with the last day, which has a print behind its close", 0);
    late.listed = last_date;
    late.late_print = true;
    add("no list", 0).listed = 0;
    auto& named = add("no list, but a day off that is named", 0);
    named.listed = 0;
    named.tell = [](Script& run) { return run.add_session_holiday(yyyymmdd(day_off)); };

    // Which questions: everything about a day or longer.
    add("no question", 0).asks = {};
    add("minutes alone", 0).asks = {{Ask::request, "240"}, {Ask::opening, "240"}, {Ask::change, "240"}};
    for (const auto& question : {Question{Ask::request, "D"}, Question{Ask::request, "M"}, Question{Ask::opening, "D"},
                                 Question{Ask::change, "W"}})
        add("question " + std::to_string(static_cast<int>(question.what)) + " for " + question.timeframe, last_date)
            .asks = {question};
    add("several questions", last_date).asks = {{Ask::request, "D"}, {Ask::request, "W"}, {Ask::opening, "M"}};
    auto& joined = add("a chart of days made of these bars", last_date);
    joined.asks = {};
    joined.chart = "D";

    // Which rows.
    for (const bool at_midnight : {false, true}) {
        auto& daily = add(std::string("rows of days") + (at_midnight ? ", stamped at midnight" : ""), last_date);
        daily.rows = daily.chart = "D";
        daily.at_midnight = at_midnight;
        all.push_back(daily);
        all.back().name += ", listed to the end";
        all.back().last_bar = 0;
        all.back().listed = last_date;
    }
    // The evening behind the last listed Friday belongs to a Monday.
    auto& evening = add("data that end on a Sunday evening", on(1, 15));
    evening.market = over_midnight;
    evening.listed = on(1, 12);
    evening.until = on(1, 15);
    evening.stops = -240;

    // A live run says it of its history, or else with the first bar or trade behind the list.
    const auto live = [&](const std::string& name, Stamp from, Stamp last_bar) -> Case& {
        auto& run = add("a live run, " + name, last_bar);
        run.live_from = from;
        return run;
    };
    (void)live("its history goes on behind the list", last_date, last_date - 1);
    live("listed to the end", listed_until, 0).listed = last_date;
    // The list ends on a Tuesday, and the data on the Friday. At the day off behind it a run by bars would stop, since
    // that day's bars are missing.
    const auto passes = [&](const std::string& name, bool says) -> Case& {
        auto& run = live(name, on(1, 16), says ? on(1, 17) : 0);
        run.listed = on(1, 16);
        run.until = on(1, 19);
        return run;
    };
    (void)passes("which passes the end of the list", true);
    passes("which passes the end of the list by trades", true).by_trades = true;
    passes("saved behind the end of the list and gone on", true).saved = true;
    passes("which passes it and asks for minutes alone", false).asks = {{Ask::request, "240"}};

    // The week behind the list begins with a day off. By the usual hours it opens on that Monday.
    auto& wrong_week = add("the opening of the week behind the list", last_date);
    wrong_week.asks = {{Ask::opening, "W"}};
    wrong_week.week_opens = day_off;
    auto& the_way_out = add("the same with the list to the end of the data", 0);
    the_way_out.asks = {{Ask::opening, "W"}};
    the_way_out.listed = last_date;
    the_way_out.week_opens = day_off + 1;
    return all;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Case& run : cases()) ok &= check(run);
    return ok ? 0 : 1;
}
