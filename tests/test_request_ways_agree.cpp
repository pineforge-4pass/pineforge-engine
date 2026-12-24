#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

// TradingView has one answer for a request. It doesn't know how the bars came
// in: as one feed of finer bars that the engine cuts into chart bars, as a feed
// beside the chart's bars, or one after the other in a live run. So the same
// script over the same prices reads the same values, whichever way they came.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t start = 4 * 1440 * minute;  // Monday, 00:00 UTC
constexpr int rows = 32, chart_rows = 4;           // 15 minutes each, an hour each
constexpr std::size_t chart_bars = rows / chart_rows;
constexpr double other_level = 1000;               // the other symbol trades this much higher
const std::string other_symbol = "TEST:OTHER";

// Row i trades at this price, from one below to one above it.
double price(int row) { return 100 + row; }

// The rows in bars of `width` rows each. With `late` the first two chart bars
// trade late: the first row of each is missing, and no other.
std::vector<Bar> bars_of(int width, bool late, double level = 0) {
    std::vector<Bar> out;
    for (int opening = 0; opening < rows; opening += width) {
        const int last = opening + width - 1;
        const int first = late && (opening == 0 || opening == chart_rows) ? opening + 1 : opening;
        if (first > last) continue;
        out.push_back({level + price(first), level + price(last) + 1, level + price(first) - 1,
                       level + price(last), static_cast<double>(last - first + 1),
                       start + opening * 15 * minute});
    }
    return out;
}

int count(const std::vector<Bar>& list) { return static_cast<int>(list.size()); }

// The first and the last row of a requested bar.
struct Span {
    int first, last;
};
constexpr Span none{-1, -1};

struct Request {
    std::string timeframe;
    bool ahead;               // lookahead
    std::vector<Span> reads;  // the bar that each chart bar reads
    bool gaps = false, heikinashi = false;
    bool other = false;       // of the other symbol
    bool array = false;       // request.security_lower_tf: the span holds its elements,
    int element = 1;          // each of so many rows
};

// With gaps on only a new requested bar has a value. The prices only rise, so a
// Heikin-Ashi bar of the rows a to b closes at
// (open + high + low + close) / 4 = (a + (b + 1) + (a - 1) + b) / 4 = (a + b) / 2.
// An array counts with the sum of its elements, each with the price of its last row.
double expected(const Request& request, std::size_t bar) {
    const Span span = request.reads[bar];
    if (span.first < 0 || (request.gaps && bar > 0 && request.reads[bar - 1].first == span.first))
        return std::numeric_limits<double>::quiet_NaN();
    const double level = request.other ? other_level : 0;
    double sum = 0;
    for (int row = span.first; row <= span.last; ++row)
        if ((row + 1) % request.element == 0) sum += level + price(row);
    if (request.array) return sum;
    return level + (request.heikinashi ? (price(span.first) + price(span.last)) / 2 : price(span.last));
}

struct Host final : source::PineStrategyHost {
    // A request made during the run, as by a script that works its symbol or its
    // timeframe out.
    struct InRun {
        std::size_t request;  // its place in the list
        source::PineRuntimeSecurityCursor cursor;
        std::size_t next = 0;
        double value = std::numeric_limits<double>::quiet_NaN();
    };
    const std::vector<Request>& requests;
    // The bars the run is fed with. Where they are set, each request but a finer one
    // with lookahead is made once more, during the run.
    const std::vector<Bar>* input = nullptr;
    // Buys when the first request is above 115.5 and sells when it is above 125.5.
    bool trades = false;
    std::vector<InRun> in_run;
    // A generated script keeps a second value of a request, and asks which one to read.
    std::vector<double> current, selected;
    std::map<std::int64_t, std::vector<double>> reads;  // by the chart bar's time

