#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

// A market can trade on a Saturday that its hours don't name and of which nobody has told the run. Over history the
// bars show it. A live run learns of it with the first bar or trade of that day, and a requested week can have ended
// with the Friday by then. So it says once which date it was and how to name the next one (bars_on_unnamed_day in
// docs/pages/report-schema.md), if the script asks for a day or longer. Where somebody has named the date it says
// nothing. Its words end with the line to type: with it from the start a live run has the bars of the finished one, and
// neither says a word. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // a Monday
constexpr int saturday = 20, opens = 555, closes = 930;                    // in minutes of the date

struct Script final : source::PineStrategyHost {
    std::string request;
    std::vector<Bar> reads;  // at each chart bar the bar itself, then the last whole one of the request
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!request.empty()) register_security_eval(0, request, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool whole) override {
        if (whole) last_ = bar;
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back(bar);
        reads.push_back(last_);
    }

private:
    Bar last_{};
};

struct Row {
    std::string name;
    bool says = true;
    const char* hours = "0915-1530";
    bool daily = false, trades = false, over_history = false;
    const char* request = "W";
    int stamped = opens;      // where a row of a day has its stamp, in minutes of its date
    bool on_saturday = true;  // whether it trades then
    std::function<bool(Script&)> tell{};
    bool line_alone = false;  // what else the words say of hours in several entries isn't asked here
    bool typed = false;       // and whether the line is right for whoever types it
    bool by_profile = false;  // the run has the days off of a market profile
};

std::vector<Row> rows() {
    std::vector<Row> all;
    const auto add = [&](const std::string& name, bool says = true) -> Row& {
        all.push_back({name, says});
        return all.back();
    };
    // Who hears of it.
    auto& daily_bars = add("daily bars");
    daily_bars.daily = daily_bars.typed = true;
    auto& midnight = add("daily bars stamped at midnight");
    midnight.daily = true;
    midnight.stamped = 0;
    auto& at_closes = add("daily bars stamped at their closes");
    at_closes.daily = true;
    at_closes.stamped = closes;
    add("hourly bars").typed = true;
    add("hourly bars, the weekdays named").hours = "0915-1530:23456";
    // The line has the hours of the Friday in front of that date, and not those of the first entry.
    auto& monday_first = add("hourly bars, hours in several entries, Monday first");
    monday_first.hours = "0915-1545:2|0915-1530:3456";
    monday_first.line_alone = true;
    add("hourly bars, a request for a day").request = "D";
    add("hourly bars, nothing requested", false).request = "";
    add("single trades").trades = true;
    auto& daily_trades = add("single trades that make daily bars");
    daily_trades.trades = daily_trades.daily = true;
    auto& by_profile = add("the days off of a market profile");
    by_profile.by_profile = true;
    by_profile.tell = [](Script& run) {
        run.set_syminfo_metadata("days_off_until", 20351231);
        return true;
    };

    // Who has spoken of it, and where there is nothing to say.
    const auto by_own_hours = [](Script& run) { return run.add_session_correction(20350120, "0915-1530"); };
    add("the date has hours of its own", false).tell = by_own_hours;
    auto& own = add("the date has hours of its own, daily bars", false);
    own.tell = by_own_hours;
    own.daily = true;
    add("the date is told as a day off", false).tell = [](Script& run) { return run.add_session_holiday(20350120); };
    add("the date is on the list of all trading days", false).tell = [](Script& run) {
        SessionDates::Values list;
        for (int date = 1; date <= 40; ++date)
            if ((date - 1) % 7 < 5 || date == saturday)
                list.emplace_back(((january + date - 1) * 1440 + opens) * minute,
                                  ((january + date - 1) * 1440 + closes) * minute);
        return run.set_symbol_calendar(SessionDates(list));
    };
    add("no bar on a Saturday", false).on_saturday = false;
    auto& no_saturday = add("no bar on a Saturday, daily bars stamped at their closes", false);
    no_saturday.daily = true;
    no_saturday.stamped = closes;
    no_saturday.on_saturday = false;
    auto& round_the_clock = add("round the clock, single trades", false);
    round_the_clock.hours = "24x7";
    round_the_clock.trades = true;
    // A history shows it by its bars, and so everything counts by them.
    auto& history = add("the same over history", false);
    history.over_history = history.daily = true;
    return all;
}

const std::string code = "\"code\":\"bars_on_unnamed_day\"";
const std::string of_the_date =
    "{\"args\":{\"first_day\":\"2035-01-20\",\"hint\":\"the hours don't name this date, but it has bars, so it was"
    " taken as a trading day; list it with its hours in session_corrections";
const std::string of_the_line =
    ". A live run learns of such a date with its first bar alone, so a week, a month or a bar of several days can have"
    " ended without it: name the next one with its hours before it comes, such as"
    " session_corrections=20350120=0915-1530 for this one";
// With one date named alone every other weekday counts as a trading day. A market profile has named the others.
const std::string of_all_others = ", beside all days off, also those of the same year ahead of your first bar, such as"
                                  " 1 January, and all days that close early,";

