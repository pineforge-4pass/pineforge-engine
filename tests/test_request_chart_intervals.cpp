#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60000, hour = 60 * minute, day = 24 * hour;
constexpr auto monday = (4 + 17 * 7) * day;

Bar candle(std::int64_t open, double close) {
    return {close, close, close, close, 1, open};
}

struct CloseReader final : source::PineStrategyHost {
    CloseReader(const char* tf, bool lookahead) : requested(tf), ahead(lookahead) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_string("tickerid", "FABLE:PEBBLE");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!in_run) register_security_eval(0, requested, input_tf_, ahead, false, heikinashi);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        close = bar.close;
        if (complete && first_requested < 0) first_requested = bar.timestamp;
    }
    void on_source_bar(const Bar& bar) override {
        if (in_run) {
            const std::uint64_t at = opens.size();
            if (!cursor) cursor.emplace(make_runtime_security_cursor(requested, ahead, false, false, heikinashi));
            cursor->feed({bar, at, at + 1}, [&](const Bar& value, bool) { close = value.close; }, [] {});
        }
        opens.push_back(bar.timestamp);
        reads.push_back(close);
        if (opens.size() == 1 && !security_eval_states_.empty())
            native = security_eval_states_.front().native_feed_index >= 0;
    }

    std::string requested;
    bool ahead, native = false, heikinashi = false;
    bool in_run = false;  // made during the run, as by a script that works its timeframe out
    std::optional<source::PineRuntimeSecurityCursor> cursor;
    double close = na<double>();
    std::int64_t first_requested = -1;
    std::vector<std::int64_t> opens;
    std::vector<double> reads;
};

bool aligned(const char* row, const CloseReader& host, const std::vector<Bar>& chart) {
    if (!host.last_error().empty() || host.opens.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu chart bars and no error; got %zu, '%s'\n",
                     row, chart.size(), host.opens.size(), host.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (host.opens[i] != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s: chart bar %zu expected %lld, got %lld\n", row, i,
                         static_cast<long long>(chart[i].timestamp), static_cast<long long>(host.opens[i]));
            return false;
        }
    }
    return true;
}

bool auxiliary(const char* row, CloseReader& host, const std::vector<Bar>& finer) {
    if (host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "60")) return true;
    std::fprintf(stderr, "NOT COMPARED %s: expected accepted finer bars, got '%s'\n",
                 row, host.last_error().c_str());
    return false;
}

bool first_hour(const char* row, bool split) {
    const auto open = split ? monday + 7 * hour : monday;
    CloseReader host("60", false);
    if (split) host.set_syminfo_session("0700-0700");
    std::vector<Bar> chart{candle(open, 41), candle(open + day, 53)};
    std::vector<Bar> finer;
    for (auto t = monday - hour; t < open + 2 * day; t += hour)
        finer.push_back(candle(t, 31 + (t - open) / hour));
    if (split) {
        host.set_syminfo_metadata("security_range_start_ms", open - hour);
        if (!auxiliary(row, host, finer)) return false;
        host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    } else {
        host.set_syminfo_metadata("series_origin_ms", open);
        host.run(finer.data(), static_cast<int>(finer.size()), "60", "1D");
    }
    if (!aligned(row, host, chart)) return false;
    // A stated 06:00 start includes the whole UTC date, starting at midnight.
    const auto want = monday;
    if (host.first_requested == want) return true;
    std::fprintf(stderr, "FAIL %s: first hour expected %lld, got %lld\n", row,
                 static_cast<long long>(want), static_cast<long long>(host.first_requested));
    return false;
}

bool chart_candle(const char* tf) {
    CloseReader host(tf, false);
    std::vector<Bar> chart, finer;
    for (int i = 0; i < 3; ++i) {
        chart.push_back(candle(monday + i * day, 47 + 13 * i));
        if (i != 1)
            for (int j = 0; j < 24; ++j)
                finer.push_back(candle(chart.back().timestamp + j * hour, 22 + j));
    }
    if (!auxiliary(tf, host, finer)) return false;
    host.run(chart.data(), static_cast<int>(chart.size()), tf, tf);
    if (!aligned(tf, host, chart)) return false;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (host.reads[i] != chart[i].close) {
            std::fprintf(stderr, "FAIL %s: chart bar %zu expected own close %g, got %g\n",
                         tf, i, chart[i].close, host.reads[i]);
            return false;
        }
    }
    return true;
}

