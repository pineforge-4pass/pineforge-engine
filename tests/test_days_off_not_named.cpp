// A chart of several days that comes in as it is, of 2D or 3D, doesn't show on which dates nobody traded. The run
// counts the days of each year by the hours to know where a bar ends, and a day off that nobody has named shifts that
// count up to the end of its year. So a requested day, week or month can come a bar late or too early, and no value
// shows it. The run says once, at its start or with the first such request, that nobody has named the days off, and
// what to do (days_off_not_named in docs/pages/report-schema.md). It says so whether or not there is one: with all of
// them named every such run is right. Where somebody has named them, where the market has none, and where nothing that
// long is requested, it says nothing. On forex and cfd each date of the hours counts, as on TradingView, so there it
// speaks only if the bars themselves pass over one. The dates and the prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // a Monday
constexpr int dates = 60;                                                  // up to Thursday, 1 March
constexpr int off[]{0, 16, 38};                                            // 1 and 17 January, 8 February

struct Market {
    const char *hours = "0900-1500", *type = "stock";
    int opens = 540, closes = 900;  // in minutes of the date
};
const Market over_midnight{"1700-1600", "futures", -420, 960}, with_night{"1700-0300,0900-1500", "futures", -420, 900},
    round_the_clock{"24x7", "crypto", 0, 1440}, never_shut{"1700-1700", "futures", -420, 1020};

// How a file counts its days and stamps its bars, if not by the days that trade and each where its first one opens.
struct File {
    bool each_date = false;    // the days off count, too, and a bar that begins with one opens with the next day
    bool at_closes = false;    // each bar has the stamp at which its last day closes
    bool year_before = false;  // the bars begin with the year before, and each year begins a count of its own
    int until = dates;         // the first date behind them
};
std::vector<Bar> bars_of(const Market& market, const std::string& timeframe, const File& file = {}) {
    std::vector<Bar> bars;
    const bool never_off = market.hours == std::string("24x7");
    int counted = 0, last = -1, year = 2034;
    for (int date = file.year_before ? -365 : 0; date < file.until; ++date) {
        const bool shut = !never_off && std::find(std::begin(off), std::end(off), date) != std::end(off);
        if ((!never_off && (date + 371) % 7 > 4) || (shut && !file.each_date)) continue;
        if (std::exchange(year, 2034 + (date >= 0)) != 2034 + (date >= 0)) counted = 0;
        const int its = timeframe == "W" ? date / 7 : timeframe == "M" ? (date > 30) + (date > 58)
                                                                      : year * 1000 + counted / std::stoi(timeframe);
        ++counted;
        if (shut) continue;
        const Stamp opens = ((january + date) * 1440 + market.opens) * minute;
        if (std::exchange(last, its) != its) {
            const auto price = 100 + static_cast<double>(bars.size());
            bars.push_back({price, price + 1, price - 1, price, 10, opens});
        }
        if (file.at_closes) bars.back().timestamp = opens + (market.closes - market.opens) * minute;
    }
    return bars;
}

struct Script;
struct Row {
    std::string name;
    bool says = true;
    std::vector<std::string> requests{"W"};
    std::string chart = "2D";
    Market market{};
    std::function<bool(Script&)> tell{};
    bool on_the_way = false;  // the script makes its requests while it runs
    bool by_clock = false;    // and asks time() and time_close() instead of them
    bool by_profile = false;  // the run has the days off of a market profile
    bool live = false;        // the last bar comes live
    bool counted = false;     // the older warning names such a day, weekday_without_bars_counted
    File file{};
};

