// A file of bars and the trading hours, and nothing else: that is how most runs start. Each date that the hours name
// counts as a trading day then, a holiday, too. Over history the later bars show that the market was closed, so mostly
// nothing hangs on it. Where something does, the run says once on which dates it is so, what it is and what to do
// (untold_days_without_bars in docs/pages/report-schema.md):
//   the evening in front of the day off has trades, which count for the date and not for the next trading day;
//   time() or time_close() counts a week or a month from a day off with which it begins;
//   the date lies right in front of the data, so the period that it opens counts as begun before them, or a request
//   shows this period without the date;
//   the run is live and knows no day off that is still to come.
// Where somebody has spoken about the date, and where nothing hangs on it, the run says nothing. On forex, cfd and
// crypto TradingView counts each date of the hours, with a bar or without. So there nobody is asked to name one. The
// dates and the prices are made up.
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
constexpr Stamp monday = on(1, 15), wednesday = on(1, 17), friday = on(1, 19), thursday = on(2, 8);
constexpr Stamp month_ends = on(1, 31), month_begins = on(2, 1);                // a Wednesday and a Thursday

int yyyymmdd(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return static_cast<int>(day.year * 10000 + day.month * 100 + day.day);
}
std::string text(Stamp date) {
    const auto number = std::to_string(yyyymmdd(date));
    return number.substr(0, 4) + '-' + number.substr(4, 2) + '-' + number.substr(6);
}

// What the run says of the dates. `each_counts`: on a type of symbol for which each date of the hours counts.
// `by_profile`: the run has the days off of a market profile already, which are no other way out then.
constexpr int evening = 1, opening = 2, hidden = 4, begun = 8, counted = 16, to_come = 32, lacking = 64,
              each_counts = 128, by_profile = 256;
std::string words(int because) {
    std::string all = "no bar came by day on a date that the hours name";
    all += because & each_counts ? "." : ", and nobody has named it as a day off.";
    if (because & evening)
        all += " Its evening has trades. They count for this date and not for the next trading day, so a day, a week, a"
               " month or a bar of several days is wrong around it.";
    if (because & opening)
        all += " time() and time_close() count the week or the month that begins with it from this date, and not from"
               " its first trade.";
    if (because & (hidden | begun | counted | lacking)) all += " The first of these dates lies ahead of your data.";
    if (because & hidden)
        all += " So the first week, month or year counts as begun before them, and a request doesn't show it.";
    if (because & begun) all += " The first week, month or year counts from it, and not from your first bar.";
    if (because & counted) all += " Bars of several days are counted from it, so they can hold other days.";
    if (because & lacking)
        all += " A request shows the first week, month or year although this date is missing in it.";
    if (because & to_come)
        all += " Over history the bars show such a day. A live run can't know one before it comes, so a week, a month"
               " or a bar of several days can be wrong around it.";
    if (because & each_counts) return all + " Let your data begin some days earlier";
    if (because & lacking) all += " If the market was open then, let your data begin some days earlier.";
    all += because & to_come ? " Name all days off in session_holidays, those of the past and those to come"
                             : " If the market was closed then, name all days off in session_holidays";
    // expectation corrected: "all days off" alone -> also those ahead of the data, because the first week, month and
    // count of days begin with them, and whoever reads "all" thinks of the dates of the file.
    all += ", also those of the same year ahead of your first bar, such as 1 January";
    if (because & evening) all += ", and each holiday that traded by day";
    all += ", and all early closes in session_corrections, such as 20251128=0930-1300";
    return all + (because & by_profile ? "" : ", or take a market profile that has them (--market-profile)");
}

// In minutes of a date. An evening lies on the date before, and a Monday's on that of Friday if `far_monday`.
struct Part {
    int opens, closes;
};
struct Market {
    const char* hours;
    std::vector<Part> parts;
    bool far_monday = false;
    const char* type = "futures";
    std::vector<Part> mondays{};  // where these have hours of their own
};
const std::vector<Part> night_and_day{{-420, 180}, {540, 900}};
const Market by_day{"0900-1500", {{540, 900}}, false, "stock"}, with_night{"1700-0300,0900-1500", night_and_day},
    with_named_days{"1700-0300,0900-1500:23456", night_and_day, true},
    // As TradingView writes such hours: a night of Friday's for Monday.
    of_two_entries{"1700F-0300,0900-1500:3456|1700F3-0300F2,0900-1500:2", night_and_day, true};

