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
// from that Friday's 07:00 on. "The later date has them" (docs/pages/timeframes.md). So on a chart of days or weeks no
// bar opens ahead of one that the script has had, and a live run gives every bar of the finished run on the same rows.
//
// One of them it can give without its last rows. The usual hours go on behind the close of the Thursday, up to that
// Friday's 07:00, and live the bar that ends with this Thursday has been calculated by then. The run names the first
// row that came too late (bars_in_no_chart_bar in docs/pages/report-schema.md).
//
// The rows are of 30 minutes, each with its number for a price, and lie in the usual hours or in those of a date. The
// first eight days are known. The dates and the prices are made up.
//
// expectation corrected: the live run named a whole chart bar, that of the Monday -> it names the first row behind the
// Thursday's close, because the two dates share no hours any more.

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

// The first row that the run says is in no chart bar, by its day and time.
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
    std::string left_out = "none";
    for (auto bar = finished.bars.begin(); bar != finished.bars.end() - 1; ++bar) {
        const auto one = std::find_if(live.bars.begin(), live.bars.end(), [&](const Bar& its) {
            return its.timestamp == bar->timestamp && its.open == bar->open;
        });
        if (one == live.bars.end()) return fail("the live run hasn't got the chart bar of " + text_of(bar->timestamp));
        if (one->close == bar->close && one->volume == bar->volume) continue;
        // Its close is the number of its last row, so this is the next one.
        if (left_out == "none") left_out = text_of(rows[static_cast<std::size_t>(one->close)].timestamp);
    }
    const auto named = named_by(live);
    return named == left_out
        || fail("the first row that the live run leaves out is that of " + left_out + ", and it names " + named);
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : {Market{"1700-1600", 17, 16}, Market{"1800-1700:23456", 18, 17}})
        for (const char* const chart : {"1D", "1W"}) ok &= check(market, chart);
    return ok ? 0 : 1;
}
