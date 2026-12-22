// A session text in which no hours are written is no session: time() and time_close()
// then give every bar what they give without one. Recorded on TradingView for
// time("60", text) on a 60-minute chart, with the text coming in while the script runs;
// time_close(), "D", the daily chart and the request follow the same rule. Hours that
// are there but can't be read still stop the run. Prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000, day = 24 * hour;
// The symbol trades from 09:30 to 16:00 UTC.
constexpr Stamp opens = 9 * hour + hour / 2, closes = 16 * hour;

struct Reader final : source::PineStrategyHost {
    struct Row {
        Stamp at, open, close;
    };
    std::string timeframe;
    std::string written;  // The text as the script writes it. Empty: an input gives it.
    bool requests = false;
    std::vector<Row> chart, requested;

    Row read(Stamp at) const {
        // The input's default leaves the first bar out, so an input that doesn't arrive shows.
        const std::string text = written.empty() ? get_input_string("Hours", "1000-1200") : written;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        return {at, pine_time(at, timeframe, text, "", session_timeframe(), tz, hours),
                pine_time_close(at, timeframe, text, "", session_timeframe(), tz, hours)};
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (requests) register_security_eval(0, "240", input_tf_, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) requested.push_back(read(bar.timestamp));
    }
    void on_source_bar(const Bar& bar) override { chart.push_back(read(bar.timestamp)); }
};

// Monday 2 and Tuesday 3 June 2025; returns the number of bars.
std::size_t run(Reader& reader, const std::string& chart) {
    std::vector<Bar> bars;
    for (const int date : {2, 3}) {
        const Stamp midnight = native_calendar::native_civil_days(2025, 6, date) * day;
        for (Stamp at = opens; at < closes; at += chart == "D" ? day : hour) {
            const double price = 50 + static_cast<double>(bars.size());
            bars.push_back({price, price, price, price, 1, midnight + at});
        }
    }
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session("0930-1600");
    reader.requests = chart == "60";
    reader.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    return bars.size();
}

bool no_session(const std::string& chart, const std::string& timeframe, bool from_input) {
    const std::string name = "\"" + timeframe + "\" on " + chart + (from_input ? ", from an input" : "");
    Reader reader;
    reader.timeframe = timeframe;
    if (from_input) reader.set_input("Hours", "no hours here");
    else reader.written = "no hours here";
    const auto bars = run(reader, chart);
    if (reader.last_run_status() || !reader.last_error().empty() || reader.chart.size() != bars
        || reader.requested.empty() == reader.requests) {
        std::cerr << name << " NOT COMPARED: expected status 0, no error, " << bars << " bars; got "
                  << reader.last_run_status() << ", '" << reader.last_error() << "', "
                  << reader.chart.size() << " bars and " << reader.requested.size() << " requested\n";
        return false;
    }
    auto rows = reader.chart;
    rows.insert(rows.end(), reader.requested.begin(), reader.requested.end());
    for (const auto& row : rows) {
        // "D" lasts from 09:30 to 16:00. "60" begins with the bar that asks and
        // ends an hour later, the day's last one at 16:00.
        const Stamp midnight = row.at - row.at % day;
        const Stamp open = timeframe == "D" ? midnight + opens : row.at;
        const Stamp close = timeframe == "D" ? midnight + closes : std::min(row.at + hour, midnight + closes);
        if (row.open == open && row.close == close) continue;
        std::cerr << name << " FAIL at " << row.at << ": expected open/close " << open << '/' << close
                  << ", got " << row.open << '/' << row.close << '\n';
        return false;
    }
    return true;
}

// Words beside the hours: they are there, but can't be read.
bool still_stops() {
    Reader reader;
    reader.timeframe = "60";
    reader.set_input("Hours", "0930-1600 here");
    run(reader, "60");
    const std::string code = run_failure_code_of(reader);
    if (reader.last_run_status() == 1 && reader.chart.empty() && code == "pine_invalid_argument"
        && reader.last_error().find("bad session - 0930-1600 here") != std::string::npos) return true;
    std::cerr << "unreadable hours FAIL: expected a stop on the first bar, got status "
              << reader.last_run_status() << ", " << reader.chart.size() << " bars, '" << code
              << "', '" << reader.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = still_stops();
    for (const char* chart : {"60", "D"})
        for (const char* timeframe : {"60", "D"})
            for (const bool from_input : {false, true}) ok &= no_session(chart, timeframe, from_input);
    return ok ? 0 : 1;
}