    explicit Host(const std::vector<Request>& list)
        : requests(list), current(list.size(), std::numeric_limits<double>::quiet_NaN()), selected(current) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests.size(); ++i) {
            const auto& request = requests[i];
            const int id = static_cast<int>(i);
            if (request.array && request.other)
                register_security_lower_tf_eval(id, other_symbol, request.timeframe, input_tf_);
            else if (request.array)
                register_security_lower_tf_eval(id, request.timeframe, input_tf_);
            else if (request.other)
                register_security_eval(id, other_symbol, request.timeframe, input_tf_, request.ahead,
                                       request.gaps, false);
            else
                register_security_eval(id, request.timeframe, input_tf_, request.ahead, request.gaps,
                                       request.heikinashi);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (requests[at].array) {
            if (complete)
                current[at] = (security_lower_tf_sub_bar_index(id) == 0 ? 0 : current[at]) + bar.close;
            return;
        }
        current[at] = bar.close;
        if (!requests[at].other && current_request_delivery(id).eligible) selected[at] = bar.close;
    }
    void clear_security(int id) override {
        current[static_cast<std::size_t>(id)] = std::numeric_limits<double>::quiet_NaN();
    }
    void on_source_bar(const Bar& bar) override {
        auto& read = reads[bar.timestamp];
        read = current;
        for (std::size_t i = 0; i < read.size(); ++i)
            if (!requests[i].other
                && current_request_read(static_cast<int>(i)).action == source::PineRequestReadAction::Selected)
                read[i] = selected[i];
        if (trades && read[0] > 125.5) strategy_close("A");
        else if (trades && read[0] > 115.5) strategy_entry("A", true);
        if (!input) return;
        if (in_run.empty()) {
            in_run.reserve(requests.size());
            for (std::size_t i = 0; i < requests.size(); ++i) {
                const auto& request = requests[i];
                if (request.other)
                    in_run.push_back({i, make_runtime_security_cursor(
                        other_symbol, request.timeframe, request.ahead, request.gaps, request.array)});
                else if (!request.ahead || tf_to_seconds(request.timeframe) > tf_to_seconds(script_tf_))
                    in_run.push_back({i, make_runtime_security_cursor(
                        request.timeframe, request.ahead, request.gaps, request.array, request.heikinashi)});
            }
        }
        // Each one takes the bars of the run up to the chart bar's end.
        const auto end = chart_time_close();
        for (auto& request : in_run) {
            const auto& asked = requests[request.request];
            for (; request.next < input->size() && (*input)[request.next].timestamp < end; ++request.next) {
                const auto at = static_cast<std::uint64_t>(request.next);
                request.cursor.feed(
                    {(*input)[request.next], at, at + 1},
                    [&](const Bar& value, bool complete) {
                        if (!asked.array) request.value = value.close;
                        else if (complete) request.value += value.close;
                    },
                    [&] {
                        if (asked.array) request.value = 0;
                        else if (asked.gaps) request.value = std::numeric_limits<double>::quiet_NaN();
                    });
            }
            read.push_back(request.value);
        }
    }
};

