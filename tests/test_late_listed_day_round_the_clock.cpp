#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A market round the clock can open a date some time after midnight, and the list of all trading days says so. The
// exchange's own daily bar still carries midnight. A chart bar of several days or of a week in front of such a date
// ends with its own last day: "Elsewhere `time_close` is the end of the bar's last trading, on the chart and in a
// request alike" (docs/pages/mtf.md). So a requested day never shows a price of the next chart bar.
//
// The k-th row trades at k, and the exchange closes each day a quarter above its last row. The dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 15, day_minutes = 1440;
constexpr double quarter = 0.25;

constexpr int dates = 16;  // from a Monday on
// These dates open so many minutes after midnight. The second opens a bar of "2D", the third one of "3D" and a week.
constexpr std::pair<int, int> late[]{{3, 15}, {6, 105}, {7, 45}, {9, 30}};

constexpr Stamp midnight(int date) {
    return (native_calendar::native_civil_days(2031, 3, 10) + date) * day_minutes * minute;
}
constexpr int opening(int date) {
    for (const auto& [day, minutes] : late)
        if (day == date) return minutes;
    return 0;
}

struct Read {
    double open, close;  // the chart bar's
    Stamp end;           // its time_close
    double shown[2];     // the requested day's close, without lookahead and with it
};

struct Script final : source::PineStrategyHost {
    double shown[2]{};
    std::vector<Read> reads;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int ahead : {0, 1}) register_security_eval(ahead, "D", input_tf_, ahead == 1, false);
    }
    void evaluate_security(int ahead, const Bar& bar, bool complete) override {
        if (complete || ahead) shown[ahead] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.open, bar.close, time_close(), {shown[0], shown[1]}});
    }
};

bool check(const std::string& chart) {
    std::vector<Bar> rows, days;
    std::vector<int> date_of;  // each row's
    std::vector<std::pair<Stamp, Stamp>> list;
    for (int date = 0; date < dates; ++date) {
        list.emplace_back(midnight(date) + opening(date) * minute, midnight(date + 1));
        const auto first = static_cast<double>(rows.size() + 1);
        days.push_back({first, first, first, first, 0, midnight(date)});
        for (int at = opening(date); at < day_minutes; at += length) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, midnight(date) + at * minute});
            date_of.push_back(date);
            days.back().high = days.back().close = price + quarter;
            days.back().volume += 1;
        }
    }
    Script script;
    script.set_syminfo_type("crypto");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("24x7");
    const bool ready = script.set_symbol_calendar(list)
        && script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    script.run(rows.data(), static_cast<int>(rows.size()), std::to_string(length), chart);
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.size() < 2) {
        std::cerr << "NOT COMPARED [a chart of " << chart << "]: expected a run, got " << script.reads.size()
                  << " chart bars, error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    const auto expect = [&](std::size_t ends, const char* what, double want, double got) {
        if (got == want) return;
        std::cerr << "FAIL [a chart of " << chart << "] the bar up to row " << ends << " on date " << date_of[ends - 1]
                  << ", " << what << ": expected " << want << ", got " << got << '\n';
        ok = false;
    };
    // The exchange's close of a date.
    const auto close_of = [&](int date) {
        return static_cast<double>(std::upper_bound(date_of.begin(), date_of.end(), date) - date_of.begin()) + quarter;
    };
    for (const auto& read : script.reads) {
        // The bar can have the exchange's close or that of its last row.
        const auto begins = static_cast<std::size_t>(read.open) - 1, ends = static_cast<std::size_t>(read.close);
        const int newest = date_of[ends - 1];
        if (newest == dates - 1) break;  // what the last date brings depends on the data's end
        expect(ends, "hours from the first midnight to its time_close", 24.0 * (newest + 1),
               static_cast<double>(read.end - midnight(0)) / (60.0 * minute));
        // Every chart bar ends with a whole day. With lookahead its first row tells the day.
        expect(ends, "\"D\"", close_of(newest), read.shown[0]);
        expect(ends, "\"D\" with lookahead", close_of(date_of[begins]), read.shown[1]);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* chart : {"1D", "2D", "3D", "1W"}) ok &= check(chart);
    return ok ? 0 : 1;
}