struct DailyRead { std::size_t index; double close; };

bool empty_slices(const char* row, const char* tf, bool ahead, int from, int until,
                  std::initializer_list<DailyRead> expected) {
    constexpr auto first = 19'723 * day;  // Monday 2024-01-01, 00:00 UTC
    std::vector<Bar> chart, finer;
    for (int d = 0; d < 63; ++d) {
        const auto open = first + d * day;
        chart.push_back(candle(open, 100 + d));
        if (from <= d && d < until) continue;
        for (int h = 0; h < 24; ++h) finer.push_back(candle(open + h * hour, 200 + d));
    }
    CloseReader host(tf, ahead);
    if (!auxiliary(row, host, finer)) return false;
    host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    if (!aligned(row, host, chart)) return false;
    for (const auto& [i, want] : expected) {
        const double got = host.reads[i];
        if (is_na(want) ? is_na(got) : got == want) continue;
        std::fprintf(stderr, "FAIL %s: chart day %zu expected %g, got %g\n", row, i, want, got);
        return false;
    }
    return true;
}

bool late_hourly_feed() {
    const double absent = na<double>();
    // January and February span 31 + 29 = 60 days. The chart closes at 100 + d.
    const bool daily = empty_slices("late 1D", "1D", false, 0, 60, {{0, 100}, {59, 159}});
    // On a daily chart a week or month is made of the chart's own days. The
    // finer feed only says when it ends (BacktestEngine::prepare_native_security_feeds).
    // No close before Sunday (day 6); March 3 (day 62) closes at the chart's 100 + 62.
    const bool week = empty_slices("late 1W", "1W", false, 0, 60,
                                   {{5, absent}, {6, 106}, {62, 162}});
    // No close before January 31 (day 30); February 29 is day 31 + 29 - 1 = 59.
    const bool month = empty_slices("late 1M", "1M", false, 0, 60,
                                    {{29, absent}, {30, 130}, {59, 159}});
    // expectation corrected: day 59 na -> 162, because days 56-62 all see Sunday's 100 + 62.
    // Day 0 sees the first Sunday's 100 + 6; day 55 is itself Sunday (8 * 7 - 1).
    const bool week_ahead = empty_slices("late 1W lookahead", "1W", true, 0, 60,
                                         {{59, 162}, {0, 106}, {55, 155}});
    // January sees 100 + 30 from day 0; all of February sees 100 + (31 + 29 - 1).
    const bool month_ahead = empty_slices("late 1M lookahead", "1M", true, 0, 60,
                                          {{0, 130}, {31, 159}, {59, 159}});
    // With every hour present, March starts on day 31 + 29 = 60 and has only
    // three chart days. Its last available close is 100 + (60 + 3 - 1).
    const bool tail = empty_slices("full 1M lookahead", "1M", true, 0, 0,
                                   {{60, 162}, {62, 162}});
    // A day sees only its own 100 + d, before and after the first hourly bar.
    const bool daily_ahead = empty_slices("late 1D lookahead", "1D", true, 0, 60,
                                          {{0, 100}, {59, 159}, {60, 160}});
    return daily && week && month && week_ahead && month_ahead && tail && daily_ahead;
}