bool check(const std::string& way, const std::vector<Request>& requests,
           const std::function<bool(Host&)>& play) {
    Host host(requests);
    const bool played = play(host);
    const std::size_t bars = requests.front().reads.size();
    if (!played || !host.last_error().empty() || host.reads.size() != bars) {
        std::cerr << "NOT COMPARED " << way << ": expected " << bars
                  << " chart bars without error, got " << host.reads.size() << ", error='"
                  << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    std::size_t bar = 0;
    for (const auto& entry : host.reads) {
        for (std::size_t i = 0; i < entry.second.size(); ++i) {
            const bool in_run = i >= requests.size();
            const auto& request = requests[in_run ? host.in_run[i - requests.size()].request : i];
            const double want = expected(request, bar), got = entry.second[i];
            if (got == want || (std::isnan(got) && std::isnan(want))) continue;
            std::cerr << "FAIL " << way << ", " << request.timeframe << (request.ahead ? ", lookahead" : "")
                      << (request.gaps ? ", gaps" : "") << (request.heikinashi ? ", Heikin-Ashi" : "")
                      << (request.array ? ", array" : "") << (in_run ? ", made during the run" : "")
                      << ", chart bar " << (entry.first - start) / minute << ": expected " << want
                      << ", got " << got << '\n';
            ok = false;
        }
        ++bar;
    }
    return ok;
}

// The request as it is, with gaps, and on Heikin-Ashi bars.
void add(std::vector<Request>& list, Request request) {
    list.push_back(request);
    request.gaps = true;
    list.push_back(request);
    request.gaps = false;
    request.heikinashi = true;
    list.push_back(request);
}

const char* rows_name(bool late) { return late ? ", the first two chart bars trade late" : ""; }

// The ways of a run over history that hold finer bars than the chart's. The last one
// reads `held` from a feed of 30 minutes with one of 15 minutes beside it.
bool over_history(bool late, const std::vector<Request>& requests, const std::vector<Request>& held) {
    const auto fine = bars_of(1, late), halves = bars_of(2, late), hours = bars_of(chart_rows, late);
    bool ok = check(std::string("one feed of finer bars") + rows_name(late), requests, [&](Host& host) {
        host.input = &fine;
        host.run(fine.data(), count(fine), "15", "60");
        return true;
    });
    ok &= check(std::string("a feed beside the chart's bars") + rows_name(late), requests, [&](Host& host) {
        host.input = &hours;
        if (!host.set_aux_security_feed(fine.data(), count(fine), "15")) return false;
        host.run(hours.data(), count(hours), "60", "60");
        return true;
    });
    // The same, with the orders filled on bars of 30 minutes.
    ok &= check(std::string("a feed beside the chart's bars and a finer input") + rows_name(late), requests,
                [&](Host& host) {
        host.input = &halves;
        if (!host.set_chart_bars(hours.data(), count(hours))
            || !host.set_aux_security_feed(fine.data(), count(fine), "15")) return false;
        host.run(halves.data(), count(halves), "30", "60");
        return true;
    });
    ok &= check(std::string("two feeds beside the chart's bars") + rows_name(late), held, [&](Host& host) {
        if (!host.set_aux_security_feed(halves.data(), count(halves), "30")
            || !host.set_aux_security_finer_feed(fine.data(), count(fine), "15")) return false;
        host.run(hours.data(), count(hours), "60", "60");
        return true;
    });
    return ok;
}

// The first two chart bars are known before the live run begins.
bool live(bool late, const std::vector<Request>& requests) {
    const auto fine = bars_of(1, late);
    return check(std::string("a live run") + rows_name(late), requests, [&](Host& host) {
        host.input = &fine;
        const int known = 2 * (late ? chart_rows - 1 : chart_rows);
        bool taken = host.stream_begin(fine.data(), known, "15", "60");
        for (int i = known; taken && i < count(fine); ++i)
            taken = host.stream_push_bar(fine[static_cast<std::size_t>(i)]);
        return taken;
    });
}

// A finer request reads the requested bar at the chart bar's opening with lookahead
// and the last one that closes in the chart bar without it. A chart bar is four rows long.
bool finer_requests(bool late) {
    // What the first two chart bars read with lookahead. When they trade late, no bar
    // of 15 minutes opens with them: the first one has nothing to read, the second one
    // reads the last bar before it. The longer bars are there without their first row.
    const Span quarter[] = {late ? none : Span{0, 0}, late ? Span{3, 3} : Span{4, 4}};
    const Span half[] = {{late ? 1 : 0, 1}, {late ? 5 : 4, 5}};
    const Span three[] = {{late ? 1 : 0, 2}, {3, 5}};

    std::vector<Request> held;  // by a feed of 30 minutes with one of 15 minutes beside it
    add(held, {"15", true, {quarter[0], quarter[1], {8, 8}, {12, 12}, {16, 16}, {20, 20}, {24, 24}, {28, 28}}});
    add(held, {"15", false, {{3, 3}, {7, 7}, {11, 11}, {15, 15}, {19, 19}, {23, 23}, {27, 27}, {31, 31}}});
    add(held, {"30", true, {half[0], half[1], {8, 9}, {12, 13}, {16, 17}, {20, 21}, {24, 25}, {28, 29}}});
    add(held, {"30", false, {{2, 3}, {6, 7}, {10, 11}, {14, 15}, {18, 19}, {22, 23}, {26, 27}, {30, 31}}});
    // Bars of three rows, which can go on behind the chart bar's end. With lookahead
    // the one that holds the chart bar's opening. Without it the last whole one.
    // expectation corrected: the rows up to the chart bar's end -> the last whole bar,
    // because TradingView counts a bar that crosses that end to the chart bar in which
    // it closes (recorded on the weeks of 131 months and on 7 minutes in 15).
    auto finer = held;
    add(finer, {"45", true, {three[0], three[1], {6, 8}, {12, 14}, {15, 17}, {18, 20}, {24, 26}, {27, 29}}});
    add(finer, {"45", false, {three[0], three[1], {9, 11}, {12, 14}, {15, 17}, {21, 23}, {24, 26}, {27, 29}}});

    bool ok = over_history(late, finer, held);
    const auto hours = bars_of(chart_rows, late);
    ok &= check(std::string("bars of the requested timeframes") + rows_name(late), finer, [&](Host& host) {
        for (const int width : {1, 2, 3}) {
            const auto bars = bars_of(width, late);
            if (!host.set_native_security_feed(std::to_string(15 * width), bars.data(), count(bars)))
                return false;
        }
        host.run(hours.data(), count(hours), "60", "60");
        return true;
    });
    return live(late, finer) && ok;
}

// A longer request with lookahead reads its bar to the end from the bar's first chart
// bar on. With gaps on only that chart bar has the value.
bool longer_requests(bool late) {
    const auto hours = bars_of(chart_rows, late);
    const int first = late ? 1 : 0;
    const Span two_bars{first, 7}, four_bars{first, 15}, six_rows{first, 5};

    std::vector<Request> longer;
    add(longer, {"120", true, {two_bars, two_bars, {8, 15}, {8, 15}, {16, 23}, {16, 23}, {24, 31}, {24, 31}}});
    add(longer, {"240", true, {four_bars, four_bars, four_bars, four_bars, {16, 31}, {16, 31}, {16, 31}, {16, 31}}});
    bool ok = check(std::string("the chart's bars alone") + rows_name(late), longer, [&](Host& host) {
        host.input = &hours;
        host.run(hours.data(), count(hours), "60", "60");
        return true;
    });
    // A bar of six rows can begin inside a chart bar, which finer bars alone show. With
    // lookahead the chart bar reads the one that holds its opening, without it the last whole one.
    const Request last_whole{"90", false, {none, six_rows, {6, 11}, {6, 11}, {12, 17}, {18, 23}, {18, 23}, {24, 29}}};
    add(longer, {"90", true, {six_rows, six_rows, {6, 11}, {12, 17}, {12, 17}, {18, 23}, {24, 29}, {24, 29}}});
    add(longer, last_whole);
    ok &= over_history(late, longer, longer);

    // Only the rows received so far are known in a live run: those of the first two chart
    // bars when it begins, and then those up to the end of each chart bar.
    std::vector<Request> so_far;
    add(so_far, {"120", true, {two_bars, two_bars, {8, 11}, {8, 15}, {16, 19}, {16, 23}, {24, 27}, {24, 31}}});
    add(so_far, {"240", true, {two_bars, two_bars, {first, 11}, {first, 15}, {16, 19}, {16, 23}, {16, 27}, {16, 31}}});
    add(so_far, {"90", true, {six_rows, six_rows, {6, 11}, {12, 15}, {12, 17}, {18, 23}, {24, 27}, {24, 29}}});
    add(so_far, last_whole);
    return live(late, so_far) && ok;
}

// An hour without finer bars is one bar itself, with the prices of the chart's bar. So a
// request of whole hours reads what it reads without the gap, and one of six rows takes
// the whole hour where that hour opens in it.
bool empty_hours() {
    const auto hours = bars_of(chart_rows, false), halves = bars_of(2, false);
    // The second hour ends a bar of 120 minutes. The fifth one begins a new bar of 120 and
    // of 240 minutes.
    const auto without_two = [](std::vector<Bar> bars) {
        bars.erase(std::remove_if(bars.begin(), bars.end(), [](const Bar& bar) {
            const auto hour = (bar.timestamp - start) / (60 * minute);
            return hour == 1 || hour == 4;
        }), bars.end());
        return bars;
    };
    const auto fine = without_two(bars_of(1, false)), coarse = without_two(halves);

    std::vector<Request> longer;
    add(longer, {"120", true, {{0, 7}, {0, 7}, {8, 15}, {8, 15}, {16, 23}, {16, 23}, {24, 31}, {24, 31}}});
    add(longer, {"120", false, {none, {0, 7}, {0, 7}, {8, 15}, {8, 15}, {16, 23}, {16, 23}, {24, 31}}});
    add(longer, {"240", true, {{0, 15}, {0, 15}, {0, 15}, {0, 15}, {16, 31}, {16, 31}, {16, 31}, {16, 31}}});
    add(longer, {"240", false, {none, none, none, {0, 15}, {0, 15}, {0, 15}, {0, 15}, {16, 31}}});
    // The bar of 0:00 to 1:30 takes the hour of 1:00, and that of 3:00 to 4:30 the hour of 4:00.
    add(longer, {"90", true, {{0, 7}, {0, 7}, {8, 11}, {12, 19}, {12, 19}, {20, 23}, {24, 29}, {24, 29}}});
    add(longer, {"90", false, {none, {0, 7}, {8, 11}, {8, 11}, {12, 19}, {20, 23}, {20, 23}, {24, 29}}});

    bool ok = check("a feed that lacks two hours", longer, [&](Host& host) {
        host.input = &hours;
        if (!host.set_aux_security_feed(fine.data(), count(fine), "15")) return false;
        host.run(hours.data(), count(hours), "60", "60");
        return true;
    });
    ok &= check("a feed that lacks two hours, and a finer input", longer, [&](Host& host) {
        host.input = &halves;
        if (!host.set_chart_bars(hours.data(), count(hours))
            || !host.set_aux_security_feed(fine.data(), count(fine), "15")) return false;
        host.run(halves.data(), count(halves), "30", "60");
        return true;
    });
    ok &= check("two feeds that lack two hours", longer, [&](Host& host) {
        if (!host.set_aux_security_feed(coarse.data(), count(coarse), "30")
            || !host.set_aux_security_finer_feed(fine.data(), count(fine), "15")) return false;
        host.run(hours.data(), count(hours), "60", "60");
        return true;
    });
    return ok;
}

// An array of the chart's own timeframe holds one element, the chart bar itself. The empty
// text names the same timeframe.
bool own_timeframe_arrays(bool late) {
    const auto hours = bars_of(chart_rows, late);
    std::vector<Request> arrays;
    for (const char* timeframe : {"60", ""}) {
        Request array{timeframe, false,
                      {{0, 3}, {4, 7}, {8, 11}, {12, 15}, {16, 19}, {20, 23}, {24, 27}, {28, 31}}};
        array.array = true;
        array.element = chart_rows;
        arrays.push_back(array);
    }
    bool ok = check(std::string("the chart's bars alone") + rows_name(late), arrays, [&](Host& host) {
        host.input = &hours;
        host.run(hours.data(), count(hours), "60", "60");
        return true;
    });
    ok &= over_history(late, arrays, arrays);
    return live(late, arrays) && ok;
}

// Bars of `width` minutes from `opens` on. Bar i trades as row i does. The ones that
// `missing` names never came.
std::vector<Bar> bars_without(const std::vector<int>& missing, int bars, int width, std::int64_t opens) {
    std::vector<Bar> out;
    for (int i = 0; i < bars; ++i)
        if (std::find(missing.begin(), missing.end(), i) == missing.end())
            out.push_back({price(i), price(i) + 1, price(i) - 1, price(i), 1, opens + i * width * minute});
    return out;
}

// The first `known` bars at once and the others one by one. Where bars are `missing`, the
// caller says before each one that nothing traded up to it (docs/pages/streaming.md).
bool live_from_bars(Host& host, const std::vector<Bar>& bars, int known, bool missing) {
    bool taken = host.stream_begin(bars.data(), known, "15", "60");
    for (auto i = static_cast<std::size_t>(known); taken && i < bars.size(); ++i)
        taken = (!missing || host.stream_advance_time(bars[i].timestamp)) && host.stream_push_bar(bars[i]);
    return taken;
}

// Nothing has to trade at the end of a chart bar, so its last row can be missing. With
// lookahead off a chart bar still sees the last period that has ended by its end
// (docs/pages/mtf.md): no later row is needed to end that period.
bool last_rows_missing() {
    // Each of these rows is the last one of its hour. Two of them also end a bar of 120
    // minutes, and the last one ends a bar of 240 minutes.
    const auto fine = bars_without({3, 7, 15}, rows, 15, start);
    std::vector<Bar> hours;
    for (const Bar& row : fine) {
        const auto opens = row.timestamp - row.timestamp % (60 * minute);
        if (hours.empty() || hours.back().timestamp != opens) {
            hours.push_back(row);
            hours.back().timestamp = opens;
        }
        Bar& hour = hours.back();
        hour.high = row.high;
        hour.close = row.close;
    }
    std::vector<Request> ended;
    add(ended, {"30", false, {{2, 2}, {6, 6}, {10, 11}, {14, 14}, {18, 19}, {22, 23}, {26, 27}, {30, 31}}});
    add(ended, {"120", false, {none, {0, 6}, {0, 6}, {8, 14}, {8, 14}, {16, 23}, {16, 23}, {24, 31}}});
    add(ended, {"240", false, {none, none, none, {0, 14}, {0, 14}, {0, 14}, {0, 14}, {16, 31}}});
    // A bar of three rows can go on behind the chart bar's end. Then it isn't over.
    auto requests = ended;
    add(requests, {"45", false, {{0, 2}, {4, 5}, {9, 11}, {12, 14}, {16, 17}, {21, 23}, {24, 26}, {27, 29}}});

    const std::string named = ", the last rows of three chart bars are missing";
    bool ok = check("one feed of finer bars" + named, requests, [&](Host& host) {
        host.input = &fine;
        host.run(fine.data(), count(fine), "15", "60");
        return true;
    });
    ok &= check("a feed beside the chart's bars" + named, requests, [&](Host& host) {
        host.input = &hours;
        if (!host.set_aux_security_feed(fine.data(), count(fine), "15")) return false;
        host.run(hours.data(), count(hours), "60", "60");
        return true;
    });
    // The first two hours are known before the live run begins. The clock ends an hour,
    // or the next trade does.
    for (const bool clock : {false, true})
        ok &= check((clock ? "a live run from trades and the clock" : "a live run from trades") + named, ended,
                    [&](Host& host) {
            constexpr std::size_t known = 2 * (chart_rows - 1);
            std::uint64_t number = 0;
            bool taken = host.stream_begin(fine.data(), static_cast<int>(known), "15", "60");
            for (auto i = known; taken && i < fine.size(); ++i) {
                const Bar& row = fine[i];
                auto time = row.timestamp;
                for (const double paid : {row.open, row.high, row.low, row.close}) {
                    taken = taken && host.stream_push_tick({time, ++number, paid, row.volume / 4});
                    time += minute;
                }
                const auto hour_ends = row.timestamp - row.timestamp % (60 * minute) + 60 * minute;
                const bool last = i + 1 == fine.size();
                if (taken && (last || (clock && fine[i + 1].timestamp >= hour_ends)))
                    taken = host.stream_advance_time(hour_ends);
            }
            return taken;
        });

    // From bars, the next hour's first row ends an hour without a last one. It isn't a row of
    // that hour.
    auto own_rows = ended;
    add(own_rows, {"15", false, {{2, 2}, {6, 6}, {11, 11}, {14, 14}, {19, 19}, {23, 23}, {27, 27}, {31, 31}}});
    add(own_rows, {"15", true, {{0, 0}, {4, 4}, {8, 8}, {12, 12}, {16, 16}, {20, 20}, {24, 24}, {28, 28}}});
    ok &= check("a live run from bars" + named, own_rows, [&](Host& host) {
        return live_from_bars(host, fine, 2 * (chart_rows - 1), true);
    });

    // Here the chart's own bars are handed in, and the second hour has no row at all. It is a
    // chart bar with the bar magnifier on (strategy_set_chart_bars in pineforge.h).
    const auto hole = bars_without({3, 4, 5, 6, 7}, rows, 15, start), whole = bars_of(chart_rows, false);
    const std::vector<Request> half{{"30", false,
        {{2, 2}, {2, 2}, {10, 11}, {14, 15}, {18, 19}, {22, 23}, {26, 27}, {30, 31}}}};
    ok &= check("the chart's own bars and an hour without a row", half, [&](Host& host) {
        host.input = &hole;
        if (!host.set_chart_bars(whole.data(), count(whole))) return false;
        host.run(hole.data(), count(hole), "15", "60", 1);
        return true;
    });

    // From Sunday, 20:00. The missing row is the last one of the day.
    const auto sunday = bars_without({15}, rows, 15, start + (7 * 1440 - 240) * minute);
    std::vector<Request> daily;
    add(daily, {"D", false, {none, none, none, {0, 14}, {0, 14}, {0, 14}, {0, 14}, {0, 14}}});
    ok &= check("one feed of finer bars, a day without its last row", daily, [&](Host& host) {
        host.input = &sunday;
        host.run(sunday.data(), count(sunday), "15", "60");
        return true;
    });

    // Bars of 720 minutes from Monday on: a request has no value for a week that opened before
    // the run's first day (security_range_start_ms in pineforge.h). The missing one is the last
    // of Sunday and of the week.
    const auto halves = bars_without({13}, 2 * static_cast<int>(chart_bars), 720, start);
    std::vector<Request> weekly;
    add(weekly, {"W", false, {none, none, none, none, none, none, {0, 12}, {0, 12}}});
    ok &= check("days made of finer bars, a week without its last row", weekly, [&](Host& host) {
        host.input = &halves;
        host.run(halves.data(), count(halves), "720", "D");
        return true;
    });

    // Days on a chart of weeks, from bars of 720 minutes. The first week lacks its last one.
    const auto weeks = bars_without({13}, 14 * static_cast<int>(chart_bars), 720, start);
    std::vector<Span> last_days;
    for (int week = 0; week < static_cast<int>(chart_bars); ++week)
        last_days.push_back({14 * week + 12, 14 * week + (week ? 13 : 12)});
    std::vector<Request> days;
    add(days, {"D", false, last_days});
    ok &= check("weeks made of finer bars, the first one without its last row", days, [&](Host& host) {
        host.input = &weeks;
        host.run(weeks.data(), count(weeks), "720", "W");
        return true;
    });
    return ok;
}

// A second market: 9:30 to 16:00 from Monday to Friday. The bars within a day begin anew each
// morning, and the short last one ends with the day (docs/pages/mtf.md). On Wednesday the
// market closes at 13:00, as the run's list says. A minute is counted from Monday, 0:00.
struct Period {
    int opens, ends;
};

// The bar of a timeframe that holds a minute.
Period period(const std::string& timeframe, int at) {
    const int day = at - at % 1440, week = at - at % (7 * 1440);
    const Period hours{day + 570, day + (day == 2 * 1440 ? 780 : 960)};
    if (timeframe == "W") return {week, week + 4 * 1440 + 960};
    if (timeframe == "D") return hours;
    if (timeframe == "2D") {  // Monday is the third day of its year that trades, and opens a pair
        const auto date = [](int place) { return (place / 5 * 7 + place % 5) * 1440; };
        const int pair = (week / (7 * 1440) * 5 + (day - week) / 1440) / 2 * 2;
        return {date(pair), period("D", date(pair + 1)).ends};
    }
    const int length = std::stoi(timeframe), opens = at - (at - hours.opens) % length;
    return {opens, std::min(opens + length, hours.ends)};
}

enum class Way { history, bars, trades };

const char* name_of(Way way) {
    return way == Way::history ? "one feed of finer bars"
        : way == Way::bars ? "a live run from bars" : "a live run from trades";
}

// The rows of one week there and of the Monday behind it.
struct Week {
    int width;               // of a row, in minutes
    bool whole;              // without it Tuesday and Wednesday lack their last row
    std::vector<int> opens;  // the minute at which each row opens

    Week(int row_width, bool all_rows) : width(row_width), whole(all_rows) {
        for (const int day : {0, 1, 2, 3, 4, 7}) {
            const auto hours = period("D", day * 1440);
            for (int at = hours.opens; at < hours.ends; at += width)
                if (whole || at + width < hours.ends || (day != 1 && day != 2)) opens.push_back(at);
        }
    }

    int size() const { return static_cast<int>(opens.size()); }

    int rows_before(int at) const {
        return static_cast<int>(std::lower_bound(opens.begin(), opens.end(), at) - opens.begin());
    }

    Period bar(const std::string& timeframe, int row) const {
        return period(timeframe, opens[static_cast<std::size_t>(row)]);
    }

    // The rows of the bar that holds this one.
    Span rows_with(const std::string& timeframe, int row) const {
        const int opening = bar(timeframe, row).opens;
        Span out{row, row};
        while (out.first > 0 && bar(timeframe, out.first - 1).opens == opening) --out.first;
        while (out.last + 1 < size() && bar(timeframe, out.last + 1).opens == opening) ++out.last;
        return out;
    }

    // Requests with what each chart bar reads, by the rules of that page. With lookahead it is
    // the bar that holds the chart bar's opening. A live run knows it up to the chart bar's end,
    // or as far as the `known` rows went with which the run began. Without lookahead it is the
    // last bar that is over by the chart bar's end. An array holds the chart bar's rows.
    std::vector<Request> requests(const std::string& chart, const std::vector<std::string>& timeframes,
                                  int known) const {
        std::vector<Span> bars;
        for (int row = 0; row < size(); row = bars.back().last + 1) bars.push_back(rows_with(chart, row));
        std::vector<Request> out;
        for (const auto& timeframe : timeframes)
            for (const bool ahead : {false, true}) {
                std::vector<Span> reads;
                for (const Span& own : bars) {
                    Span read = rows_with(timeframe, ahead ? own.first : own.last);
                    if (ahead) read.last = std::min(read.last, std::max(known - 1, own.last));
                    else if (bar(timeframe, read.first).ends > bar(chart, own.first).ends)
                        read = read.first > 0 ? rows_with(timeframe, read.first - 1) : none;
                    reads.push_back(read);
                }
                add(out, {timeframe, ahead, reads});
            }
        Request array{std::to_string(whole ? 15 : width), false, bars};
        array.array = true;
        array.element = whole ? 15 / width : 1;
        out.push_back(array);
        return out;
    }

    // Where a day lacks its last row, the caller says at the close that nothing more traded
    // (docs/pages/streaming.md). With trades it says so every day.
    bool play(Host& host, const std::string& chart, Way way, int known) const {
        std::vector<Bar> fine;
        for (const int at : opens) {
            const double paid = price(count(fine));
            fine.push_back({paid, paid + 1, paid - 1, paid, 1, start + at * minute});
        }
        const std::string input = std::to_string(width);
        host.set_syminfo_session("0930-1600");
        if (!host.add_session_correction(19700107, "0930-1300")) return false;
        if (way == Way::history) {
            host.input = &fine;
            host.run(fine.data(), size(), input, chart);
            host.input = nullptr;
            return true;
        }
        std::uint64_t number = 0;
        bool taken = host.stream_begin(fine.data(), known, input, chart);
        for (int i = known - 1; taken && i < size(); ++i) {
            const Bar& row = fine[static_cast<std::size_t>(i)];
            if (i >= known && way == Way::bars) taken = host.stream_push_bar(row);
            if (i >= known && way == Way::trades) {
                auto time = row.timestamp;
                for (const double paid : {row.open, row.high, row.low, row.close}) {
                    taken = taken && host.stream_push_tick({time, ++number, paid, row.volume / 4});
                    time += minute;
                }
            }
            const auto closes = start + bar("D", i).ends * minute;
            if (taken && (i + 1 == size() || fine[static_cast<std::size_t>(i) + 1].timestamp > closes)
                && (way == Way::trades || row.timestamp + width * minute < closes))
                taken = host.stream_advance_time(closes);
        }
        return taken && host.stream_end(false);
    }
};

// Charts of an hour, of four hours and of a day. The last row of a day ends none of their bars:
// a live run from bars calculates the day's last one only when the next day's first row comes.
// What it reads ends with its own rows all the same, "whichever way the finer bars come in".
bool market_with_hours() {
    const struct {
        std::string timeframe;
        std::vector<std::string> requests;
    } charts[] = {
        {"60", {"15", "30", "120", "D", "W"}},
        {"240", {"15", "60", "D", "W"}},
        {"D", {"15", "60", "W"}},
    };
    bool ok = true;
    for (const int width : {15, 5})
        for (const bool whole : {true, false}) {
            const Week week(width, whole);
            for (const auto& chart : charts) {
                const auto compare = [&](Way way, int from) {
                    const int known = week.rows_before(from);
                    const auto name = std::string(name_of(way)) + ", rows of " + std::to_string(width)
                        + " minutes from 9:30 to 16:00 on a chart of " + chart.timeframe
                        + (way == Way::history ? "" : ", live from minute " + std::to_string(from))
                        + (whole ? "" : ", two days lack their last row");
                    return check(name, week.requests(chart.timeframe, chart.requests, known), [&](Host& host) {
                        return week.play(host, chart.timeframe, way, known);
                    });
                };
                ok &= compare(Way::history, 14 * 1440);
                // The live run begins behind Monday, behind Tuesday and inside Wednesday's first bar.
                for (const int from : {1440, 2 * 1440, 2 * 1440 + 600})
                    for (const Way way : {Way::bars, Way::trades}) ok &= compare(way, from);
            }
        }
    return ok;
}

// A requested bar can go on behind Friday's close: a pair of days that opens on Friday with Monday,
// and a week with a Saturday that trades, which the hours don't tell (recorded on TradingView, see
// test_request_weekend_date.cpp). With lookahead it stays one bar, also where a live run begins
// there. So with gaps on only its first chart bar has the value.
bool bars_that_go_on() {
    const Week pairs(15, true);
    Week saturday = pairs;
    for (int at = 5 * 1440 + 570; at < 5 * 1440 + 960; at += 15)
        saturday.opens.insert(saturday.opens.begin() + saturday.rows_before(at), at);
    const struct {
        const char* timeframe;
        const Week& week;
    } asked[]{{"2D", pairs}, {"W", saturday}};
    bool ok = true;
    for (const auto& bar : asked) {
        const auto compare = [&](Way way, int from) {
            const int known = bar.week.rows_before(from);
            auto requests = bar.week.requests("60", {bar.timeframe}, known);
            requests.erase(std::remove_if(requests.begin(), requests.end(),
                                          [](const Request& request) { return !request.ahead; }), requests.end());
            return check(std::string(name_of(way)) + ", a bar that goes on behind Friday"
                             + (way == Way::history ? "" : ", live from minute " + std::to_string(from)),
                         requests, [&](Host& host) { return bar.week.play(host, "60", way, known); });
        };
        ok &= compare(Way::history, 14 * 1440);
        for (const int from : {4 * 1440, 5 * 1440})  // behind Thursday and behind Friday
            for (const Way way : {Way::bars, Way::trades}) ok &= compare(way, from);
    }
    return ok;
}

// Bought when the request is above 115.5 and sold when it is above 125.5. Monday's short chart
// bar reads 125, so the next hour sells, and the row behind it pays.
bool trades_by_a_short_bar() {
    Week week(15, true);
    week.opens.resize(34);
    const auto bought = start + week.opens[20] * minute, sold = start + week.opens[30] * minute;
    const std::vector<Request> quarter{{"15", false, {}}};
    bool ok = true;
    for (const Way way : {Way::history, Way::bars, Way::trades}) {
        Host host(quarter);
        host.trades = true;
        const bool played = week.play(host, "60", way, 2 * chart_rows) && host.last_error().empty();
        const int trades = host.trade_count();
        const Trade trade = trades > 0 ? host.get_trade(0) : Trade{};
        if (played && trades == 1 && trade.entry_time == bought && trade.entry_price == price(20)
            && trade.exit_time == sold && trade.exit_price == price(30)) continue;
        std::cerr << "FAIL " << name_of(way) << ", the day ends with a short chart bar: expected 1 trade, "
                  << "from minute " << week.opens[20] << " for " << price(20) << " to minute "
                  << week.opens[30] << " for " << price(30) << ", got " << trades << ", the first from minute "
                  << (trade.entry_time - start) / minute << " for " << trade.entry_price << " to minute "
                  << (trade.exit_time - start) / minute << " for " << trade.exit_price << ", error='"
                  << host.last_error() << "'\n";
        ok = false;
    }
    return ok;
}

// The other symbol has all of its rows. The chart bar's own times decide what it
// shows of them, also when the chart bar trades late. A live run takes no bars of
// another symbol.
bool other_symbol_requests(bool late) {
    const auto fine = bars_of(1, late), hours = bars_of(chart_rows, late);
    std::vector<Request> values;
    const auto add_other = [&](const std::string& timeframe, bool ahead, std::vector<Span> reads) {
        Request request{timeframe, ahead, std::move(reads)};
        request.other = true;
        values.push_back(request);
        request.gaps = true;
        values.push_back(request);
    };
    // With lookahead the bar that opened last by the chart bar's opening, whole.
    // Without it the bar that closed last by the chart bar's end.
    add_other("15", true, {{0, 0}, {4, 4}, {8, 8}, {12, 12}, {16, 16}, {20, 20}, {24, 24}, {28, 28}});
    add_other("15", false, {{3, 3}, {7, 7}, {11, 11}, {15, 15}, {19, 19}, {23, 23}, {27, 27}, {31, 31}});
    add_other("30", true, {{0, 1}, {4, 5}, {8, 9}, {12, 13}, {16, 17}, {20, 21}, {24, 25}, {28, 29}});
    add_other("30", false, {{2, 3}, {6, 7}, {10, 11}, {14, 15}, {18, 19}, {22, 23}, {26, 27}, {30, 31}});
    for (const bool ahead : {true, false})
        add_other("60", ahead, {{0, 3}, {4, 7}, {8, 11}, {12, 15}, {16, 19}, {20, 23}, {24, 27}, {28, 31}});
    add_other("240", true, {{0, 15}, {0, 15}, {0, 15}, {0, 15}, {16, 31}, {16, 31}, {16, 31}, {16, 31}});
    add_other("240", false, {none, none, none, {0, 15}, {0, 15}, {0, 15}, {0, 15}, {16, 31}});
    Request array{"15", false, {{0, 3}, {4, 7}, {8, 11}, {12, 15}, {16, 19}, {20, 23}, {24, 27}, {28, 31}}};
    array.other = array.array = true;
    // One of the chart's own timeframe has one element here, too.
    Request own = array;
    own.timeframe = "60";
    own.element = chart_rows;

    const auto hand_in = [](Host& host) {
        for (const int width : {1, 2, 4, 16}) {
            const auto list = bars_of(width, false, other_level);
            std::vector<std::int64_t> closes;
            for (const Bar& bar : list) closes.push_back(bar.timestamp + width * 15 * minute);
            if (!host.set_symbol_feed(other_symbol, std::to_string(15 * width), list.data(), closes.data(),
                                      count(list))) return false;
        }
        return true;
    };
    bool ok = true;
    for (const auto& list : {values, std::vector<Request>{array, own}}) {
        const std::string what = std::string(list.front().array ? "another symbol's array, " : "another symbol, ");
        ok &= check(what + "the chart's bars alone" + rows_name(late), list, [&](Host& host) {
            host.input = &hours;
            if (!hand_in(host)) return false;
            host.run(hours.data(), count(hours), "60", "60");
            return true;
        });
        ok &= check(what + "one feed of finer bars" + rows_name(late), list, [&](Host& host) {
            host.input = &fine;
            if (!hand_in(host)) return false;
            host.run(fine.data(), count(fine), "15", "60");
            return true;
        });
        ok &= check(what + "a feed beside the chart's bars" + rows_name(late), list, [&](Host& host) {
            host.input = &hours;
            if (!hand_in(host) || !host.set_aux_security_feed(fine.data(), count(fine), "15")) return false;
            host.run(hours.data(), count(hours), "60", "60");
            return true;
        });
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = finer_requests(false);
    ok &= finer_requests(true);
    ok &= longer_requests(false);
    ok &= longer_requests(true);
    ok &= empty_hours();
    ok &= own_timeframe_arrays(false);
    ok &= own_timeframe_arrays(true);
    ok &= last_rows_missing();
    ok &= market_with_hours();
    ok &= bars_that_go_on();
    ok &= trades_by_a_short_bar();
    ok &= other_symbol_requests(false);
    ok &= other_symbol_requests(true);
    return ok ? 0 : 1;
}
