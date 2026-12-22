// A session text with hours of its own counts its own days, not the market's: every
// weekday that it names, holidays too, from 1 January of each year on. A period of
// several days opens with the hours of its first day. On a chart shorter than a day
// it closes where the next one opens, on a daily one with the hours of its last day.
//
// A call holds one period until a bar reaches the opening of the next. It then takes
// the period whose hours hold the bar. A bar behind those hours makes it wait for the
// one after: the call is na until that one opens, and then shows it on every bar. The
// week and the month of such a text move the same way.
//
// All dates and prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, hour = 60 * minute, day = 24 * hour, half = hour / 2;

// Days are counted from 31 December 2029, a Monday: 1 is 1 January 2030, a Tuesday,
// and -6 is 25 December 2029.
const Stamp start = native_calendar::native_civil_days(2029, 12, 31) * day;

struct Period {
    int first, last;      // Its first and its last day.
    bool passed = false;  // Whether its bars find the call waiting for the next one.
};
constexpr bool passed = true;

struct Call {
    const char* timeframe;
    const char* session;
    const char* zone;             // Empty for the symbol's.
    Stamp opens, closes;          // The hours of one day, from its midnight in UTC.
    std::vector<Period> periods;  // In order, from the last one that opens by the first bar.
    int bars_back = 0, periods_back = 0;
};

struct HourSeries {
    const char* name;
    bool share;  // New York, weekdays from 09:30 to 16:00. Otherwise round the clock in UTC.
    int minutes, first, last;  // The length of a bar and the days of the first and the last one.
    std::vector<Call> calls;
};
constexpr int daily = 1440;

// The share doesn't trade on 25 December, 1 January and 4 January, a Friday. On 24
// December it closes at 13:00.
constexpr int days_off[] = {-6, 1, 4}, short_day = -7;
bool trades(const HourSeries& series, int date) {
    if (!series.share) return true;
    for (const int off : days_off)
        if (date == off) return false;
    return (date % 7 + 7) % 7 < 5;
}

std::vector<Bar> make_bars(const HourSeries& series, std::vector<Stamp>& ends) {
    std::vector<Bar> bars;
    for (int date = series.first; date <= series.last; ++date) {
        if (!trades(series, date)) continue;
        const Stamp midnight = start + date * day;
        const Stamp opens = series.share ? 14 * hour + half : 0;
        const Stamp closes = !series.share ? day : date == short_day ? 18 * hour : 21 * hour;
        for (Stamp at = opens; at < closes; at += series.minutes * minute) {
            const double price = 50 + static_cast<double>(bars.size());
            bars.push_back({price, price, price, price, 1, midnight + at});
            ends.push_back(midnight + closes);
        }
    }
    return bars;
}

struct Reader final : source::PineStrategyHost {
    struct Row {
        Stamp at;
        std::vector<std::pair<Stamp, Stamp>> answers;  // An opening and a close for each call.
    };
    const HourSeries* chart = nullptr;
    const HourSeries* request = nullptr;
    std::vector<Row> rows, requested;