std::vector<Bar> bars_of(const Row& row) {
    std::vector<Bar> bars;
    for (int date = 1; date <= 26; ++date) {
        if ((date - 1) % 7 > 4 && !(date == saturday && row.on_saturday)) continue;
        for (int at = row.daily ? row.stamped : opens; at < closes || row.daily; at += 60) {
            const double price = 100 + static_cast<double>(bars.size());
            bars.push_back({price, price + 1, price - 1, price, 10, ((january + date - 1) * 1440 + at) * minute});
            if (row.daily) break;
        }
    }
    return bars;
}

// Plays them all at once or, from a Wednesday on, one by one. Says why that didn't go through.
std::string play(const Row& row, const std::vector<Bar>& bars, bool over_history, Script& script) {
    const auto known = static_cast<std::size_t>(std::count_if(bars.begin(), bars.end(), [](const Bar& bar) {
        return bar.timestamp < (january + 16) * whole_day;
    }));
    const std::string input = row.daily ? "D" : "60";
    if (over_history) {
        script.run(bars.data(), static_cast<int>(bars.size()), input, input);
        return script.last_error();
    }
    bool goes = script.stream_begin(bars.data(), static_cast<int>(known), input, input);
    for (auto next = known; goes && next < bars.size(); ++next) {
        const Bar& bar = bars[next];
        const auto at = row.daily ? bar.timestamp + 60 * minute : bar.timestamp;  // a trade within its hours
        goes = row.trades ? script.stream_push_tick(TradeTick{at, 0, bar.close, 1}) : script.stream_push_bar(bar);
    }
    return goes ? script.last_error() : "the live run stops: " + script.last_error();
}

void set_up(const Row& row, Script& script) {
    script.set_syminfo_type("stock");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(row.hours);
    script.request = row.request;
}

std::string warnings_of(Script& script) {
    return strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
}

// What is wrong for whoever types the line of these words and starts anew, or nothing.
std::string wrong_with_line(const Row& row, const std::vector<Bar>& bars, const std::string& said) {
    const std::string setting = "session_corrections=";
    const auto at = said.find(setting), until = said.find(" for this one", at);
    if (at == std::string::npos || until == std::string::npos) return "no line to type in " + said;
    const auto line = said.substr(at + setting.size(), until - at - setting.size());  // 20350120=0915-1530
    Script live, finished;
    for (Script* const script : {&live, &finished}) {
        set_up(row, *script);
        if (!script->add_session_correction(std::stoi(line.substr(0, 8)), line.substr(9).c_str()))
            return "the run doesn't take " + line;
        if (const auto why = play(row, bars, script == &finished, *script); !why.empty())
            return "with " + line + ": NOT PLAYED, " + why;
        if (const auto words = warnings_of(*script); words.find(code) != std::string::npos)
            return "with " + line + " the run still says " + words;
    }
    const auto alike = [](const Bar& one, const Bar& other) {
        return one.timestamp == other.timestamp && one.open == other.open && one.high == other.high
            && one.low == other.low && one.close == other.close && one.volume == other.volume;
    };
    if (live.reads.size() != finished.reads.size() || live.reads.size() != 2 * bars.size())
        return "with " + line + ": " + std::to_string(live.reads.size() / 2) + " live bars and "
            + std::to_string(finished.reads.size() / 2) + " finished ones of " + std::to_string(bars.size());
    for (std::size_t i = 0; i < live.reads.size(); ++i)
        if (!alike(live.reads[i], finished.reads[i]))
            return "with " + line + (i % 2 ? ": the request at bar " : ": bar ") + std::to_string(i / 2 + 1)
                + " closes live at " + std::to_string(live.reads[i].close) + ", finished at "
                + std::to_string(finished.reads[i].close);
    return {};
}

bool check(const Row& row) {
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << row.name << "] " << what << '\n';
        return false;
    };
    const auto bars = bars_of(row);
    Script script;
    set_up(row, script);
    if (row.tell && !row.tell(script)) return fail("the run doesn't take what it is told");
    if (const auto why = play(row, bars, row.over_history, script); !why.empty()) return fail("NOT PLAYED, " + why);
    const auto said = warnings_of(script);
    const auto place = said.find(code);
    if (!row.says) return place == std::string::npos || fail("expected silence, got " + said);
    const auto of_this_date = of_the_date + (row.by_profile ? "" : of_all_others) + " to say so for good";
    const auto wanted = (row.line_alone ? "" : of_this_date) + of_the_line
        + (row.by_profile ? "" : ", beside all these days, too")
        + "\",\"session\":\"" + row.hours + "\"}," + code + '}';
    if (said.find(wanted) == std::string::npos) return fail("expected " + wanted + ", got " + said);
    if (said.find(code, place + 1) != std::string::npos) return fail("the run says it twice: " + said);
    const auto wrong = row.typed ? wrong_with_line(row, bars, said) : std::string{};
    return wrong.empty() || fail(wrong);
}
}  // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows()) ok &= check(row);
    return ok ? 0 : 1;
}
