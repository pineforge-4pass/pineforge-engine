#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// On hours that open on the evening before a date an exchange can join a holiday with the next trading date. If a
// Friday is off, "the bar that ends on Monday has the stamp of Thursday's evening, as Friday's own bar would"
// (docs/pages/timeframes.md). A chart that is run from weeks or months doesn't show that day off, and "a request for
// "D" without lookahead [...] shows the last day that is over with the chart bar, and by its stamp that is Monday's"
// (the same page). So the run warns once (weekday_without_bars_counted). It names the two dates that the bar can have,
// and the later one is `first_day` (docs/pages/report-schema.md).
//
// It says nothing where the chart bar "closes with that very day": then a Friday's bar lies in front of a Monday on
// which nothing has traded. If the chart has prices of its own, nothing tells the two apart. Nor does it say anything
// of a day off inside a week or a month, with lookahead, if the run is told of the day off or of all trading days, or
// on hours within one date. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first_date = on(2, 3), last_date = on(4, 25);                   // a Monday and a Friday
constexpr Stamp friday = on(3, 14), monday = on(3, 17), last_of_march = on(3, 31), wednesday = on(3, 12);

// In minutes of a date. An evening lies on the date before.
struct Hours {
    const char* text;
    int opens, closes;
};
constexpr Hours night{"1700-1600", 1020 - 1440, 960}, share{"0930-1600", 570, 960};

enum Told { nothing, the_day_off, all_days };
enum class Way { written, made, array };  // an array of the days in each chart bar, and the other two show the last one

struct Case {
    const char* name;
    std::optional<std::pair<Stamp, Stamp>> open;  // the two dates of the bar that the run names
    Stamp off = friday;
    bool joined = true;  // whether the exchange has traded on it and counts that for the next date
    bool months = false;
    bool own_prices = false;  // whether the chart's prices are other ones than those of the days
    bool ahead = false;
    Told told = nothing;
    Hours hours = night;
};

struct Script final : source::PineStrategyHost {
    Script(const Case& played, Way asked) : run_(played), way_(asked) {
        set_syminfo_type("futures");
        set_syminfo_timezone("Etc/GMT+6");
        set_syminfo_session(run_.hours.text);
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
        const std::string day = "1D";
        security_eval_states_.clear();
        if (way_ == Way::written) register_security_eval(0, day, input_tf_, run_.ahead, false);
        if (way_ == Way::array) register_security_lower_tf_eval(0, day, input_tf_);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar&) override {
        if (way_ != Way::made) return;
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, std::string("1D"), service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("1D", run_.ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
    }

    const Case& run_;
    const Way way_;
};

std::string text(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    const auto two = [](int number) { return (number < 10 ? "-0" : "-") + std::to_string(number); };
    return std::to_string(day.year) + two(day.month) + two(day.day);
}

bool check(const Case& run, Way way) {
    const auto at = [](Stamp date, int minutes) { return (date * 1440 + 360 + minutes) * Stamp{60'000}; };
    const auto trades = [&](Stamp date) { return weekday(date) < 5 && date != run.off; };
    const auto period_of = [&](Stamp date) {
        return run.months ? date - native_calendar::native_civil_date(date).day + 1 : date - weekday(date);
    };
    std::vector<Bar> days, chart;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::optional<Stamp> period;
    for (auto date = first_date; date <= last_date; ++date) {
        if (!trades(date)) continue;
        // The bar of the date behind the day off begins with that one's session.
        auto opens = date;
        while (run.joined && opens > run.off && std::none_of(days.begin(), days.end(), [&](const Bar& day) {
            return day.timestamp >= at(run.off, run.hours.opens);
        })) --opens;
        const auto price = static_cast<double>(date - first_date + 100), own = price + (run.own_prices ? 0.25 : 0);
        days.push_back({price, price, price, price, 1, at(opens, run.hours.opens)});
        list.emplace_back(at(opens, run.hours.opens), at(date, run.hours.closes));
        // A chart bar opens with its first day, but not on a date of the one before.
        const auto first = period_of(date);
        if (period != first)
            chart.push_back({own, own, own, own, 1, std::max(days.back().timestamp, at(first, run.hours.opens))});
        period = first;
        chart.back().high = chart.back().close = own;
    }
    const auto name = std::string("[") + run.name
        + (way == Way::made ? ", made while it runs] " : way == Way::array ? ", an array] " : "] ");
    Script script(run, way);
    bool ready = script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
    if (run.told == all_days) ready = script.set_symbol_calendar(list) && ready;
    if (run.told == the_day_off) {
        const auto day = native_calendar::native_civil_date(run.off);
        ready = script.add_session_holiday(static_cast<int>(day.year * 10000 + day.month * 100 + day.day)) && ready;
    }
    const char* const timeframe = run.months ? "1M" : "1W";
    if (ready) script.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    if (!ready || !script.last_error().empty()) {
        std::cerr << "NOT PLAYED " << name << "'" << script.last_error() << "'\n";
        return false;
    }
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const bool says = said.find("weekday_without_bars_counted") != std::string::npos;
    const auto wanted = !run.open ? std::string()
        : "can be that of " + text(run.open->first) + " or of " + text(run.open->second);
    if (says == run.open.has_value() && said.find(wanted) != std::string::npos
        && (!run.open || said.find("\"first_day\":\"" + text(run.open->second) + '"') != std::string::npos))
        return true;
    std::cerr << "FAIL " << name << "expected " << (run.open ? "a warning that a bar " + wanted : "no warning")
              << ", got " << (said.empty() ? "none" : said) << '\n';
    return false;
}

std::vector<Case> cases() {
    const std::pair<Stamp, Stamp> weekend{friday, monday}, end_of_march{last_of_march, last_of_march + 1};
    std::vector<Case> all;
    all.push_back({"a Friday off, counted for Monday", weekend});
    all.push_back({"a last of March off, on a chart of months", end_of_march, last_of_march, true, true});
    all.push_back({"nothing on a Monday", std::nullopt, monday, false});
    all.push_back({"nothing on a Monday, other prices", weekend, monday, false, false, true});
    all.push_back({"a last of March off, on a chart of weeks", std::nullopt, last_of_march});
    all.push_back({"a Wednesday off", std::nullopt, wednesday});
    Case run{"a Friday off, with lookahead", std::nullopt};
    run.ahead = true;
    all.push_back(run);
    run = Case{"a Friday off, told", std::nullopt};
    run.told = the_day_off;
    all.push_back(run);
    run = Case{"a Friday off, all days told", std::nullopt};
    run.told = all_days;
    all.push_back(run);
    run = Case{"a Friday off, by day", std::nullopt};
    run.hours = share, run.joined = false;
    all.push_back(run);
    return all;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& run : cases())
        for (const Way way : {Way::written, Way::made, Way::array})
            if (way != Way::array || !run.ahead) ok = check(run, way) && ok;
    return ok ? 0 : 1;
}