bool hourly_feed_hole() {
    // January 29 through February 4 are absent. Hold Sunday's 100 + 27 through
    // Saturday; that week still closes at 100 + 34, and the next at 100 + 41.
    const bool week = empty_slices("hole 1W", "1W", false, 28, 35,
                                   {{33, 127}, {34, 134}, {41, 141}});
    // January ends in the hole (100 + 30); February ends after it (100 + 59).
    const bool month = empty_slices("hole 1M", "1M", false, 28, 35, {{30, 130}, {59, 159}});
    // Days 26, 31 and 35 see the closes of weeks starting on days 21, 28 and 35:
    // 100 + (21 + 6), 100 + (28 + 6) and 100 + (35 + 6).
    const bool week_ahead = empty_slices("hole 1W lookahead", "1W", true, 28, 35,
                                         {{26, 127}, {31, 134}, {35, 141}});
    // Day 26 is in January (100 + 30); days 31 and 35 are in February (100 + 59).
    const bool month_ahead = empty_slices("hole 1M lookahead", "1M", true, 28, 35,
                                          {{26, 130}, {31, 159}, {35, 159}});
    return week && month && week_ahead && month_ahead;
}

bool final_close(const char* chart_tf, const char* request_tf, std::int64_t width, int children) {
    CloseReader host(request_tf, true);
    std::vector<Bar> chart, native;
    for (int group = 0; group < 2; ++group) {
        const auto open = monday + group * children * width;
        for (int j = 0; j < children; ++j)
            chart.push_back(candle(open + j * width, 37 + 17 * group + j));
        native.push_back(candle(open, chart.back().close + 23));
    }
    if (!host.set_native_security_feed(request_tf, native.data(), static_cast<int>(native.size()))) {
        std::fprintf(stderr, "NOT COMPARED %s: expected accepted native bars, got '%s'\n",
                     request_tf, host.last_error().c_str());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), chart_tf, chart_tf);
    if (!aligned(request_tf, host, chart)) return false;
    if (!host.native) {
        std::fprintf(stderr, "NOT COMPARED %s: expected a native request site, got an unbacked site\n",
                     request_tf);
        return false;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto want = native[i / children].close;
        if (host.reads[i] != want) {
            std::fprintf(stderr, "FAIL %s: chart bar %zu expected period close %g, got %g\n",
                         request_tf, i, want, host.reads[i]);
            return false;
        }
    }
    return true;
}

// The last bar of a chart of several days or weeks goes on after the one it opens in. It
// reads the finer bars up to its own end, and a longer request that ends there is complete.
// The last hour has no bar, and three more days follow the chart. A gathered chart is built
// from the hours themselves, with its own bars handed in beside them.
bool last_of_several(const char* row, const char* tf, int days, int bars, const char* longer,
                     bool gathered = false) {
    constexpr auto first = 19'723 * day;  // Monday 2024-01-01, 00:00 UTC
    const auto end = first + bars * days * day;
    std::vector<Bar> chart, finer;
    for (auto t = first; t < end; t += days * day) chart.push_back(candle(t, 50));
    for (auto t = first; t < end + 3 * day; t += hour)
        if (t != end - hour) finer.push_back(candle(t, 100 + (t - first) / hour));
    const double want = 100 + (end - 2 * hour - first) / hour;
    for (const char* asked : {"60", longer}) {
        CloseReader host(asked, false);
        if (!auxiliary(row, host, finer)) return false;
        if (!gathered) host.run(chart.data(), bars, tf, tf);
        else if (host.set_chart_bars(chart.data(), bars))
            host.run(finer.data(), bars * days * 24 - 1, "60", tf, true);
        if (!aligned(row, host, chart)) return false;
        if (host.reads.back() == want) continue;
        std::fprintf(stderr, "FAIL %s: last chart bar expected %g from the request in \"%s\", got %g\n",
                     row, want, asked, host.reads.back());
        return false;
    }
    return true;
}

struct TradingDay { std::int64_t open, close; };