struct Script final : source::PineStrategyHost {
    explicit Script(const Row& played) : row_(played) {
        set_syminfo_type(row_.market.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(row_.market.hours);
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
        if (row_.on_the_way || row_.by_clock) return;
        int id = 0;
        for (const auto& timeframe : row_.requests) register_security_eval(id++, timeframe, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override {
        if (!row_.on_the_way && !row_.by_clock) return;
        for (const auto& timeframe : row_.requests) {
            if (row_.by_clock) {
                const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
                (void)pine_time(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
                (void)pine_time_close(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
                continue;
            }
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({1, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
        }
    }

    const Row& row_;
};

const auto name_all = [](Script& run) {
    return run.add_session_holiday(20350101) && run.add_session_holiday(20350117) && run.add_session_holiday(20350208);
};

std::vector<Row> rows() {
    std::vector<Row> all;
    const auto add = [&](const std::string& name, bool says) -> Row& {
        all.push_back({name, says});
        return all.back();
    };
    // Who hears it.
    for (const char* const chart : {"2D", "3D"})
        for (const Market& market : {Market{}, over_midnight, with_night, Market{"0900-1500", "index"},
                                     Market{"0900-1500", "crypto"}}) {  // which is the type where nobody told one
            auto& run = add(std::string("a chart of ") + chart + " on " + market.hours + ", " + market.type, true);
            run.chart = chart;
            run.market = market;
        }
    add("a request for a month and one for four days", true).requests = {"M", "4D"};
    auto& days = add("a request for a day beside the exchange's own", true);
    days.requests = {"D"};
    days.tell = [](Script& run) {
        const auto file = bars_of(Market{}, "1D");
        return run.set_native_security_feed("1D", file.data(), static_cast<int>(file.size()));
    };
    add("a request on the way", true).on_the_way = true;
    add("a live run", true).live = true;
    add("nothing but an early close named", true).tell = [](Script& run) {
        return run.add_session_correction(20350119, "0900-1200");
    };

    // A market profile has the days off up to a date, and from the first year in its list on.
    const auto profile = [&](const std::string& name, bool says, int first, int until) {
        auto& run = add("a market profile with its days off " + name, says);
        run.by_profile = true;
        run.tell = [first, until](Script& script) {
            script.set_syminfo_metadata("days_off_until", until);
            return script.add_session_holiday(first);
        };
    };
    profile("for all dates", false, 20350117, 20351231);
    profile("up to the end of January", true, 20350117, 20350131);
    profile("from the next year on", true, 20360101, 20361231);

    // Who has named them, or has none.
    add("all days off named", false).tell = name_all;
    add("a list of all trading days", false).tell = [](Script& run) {
        SessionDates::Values list;
        for (const Bar& day : bars_of(Market{}, "1D")) list.emplace_back(day.timestamp, day.timestamp + 360 * minute);
        return run.set_symbol_calendar(SessionDates(list));
    };
    add("an empty list, which says that there are none", false).tell = [](Script& run) {
        run.set_syminfo_metadata("no_days_off", 1);
        return true;
    };
    add("round the clock", false).market = round_the_clock;
    // On forex and cfd the bars tell whether the file counts each date of the hours or passes over days off, also where
    // 1 January is the only one. A bar that opens late and a year that begins anew say nothing.
    const auto of_currency = [&](const char* type, const char* chart, const File& file) {
        const std::string name = std::string(type) + ", a chart of " + chart + (file.at_closes ? " at its closes" : "")
            + (file.year_before ? " over a new year" : "") + (file.until < dates ? " up to 16 January" : "")
            + (file.each_date ? ", each date counts" : ", the days off don't count");
        auto& run = add(name, !file.each_date);
        run.market = {"1700-1600", type, -420, 960};
        run.chart = chart;
        run.file = file;
    };
    for (const char* const type : {"forex", "cfd"})
        for (const char* const chart : {"2D", "3D"})
            for (const bool each_date : {true, false})
                for (const bool at_closes : {false, true}) {
                    of_currency(type, chart, {each_date, at_closes});
                    of_currency(type, chart, {each_date, at_closes, true});
                    of_currency(type, chart, {each_date, at_closes, false, 16});
                }

    // Nothing that long is requested, or the bars are no longer than a day, or weeks or months.
    add("no request", false).requests = {};
    add("a request for the chart's own bars", false).requests = {"2D"};
    add("time() and time_close() alone", false).by_clock = true;
    for (const auto& [chart, asked] : {std::pair{"1D", "W"}, std::pair{"W", "M"}, std::pair{"M", "3M"}}) {
        auto& run = add(std::string("a chart of ") + chart, false);
        run.chart = chart;
        run.requests = {asked};
    }

    // An older warning has the first such date, so that one is enough.
    auto& counted = add("a second feed shows such a day", false);
    counted.market = never_shut;
    counted.requests = {"W", "4D"};
    counted.counted = true;
    counted.tell = [](Script& run) {
        const auto file = bars_of(never_shut, "1D");
        return run.set_aux_security_feed(file.data(), static_cast<int>(file.size()), "1D");
    };
    return all;
}

const std::string code = "\"code\":\"days_off_not_named\"";
std::string warning(const Row& row) {
    return std::string("{\"args\":{\"hint\":\"")
        + (row.by_profile ? "The days off of the market profile don't reach all dates of this chart, and its bars don't"
                            " show the others."
                          : "Nobody has named this market's days off, and the bars of this chart don't show them.")
        + " Each one that isn't named shifts the count of days up to the end of its year, so a requested day, week or"
          " month can come a bar late or too early. Name all days off in session_holidays, "
        + (row.live ? "those of the past and those to come, " : "")
        + "also those of the same year ahead of your first bar, such as 1 January"
        + (row.by_profile ? "" : ", or take a market profile that has them (--market-profile)")
        + "\",\"timeframe\":\"" + row.chart + "\"}," + code + '}';
}

bool check(const Row& row, Script& script) {
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << row.name << "] " << what << '\n';
        return false;
    };
    const auto bars = bars_of(row.market, row.chart, row.file);
    const auto known = static_cast<int>(bars.size()) - row.live;
    try {
        if (!row.live) script.run(bars.data(), known, row.chart, row.chart);
        else if (!script.stream_begin(bars.data(), known, row.chart, row.chart) || !script.stream_push_bar(bars.back()))
            return fail("NOT PLAYED, '" + script.last_error() + "'");
    } catch (const std::exception& error) {
        return fail(std::string("NOT PLAYED, ") + error.what());
    }
    if (!script.last_error().empty()) return fail("NOT PLAYED, '" + script.last_error() + "'");
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    if ((said.find("weekday_without_bars_counted") != std::string::npos) != row.counted)
        return fail(std::string("the older warning: expected ") + (row.counted ? "one" : "none") + ", got " + said);
    const auto place = said.find(code);
    if (!row.says) return place == std::string::npos || fail("expected silence, got " + said);
    if (place != std::string::npos && said.find(code, place + 1) != std::string::npos)
        return fail("the run says it twice: " + said);
    return said.find(warning(row)) != std::string::npos || fail("expected " + warning(row) + ", got " + said);
}
}  // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows()) {
        Script script(row);
        if (row.tell && !row.tell(script)) {
            std::cerr << "FAIL [" << row.name << "] NOT PLAYED, the run doesn't take what it is told\n";
            ok = false;
            continue;
        }
        ok &= check(row, script);
    }
    // Each run says it anew, and the next one can have been told of the days.
    Row again{"the same handle again"};
    Script script(again);
    ok &= check(again, script) && check(again, script);
    again.says = false;
    ok &= name_all(script) && check(again, script);
    return ok ? 0 : 1;
}
