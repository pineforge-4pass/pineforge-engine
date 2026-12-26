// A file of bars and the trading hours, and nothing else: that is how most runs start. Each date that the hours name
// counts as a trading day then, a holiday, too. So a day, a week, a month or a bar of several days that a script asks
// for can be wrong around it. The run says once on which dates it is so: no bar came on them by day, and nobody has
// spoken about them (untold_days_without_bars in docs/pages/report-schema.md). Where somebody has, and where the
// script asks for no day, it says nothing. The dates and the prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/save/run.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2035, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp new_year = on(1, 1), last_date = on(3, 2);                      // a Monday and a Friday
constexpr Stamp wednesday = on(1, 17), thursday = on(2, 8);                     // no bar comes on these two by day

int yyyymmdd(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return static_cast<int>(day.year * 10000 + day.month * 100 + day.day);
}
std::string text(Stamp date) {
    const auto number = std::to_string(yyyymmdd(date));
    return number.substr(0, 4) + '-' + number.substr(4, 2) + '-' + number.substr(6);
}

// In minutes of a date. An evening lies on the date before, and a Monday's on that of Friday if `far_monday`.
struct Part {
    int opens, closes;
};
struct Market {
    const char* hours = "0900-1500";
    std::vector<Part> parts{{540, 900}};
    bool far_monday = false;
    const char* type = "stock";
};
const std::vector<Part> night_and_day{{-420, 180}, {540, 900}};
const Market with_night{"1700-0300,0900-1500", night_and_day, false, "futures"},
    with_named_days{"1700-0300,0900-1500:23456", night_and_day, true, "futures"},
    // As TradingView writes such hours: a night of Friday's for Monday.
    of_two_entries{"1700F-0300,0900-1500:3456|1700F3-0300F2,0900-1500:2", night_and_day, true, "futures"};

enum class Ask { request, request_made_on_the_way, opening, end, change, trading_day, average };
struct Question {
    Ask what;
    const char* timeframe = "";
};

struct Script;
struct Case {
    std::string name;
    int days = 0;  // that the run names, 0: it says nothing
    Stamp first = wednesday;
    std::vector<Question> asks{{Ask::request, "D"}};
    Market market{};
    std::function<bool(Script&)> tell{};
    Stamp from = new_year;
    std::vector<Stamp> without{wednesday, thursday};
    bool nights_trade = false;  // on the evenings in front of these dates
    std::string rows = "60", chart = "60";
    Stamp live_from = 0;        // the first date that comes live
    bool saved = false;         // and halfway through its rows the run is saved, and a new one goes on
    bool counted = false;       // the older warning speaks, weekday_without_bars_counted
};

