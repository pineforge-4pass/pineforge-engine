#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A seller who takes the dividends off lowers every bar ahead of each of them. So on a share that rises the days of a
// month lie more often inside the bar of the next month than inside their own. If each month is stamped at the close in
// front of it, the run reads it as the one that ends there, and a request shows its last price from its first day on.
// The places of its opening and its close between its low and its high say otherwise, and the run says so once
// (docs/pages/mtf.md, exchange_bars_stamped_at_a_close). It says nothing of the same months stamped at their openings
// or at their own closes, nor of months with the chart's own prices. A request that is made while the script runs hears
// the same as one in its text. The prices are made up: a saw of seventeen days on a slow rise, three years with twelve
// dividends.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int opens = 570, closes = 960, days = 783;  // the hours in minutes from midnight; three years of weekdays
constexpr double left_of_it = 0.98;                   // what a dividend leaves of the price

// Day 0 is Monday, 1 January 2029, and every weekday trades, in a zone five hours behind UTC.
std::int64_t date_of(int day) {
    return native_calendar::native_civil_days(2029, 1, 1) + (day < 0 ? -3 : day / 5 * 7 + day % 5);
}
Stamp at(int day, int minutes) { return (date_of(day) * 1440 + minutes + 300) * 60'000; }
int month_of(int day) {
    const auto civil = native_calendar::native_civil_date(date_of(day));
    return static_cast<int>(civil.year * 12 + civil.month);
}
// How many dividends have been paid by the opening of this day, one in the middle of each February, May, August and
// November.
int paid_by(int day) {
    const auto civil = native_calendar::native_civil_date(date_of(day));
    const int months = static_cast<int>((civil.year - 2029) * 12 + civil.month) - (civil.day < 15);
    return (months + 1) / 3;
}

// The price with all dividends left in it.
double level(int day) {
    const double place = day % 17 / 4.25;
    return 100 * std::pow(1.001, day) * (1 + 0.03 * (place < 2 ? place - 1 : 3 - place));
}
std::vector<Bar> chart_days(bool without_dividends) {
    std::vector<Bar> bars;
    for (int day = 0; day < days; ++day) {
        const double part = std::pow(left_of_it, without_dividends ? paid_by(days - 1) : paid_by(day));
        const double open = level(day) * part, close = level(day + 1) * part;
        bars.push_back({open, 1.001 * std::max(open, close), 0.999 * std::min(open, close), close, 1, at(day, opens)});
    }
    return bars;
}

enum class Stamped { at_the_close_before, at_its_opening, at_its_own_close };
std::vector<Bar> months_of(const std::vector<Bar>& of_days, Stamped stamped) {
    std::vector<Bar> months;
    for (int day = 0; day < days; ++day) {
        const Bar& bar = of_days[static_cast<std::size_t>(day)];
        if (day == 0 || month_of(day) != month_of(day - 1)) {
            months.push_back(bar);
            months.back().timestamp = stamped == Stamped::at_its_opening ? at(day, opens) : at(day - 1, closes);
        }
        Bar& month = months.back();
        month.high = std::max(month.high, bar.high);
        month.low = std::min(month.low, bar.low);
        month.close = bar.close;
        if (stamped == Stamped::at_its_own_close) month.timestamp = at(day, closes);
    }
    return months;
}

struct Script final : source::PineStrategyHost {
    bool made = false;

    Script() {
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session("0930-1600");
        runtime_contexts().enable_history();
    }

private:
    std::optional<source::PineRuntimeSecurityCursor> cursor_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!made) register_security_eval(0, "1M", input_tf_, false, false);
    }
    void on_source_bar(const Bar&) override {
        if (made && !cursor_) cursor_.emplace(make_runtime_security_cursor("1M", false, false, false));
    }
};

bool check(const std::string& name, const char* chart, const std::vector<Bar>& months, const std::string& expected) {
    bool ok = true;
    const auto rows = chart_days(false);
    for (const bool made : {false, true}) {
        const auto which = name + (made ? ", made while the script runs" : "");
        Script script;
        script.made = made;
        const bool taken = script.set_native_security_feed("1M", months.data(), static_cast<int>(months.size()));
        if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
        if (!taken || script.last_run_status() != 0 || !script.last_error().empty()) {
            std::cerr << "NOT COMPARED [" << which << "]: expected a run to its end, got '" << script.last_error()
                      << "'\n";
            return false;
        }
        std::string got;
        const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
        for (const auto& warning : told.items)
            if (warning.at("code").text() == "exchange_bars_stamped_at_a_close")
                got += warning.at("args").at("timeframe").text() + ": " + warning.at("args").at("hint").text();
        if (got == expected) continue;
        std::cerr << "FAIL [" << which << "]: expected '" << expected << "', got '" << got << "'\n";
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    const std::string said =
        "1M: These results can't be trusted. The exchange's bars are stamped where a session closes, and their prices"
        " aren't those of the run's own bars, as in a file without the dividends. Each is read as the bar that ends"
        " there, but not all of its prices agree. If each opens behind its stamp, the script could see prices up to its"
        " whole length too early. Stamp them at their opening.";
    const auto lowered = chart_days(true), own = chart_days(false);
    bool ok = true;
    for (const char* const chart : {"1D", "1W"}) {
        const std::string on = std::string(", on a chart of ") + (chart[1] == 'D' ? "days" : "weeks made of days");
        ok &= check("months without the dividends at the close before" + on, chart,
                    months_of(lowered, Stamped::at_the_close_before), said);
        ok &= check("the same at their openings" + on, chart, months_of(lowered, Stamped::at_its_opening), "");
        ok &= check("the same at their own closes" + on, chart, months_of(lowered, Stamped::at_its_own_close), "");
        ok &= check("months with the chart's own prices at the close before" + on, chart,
                    months_of(own, Stamped::at_the_close_before), "");
    }
    return ok ? 0 : 1;
}
