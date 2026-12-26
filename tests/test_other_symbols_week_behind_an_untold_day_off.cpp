#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "If the days of the other symbol are on file beside its weeks, months or bars of several days, each of these opens
// with the first of its days there" (docs/pages/mtf.md). So a week whose Monday is off opens on Tuesday. But a request
// for the chart's own weeks takes each of them as one bar, and a week of the other symbol inside it opens inside that
// bar. If the request around it looks ahead as well, the script sees that week from Monday on, a day before its first
// trade. Nobody told the run of the day off, so it says so once: `other_symbol_beside_unlisted_day`
// (docs/pages/report-schema.md).
//
// Nothing warns where nothing shows too early: if the chart's market was shut on that day as well, or if the request
// around it waits for its end. Nor does it where the run knows the day off, by its date or from the list of all trading
// days, or where nothing on file tells of it.
//
// The dates and the prices are made up. The k-th week or month of the other symbol opens at the price k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char *hours = "0930-1600", *other = "TEST:OTHER";
constexpr int opens = 570, closes = 960, whole_day = 1440;  // in minutes
// Date 0 is Monday, 1 January 2029, and the last one the end of February, a Wednesday.
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int february = 31, last_date = 58;
constexpr Stamp at(int date, int minutes) { return ((first_date + date) * whole_day + minutes) * Stamp{60'000}; }
constexpr bool weekday(int date) { return date % 7 < 5; }

struct Row {
    const char* name;
    int days = 0;                     // how many dates the run names, 0: it says nothing
    const char* first_day = nullptr;  // and the first of them
    int shows = -1;                   // the date on which the script first sees the second bar, if asked
    const char* unit = "W";
    std::vector<int> off{7};          // the dates without a trade of the other symbol
    bool chart_too = false;           // the chart's symbol has none there, either
    bool ahead = true;                // whether the request around the other symbol looks ahead
    bool days_on_file = true, told = false, listed = false, chart_of_days = false;
};

struct Script final : source::PineStrategyHost {
    struct Made final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        const bool own;  // for the chart's symbol: on each of its bars it asks for the other one
        double price = 0;

        Made(Script& host, source::PineRuntimeSecurityCursor made, bool of_chart)
            : script(host), cursor(std::move(made)), own(of_chart) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                const double value = own ? script.other_symbol() : bar.open;
                if (complete || cursor.lookahead_on) price = value;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    const Row& row;
    int calculated = 0;
    Stamp second_shows = 0;  // the first chart bar on which the script sees the second bar

    explicit Script(const Row& played) : row(played) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("stock");
        configure_pine_strategy(source::PineStrategyConfig{});
        runtime_contexts().enable_history();
    }

private:
    double read(std::uint64_t site, const std::function<source::PineRuntimeSecurityCursor()>& make) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({site, row.unit, service.active_context()},
                                                  [&] { return std::make_unique<Made>(*this, make(), site == 1); });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    double other_symbol() {
        return read(2, [&] {
            return make_runtime_security_cursor(std::string(other), std::string(row.unit), true, false, false);
        });
    }
    void on_source_bar(const Bar& bar) override {
        const auto price = read(1, [&] {
            return make_runtime_security_cursor(std::string(row.unit), row.ahead, false, false);
        });
        if (price >= 2 && !second_shows) second_shows = bar.timestamp;
        ++calculated;
    }
};

// What the run says of it, else nothing.
std::string told_by(Script& script) {
    const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    std::string out;
    for (const auto& warning : told.items)
        if (warning.at("code").text() == "other_symbol_beside_unlisted_day") out += warning.dump();
    return out;
}

bool check(const Row& row) {
    const auto trades = [&](int date) {
        return weekday(date) && std::find(row.off.begin(), row.off.end(), date) == row.off.end();
    };
    std::vector<Bar> chart, days, bars;
    std::vector<Stamp> day_ends, bar_ends;
    std::string listed;
    for (int date = 0; date <= last_date; ++date) {
        if (weekday(date) && (trades(date) || !row.chart_too))
            for (int minutes = opens; minutes < closes; minutes += row.chart_of_days ? whole_day : 60)
                chart.push_back({1, 1, 1, 1, 1, at(date, minutes)});
        if (!trades(date)) continue;
        const auto from = at(date, opens), until = at(date, closes);
        days.push_back({1, 1, 1, 1, 1, from});
        day_ends.push_back(until);
        listed += (listed.empty() ? "" : "\n") + std::to_string(from) + ',' + std::to_string(until);
    }
    // Each week and each month is stamped with its first date, and ends with its last weekday.
    const auto add = [&](int first, int last) {
        const auto price = static_cast<double>(bars.size() + 1);
        bars.push_back({price, price, price, price, 1, at(first, 0)});
        bar_ends.push_back(at(last, closes));
    };
    if (*row.unit == 'M') {
        add(0, february - 1);
        add(february, last_date);
    } else {
        for (int first = 0; first + 4 <= last_date; first += 7) add(first, first + 4);
    }
    const auto count = [](const auto& some) { return static_cast<int>(some.size()); };
    Script script(row);
    const bool taken = script.set_symbol_facts(other, "timezone", "UTC")
        && script.set_symbol_facts(other, "session", hours) && script.set_symbol_facts(other, "type", "stock")
        && (!row.told || script.set_symbol_facts(other, "session_holidays", "20290108"))
        && (!row.listed || script.set_symbol_facts(other, "session_calendar", listed))
        && (!row.days_on_file || script.set_symbol_feed(other, "1D", days.data(), day_ends.data(), count(days)))
        && script.set_symbol_feed(other, std::string("1") + row.unit, bars.data(), bar_ends.data(), count(bars));
    const std::string timeframe = row.chart_of_days ? "1D" : "60";
    if (taken) script.run(chart.data(), count(chart), timeframe, timeframe);
    if (!taken || !script.last_error().empty() || script.calculated != count(chart)) {
        std::cerr << "NOT COMPARED [" << row.name << "]: expected " << count(chart) << " calculations, got "
                  << script.calculated << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // expectation corrected: "that symbol's days off" -> all of them, also those ahead of its data, because beside a
    // named one every other weekday counts as a trading day, and its first week and month begin with them.
    const auto expected = !row.days ? std::string()
        : R"({"args":{"days":)" + std::to_string(row.days) + R"(,"first_day":")" + row.first_day
            + R"(","hint":"On these days the other symbol's hours are open, but its file has no trades, and nobody)"
              " told the run of a day off. The week, the month or the several days that begin with them first trade"
              " behind them. But inside a request that looks ahead, too, the script sees these from the opening of that"
              " request's bar on. Name all days off of that symbol in its own session_holidays, also those of the same"
              " year ahead of its first bar, such as 1 January, or give it the list of all"
              R"( its trading days as session_calendar.","symbol":")" + other
            + R"("},"code":"other_symbol_beside_unlisted_day"})";
    if (const auto got = told_by(script); got != expected) {
        ok = false;
        std::cerr << "FAIL [" << row.name << "]: expected " << (expected.empty() ? "nothing" : expected) << ", got "
                  << (got.empty() ? "nothing" : got) << '\n';
    }
    if (row.shows >= 0 && script.second_shows != at(row.shows, opens)) {
        ok = false;
        std::cerr << "FAIL [" << row.name << "]: expected the second bar from date " << row.shows << " on, got it "
                  << (script.second_shows - at(row.shows, opens)) / 60'000 << " minutes behind its opening\n";
    }
    return ok;
}

std::vector<Row> rows() {
    std::vector<Row> all;
    all.push_back({"a Monday off", 1, "2029-01-08", 7});
    all.push_back({"a Monday and a Tuesday off", 2, "2029-01-08", 7});
    all.back().off = {7, 8};
    all.push_back({"the first weekday of a month off", 1, "2029-02-01", february, "M"});
    all.back().off = {february};
    // Its Monday is over a day before the other market opens again.
    all.push_back({"a chart of days", 1, "2029-01-08", 7});
    all.back().chart_of_days = true;

    all.push_back({"no day off", 0, nullptr, 7});
    all.back().off.clear();
    all.push_back({"the chart's market is shut as well", 0, nullptr, 8});
    all.back().chart_too = true;
    all.push_back({"the request around it waits for its end"});
    all.back().ahead = false;
    all.push_back({"the day off is told"});
    all.back().told = true;
    all.push_back({"all trading days are listed"});
    all.back().listed = true;
    all.push_back({"only the weeks are on file"});
    all.back().days_on_file = false;
    return all;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows()) ok = check(row) && ok;
    return ok ? 0 : 1;
}