struct Script final : source::PineStrategyHost {
    explicit Script(const Case& played) : run_(played) {
        set_syminfo_type(run_.market.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(run_.market.hours);
        runtime_contexts().enable_history();
    }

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

// Of the whole hours of each trading date, or one for the date where the rows are days.
std::vector<Bar> rows_of(const Case& run) {
    std::vector<Bar> rows;
    for (Stamp date = run.from; date <= last_date; ++date) {
        if (weekday(date) > 4 && run.market.hours != std::string("24x7")) continue;
        const bool without = std::find(run.without.begin(), run.without.end(), date) != run.without.end();
        for (const Part& part : run.market.parts) {
            const bool night = part.opens < 0;
            if (without && !(night && run.nights_trade)) continue;
            const Stamp its_date = night && run.market.far_monday && weekday(date) == 0 ? date - 2 : date;
            for (int at = part.opens; at < part.closes; at += run.rows == "D" ? 1440 : 60) {
                const double price = 100 + static_cast<double>(rows.size() % 7);
                rows.push_back({price, price + 1, price - 1, price, 10, (its_date * 1440 + at) * 60'000});
            }
        }
    }
    return rows;
}

const std::string kept_apart =
    "no bar came by day on a date that the hours name, and nobody has named it as a day off, so the run counts it as a"
    " trading day: a day, a week, a month or a bar of several days can be wrong around it. If the market was closed"
    " then, name it in session_holidays, or take a market profile that has its days off";
const std::string ahead_of_the_data =
    ". The first of these dates lies ahead of your data, so the first week, month or year that holds it counts as begun"
    " before them: name it if it was a day off";

// Plays these rows live, from the first one of run.live_from on. The run that goes on is in `script` then.
bool play_live(const Case& run, const std::vector<Bar>& rows, std::unique_ptr<Script>& script) {
    const auto known = static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(), [&](const Bar& row) {
        return row.timestamp < run.live_from * 86'400'000;
    }));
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
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(script.get()));
    const std::string code = "\"code\":\"untold_days_without_bars\"";
    const auto place = said.find(code);
    if (place != std::string::npos && said.find(code, place + 1) != std::string::npos)
        return fail("the run says it twice: " + said);
    if ((said.find("weekday_without_bars_counted") != std::string::npos) != run.counted)
        return fail(std::string("expected ") + (run.counted ? "a" : "no") + " weekday_without_bars_counted, got " + said);
    if (!run.days) return place == std::string::npos || fail("expected silence, got " + said);
    const std::string wanted = "{\"args\":{\"days\":" + std::to_string(run.days) + ",\"first_day\":\"" + text(run.first)
        + "\",\"hint\":\"" + kept_apart + (run.first < run.from ? ahead_of_the_data : "") + "\"}," + code + '}';
    return said.find(wanted) != std::string::npos
        || fail("expected " + wanted + ", got " + (said.size() > 2 ? said : "no warning"));
}

bool name(Script& script, std::initializer_list<Stamp> dates) {
    return std::all_of(dates.begin(), dates.end(),
                       [&](Stamp date) { return script.add_session_holiday(yyyymmdd(date)); });
}
// Every trading date, from its opening by day on, with a bar for each on the exchange's own file, or the list of them.
std::vector<Bar> all_days() {
    Case days;
    days.rows = "D";
    return rows_of(days);
}

std::vector<Case> cases() {
    std::vector<Case> all;
    const auto add = [&](const std::string& name, int days, Stamp first = wednesday) -> Case& {
        all.emplace_back();
        all.back().name = name;
        all.back().days = days;
        all.back().first = first;
        return all.back();
    };
    add("two weekdays without a bar, nothing named", 2);

    // Who has spoken about them.
    add("one of them named", 1, thursday).tell = [](Script& run) { return name(run, {wednesday}); };
    add("both named", 0).tell = [](Script& run) { return name(run, {wednesday, thursday}); };
    add("both with hours of their own", 0).tell = [](Script& run) {
        return run.add_session_correction(yyyymmdd(wednesday), "0900-1200")
            && run.add_session_correction(yyyymmdd(thursday), "0900-1200");
    };
    add("a list of all trading days", 0).tell = [](Script& run) {
        std::vector<std::pair<Stamp, Stamp>> list;
        for (const Bar& day : all_days()) list.emplace_back(day.timestamp, day.timestamp + 6 * 3'600'000);
        return run.set_symbol_calendar(list);
    };
    add("the exchange's own days on file", 0).tell = [](Script& run) {
        const auto days = all_days();
        return run.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
    };
    const std::pair<Stamp, int> profiles[]{{thursday, 0}, {wednesday, 1}, {wednesday - 1, 2}};
    for (const auto& [until, days] : profiles)
        add("a market profile with its days off until " + text(until), days, days == 1 ? thursday : wednesday).tell =
            [until = until](Script& run) {
                run.set_syminfo_metadata("days_off_until", yyyymmdd(until));
                return true;
            };

    // Which questions count by days. Each of them is enough.
    add("no question", 0).asks = {};
    add("minutes alone", 0).asks = {
        {Ask::request, "240"}, {Ask::opening, "240"}, {Ask::end, "240"}, {Ask::change, "240"}};
    add("a request made on the way", 2).asks = {{Ask::request_made_on_the_way, "D"}};
    add("time(M)", 2).asks = {{Ask::opening, "M"}};
    add("time_close(D)", 2).asks = {{Ask::end, "D"}};
    add("timeframe.change(W)", 2).asks = {{Ask::change, "W"}};
    add("time_tradingday", 2).asks = {{Ask::trading_day}};
    add("ta.vwap", 2).asks = {{Ask::average}};
    add("all of them", 2).asks = {
        {Ask::request, "D"}, {Ask::opening, "M"}, {Ask::change, "W"}, {Ask::trading_day}, {Ask::average}};
    auto& joined = add("a chart of days made of these bars", 2);
    joined.asks = {};
    joined.chart = "D";

    // Which hours. The part by day decides: an evening in front of a day off trades for the next day.
    add("weekdays named", 2).market.hours = "0900-1500:23456";
    add("a shorter Friday in an entry of its own", 2).market = {"0900-1500:2345|0900-1400:6", {{540, 840}}};
    for (const bool nights_trade : {false, true})
        for (const Market& market : {with_night, with_named_days, of_two_entries}) {
            auto& run = add(market.hours + std::string(nights_trade ? ", the evening in front of them trades" : ""), 2);
            run.market = market;
            run.nights_trade = nights_trade;
        }
    add("over midnight", 2).market = {"1700-1600:23456", {{-420, 960}}, false, "futures"};
    add("24x7", 0).market = {"24x7", {{0, 1440}}, false, "crypto"};
    auto& short_day = add("a day that ends early", 0);
    short_day.without = {};
    short_day.market.parts = {{540, 660}};
    auto& days = add("rows of days", 0);
    days.rows = days.chart = "D";

    // Ahead of the first row, as far as the longest period begins there that the script asks for. With more than three
    // dates without a bar the data simply begin there. So do most files that begin in the middle of a week: there it
    // takes the first of January.
    const auto from = [&](const std::string& name, Stamp date, std::vector<Question> asks, int missing) {
        auto& run = add("data from " + text(date) + ", " + name, missing, new_year);
        run.from = date;
        run.asks = std::move(asks);
        run.without = {};
    };
    from("a request for a month", on(1, 2), {{Ask::request, "M"}}, 1);
    from("a request for a year", on(1, 2), {{Ask::request, "12M"}}, 1);
    from("a request for a week", on(1, 2), {{Ask::request, "W"}}, 1);
    from("a request for two days", on(1, 2), {{Ask::request, "2D"}}, 1);
    from("a request for a day", on(1, 2), {{Ask::request, "D"}}, 0);
    from("a day first, then time(M)", on(1, 2), {{Ask::request, "D"}, {Ask::opening, "M"}}, 1);
    from("three dates missing", on(1, 4), {{Ask::request, "M"}}, 3);
    from("four dates missing", on(1, 5), {{Ask::request, "M"}}, 0);
    from("the middle of a month", on(1, 15), {{Ask::request, "M"}}, 0);
    from("the middle of a week", on(1, 10), {{Ask::request, "W"}}, 0);
    auto& both = add("data from 2035-01-02, and two weekdays without a bar", 3, new_year);
    both.from = on(1, 2);
    both.asks = {{Ask::request, "M"}};
    auto& named = add("data from 2035-01-02, the first of January named", 0);
    named.from = on(1, 2);
    named.without = {};
    named.asks = {{Ask::request, "M"}};
    named.tell = [](Script& run) { return name(run, {new_year}); };

    // A live run says it of its history, with its first bar or before.
    add("a live run", 2).live_from = last_date;
    for (const bool saved : {false, true}) {
        auto& run = add(std::string("a live run that asks while it plays") + (saved ? ", saved and gone on" : ""), 2);
        run.live_from = last_date;
        run.asks = {{Ask::opening, "M"}};
        run.saved = saved;
    }

    // Nobody hears of the same days twice. An older warning tells of several days that are counted by the hours.
    for (const bool months_first : {false, true}) {
        auto& run = add(std::string("days counted by the hours") + (months_first ? ", months asked first" : ""), 0);
        run.market.type = "forex";
        run.asks = {{Ask::opening, "2D"}};
        if (months_first) run.asks.insert(run.asks.begin(), {Ask::opening, "M"});
        run.counted = true;
    }
    return all;
}

// Each run says it anew, and the next one can have been told of the days.
bool the_same_handle_again() {
    Case run;
    run.name = "the same handle again";
    run.asks = {{Ask::opening, "M"}};
    const auto rows = rows_of(run);
    Script script(run);
    bool ok = true;
    for (const bool named : {false, false, true}) {
        if (named) ok &= name(script, {wednesday, thursday});
        script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
        const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
        if ((said.find("untold_days_without_bars") == std::string::npos) == named) continue;
        std::cerr << "FAIL [" << run.name << "] " << (named ? "expected silence" : "expected the warning") << ", got "
                  << said << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = the_same_handle_again();
    for (const Case& run : cases()) ok &= check(run);
    return ok ? 0 : 1;
}