// A second, finer feed ends the last chart bar where the first one does: with that bar's last
// day, whatever the bar's plain length is. `starts` are the days that open a chart bar, `last`
// is the day that ends the last one. Rows of later days follow.
bool last_on_second_feed(const char* row, const char* tf, const char* zone, const char* hours,
                         const std::vector<TradingDay>& days, std::initializer_list<std::size_t> starts,
                         std::size_t last) {
    constexpr auto half = hour / 2;
    const auto price = [&](std::int64_t t) { return 100. + (t - days.front().open) / half; };
    std::vector<Bar> chart, first, second;
    for (const auto i : starts) chart.push_back(candle(days[i].open, 50));
    for (const auto& [open, close] : days)
        for (auto t = open; t < close; t += half) {
            second.push_back(candle(t, price(t)));
            if ((t - open) % hour == 0) first.push_back(candle(t, price(t)));
        }
    CloseReader host("30", false);
    host.set_syminfo_timezone(zone);
    host.set_syminfo_session(hours);
    if (!auxiliary(row, host, first)) return false;
    if (!host.set_aux_security_finer_feed(second.data(), static_cast<int>(second.size()), "30")) {
        std::fprintf(stderr, "NOT COMPARED %s: expected an accepted second feed, got '%s'\n",
                     row, host.last_error().c_str());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), tf, tf);
    if (!aligned(row, host, chart)) return false;
    const double want = price(days[last].close - half);
    if (host.reads.back() == want) return true;
    std::fprintf(stderr, "FAIL %s: last chart bar expected %g from the second feed, got %g\n",
                 row, want, host.reads.back());
    return false;
}