enum class Ask { request, request_made_on_the_way, opening, end, change, trading_day, average };
struct Question {
    Ask what;
    const char* timeframe = "";
};

struct Script;
struct Case {
    std::string name;
    int days = 0;  // that the run names, 0: it says nothing
    int because = evening;
    Stamp first = wednesday;
    std::vector<Question> asks{{Ask::request, "D"}};
    Market market = with_night;
    std::function<bool(Script&)> tell{};
    Stamp from = new_year;
    std::vector<Stamp> without{wednesday, thursday};
    bool nights_trade = true;   // on the evenings in front of these dates
    std::string rows = "60", chart = "60";
    bool at_midnight = false;   // rows of days carry their dates alone, and not their openings
    Stamp live_from = 0;        // the first date that comes live
    bool by_trades = false;     // one at the opening of each row
    bool saved = false;         // and halfway through its rows the run is saved, and a new one goes on
    bool counted = false;       // the older warning speaks, weekday_without_bars_counted
    bool in_tokyo = false;      // nine hours ahead of UTC, all year
};

struct Script final : source::PineStrategyHost {
    explicit Script(const Case& played) : run_(played) {
        set_syminfo_type(run_.market.type);
        set_syminfo_timezone(run_.in_tokyo ? "Asia/Tokyo" : "UTC");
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
        for (const Part& part : weekday(date) || run.market.mondays.empty() ? run.market.parts : run.market.mondays) {
            const bool night = part.opens < 0;
            if (without && !(night && run.nights_trade)) continue;
            const Stamp its_date = night && run.market.far_monday && weekday(date) == 0 ? date - 2 : date;
            for (int at = run.at_midnight ? 0 : part.opens; at < part.closes; at += run.rows == "D" ? 1440 : 60) {
                const double price = 100 + static_cast<double>(rows.size() % 7);
                const Stamp minute = its_date * 1440 + at - (run.in_tokyo ? 540 : 0);
                rows.push_back({price, price + 1, price - 1, price, 10, minute * 60'000});
            }
            if (run.rows == "D") break;  // the day opens with its first part
        }
    }
    return rows;
}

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
    const std::string older = "weekday_without_bars_counted";
    if ((said.find(older) != std::string::npos) != run.counted)
        return fail((run.counted ? "expected a " : "expected no ") + older + ", got " + said);
    if (!run.days) return place == std::string::npos || fail("expected silence, got " + said);
    const std::string wanted = "{\"args\":{\"days\":" + std::to_string(run.days) + ",\"first_day\":\"" + text(run.first)
        + "\",\"hint\":\"" + words(run.because) + "\"}," + code + '}';
    return said.find(wanted) != std::string::npos
        || fail("expected " + wanted + ", got " + (said.size() > 2 ? said : "no warning"));
}

bool name(Script& script, std::initializer_list<Stamp> dates) {
    return std::all_of(dates.begin(), dates.end(),
                       [&](Stamp date) { return script.add_session_holiday(yyyymmdd(date)); });
}
// Every trading date, from its opening on, with a bar for each on the exchange's own file, or the list of them.
std::vector<Bar> all_days() {
    Case days;
    days.rows = "D";
    days.nights_trade = false;
    return rows_of(days);
}

// expectation corrected in this whole list: each weekday without a bar is named wherever a script asks for a day or
// more -> only where one of the four things at the top hangs on it, because over history the later bars show that the
// market was closed, and a run with the day named gives the same values.
std::vector<Case> cases() {
    std::vector<Case> all;
    const auto add = [&](const std::string& name, int days, Stamp first = wednesday) -> Case& {
        all.emplace_back();
        all.back().name = name;
        all.back().days = days;
        all.back().first = first;
        return all.back();
    };
    add("two weekdays with nothing but the evening in front of them, nothing named", 2);

    // Who has spoken about them.
    add("one of them named", 1, thursday).tell = [](Script& run) { return name(run, {wednesday}); };
    add("both named", 0).tell = [](Script& run) { return name(run, {wednesday, thursday}); };
    add("both with hours of their own", 0).tell = [](Script& run) {
        return run.add_session_correction(yyyymmdd(wednesday), "0900-1200")
            && run.add_session_correction(yyyymmdd(thursday), "0900-1200");
    };
    add("a list of all trading days", 0).tell = [](Script& run) {
        std::vector<std::pair<Stamp, Stamp>> list;
        for (const Bar& day : all_days()) list.emplace_back(day.timestamp, day.timestamp + 22 * 3'600'000);
        return run.set_symbol_calendar(list);
    };
    add("the exchange's own days on file", 0).tell = [](Script& run) {
        const auto days = all_days();
        return run.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
    };
    const std::pair<Stamp, int> profiles[]{{thursday, 0}, {wednesday, 1}, {wednesday - 1, 2}};
    for (const auto& [until, days] : profiles) {
        auto& run = add("a market profile with its days off until " + text(until), days,
                        days == 1 ? thursday : wednesday);
        run.because = evening | by_profile;
        run.tell = [until = until](Script& script) {
            script.set_syminfo_metadata("days_off_until", yyyymmdd(until));
            return true;
        };
    }
    // Its list tells nothing of the years ahead of the first one in it.
    auto& later = add("a market profile with its days off from the next year on", 2);
    later.because = evening | by_profile;
    later.tell = [](Script& script) {
        script.set_syminfo_metadata("days_off_until", 20361231);
        return script.add_session_holiday(20360101);
    };

    // Which questions. A day and several days are wrong around each such date.
    add("no question", 0).asks = {};
    add("minutes alone", 0).asks = {
        {Ask::request, "240"}, {Ask::opening, "240"}, {Ask::end, "240"}, {Ask::change, "240"}};
    const Question of_days[]{{Ask::request, "2D"}, {Ask::request_made_on_the_way, "D"}, {Ask::opening, "D"},
                             {Ask::end, "2D"}, {Ask::change, "D"}, {Ask::trading_day}, {Ask::average}};
    for (const auto& question : of_days)
        add("question " + std::to_string(static_cast<int>(question.what)) + " for " + question.timeframe, 2).asks = {
            question};
    for (const char* const chart : {"D", "2D"}) {
        auto& joined = add(std::string("a chart of ") + chart + " made of these bars", 2);
        joined.asks = {};
        joined.chart = chart;
    }
    // A week and a month are, where they end with the date: its evening belongs to the next one.
    const auto one = [&](const std::string& name, Stamp date, std::vector<Question> asks, int days = 1) -> Case& {
        auto& run = add(name + ", without " + text(date), days, date);
        run.without = {date};
        run.asks = std::move(asks);
        return run;
    };
    for (const Ask what : {Ask::request, Ask::request_made_on_the_way, Ask::opening, Ask::end, Ask::change}) {
        const auto kind = "question " + std::to_string(static_cast<int>(what));
        (void)one(kind + " for a week", friday, {{what, "W"}});
        (void)one(kind + " for a week", wednesday, {{what, "W"}}, 0);
        (void)one(kind + " for a month", month_ends, {{what, "M"}});
        (void)one(kind + " for a month", friday, {{what, "M"}}, 0);
    }
    (void)one("a request for a quarter", month_ends, {{Ask::request, "3M"}}, 0);
    one("a chart of weeks made of these bars", friday, {}).chart = "W";
    // The second question touches a date that the first one left alone.
    auto& both_asked = one("a week, and then a day", friday, {{Ask::request, "W"}, {Ask::opening, "D"}}, 2);
    both_asked.without = {wednesday, friday};
    both_asked.first = wednesday;

    // Which hours. The same evening with weekdays named, and in a text of several entries.
    for (const Market& market : {with_named_days, of_two_entries}) add(market.hours, 2).market = market;
    // Where nobody has traded at all, only time() and time_close() of a week or a month that begins with the date go by
    // it, and on hours with a night apart from the day not even they do.
    const std::vector<Question> everything{{Ask::request, "D"},  {Ask::request, "2D"}, {Ask::request, "W"},
                                           {Ask::request, "M"},  {Ask::opening, "D"},  {Ask::end, "2D"},
                                           {Ask::change, "2D"},  {Ask::change, "W"},   {Ask::change, "M"},
                                           {Ask::trading_day},   {Ask::average}};
    for (const Market& market : {by_day, Market{"0900-1500:23456", {{540, 900}}},
                                 Market{"0900-1500:2345|0900-1400:6", {{540, 840}}},
                                 Market{"1700-1600:23456", {{-420, 960}}}, with_night, with_named_days}) {
        const bool night = market.parts.size() > 1;
        const auto closed = [&](const std::string& what, Stamp date, std::vector<Question> asks, int days) -> Case& {
            auto& run = one(market.hours + std::string(", closed all day, ") + what, date, std::move(asks), days);
            run.market = market;
            run.nights_trade = false;
            run.because = opening;
            return run;
        };
        (void)closed("all that isn't time() or time_close() of a week or a month", monday, everything, 0);
        (void)closed("the same", month_begins, everything, 0);
        (void)closed("time(W)", monday, {{Ask::opening, "W"}}, !night);
        (void)closed("time_close(W)", monday, {{Ask::end, "W"}}, !night);
        (void)closed("time(M)", month_begins, {{Ask::opening, "M"}}, !night);
        (void)closed("time(W)", friday, {{Ask::opening, "W"}}, 0);
        (void)closed("time(M)", monday, {{Ask::opening, "M"}}, 0);
        auto& two = closed("time(W) behind two of them", monday, {{Ask::opening, "W"}}, night ? 0 : 2);
        two.without = {monday, monday + 1};
    }
    // Hours of several entries have to have such a night in each of them. Here Mondays alone have one, and time() goes
    // by the date also for a week that begins with a Monday off.
    const Market break_on_mondays{"1700-1600:3456|1700F3-2300F3,0900-1600:2", {{-420, 960}}, true, "futures",
                                  {{-420, -60}, {540, 960}}};
    for (const Market& market : {of_two_entries, break_on_mondays})
        for (const auto& [asked, date] : {std::pair{"W", monday}, std::pair{"M", month_begins}})
            for (const Ask what : {Ask::opening, Ask::end, Ask::request}) {
                const bool counts = what != Ask::request && !market.mondays.empty();
                auto& run = one(market.hours + std::string(", closed all day, question ")
                                    + std::to_string(static_cast<int>(what)) + " for " + asked,
                                date, {{what, asked}}, counts);
                run.market = market;
                run.nights_trade = false;
                run.because = opening;
            }
    auto& round_the_clock = add("24x7", 0);
    round_the_clock.market = {"24x7", {{0, 1440}}, false, "crypto"};
    round_the_clock.asks = {{Ask::request, "D"}, {Ask::opening, "W"}};
    auto& short_day = add("a day that ends early", 0);
    short_day.without = {};
    short_day.market = {"0900-1500", {{540, 660}}};
    short_day.asks = {{Ask::opening, "W"}};

    // Ahead of the first row, as far as a period begins there that the script asks for. With more than three dates
    // without a bar the data simply begin there. So do most files that begin in the middle of a week: there it takes
    // the first of January.
    const auto from = [&](const std::string& name, Stamp date, std::vector<Question> asks, int missing) -> Case& {
        auto& run = add("data from " + text(date) + ", " + name, missing, new_year);
        run.market = by_day;
        run.because = hidden;
        run.from = date;
        run.asks = std::move(asks);
        run.without = {};
        return run;
    };
    for (const char* const asked : {"W", "M", "3M", "12M"})
        (void)from(std::string("a request for ") + asked, on(1, 2), {{Ask::request, asked}}, 1);
    from("a request for two days", on(1, 2), {{Ask::request, "2D"}}, 1).because = counted;
    from("two days and a month", on(1, 2), {{Ask::request, "2D"}, {Ask::request, "M"}}, 1).because = counted | hidden;
    (void)from("time(M)", on(1, 2), {{Ask::opening, "M"}}, 1);
    (void)from("the first bar of each month", on(1, 2), {{Ask::change, "M"}}, 0);
    from("a chart of weeks", on(1, 2), {}, 1).chart = "W";
    (void)from("a request for a day", on(1, 2), {{Ask::request, "D"}}, 0);
    (void)from("a day first, then a month", on(1, 2), {{Ask::request, "D"}, {Ask::request, "M"}}, 1);
    (void)from("three dates missing", on(1, 4), {{Ask::request, "M"}}, 3);
    (void)from("four dates missing", on(1, 5), {{Ask::request, "M"}}, 0);
    (void)from("the middle of a month", on(1, 15), {{Ask::request, "M"}}, 0);
    (void)from("the middle of a week", on(1, 10), {{Ask::request, "W"}}, 0);
    // Several days look back to the first of January, and a month that is asked behind them to its own first day.
    from("two days first, then a month", on(2, 2), {{Ask::request, "2D"}, {Ask::request, "M"}}, 1).first = month_begins;
    // Where the hours open on the evening before, the data begin on the month's first date. So a request shows it.
    const Market over_midnight{"1700-1600", {{-420, 960}}};
    from("a request for a month over midnight", on(1, 2), {{Ask::request, "M"}}, 0).market = over_midnight;
    auto& its_opening = from("time(M) over midnight", on(1, 2), {{Ask::opening, "M"}}, 1);
    its_opening.market = over_midnight;
    its_opening.because = begun;
    // But a request shows it so, too, if the month's first trading day is missing: data that begin on the evening of
    // this very date, or days that are stamped at a midnight east of Greenwich, which lies on the date before by UTC.
    const auto name_new_year = [](Script& run) { return name(run, {new_year}); };
    const auto lacks = [&](const std::string& name, Stamp date, const char* asked, Stamp missing) -> Case& {
        auto& run = from("the first trading day is missing, " + name + ", " + asked, date, {{Ask::request, asked}}, 1);
        run.market = over_midnight;
        run.because = lacking;
        run.first = missing;
        run.tell = name_new_year;
        return run;
    };
    for (const char* const asked : {"W", "M", "3M", "12M"}) {
        (void)lacks("over midnight", on(1, 3), asked, on(1, 2));
        lacks("live", on(1, 3), asked, on(1, 2)).live_from = last_date;
        auto& in_tokyo = lacks("rows of days in Tokyo", on(1, 3), asked, on(1, 2));
        in_tokyo.market = by_day;
        in_tokyo.rows = in_tokyo.chart = "D";
        in_tokyo.at_midnight = in_tokyo.in_tokyo = true;
    }
    (void)lacks("a Monday", on(1, 9), "W", on(1, 8));
    lacks("a Monday that is named", on(1, 9), "W", on(1, 8)).tell = [](Script& run) { return name(run, {on(1, 8)}); };
    all.back().days = 0;
    lacks("the first bar of each month", on(1, 3), "D", on(1, 2)).asks = {{Ask::change, "M"}};
    all.back().days = 0;
    auto& named = add("data from 2035-01-02, the first of January named", 0);
    named.market = by_day;
    named.from = on(1, 2);
    named.without = {};
    named.asks = {{Ask::request, "M"}};
    named.tell = [](Script& run) { return name(run, {new_year}); };

    // A live run says it of its history, with its first bar or before. Its bars show no day off that is still to come.
    const auto live = [&](const std::string& name, int days, std::vector<Question> asks) -> Case& {
        auto& run = add("a live run, " + name, days);
        run.market = by_day;
        run.because = to_come;
        run.live_from = last_date;
        run.asks = std::move(asks);
        return run;
    };
    for (const char* const asked : {"2D", "W", "M"})
        (void)live(std::string("a request for ") + asked, 2, {{Ask::request, asked}});
    (void)live("a request for a day", 0, {{Ask::request, "D"}});
    for (const bool saved : {false, true})
        live(std::string("which asks while it plays") + (saved ? ", saved and gone on" : ""), 2, {{Ask::change, "M"}})
            .saved = saved;
    auto& behind_evenings = live("a request for a day behind such evenings", 2, {{Ask::request, "D"}});
    behind_evenings.market = with_night;
    behind_evenings.because = evening;

    // Over history rows of days show themselves which dates trade. A live run can't know a day off ahead of it. A day
    // alone is right there all the same.
    const auto daily = [&](const std::string& name, int missing, const char* asked) -> Case& {
        auto& run = live("rows of days, " + name, missing, {{Ask::request, asked}});
        run.rows = run.chart = "D";
        run.nights_trade = false;
        return run;
    };
    for (const char* const asked : {"2D", "W", "M"}) (void)daily(std::string("a request for ") + asked, 2, asked);
    (void)daily("a request for a day", 0, "D");
    daily("stamped at midnight", 2, "W").at_midnight = true;
    daily("a night in front of the day", 2, "W").market = with_night;
    daily("a chart of weeks", 2, "W").chart = "W";
    daily("both dates named", 0, "W").tell = [](Script& run) { return name(run, {wednesday, thursday}); };
    auto& other = daily("one of them named", 1, "W");
    other.first = thursday;
    other.tell = [](Script& run) { return name(run, {wednesday}); };
    auto& finished = daily("the same rows over history", 0, "W");
    finished.live_from = 0;
    // Nor can rows of days show a date ahead of the first of them, live or not.
    const auto from_january = [&](const std::string& name, int missing, const char* asked) -> Case& {
        auto& run = daily("from 2035-01-02, " + name, missing, asked);
        run.first = new_year;
        run.from = on(1, 2);
        run.because = hidden;
        return run;
    };
    from_january("and two weekdays without a bar", 3, "M").because = hidden | to_come;
    from_january("no other date missing", 1, "M").without = {};
    for (const char* const asked : {"2D", "W", "M", "12M"}) {
        auto& run = from_january(std::string("over history, a request for ") + asked, 1, asked);
        run.live_from = 0;
        run.at_midnight = true;
        if (asked == std::string("2D")) run.because = counted;
    }

    // A history without such a date can't tell of them. Then the run says it as soon as it hears of the first one that
    // came live: with the next trade, or with the next row of a day that is stamped at a midnight. Other rows show by
    // their stamps that one is missing, and a run by them stops.
    const auto passes = [&](const std::string& name, std::vector<Question> asks, int days = 1) -> Case& {
        auto& run = live("the day off comes live, " + name, days, std::move(asks));
        run.first = thursday;
        run.without = {thursday, on(2, 14)};
        run.live_from = month_begins;
        run.by_trades = true;
        return run;
    };
    for (const char* const asked : {"2D", "W", "M"}) {
        (void)passes(std::string("a request for ") + asked, {{Ask::request, asked}});
        auto& of_days = passes(std::string("rows of days, a request for ") + asked, {{Ask::request, asked}});
        of_days.rows = of_days.chart = "D";
        of_days.by_trades = false;
        of_days.at_midnight = true;
    }
    (void)passes("a request for a day", {{Ask::request, "D"}}, 0);
    passes("saved and gone on", {{Ask::request, "W"}}).saved = true;
    passes("both dates named", {{Ask::request, "W"}}, 0).tell = [](Script& run) {
        return name(run, {thursday, on(2, 14)});
    };

    // Forex and cfd count each date, as TradingView does. Nothing is wrong around one, live or not. Only a first month
    // that no request shows, or that lacks its first trading day, is told. The way out is to begin earlier and not to
    // name a day.
    for (const char* const type : {"forex", "cfd"}) {
        const auto counts_each = [&](Case& run) -> Case& {
            run.name = std::string(type) + ", " + run.name;
            run.market.type = type;
            return run;
        };
        (void)counts_each(add("two weekdays with nothing but the evening in front of them", 0));
        auto& opens = counts_each(one("time(W)", monday, {{Ask::opening, "W"}}, 0));
        opens.market.hours = by_day.hours;
        opens.market.parts = by_day.parts;
        for (const char* const asked : {"2D", "W", "M"})
            (void)counts_each(live(std::string("a request for ") + asked, 0, {{Ask::request, asked}}));
        (void)counts_each(from("two days", on(1, 2), {{Ask::request, "2D"}}, 0));
        (void)counts_each(from("time(M)", on(1, 2), {{Ask::opening, "M"}}, 0));
        (void)counts_each(passes("a request for W", {{Ask::request, "W"}}, 0));
        counts_each(from("a request for a month", on(1, 2), {{Ask::request, "M"}}, 1)).because = hidden | each_counts;
        counts_each(lacks("over midnight", on(1, 3), "M", on(1, 2))).because = lacking | each_counts;
    }
    // Crypto trades round the clock. Beside other hours it is the type of a run that nobody has told one.
    add("no type told", 2).market.type = "crypto";

    // Nobody hears of the same days twice. An older warning tells of several days that are counted by the hours.
    for (const bool months_first : {false, true}) {
        auto& run = add(std::string("days counted by the hours") + (months_first ? ", months asked first" : ""), 0);
        run.market = by_day;
        run.market.type = "forex";
        run.without = {monday, month_begins};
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
