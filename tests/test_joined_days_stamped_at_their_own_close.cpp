#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A day counts as the date on which it trades, whether your file stamps it at its opening or at its close"
// (docs/pages/mtf.md). So a chart of several days, of weeks or of months that a run joins from daily bars is the same
// one from both files: each of its bars has the same first and last day, the same time and the same close, and so do
// the requests on it, known before the run, made while it runs, or inside a requested day. The trades are the same,
// too. It is so over history and live, with nothing told, with all trading days listed, with a day off and two early
// closes told by entries, with an early close that nobody told, and where a Saturday trades. A file can also have
// nothing but such short days, told by entries or by the list. No other stamp shows then that the days end at theirs.
//
// The file stamped at the openings is the measure. The dates and the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * minute; }

// From a Monday over New Year to the end of February and a week behind it. A live run knows the first three weeks.
constexpr Stamp first = on(2029, 12, 3), last = on(2030, 3, 8), listed_until = on(2030, 6, 28);
constexpr std::size_t known = 15;
constexpr Stamp day_off = on(2030, 1, 16), saturday = on(2030, 1, 19), short_day = on(2030, 2, 13);

enum Told { nothing, all_days, entries, listed, short_day_untold, saturday_untold };
constexpr const char* told_names[]{"nothing told", "all days listed", "a day off and two early closes by entry",
                                   "a day off and two early closes by the list", "an early close that nobody told",
                                   "a Saturday that trades"};

struct Market {
    const char *hours, *type;
    int opens, closes, closes_early;  // in minutes of the trading date
    const char* short_hours;
    bool night = false;  // the day opens on the evening of the trading date before
};
constexpr Market markets[]{{"0930-1600", "stock", 570, 960, 780, "0930-1300"},
                           {"1700-1600", "futures", -420, 960, 780, "1700-1300"},
                           {"1800-1700", "futures", -360, 1020, 780, "1800-1300"},
                           {"1500-0500,0845-1345", "futures", 900, 825, 660, "1500-0500,0845-1100", true}};

struct Scene {
    const Market& market;
    Told told;

    bool by_name() const { return told == entries || told == listed; }
    bool trades(Stamp date) const {
        if (by_name() && date == day_off) return false;
        return (date + 3) % 7 < 5 || (told == saturday_untold && date == saturday);
    }
    Stamp opening(Stamp date) const {
        if (market.night)
            do --date;
            while (!trades(date));
        return at(date, market.opens);
    }
    Stamp closing(Stamp date) const {
        const bool early = date == short_day ? by_name() || told == short_day_untold
                                             : date == short_day + 1 && by_name();
        return at(date, early ? market.closes_early : market.closes);
    }
};

struct Ask {
    const char* timeframe;
    bool ahead;
    enum Way { written, made, inside } way;
    std::string name() const {
        constexpr const char* ways[]{"", ", made while it runs", ", inside a \"D\""};
        return std::string("\"") + timeframe + '"' + (ahead ? " with lookahead" : "") + ways[way];
    }
};
std::vector<Ask> every_ask() {
    std::vector<Ask> asks;
    for (const auto way : {Ask::written, Ask::made, Ask::inside})  // the first eight are known before the run
        for (const char* timeframe : {"2D", "3D", "W", "M"})
            for (const bool ahead : {false, true}) asks.push_back({timeframe, ahead, way});
    return asks;
}
const std::vector<Ask> asks = every_ask();
constexpr int day_request = 100;