bool ends_with_its_last_day() {
    const auto weekdays = [](std::initializer_list<int> january) {
        std::vector<TradingDay> days;
        for (const int d : january) {
            const auto midnight = (19'722 + d) * day;  // January 1, 2024 is day 19,723, a Monday
            days.push_back({midnight + 8 * hour, midnight + 16 * hour});
        }
        return days;
    };
    // Friday 5 and Monday 8 make the last bar of two days.
    const bool pair = last_on_second_feed("2D over a weekend", "2D", "UTC", "0800-1600:23456",
                                          weekdays({1, 2, 3, 4, 5, 8, 9, 10}), {0, 2, 4}, 5);
    // No trading on Monday 8: the last week opens on Tuesday and ends on Friday 12 all the same.
    const bool week = last_on_second_feed("1W from Tuesday", "1W", "UTC", "0800-1600:23456",
                                          weekdays({1, 2, 3, 4, 5, 9, 10, 11, 12, 15, 16}), {0, 5}, 8);
    // New York sets its clocks back on Sunday, November 3, 2024: a day of 25 hours.
    constexpr auto sunday = 20'030 * day + 4 * hour;
    const bool autumn = last_on_second_feed("1D of 25 hours", "1D", "America/New_York", "24x7",
        {{sunday - day, sunday}, {sunday, sunday + 25 * hour}, {sunday + 25 * hour, sunday + 49 * hour}},
        {0, 1}, 1);
    // February begins on day 32 and ends on Thursday, February 29, day 60.
    const bool month = last_on_second_feed("1M", "1M", "UTC", "0800-1600:23456",
                                           weekdays({1, 2, 31, 32, 33, 60, 61, 64}), {0, 3}, 5);
    return pair && week && autumn && month;
}

// Hours beside a chart of months. February has none: a request shorter than a month keeps its
// last value there, and a longer one takes the chart bar itself. Hours of May follow the chart.
bool beside_months() {
    constexpr std::int64_t opens[]{19'723, 19'754, 19'783, 19'814};  // January 1 to April 1, 2024
    constexpr std::int64_t may = 19'844;
    std::vector<Bar> chart, finer;
    for (const auto open : opens) chart.push_back(candle(open * day, 50. + chart.size()));
    for (auto t = opens[0] * day; t < (may + 3) * day; t += hour)
        if (t < opens[1] * day || t >= opens[2] * day)
            finer.push_back(candle(t, 100. + (t - opens[0] * day) / hour));
    // The last hour before a day: 100 plus the hours since January 1, less one.
    const auto before = [&](std::int64_t date) { return 99. + (date - opens[0]) * 24; };
    const double january = before(opens[1]), march = before(opens[3]), april = before(may);
    const double absent = na<double>();

    struct Request {
        const char* tf;
        bool heikinashi, in_run;
        std::vector<DailyRead> expected;
    };
    const std::vector<Request> requests{
        {"60", false, false, {{0, january}, {1, january}, {2, march}, {3, april}}},
        {"60", false, true, {{0, january}, {1, january}, {2, march}, {3, april}}},
        {"1D", false, false, {{0, january}, {1, january}, {2, march}, {3, april}}},
        {"3M", false, false, {{0, absent}, {1, absent}, {2, march}, {3, march}}},
        // The chart's own bars, and not those that the hours would give.
        {"1M", false, false, {{0, 50}, {1, 51}, {2, 52}, {3, 53}}},
        {"1M", true, false, {{0, 50}, {2, 52}, {3, 53}}},
    };
    bool ok = true;
    for (const auto& request : requests) {
        CloseReader host(request.tf, false);
        host.heikinashi = request.heikinashi;
        host.in_run = request.in_run;
        if (!auxiliary("months", host, finer)) return false;
        host.run(chart.data(), static_cast<int>(chart.size()), "1M", "1M");
        if (!aligned("months", host, chart)) return false;
        for (const auto& [i, want] : request.expected) {
            const double got = host.reads[i];
            if (is_na(want) ? is_na(got) : got == want) continue;
            std::fprintf(stderr, "FAIL months, \"%s\"%s%s: chart bar %zu expected %g, got %g\n", request.tf,
                         request.heikinashi ? ", Heikin-Ashi" : "", request.in_run ? ", made during the run" : "",
                         i, want, got);
            ok = false;
        }
    }

    // A month is no whole number of weeks.
    const std::vector<Bar> weeks{candle(opens[0] * day, 1), candle((opens[0] + 7) * day, 2)};
    CloseReader weekly("1W", false);
    if (weekly.set_aux_security_feed(weeks.data(), static_cast<int>(weeks.size()), "1W"))
        weekly.run(chart.data(), static_cast<int>(chart.size()), "1M", "1M");
    if (weekly.last_error().find("must evenly divide") == std::string::npos) {
        std::fprintf(stderr, "FAIL months: expected a refusal of weeks beside them, got '%s'\n",
                     weekly.last_error().c_str());
        ok = false;
    }
    return ok;
}

// On a chart of quarters a month is a shorter request like any other: it reads the hours beside
// the chart, also when it is made during the run, and its official bars where they are handed in.
bool months_of_quarters() {
    // January 1 to July 1, 2024
    constexpr std::int64_t opens[]{19'723, 19'754, 19'783, 19'814, 19'844, 19'875, 19'905};
    const std::vector<Bar> chart{candle(opens[0] * day, 50), candle(opens[3] * day, 51)};
    std::vector<Bar> hours, official;
    for (auto t = opens[0] * day; t < opens[6] * day; t += hour)
        hours.push_back(candle(t, 100. + (t - opens[0] * day) / hour));
    for (int month = 0; month < 6; ++month) official.push_back(candle(opens[month] * day, 70 + month));
    // The last hour before a day: 100 plus the hours since January 1, less one.
    const auto before = [&](std::int64_t date) { return 99. + (date - opens[0]) * 24; };

    const struct {
        const char* name;
        bool ahead, in_run, own;
        double first, second;
    } rows[]{
        {"beside hours", false, false, false, before(opens[3]), before(opens[6])},
        {"beside hours, made during the run", false, true, false, before(opens[3]), before(opens[6])},
        // The third month of each quarter closes with it, and the first one opens with it.
        {"official", false, false, true, 72, 75},
        {"official, lookahead", true, false, true, 70, 73},
    };
    bool ok = true;
    for (const auto& row : rows) {
        CloseReader host("1M", row.ahead);
        host.in_run = row.in_run;
        if (!row.own && !auxiliary(row.name, host, hours)) return false;
        if (row.own && !host.set_native_security_feed("1M", official.data(), static_cast<int>(official.size()))) {
            std::fprintf(stderr, "NOT COMPARED %s: expected accepted official months, got '%s'\n",
                         row.name, host.last_error().c_str());
            return false;
        }
        host.run(chart.data(), static_cast<int>(chart.size()), "3M", "3M");
        if (!aligned(row.name, host, chart)) return false;
        if (host.reads[0] == row.first && host.reads[1] == row.second) continue;
        std::fprintf(stderr, "FAIL months of quarters, %s: expected %g and %g, got %g and %g\n", row.name,
                     row.first, row.second, host.reads[0], host.reads[1]);
        ok = false;
    }
    return ok;
}

// An official bar belongs to the chart bar in which it closes, as any other finer bar does.
bool official_bars_by_their_close() {
    struct Row {
        const char* name;
        const char* hours;
        const char* requested;
        const char* input_tf;
        const char* chart_tf;
        std::vector<Bar> official, input;
        std::vector<Bar> reads;  // each chart bar, with the price that it reads
    };
    // Recorded on TradingView with the weeks of 131 months: a month reads the last week that
    // ends in it. Week k of 2024 has the price k. The fifth goes on until February 5 and the
    // ninth until March 4, and the 13th ends with March.
    constexpr std::int64_t january = 19'723 * day, february = 19'754 * day, march = 19'783 * day;
    Row weeks{"weeks of months", "24x7", "1W", "1M", "1M", {},
              {candle(january, 50), candle(february, 50), candle(march, 50)},
              {candle(january, 4), candle(february, 8), candle(march, 13)}};
    for (int k = 1; k <= 14; ++k) weeks.official.push_back(candle(january + (k - 1) * 7 * day, k));

    // The second day ends at 13:00, as the input shows. By the hours its fourth hour goes on
    // until 13:30, but no other day has a part of it. Hour k of day d has the price 10 * d + k.
    constexpr auto morning = monday + 9 * hour + 30 * minute;
    Row hours{"hours of a short day", "0930-1600", "60", "30", "1D", {}, {},
              {candle(morning, 17), candle(morning + day, 24), candle(morning + 2 * day, 37)}};
    for (int d = 1; d <= 3; ++d) {
        const auto open = morning + (d - 1) * day;
        const int halves = d == 2 ? 7 : 13;
        for (int i = 0; i < halves; ++i) hours.input.push_back(candle(open + i * 30 * minute, 50));
        for (int k = 1; 2 * k <= halves + 1; ++k)
            hours.official.push_back(candle(open + (k - 1) * hour, 10 * d + k));
    }

    bool ok = true;
    for (const auto* row : {&weeks, &hours}) {
        CloseReader host(row->requested, false);
        host.set_syminfo_session(row->hours);
        if (!host.set_native_security_feed(row->requested, row->official.data(),
                                           static_cast<int>(row->official.size()))) {
            std::fprintf(stderr, "NOT COMPARED %s: expected accepted official bars, got '%s'\n", row->name,
                         host.last_error().c_str());
            return false;
        }
        host.run(row->input.data(), static_cast<int>(row->input.size()), row->input_tf, row->chart_tf);
        if (!aligned(row->name, host, row->reads)) return false;
        for (std::size_t i = 0; i < row->reads.size(); ++i) {
            if (host.reads[i] == row->reads[i].close) continue;
            std::fprintf(stderr, "FAIL %s: chart bar %zu expected %g, got %g\n", row->name, i,
                         row->reads[i].close, host.reads[i]);
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    const bool hours = first_hour("primary hours", false);
    const bool slice = first_hour("first auxiliary slice", true);
    const bool daily = chart_candle("1D");
    const bool fixed = chart_candle("1440");
    const bool late = late_hourly_feed();
    const bool hole = hourly_feed_hole();
    const bool week = final_close("1D", "W", day, 7);
    const bool intraday = final_close("15", "60", 15 * minute, 4);
    // The week ends with the seventh bar of two days, four weeks with the second of two.
    const bool days = last_of_several("2D", "2D", 2, 7, "1W");
    const bool weeks = last_of_several("2W", "2W", 14, 2, "4W");
    const bool gathered = last_of_several("2D from hours", "2D", 2, 7, "1W", true);
    const bool second = ends_with_its_last_day();
    const bool months = beside_months();
    const bool quarters = months_of_quarters();
    const bool official = official_bars_by_their_close();
    return hours && slice && daily && fixed && late && hole && week && intraday
        && days && weeks && gathered && second && months && quarters && official ? 0 : 1;
}
