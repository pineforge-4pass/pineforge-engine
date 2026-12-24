// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A weekend date that trades has "its own D, 2D and longer counts take it in" (docs/pages/mtf.md). So with the
// dates of a year that trade numbered from 0, number k opens a bar of n days exactly where n divides k,
// whatever day of the week it is, and the count begins anew with each year. Recorded on TradingView on a chart
// of days of an index with four Saturdays and a Sunday that traded, for 2, 3, 5, 8 and 13 days. The dates here
// are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int date) {  // in days since 1970; `date` as in 20310118
    return native_calendar::native_civil_days(date / 10000, date / 100 % 100, date % 100);
}
constexpr bool at_weekend(Stamp date) { return (date % 7 + 4) % 7 % 6 == 0; }  // 1970 began on a Thursday

// Weekdays without trading, and four Saturdays and a Sunday that trade.
constexpr int closed[]{20310314, 20310815, 20311225, 20320101, 20320301};
constexpr int extra[]{20310118, 20310301, 20310517, 20311101, 20320201};

struct Date {
    Stamp day;
    int number;  // among the dates of its year that trade
};

std::vector<Date> dates() {
    const auto lists = [](const auto& list, Stamp day) {
        return std::any_of(std::begin(list), std::end(list), [&](int date) { return on(date) == day; });
    };
    std::vector<Date> all;
    int number = 0;
    for (Stamp day = on(20310101); day < on(20320501); ++day) {
        if (day == on(20320101)) number = 0;
        if (at_weekend(day) ? lists(extra, day) : !lists(closed, day)) all.push_back({day, number++});
    }
    return all;
}

struct Hours {
    const char* text;
    int opens;  // in hours from midnight of the date for which they trade
};

struct Script final : source::PineStrategyHost {
    struct Reading {
        Stamp time, request;  // the opening of the longer bar: time() and the bar of a request
        double volume;        // of that bar, so far
        bool changed;         // timeframe.change()
    };
    std::string period;
    std::vector<Reading> readings;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, period, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const Bar held = security_eval_states_.front().aggregator.current();
        readings.push_back({pine_time(bar.timestamp, period, "", "", script_tf_, zone, hours), held.timestamp,
                            held.volume, tf_change(prev_bar_timestamp_, bar.timestamp, period, zone, hours)});
    }
};

// Each date has bars from its opening on, one of a day or six of an hour, each with a volume of 1. With `listed`
// the run is told the weekdays without trading; without them it counts the dates that have bars.
bool counts_every_date(int days, const Hours& hours, bool by_hour, bool listed) {
    constexpr Stamp hour_ms = 3'600'000;
    const int bars_a_day = by_hour ? 6 : 1;
    const char* const chart = by_hour ? "60" : "1D";
    const auto all = dates();
    const auto opening = [&](const Date& date) { return date.day * kMsPerDay + hours.opens * hour_ms; };
    std::vector<Bar> rows;
    for (const Date& date : all)
        for (int hour = 0; hour < bars_a_day; ++hour)
            rows.push_back({100, 100, 100, 100, 1, opening(date) + hour * hour_ms});

    Script script;
    script.period = std::to_string(days) + "D";
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(hours.text);
    script.set_syminfo_type("index");
    bool taken = true;
    for (const int date : closed)
        if (listed) taken = script.add_session_holiday(date) && taken;
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), chart, chart);
    const auto name = script.period + " on a chart of " + chart + ", hours " + hours.text
        + (listed ? ", days off listed" : ", no days off listed");
    if (!taken || script.last_run_status() != 0 || !script.last_error().empty()
        || script.readings.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run over " << rows.size() << " bars, got "
                  << script.readings.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    Stamp open = 0;
    double volume = 0;
    std::size_t row = 0;
    for (const Date& date : all) {
        const bool opens = date.number % days == 0;
        if (opens) {
            open = opening(date);
            volume = 0;
        }
        for (int hour = 0; hour < bars_a_day; ++hour, ++row) {
            const auto& got = script.readings[row];
            const bool changed = opens && hour == 0 && row > 0;
            ++volume;
            if (got.time == open && got.request == open && got.volume == volume && got.changed == changed) continue;
            std::cerr << "FAIL " << name << ", date number " << date.number << " at " << rows[row].timestamp
                      << ": expected time/request/volume/change " << open << '/' << open << '/' << volume << '/'
                      << changed << ", got " << got.time << '/' << got.request << '/' << got.volume << '/'
                      << got.changed << '\n';
            return false;
        }
    }
    return true;
}
}  // namespace

int main() {
    const auto all = dates();
    const auto weekend = std::count_if(all.begin(), all.end(), [](const Date& date) { return at_weekend(date.day); });
    if (weekend != 5) {
        std::cerr << "NOT COMPARED: expected five weekend dates that trade, got " << weekend << '\n';
        return 1;
    }
    bool ok = true;
    // The last two open on the evening before the date for which they trade.
    for (const Hours& hours : {Hours{"0900-1500", 9}, Hours{"0900-1500:23456", 9}, Hours{"1700-1600", -7},
                               Hours{"1700-1600:23456", -7}})
        for (const int days : {2, 3, 5, 8, 13})
            for (const bool by_hour : {false, true})
                for (const bool listed : {false, true}) {
                    // The evening before a listed day off counts for the day behind it, which is another rule.
                    if (listed && hours.opens < 0) continue;
                    ok &= counts_every_date(days, hours, by_hour, listed);
                }
    return ok ? 0 : 1;
}
