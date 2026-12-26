// Many markets whose day opens on the evening before trade on holidays, too, and the exchange counts these bars for its
// next trading day. A run that nobody has told of the holiday makes a day of its own of them, so its chart has more
// days than the exchange. Most of these sessions end hours before the usual close, and that is all that the bars show.
// A trading day that closed early looks the same.
//
// So the run says it once, when the script first asks for a day or longer: how many dates look like that, which one is
// the first, and what to do. Whoever does it has the days of the exchange (doing_what_it_says).
//
// docs/pages/report-schema.md has the rule. The hours, the dates and the prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/save/run.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day, int year = 2035) {
    return native_calendar::native_civil_days(year, month, day);
}
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// The data have 25 weekdays. The first is a Monday and the last a Friday.
constexpr Stamp first_date = on(1, 1), last_date = on(2, 2);
constexpr Stamp holiday = on(1, 15), its_evening_alone = on(1, 25), short_day = on(1, 31);

int yyyymmdd(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return static_cast<int>(day.year * 10000 + day.month * 100 + day.day);
}
std::string text(Stamp date) {
    const auto number = std::to_string(yyyymmdd(date));
    return number.substr(0, 4) + '-' + number.substr(4, 2) + '-' + number.substr(6);
}

// In minutes of a date. An evening lies on the date before.
struct Part {
    int opens, closes;
};
struct Market {
    const char* hours;
    std::vector<Part> parts;
    const char* type = "futures";
    std::vector<Part> mondays{};  // where these have hours of their own
};
constexpr int noon = 720, evening = -120, shut = -100'000;
const Market over_midnight{"1700-1600", {{-420, 960}}};

enum class Ask { request, request_made_on_the_way, opening, end, change, trading_day, average };
struct Question {
    Ask what;
    const char* timeframe = "";
};

struct Script;
struct Case {
    std::string name;
    int days = 0;  // that look like a holiday, 0: the run says nothing
    Stamp first = holiday;
    // The dates that stop trading ahead of their close, and when: `shut` for one without a bar.
    std::map<Stamp, int> stops{{holiday, noon}, {its_evening_alone, evening}};
    std::function<bool(Script&)> tell{};
    std::vector<Question> asks{{Ask::request, "D"}};
    Market market = over_midnight;
    std::string rows = "60", chart = "60";
    Stamp from = first_date, until = last_date;
    Stamp live_from = 0;  // the first date that comes live
    bool saved = false;   // and halfway through its rows the run is saved, and a new one goes on
    int bars = 0;         // that the chart has, 0: not looked at
};