    void read(Stamp at, const std::vector<Call>& calls, std::vector<Row>& into) const {
        const auto& zone = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        Row row{at, {}};
        for (const auto& call : calls) {
            const int bars = call.bars_back, periods = call.periods_back;
            if (bars == 0 && periods == 0)
                row.answers.emplace_back(
                    pine_time(at, call.timeframe, call.session, call.zone, session_timeframe(), zone, hours),
                    pine_time_close(at, call.timeframe, call.session, call.zone, session_timeframe(), zone, hours));
            else
                row.answers.emplace_back(
                    pine_time_offset(at, bars, call.timeframe, call.session, call.zone, periods, false),
                    pine_time_offset(at, bars, call.timeframe, call.session, call.zone, periods, true));
        }
        into.push_back(row);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!request) return;
        if (request->share == chart->share) register_security_eval(0, "1D", input_tf_, false);
        else register_security_eval(0, "TEST:B", "1D", input_tf_, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { read(bar.timestamp, request->calls, requested); }
    void on_source_bar(const Bar& bar) override { read(bar.timestamp, chart->calls, rows); }
};

// Reports the first wrong bar of each call.
bool compare(const HourSeries& series, const std::vector<Reader::Row>& rows) {
    bool ok = true;
    for (std::size_t c = 0; c < series.calls.size(); ++c) {
        const auto& call = series.calls[c];
        const auto& periods = call.periods;
        const auto opening = [&](std::size_t k) { return start + periods.at(k).first * day + call.opens; };
        const auto bars_back = static_cast<std::size_t>(call.bars_back);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            // No bar lies before the chart's first one.
            Stamp open = na<Stamp>(), close = na<Stamp>();
            if (i >= bars_back) {
                std::size_t k = 0;
                while (k + 1 < periods.size() && opening(k + 1) <= rows[i - bars_back].at) ++k;
                if (!periods[k].passed) {
                    k -= static_cast<std::size_t>(call.periods_back);
                    open = opening(k);
                    close = series.minutes == daily ? start + periods[k].last * day + call.closes : opening(k + 1);
                }
            }
            const auto& got = rows[i].answers[c];
            if (got.first == open && got.second == close) continue;
            std::cerr << series.name << ", \"" << call.timeframe << "\", session \"" << call.session << "\", zone \""
                      << call.zone << "\", bars_back " << call.bars_back << ", timeframe_bars_back "
                      << call.periods_back << " FAIL at bar " << i << ", " << rows[i].at << ": expected open/close "
                      << open << '/' << close << ", got " << got.first << '/' << got.second << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// With `request` the calls of that series are made in a one-day request: of the chart's
// symbol, or of another one where only one of the two is a share.
bool check(const HourSeries& chart, const HourSeries* request = nullptr) {
    const char* const york = "America/New_York";
    const char* const regular = "0930-1600";
    Reader reader;
    reader.chart = &chart;
    reader.request = request;
    bool ready = reader.set_syminfo_string("tickerid", "TEST:A");
    reader.set_syminfo_timezone(chart.share ? york : "UTC");
    reader.set_syminfo_session(chart.share ? regular : "24x7");
    reader.set_syminfo_type(chart.share ? "stock" : "crypto");
    if (chart.share) {
        auto* const handle = static_cast<BacktestEngine*>(&reader);
        for (const int key : {20291225, 20300101, 20300104})
            ready = ready && strategy_add_syminfo_session_holiday(handle, key) == 0;
        ready = ready && strategy_add_syminfo_session_correction(handle, 20291224, "0930-1300") == 0;
    }
    std::size_t days = 0;
    if (request) {
        std::vector<Stamp> ends;
        const auto feed = make_bars(*request, ends);
        days = feed.size();
        if (request->share != chart.share)
            ready = ready && reader.set_symbol_facts("TEST:B", "timezone", york)
                && reader.set_symbol_facts("TEST:B", "session", "regular")
                && reader.set_symbol_facts("TEST:B", "trading_hours", regular)
                && reader.set_symbol_feed("TEST:B", "1D", feed.data(), ends.data(), static_cast<int>(feed.size()));
    }
    std::vector<Stamp> ends;
    const auto bars = make_bars(chart, ends);
    const std::string length = chart.minutes == daily ? "1D" : std::to_string(chart.minutes);
    if (ready) reader.run(bars.data(), static_cast<int>(bars.size()), length, length);
    // The request can leave its last bar open.
    if (!ready || reader.last_run_status() || !reader.last_error().empty() || reader.rows.size() != bars.size()
        || reader.requested.size() + 1 < days) {
        std::cerr << chart.name << " NOT COMPARED: expected setup 1, status 0, no error, " << bars.size()
                  << " bars and at least " << days << " less 1 requested; got " << ready << ", "
                  << reader.last_run_status() << ", '" << reader.last_error() << "', " << reader.rows.size()
                  << " and " << reader.requested.size() << '\n';
        return false;
    }
    const bool shown = compare(chart, reader.rows);
    return (!request || compare(*request, reader.requested)) && shown;
}
}  // namespace

int main() {
    const char* const weekdays = "1000-1500:23456";
    const char* const mondays = "1000-1500:2";

    // 31 December is the 365th day of 2029 and its 261st weekday. It is the first day
    // of a period of two in both counts, and that period ends with the year.
    const std::vector<Period> pairs = {{-6, -5, passed}, {-4, -3}, {-2, -1}, {0, 0}, {1, 2}, {3, 4}, {5, 6},
                                       {7, 8}, {9, 10}, {11, 12}};
    // Hours over midnight belong to the day on which they end.
    const std::vector<Period> nights = {{-6, -5}, {-4, -3}, {-2, -1}, {0, 0}, {1, 2}, {3, 4}, {5, 6}, {7, 8},
                                        {9, 10}, {11, 12}, {13, 14}, {15, 16}};
    const HourSeries always{"round the clock", false, 60, -4, 10,
        {{"2D", "0900-1700", "", 9 * hour, 17 * hour, pairs},
         {"2D", "0900-1700", "", 9 * hour, 17 * hour, pairs, 1},
         {"2D", "0900-1700", "America/New_York", 14 * hour, 22 * hour, pairs},
         {"3D", "0900-1700", "", 9 * hour, 17 * hour,
          {{-7, -5, passed}, {-4, -2}, {-1, 0}, {1, 3}, {4, 6}, {7, 9}, {10, 12}, {13, 15}}},
         {"2D", weekdays, "", 10 * hour, 15 * hour,
          {{-6, -5, passed}, {-4, -3}, {0, 0}, {1, 2}, {3, 4}, {7, 8}, {9, 10}, {11, 14}}},
         {"2D", "1800-0200", "", -6 * hour, 2 * hour, nights},
         {"2D", "1800-0200", "", -6 * hour, 2 * hour, nights, 0, 1},
         {"2D", "1800-0200", "", -6 * hour, 2 * hour, nights, 0, -1},
         {"W", mondays, "", 10 * hour, 15 * hour, {{-7, -7, passed}, {0, 0}, {7, 7}, {14, 14}}},
         {"M", weekdays, "", 10 * hour, 15 * hour, {{-28, 0}, {1, 31}, {32, 59}}}}};
    // Its bars open at midnight. No bar opens inside a week of one Monday, so every
    // second one is passed over. No bar opens inside the hours of 31 December either.
    const HourSeries always_by_day{"round the clock, in a one-day request", false, daily, -4, 10,
        {{"2D", "0900-1700", "", 9 * hour, 17 * hour,
          {{-6, -5, passed}, {-4, -3}, {-2, -1}, {0, 0, passed}, {1, 2}, {3, 4}, {5, 6}, {7, 8}, {9, 10}}},
         {"W", mondays, "", 10 * hour, 15 * hour, {{-7, -7, passed}, {0, 0}, {7, 7, passed}}}}};

    const Stamp opens = 14 * hour + half;
    const HourSeries share{"a share", true, 30, -7, 15,
        {{"2D", "0930-1600", "", opens, 21 * hour,
          {{-8, -7}, {-6, -5}, {-4, -3}, {-2, -1}, {0, 0}, {1, 2}, {3, 4}, {5, 6}, {7, 8}, {9, 10}, {11, 12},
           {13, 14}, {15, 16}, {17, 18}}},
         {"2D", weekdays, "", 15 * hour, 20 * hour,
          {{-10, -7}, {-6, -5}, {-4, -3}, {0, 0}, {1, 2}, {3, 4}, {7, 8}, {9, 10}, {11, 14}, {15, 16}, {17, 18}}},
         {"3D", "0930-1200", "", opens, 17 * hour,
          {{-7, -5}, {-4, -2}, {-1, 0}, {1, 3}, {4, 6}, {7, 9}, {10, 12}, {13, 15}, {16, 18}}},
         // The chart is closed on two of the Tuesdays. The call waits for the first one,
         // so it takes it from the day after on, and passes the second one over.
         {"W", "1000-1500:3", "", 15 * hour, 20 * hour,
          {{-13, -13, passed}, {-6, -6}, {1, 1, passed}, {8, 8}, {15, 15}, {22, 22}}}}};

    // Its bars open half an hour before the hours of the weekdays: the one of 7 January
    // is the first behind the hours of the 3rd and the 4th, a day off.
    const std::vector<Period> by_day = {{-18, -17, passed}, {-14, -13}, {-12, -11}, {-10, -7}, {-6, -5}, {-4, -3},
                                        {0, 0}, {1, 2}, {3, 4, passed}, {7, 8}, {9, 10}, {11, 14}, {15, 16}};
    const HourSeries share_by_day{"a share, a day a bar", true, daily, -14, 15,
        {{"2D", "0930-1600", "", opens, 21 * hour,
          {{-14, -13}, {-12, -11}, {-10, -9}, {-8, -7}, {-6, -5}, {-4, -3}, {-2, -1}, {0, 0}, {1, 2}, {3, 4},
           {5, 6}, {7, 8}, {9, 10}, {11, 12}, {13, 14}, {15, 16}}},
         {"2D", weekdays, "", 15 * hour, 20 * hour, by_day},
         {"2D", weekdays, "", 15 * hour, 20 * hour, by_day, 1},
         {"3D", "0900-1200", "", 14 * hour, 17 * hour,
          {{-16, -14}, {-13, -11}, {-10, -8}, {-7, -5}, {-4, -2}, {-1, 0}, {1, 3}, {4, 6}, {7, 9}, {10, 12},
           {13, 15}}},
         {"W", mondays, "", 15 * hour, 20 * hour,
          {{-21, -21, passed}, {-14, -14}, {-7, -7, passed}, {0, 0}, {7, 7, passed}, {14, 14}}},
         {"M", weekdays, "", 15 * hour, 20 * hour, {{-28, 0}, {1, 31}}}}};
    // The same weeks from a chart that begins one week later: now the others are shown.
    const HourSeries share_from_later{"a share, a day a bar, from 24 December", true, daily, -7, 15,
        {{"W", mondays, "", 15 * hour, 20 * hour,
          {{-14, -14, passed}, {-7, -7}, {0, 0, passed}, {7, 7}, {14, 14, passed}}}}};
    // Another symbol's bars move the call in its request, not the chart's.
    const HourSeries share_requested{"a share, requested on a chart round the clock", true, daily, -4, 10,
        {{"2D", weekdays, "", 15 * hour, 20 * hour,
          {{-6, -5, passed}, {-4, -3}, {0, 0}, {1, 2}, {3, 4, passed}, {7, 8}, {9, 10}}},
         {"W", mondays, "", 15 * hour, 20 * hour, {{-7, -7, passed}, {0, 0}, {7, 7, passed}}}}};
    const HourSeries silent{"round the clock, without calls", false, 60, -4, 10, {}};

    bool ok = check(always, &always_by_day);
    ok &= check(silent, &share_requested);
    for (const HourSeries* chart : {&share, &share_by_day, &share_from_later}) ok &= check(*chart);
    return ok ? 0 : 1;
}