// A bar by the numbers of its first and last day, how many it holds, and its time.
std::string text(const Bar& bar) {
    if (!(bar.volume > 0)) return "no bar";
    const auto number = [](double value) { return std::to_string(static_cast<int>(value)); };
    return "the days " + number(bar.open) + " to " + number(bar.close) + ", " + number(bar.volume)
        + " of them, from minute " + std::to_string(bar.timestamp / minute);
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Bar shown{};

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) shown = bar; },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<std::string>> looks;  // by chart bar: its own bar and its close, then the requests

    explicit Script(const Market& market) : shown_(asks.size()) {
        set_syminfo_type(market.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }
    std::vector<std::string> trades() const {
        std::vector<std::string> all;
        for (int i = 0; i < trade_count(); ++i)
            all.push_back("in at " + std::to_string(closed_trade_entry_price(i)) + " in minute "
                          + std::to_string(closed_trade_entry_time(i) / minute) + ", out at "
                          + std::to_string(closed_trade_exit_price(i)) + " in minute "
                          + std::to_string(closed_trade_exit_time(i) / minute));
        return all;
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && asks[i].way == Ask::written; ++i)
            register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
        register_security_eval(day_request, "D", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == day_request) return ask(Ask::inside);
        const auto place = static_cast<std::size_t>(id);
        if (complete || asks[place].ahead) shown_[place] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        ask(Ask::made);
        auto& look = looks.emplace_back();
        look.push_back(text(bar));
        look.push_back("minute " + std::to_string(chart_time_close() / minute));
        for (const Bar& one : shown_) look.push_back(text(one));
        // In with one bar and out with the next one.
        if (looks.size() % 2) strategy_entry("in", true);
        else strategy_close("in");
    }
    void ask(Ask::Way way) {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (asks[i].way != way) continue;
            const std::string timeframe = asks[i].timeframe;
            const auto handle = service.get_or_create({200 + i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, asks[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown_[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
    }

    std::vector<Bar> shown_;
};

// Whether the run took the whole file. One of `short_days` has these alone, and a live run goes on behind them.
bool play(Script& script, const Scene& scene, const char* chart, bool at_closes, bool live, std::size_t short_days) {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = first; date <= listed_until; ++date) {
        if (!scene.trades(date)) continue;
        list.emplace_back(scene.opening(date), scene.closing(date));
        if (date > last || (short_days && date < short_day)) continue;
        const auto number = static_cast<double>(rows.size() + 1);
        rows.push_back({number, number, number, number, 1, at_closes ? list.back().second : list.back().first});
    }
    bool taken = (scene.told != all_days && scene.told != listed) || script.set_symbol_calendar(list);
    if (scene.told == entries)
        taken = script.add_session_holiday(20300116)
            && script.add_session_correction(20300213, scene.market.short_hours)
            && script.add_session_correction(20300214, scene.market.short_hours);
    if (!taken) return false;
    const std::size_t begins_with = short_days ? short_days : known;
    if (live) {
        taken = script.stream_begin(rows.data(), static_cast<int>(begins_with), "1D", chart);
        for (auto i = begins_with; taken && i < rows.size(); ++i) taken = script.stream_push_bar(rows[i]);
        taken = taken && script.stream_end();
    } else {
        script.run(rows.data(), static_cast<int>(short_days ? short_days : rows.size()), "1D", chart);
        taken = !script.last_run_status();
    }
    return taken && script.last_error().empty();
}

bool check(const Scene& scene, const char* chart, bool live, std::size_t short_days = 0) {
    const std::string name = std::string(scene.market.hours) + ", " + told_names[scene.told] + ", a chart of " + chart
        + (live ? ", live" : ", over history")
        + (short_days ? ", from short days alone: " + std::to_string(short_days) : "");
    Script wanted(scene.market), got(scene.market);
    // A chart bar that isn't over is not shown over history. The two short days are one of two days.
    const bool over = live || (short_days == 2 && chart == std::string("2D"));
    const std::size_t least = !short_days ? 2 : over ? 1 : 0;
    const bool taken = play(wanted, scene, chart, false, live, short_days);
    if (!taken || wanted.looks.size() < least || !play(got, scene, chart, true, live, short_days)) {
        std::cerr << "NOT COMPARED [" << name << "]: " << wanted.looks.size() << " bars with '" << wanted.last_error()
                  << "' from the openings, " << got.looks.size() << " with '" << got.last_error()
                  << "' from the closes\n";
        return false;
    }

    std::vector<std::string> names{"its own bar", "time_close"};
    for (const Ask& ask : asks) names.push_back(ask.name());
    bool ok = true;
    const auto fail = [&](const std::string& what, const std::string& want, const std::string& has) {
        std::cerr << "FAIL [" << name << "] " << what << ": expected " << want << ", got " << has << '\n';
        ok = false;
    };
    if (wanted.looks.size() != got.looks.size())
        fail("the chart", std::to_string(wanted.looks.size()) + " bars", std::to_string(got.looks.size()));
    for (std::size_t what = 0; what < names.size(); ++what)
        for (std::size_t bar = 0; bar < std::min(wanted.looks.size(), got.looks.size()); ++bar) {
            const auto &want = wanted.looks[bar][what], &has = got.looks[bar][what];
            if (want == has) continue;
            fail(names[what] + " on bar " + std::to_string(bar + 1), want, has);
            break;  // the first one says it
        }
    const auto want = wanted.trades(), has = got.trades();
    if (want.size() != has.size()) fail("the trades", std::to_string(want.size()), std::to_string(has.size()));
    for (std::size_t i = 0; i < std::min(want.size(), has.size()); ++i) {
        if (want[i] == has[i]) continue;
        fail("trade " + std::to_string(i + 1), want[i], has[i]);
        break;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Told told : {entries, listed})
            for (const char* chart : {"2D", "3D", "W", "M"})
                for (const bool live : {false, true})
                    for (const int short_days : {1, 2})
                        ok &= check({market, told}, chart, live, static_cast<std::size_t>(short_days));
    for (const Market& market : markets)
        for (const Told told : {nothing, all_days, entries, short_day_untold, saturday_untold}) {
            const bool saturday_trades = told == saturday_untold;
            // A Saturday isn't told apart from the night in front of Monday there.
            if (market.night && saturday_trades) continue;
            for (const char* chart : {"2D", "3D", "W", "M"})
                for (const bool live : {false, true}) {
                    // A live week has ended with its Friday, and the run refuses such a row behind it from either file.
                    if (saturday_trades && live && chart == std::string("W")) continue;
                    ok &= check({market, told}, chart, live);
                }
        }
    return ok ? 0 : 1;
}