struct Script final : source::PineStrategyHost {
    explicit Script(const Case& played) : run_(played) {
        set_syminfo_type(run_.market.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(run_.market.hours);
        runtime_contexts().enable_history();
    }
    int bars = 0;
    bool days_off_named = false;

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
        int id = 0;
        for (const auto& asked : run_.asks)
            if (asked.what == Ask::request) register_security_eval(id++, asked.timeframe, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    bool save_script_state(save::Writer&) const override { return true; }
    bool load_script_state(save::Reader&) override { return true; }
    void on_source_bar(const Bar& bar) override {
        ++bars;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        for (const auto& asked : run_.asks) {
            const std::string timeframe = asked.timeframe;
            switch (asked.what) {
                case Ask::request: break;
                case Ask::request_made_on_the_way: {
                    auto& service = runtime_contexts();
                    const auto handle = service.get_or_create({1, timeframe, service.active_context()}, [&] {
                        return std::make_unique<Made>(make_runtime_security_cursor(timeframe, false, false, false));
                    });
                    service.advance(handle, runtime_security_frontier());
                    break;
                }
                case Ask::opening:
                    (void)pine_time(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
                    break;
                case Ask::end:
                    (void)pine_time_close(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
                    break;
                case Ask::change: (void)tf_change(prev_bar_timestamp_, bar.timestamp, timeframe, zone, hours); break;
                case Ask::trading_day: (void)pine_time_tradingday_calendar(bar.timestamp); break;
                case Ask::average: (void)average_.compute(bar.close, bar.volume, bar.timestamp, zone, hours); break;
            }
        }
    }

    const Case& run_;
    ta::VWAP average_;
};

std::vector<Bar> rows_of(const Case& run) {
    const bool daily = run.rows == "D";
    const int step = daily ? 1440 : std::stoi(run.rows);
    std::vector<Bar> rows;
    for (Stamp date = run.from; date <= run.until; ++date) {
        if (weekday(date) > 4 && run.market.hours != std::string("24x7")) continue;
        const auto stops = run.stops.find(date);
        for (const Part& part : weekday(date) || run.market.mondays.empty() ? run.market.parts : run.market.mondays) {
            const int until = stops == run.stops.end() ? part.closes : std::min(part.closes, stops->second);
            for (int at = part.opens; at < until; at += step) {
                const double price = 100 + static_cast<double>(rows.size() % 7);
                rows.push_back({price, price + 1, price - 1, price, 10, (date * 1440 + at) * 60'000});
            }
            if (daily) break;
        }
    }
    return rows;
}

// Plays these rows live, from the first one of run.live_from on. The run that goes on is in `script` then.
bool play_live(const Case& run, const std::vector<Bar>& rows, std::unique_ptr<Script>& script) {
    const auto opens = (run.live_from * 1440 + run.market.parts.front().opens) * 60'000;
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
            save::load_run(*script, rows.data(), static_cast<int>(known), run.rows, run.chart, state);
        }
        if (!script->stream_push_bar(rows[next])) return false;
    }
    return true;
}

// A market profile is the first way out, unless days off were told: by one, whose list doesn't hold these dates, or by
// the user, whose list takes the place of a profile's.
// expectation corrected: "from your first bar to your last" -> also those of the same year ahead of the first bar,
// because the first week, month and count of days begin with them (docs/pages/report-schema.md).
std::string sentence(Stamp first, bool told) {
    const std::string cure = told
        ? " Name"
        : " If there is a market profile with the days off of your market (--market-profile), take it. Else name";
    return "This run can have more days than the exchange, and every average over days counts them. Many markets that"
           " open on the evening before also trade on holidays; the exchange counts those bars for its next trading"
           " day. The first date that looks like a holiday is " + text(first) + "; a trading day that closed early"
           " looks the same." + cure + " every holiday of the exchange up to your last bar in session_holidays, also"
           " those that traded and those of the same year ahead of your first bar, such as 1 January, and each early"
           " close with its hours in session_corrections, such as 20241129=1700-1215. If the run asks about one of"
           " these holidays once more (whole_session_on_day_off), leave it on the list";
}

bool check(const Case& run) {
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << run.name << "] " << what << '\n';
        return false;
    };
    const auto rows = rows_of(run);
    auto script = std::make_unique<Script>(run);
    if (run.tell && !run.tell(*script)) return fail("NOT PLAYED, the run doesn't take what it is told");
    bool played = true;
    try {
        if (run.live_from) played = play_live(run, rows, script);
        else script->run(rows.data(), static_cast<int>(rows.size()), run.rows, run.chart);
    } catch (const std::exception& error) {
        return fail(std::string("NOT PLAYED, ") + error.what());
    }
    if (!played || !script->last_error().empty()) return fail("NOT PLAYED, '" + script->last_error() + "'");
    if (run.bars && script->bars != run.bars)
        return fail("expected " + std::to_string(run.bars) + " bars, got " + std::to_string(script->bars));
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(script.get()));
    const std::string code = "\"code\":\"holidays_counted_as_days\"";
    const auto place = said.find(code);
    if (place != std::string::npos && said.find(code, place + 1) != std::string::npos)
        return fail("the run says it twice: " + said);
    if (!run.days) return place == std::string::npos || fail("expected silence, got " + said);
    const std::string wanted = "{\"args\":{\"days\":" + std::to_string(run.days) + ",\"first_day\":\""
        + text(run.first) + "\",\"hint\":\"" + sentence(run.first, script->days_off_named) + "\"}," + code + '}';
    return said.find(wanted) != std::string::npos
        || fail("expected " + wanted + ", got " + (said.size() > 2 ? said : "no warning"));
}

bool name(Script& script, std::initializer_list<Stamp> dates) {
    script.days_off_named = true;
    return std::all_of(dates.begin(), dates.end(),
                       [&](Stamp date) { return script.add_session_holiday(yyyymmdd(date)); });
}

std::vector<Case> cases() {
    std::vector<Case> all;
    const auto add = [&](const std::string& name, int days, Stamp first = holiday) -> Case& {
        all.emplace_back();
        all.back().name = name;
        all.back().days = days;
        all.back().first = first;
        return all.back();
    };
    add("a holiday that stops at noon and one with nothing but its evening, nothing named", 2);

    // Which dates look like a holiday: those that stop an hour ahead of their close or more. The data's last date can
    // still go on, and a date without any bar gives no day.
    const std::tuple<const char*, int, const char*, int> ends[]{
        {"stops an hour ahead of its close", 900, "60", 1}, {"stops half an hour ahead of it", 930, "30", 0},
        {"has no bar", shut, "60", 0}};
    for (const auto& [what, stops, rows, days] : ends) {
        auto& run = add(std::string("a date that ") + what, days);
        run.stops = {{holiday, stops}};
        run.rows = run.chart = rows;
    }
    add("the last date stops at noon", 0).stops = {{last_date, noon}};
    auto& long_rows = add("rows of four hours", 2);
    long_rows.rows = long_rows.chart = "240";
    // More than three dates and a tenth of all others: that is a thin market. Here it takes six of 24.
    for (const int many : {5, 6}) {
        auto& thin = add(std::to_string(many) + " such dates", many == 5 ? 5 : 0, first_date);
        thin.stops.clear();
        for (int date = 0; date < many; ++date) thin.stops[first_date + date + date / 5 * 2] = noon;
    }
    // Or, in a short file, more than half of the dates.
    for (const int many : {1, 2}) {
        auto& few = add(std::to_string(many) + " of three dates", many == 1 ? 1 : 0, first_date);
        few.until = first_date + 3;
        few.stops = {{first_date, noon}, {first_date + 1, many == 1 ? 960 : noon}};
    }

    // Who has spoken about them.
    add("one of them named", 1, its_evening_alone).tell = [](Script& run) { return name(run, {holiday}); };
    add("both named", 0).tell = [](Script& run) { return name(run, {holiday, its_evening_alone}); };
    add("one with hours of its own", 1, its_evening_alone).tell = [](Script& run) {
        return run.add_session_correction(yyyymmdd(holiday), "1700-1200");
    };
    add("a list of all trading days", 0).tell = [](Script& run) {
        std::vector<std::pair<Stamp, Stamp>> list;
        for (Stamp date = first_date; date <= last_date; ++date)
            if (weekday(date) <= 4) list.emplace_back((date * 1440 - 420) * 60'000, (date * 1440 + 960) * 60'000);
        return run.set_symbol_calendar(list);
    };
    // The exchange's own days on file tell up to their last bar which ones it has.
    for (const auto& [until, days] : {std::pair{last_date, 0}, std::pair{on(1, 18), 1}})
        add("the exchange's own days on file until " + text(until), days, its_evening_alone).tell =
            [until = until](Script& run) {
                Case days_on_file;
                days_on_file.rows = "D";
                days_on_file.until = until;
                const auto rows = rows_of(days_on_file);
                return run.set_native_security_feed("1D", rows.data(), static_cast<int>(rows.size()));
            };
    constexpr Stamp new_year = on(1, 1);
    const std::pair<Stamp, int> profiles[]{{its_evening_alone, 0}, {holiday, 1}, {holiday - 1, 2}};
    for (const auto& [until, days] : profiles)
        add("a market profile with its days off until " + text(until), days, days == 1 ? its_evening_alone : holiday)
            .tell = [until = until](Script& run) {
                run.set_syminfo_metadata("days_off_until", yyyymmdd(until));
                return name(run, {new_year});
            };
    // Its list tells nothing of the years ahead of the first one in it. Here it holds one of two dates.
    constexpr Stamp december = on(12, 20, 2034);
    auto& older = add("data from the year ahead of a market profile's list", 1, december);
    older.from = on(12, 4, 2034);
    older.until = on(1, 19);
    older.stops = {{december, noon}, {holiday, noon}};
    older.tell = [](Script& run) {
        run.set_syminfo_metadata("days_off_until", 20351231);
        return name(run, {new_year});
    };
    // A list that names none in a year of the data doesn't reach so far. There a date without any bar counts, too.
    constexpr Stamp christmas = on(12, 25, 2034);
    const auto over_two_years = [&](const std::string& what, int days, const std::vector<Stamp>& named) {
        auto& run = add("no bar on two dates of two years, " + what, days, christmas);
        run.from = on(12, 4, 2034);
        run.until = on(1, 12);
        run.stops = {{christmas, shut}, {new_year, shut}};
        run.tell = [named](Script& script) {
            return std::all_of(named.begin(), named.end(), [&](Stamp date) { return name(script, {date}); });
        };
    };
    over_two_years("nothing named", 0, {});
    over_two_years("the one of the second year named", 1, {new_year});
    over_two_years("both named", 0, {christmas, new_year});
    over_two_years("another one of the first year named", 0, {on(12, 5, 2034), new_year});

    // Which questions: everything about a day or longer.
    add("no question", 0).asks = {};
    add("minutes alone", 0).asks = {
        {Ask::request, "240"}, {Ask::opening, "240"}, {Ask::end, "240"}, {Ask::change, "240"}};
    const Question of_days[]{{Ask::request, "W"}, {Ask::request, "M"}, {Ask::request_made_on_the_way, "D"},
                             {Ask::opening, "D"}, {Ask::end, "2D"},    {Ask::change, "D"},
                             {Ask::trading_day},  {Ask::average}};
    for (const auto& question : of_days)
        add("question " + std::to_string(static_cast<int>(question.what)) + " for " + question.timeframe, 2).asks = {
            question};
    add("several questions", 2).asks = {{Ask::request, "D"}, {Ask::request, "W"}, {Ask::opening, "M"}};
    for (const char* const chart : {"D", "W"}) {
        auto& joined = add(std::string("a chart of ") + chart + " made of these bars", 2);
        joined.asks = {};
        joined.chart = chart;
    }
    // The file has days of its own then.
    auto& daily = add("rows of days", 0);
    daily.rows = daily.chart = "D";

    // Which markets: those that open on the evening before, without a break. Behind a break the day itself shows if the
    // market was open, and another warning tells of an evening alone (test_untold_days_without_bars).
    for (const Market& market : {Market{"1700-1600:23456", {{-420, 960}}}, Market{"1700-1700", {{-420, 1020}}}})
        add(market.hours, 2).market = market;
    for (const Market& market : {Market{"0900-1500", {{540, 900}}}, Market{"0900-1500:23456", {{540, 900}}},
                                 Market{"1700-0300,0900-1500", {{-420, 180}, {540, 900}}},
                                 Market{"24x7", {{0, 1440}}, "crypto"}})
        add(market.hours, 0).market = market;
    // By hours of several entries that is asked for each date by itself. Here Mondays open on Friday's evening and have
    // a break behind it, and the holiday that stops at noon is one of them.
    add("a break on Mondays alone", 1, its_evening_alone).market = {
        "1700-1600:3456|1700F3-2300F3,0900-1600:2", {{-420, 960}}, "futures", {{-3300, -2940}, {540, 960}}};
    // On forex and cfd TradingView has a day for each date. Crypto is also the type of a run that nobody has told one.
    const std::pair<const char*, int> types[]{{"forex", 0}, {"cfd", 0}, {"index", 2}, {"stock", 2}, {"crypto", 2}};
    for (const auto& [type, days] : types) add(type, days).market.type = type;

    // A live run says it of its history.
    for (const bool saved : {false, true}) {
        auto& live = add(std::string("a live run") + (saved ? ", saved and gone on" : ""), 2);
        live.live_from = on(1, 29);
        live.saved = saved;
    }

    // Doing what it says. The run counts a day for each date with bars. Told of the two holidays it has their bars in
    // the next day, as the exchange does, and the day that closed early stays a day.
    auto& untold = add("three dates that stop early, a chart of days", 3);
    untold.stops[short_day] = noon;
    untold.asks = {};
    untold.chart = "D";
    untold.bars = 25;
    auto& doing_what_it_says = add("the same with all that the sentence asks for", 0);
    doing_what_it_says.stops = untold.stops;
    doing_what_it_says.asks = {};
    doing_what_it_says.chart = "D";
    doing_what_it_says.bars = 23;
    doing_what_it_says.tell = [](Script& run) {
        return name(run, {holiday, its_evening_alone})
            && run.add_session_correction(yyyymmdd(short_day), "1700-1200");
    };
    return all;
}

// Each run says it anew, and the next one can have been told of the days.
bool the_same_handle_again() {
    Case run;
    const auto rows = rows_of(run);
    Script script(run);
    const auto says_it = [&] {
        script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
        const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
        return said.find("holidays_counted_as_days") != std::string::npos;
    };
    const bool first = says_it(), second = says_it(), named = name(script, {holiday, its_evening_alone});
    const bool third = says_it();
    if (first && second && named && !third) return true;
    std::cerr << "FAIL [the same handle again] expected the warning twice and then silence, got " << first << second
              << third << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Case& run : cases()) ok &= check(run);
    ok &= the_same_handle_again();
    return ok ? 0 : 1;
}
