#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <set>
#include <string>
#include <vector>

// A list of single dates can give two of them the same hours: a Friday from 08:00 to 18:00, and the Monday behind it
// from that Friday's 07:00 on. On a chart of days or weeks the bar of that Monday then opens ahead of bars that the
// script has had by then. A run over history shows it to the script all the same. A live run doesn't, and it has to say
// so: "A run over history shows it. Give each hour to one date" (bars_in_no_chart_bar in
// docs/pages/report-schema.md).
//
// So each live run here gives the chart bars of the finished run on the same rows, or it names the first one that it
// leaves out, by its opening. The rows are of 30 minutes, each with its number for a price, and lie in the usual hours
// or in those of a date. So two of them come on that Friday before its own hours begin. The first eight days are known.
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp monday = native_calendar::native_civil_days(2035, 6, 4);  // day 0
constexpr Stamp at(int day, int hour) { return ((monday + day) * 1440 + hour * 60) * minute; }
constexpr int friday = 11, monday_behind = 14, live_day = 8, last_day = 25;

struct Market {
    const char* hours;
    int opens, closes;  // of a day, in hours; it opens on the evening before
};

struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;
    bool told = false;

    explicit Script(const Market& market) {
        set_syminfo_type("index");
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        told = add_session_correction(20350615, "0800-1800")
            && add_session_correction(20350618, "0700F3-1900F3,0700-1900");
    }
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
    void configure_security_evaluators() override { security_eval_states_.clear(); }
    void evaluate_security(int, const Bar&, bool) override {}
};

std::vector<Bar> rows_of(const Market& market) {
    std::set<Stamp> opens;
    const auto add = [&](Stamp from, Stamp until) {
        for (auto time = from; time < until; time += 30 * minute) opens.insert(time);
    };
    for (int day = 0; day <= last_day; ++day)
        if (day % 7 < 5) add(at(day - 1, market.opens), at(day, market.closes));
    add(at(friday, 7), at(friday, 19));
    add(at(monday_behind, 7), at(monday_behind, 19));
    std::vector<Bar> rows;
    for (const auto time : opens) {
        const auto price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, time});
    }
    return rows;
}

std::string text_of(Stamp time) {
    const auto date = native_calendar::native_civil_date(time / minute / 1440);
    const auto of_day = static_cast<int>(time / minute % 1440);
    char text[64];
    std::snprintf(text, sizeof text, "%04d-%02d-%02d %02d:%02d", static_cast<int>(date.year),
                  static_cast<int>(date.month), static_cast<int>(date.day), of_day / 60, of_day % 60);
    return text;
}

// The first bar that the run says is in none, by its day and time.
std::string named_by(Script& script) {
    const auto said = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    for (const auto& warning : said.items)
        if (warning.at("code").text() == "bars_in_no_chart_bar")
            return warning.at("args").at("first_day").text() + ' ' + warning.at("args").at("first_time").text();
    return "none";
}

bool check(const Market& market, const char* chart) {
    const auto rows = rows_of(market);
    Script finished(market), live(market);
    finished.run(rows.data(), static_cast<int>(rows.size()), "30", chart);
    const auto begins = std::find_if(rows.begin(), rows.end(), [](const Bar& row) {
        return row.timestamp >= at(live_day, 0);
    });
    bool taken = finished.told && live.told && finished.last_error().empty()
        && live.stream_begin(rows.data(), static_cast<int>(begins - rows.begin()), "30", chart);
    for (auto row = begins; taken && row != rows.end(); ++row) taken = live.stream_push_bar(*row);
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << market.hours << ", chart " << chart << "]: " << what << '\n';
        return false;
    };
    if (!taken) return fail("a run stops: '" + finished.last_error() + "', '" + live.last_error() + "'");
    // The rows can end inside the last chart bar, which a live run doesn't show then.
    const auto same = [](const Bar& one, const Bar& other) {
        return one.timestamp == other.timestamp && one.open == other.open && one.close == other.close
            && one.volume == other.volume;
    };
    const auto missing = std::find_if(finished.bars.begin(), finished.bars.end() - 1, [&](const Bar& bar) {
        return std::none_of(live.bars.begin(), live.bars.end(), [&](const Bar& one) { return same(one, bar); });
    });
    const auto expected = missing == finished.bars.end() - 1 ? "none" : text_of(missing->timestamp);
    const auto named = named_by(live);
    return named == expected
        || fail("the live run leaves out the chart bar of " + expected + ", and it names " + named);
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : {Market{"1700-1600", 17, 16}, Market{"1800-1700:23456", 18, 17}})
        for (const char* const chart : {"1D", "1W"}) ok &= check(market, chart);
    return ok ? 0 : 1;
}
