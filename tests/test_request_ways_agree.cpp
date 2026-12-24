#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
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
    bool array = false;       // request.security_lower_tf: instead of one bar each chart bar
    std::vector<std::vector<int>> elements{};  // has these, by the last row of each
    bool chosen = false;      // asked by a choice on each chart bar, too
};

// The array of bars of so many rows, on a chart of an hour. It holds the ones that end in the
// chart bar, short or with a gap in them. `missing` rows never came.
Request array_of(int width, const std::vector<int>& missing = {}) {
    Request out{std::to_string(15 * width), false, {}};
    out.array = true;
    out.elements.resize(chart_bars);
    for (int opening = 0; opening + width <= rows; opening += width) {
        int last = opening + width - 1;
        const auto chart_bar = static_cast<std::size_t>(last / chart_rows);
        while (last >= opening && std::find(missing.begin(), missing.end(), last) != missing.end()) --last;
        if (last >= opening) out.elements[chart_bar].push_back(last);
    }
    return out;
}

// With gaps on only a new requested bar has a value. The prices only rise, so a
// Heikin-Ashi bar of the rows a to b closes at
// (open + high + low + close) / 4 = (a + (b + 1) + (a - 1) + b) / 4 = (a + b) / 2.
// An array counts with the sum of its elements, each with the price of its last row.
double expected(const Request& request, std::size_t bar) {
    const double level = request.other ? other_level : 0;
    if (request.array) {
        double sum = 0;
        for (const int row : request.elements[bar]) sum += level + price(row);
        return sum;
    }
    const Span span = request.reads[bar];
    if (span.first < 0 || (request.gaps && bar > 0 && request.reads[bar - 1].first == span.first))
        return std::numeric_limits<double>::quiet_NaN();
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
    // The bars the run is fed with. Where they are set, each request is made once more, during
    // the run.
    const std::vector<Bar>* input = nullptr;
    bool joins_prints = false;  // whether the run has fewer rows, since it joins each print to the row before
    // Buys when the first request is above 115.5 and sells when it is above 125.5.
    bool trades = false;
    std::vector<InRun> in_run;
    // A generated script keeps a second value of a request, and asks which one to read.
    std::vector<double> current, selected;
    std::map<std::int64_t, std::vector<double>> reads;  // by the chart bar's time
    const bool during;  // whether the script makes requests during the run
    // The opening of the last bar that each request gave, and its number in the request's own
    // history. A bar can come again with each row, but it is one bar there and keeps its number.
    struct Numbered {
        std::int64_t opening = std::numeric_limits<std::int64_t>::min(), number = -1;
        bool twice = false;
    };
    std::vector<Numbered> numbered;
    // A script can take the timeframe out of a list, in a loop or by a choice. The run keeps a request for each
    // text then, and one goes on behind the chart bars on which it wasn't asked.
    struct Kept final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double value = std::numeric_limits<double>::quiet_NaN();

        explicit Kept(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool) { value = bar.close; },
                        [&] { if (cursor.gaps_on) value = std::numeric_limits<double>::quiet_NaN(); });
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };
    struct Chosen {
        std::size_t request, bar;  // its place in the list, and the number of the chart bar
        std::int64_t opening;      // of that one
        double value;
    };
    std::vector<Chosen> chosen;

    explicit Host(const std::vector<Request>& list, bool made_during_run = true)
        : requests(list), current(list.size(), std::numeric_limits<double>::quiet_NaN()), selected(current),
          during(made_during_run), numbered(list.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        if (during) runtime_contexts().enable_history();
    }
    // A generated script that makes requests during the run has the run keep its rows for them.
    void make_requests_live(const std::vector<Bar>& bars) {
        input = &bars;
        runtime_contexts().enable_history();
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
    // A generated script puts whatever comes for an array of the chart's own symbol into it. Only
    // for another symbol it asks whether the bar is complete.
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (requests[at].array) {
            if (complete || !requests[at].other)
                current[at] = (security_lower_tf_sub_bar_index(id) == 0 ? 0 : current[at]) + bar.close;
            return;
        }
        current[at] = bar.close;
        if (requests[at].other) return;
        const auto delivery = current_request_delivery(id);
        if (delivery.eligible) selected[at] = bar.close;
        auto& last = numbered[at];
        last.twice |= last.opening == bar.timestamp && last.number != delivery.requested_slot;
        last.opening = bar.timestamp;
        last.number = delivery.requested_slot;
    }
    void clear_security(int id) override {
        const auto at = static_cast<std::size_t>(id);
        current[at] = requests[at].array ? 0 : std::numeric_limits<double>::quiet_NaN();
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
        if (!input || !during) return;
        if (in_run.empty()) {
            in_run.reserve(requests.size());
            for (std::size_t i = 0; i < requests.size(); ++i) {
                const auto& request = requests[i];
                if (request.other)
                    in_run.push_back({i, make_runtime_security_cursor(
                        other_symbol, request.timeframe, request.ahead, request.gaps, request.array)});
                else
                    in_run.push_back({i, make_runtime_security_cursor(
                        request.timeframe, request.ahead, request.gaps, request.array, request.heikinashi)});
            }
        }
        // Each one takes the bars that the run gives this chart bar, as in a generated script.
        const auto given = runtime_security_frontier();
        for (auto& request : in_run) {
            const auto& asked = requests[request.request];
            const auto take = [&](const Bar& value, bool complete) {
                if (asked.array && asked.other && !complete) return;
                const bool begins = !asked.array || request.cursor.sub_bar_index == 0;
                request.value = (begins ? 0 : request.value) + value.close;
            };
            const auto begin = [&] {
                if (asked.array) request.value = 0;
                else if (asked.gaps) request.value = std::numeric_limits<double>::quiet_NaN();
            };
            for (; request.next < std::min<std::uint64_t>(given, input->size()); ++request.next) {
                const auto at = static_cast<std::uint64_t>(request.next);
                const Bar row = joins_prints ? runtime_contexts().row(at).value() : (*input)[request.next];
                request.cursor.feed({row, at, at + 1}, take, begin);
            }
            // A chart bar can have no row. The event behind the rows tells the request of it.
            request.cursor.feed({{}, given, given, false}, take, begin);
            read.push_back(request.value);
        }
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < requests.size(); ++i) {
            const auto& request = requests[i];
            if (!request.chosen || (reads.size() + i) % 3 == 0) continue;
            const auto handle = service.get_or_create({i + 1, request.timeframe, service.active_context()}, [&] {
                return std::make_unique<Kept>(make_runtime_security_cursor(
                    request.timeframe, request.ahead, request.gaps, false, request.heikinashi));
            });
            service.advance(handle, given);
            chosen.push_back({i, reads.size() - 1, bar.timestamp,
                              dynamic_cast<Kept&>(service.published(handle)).value});
        }
    }
};

bool check(const std::string& way, const std::vector<Request>& requests,
           const std::function<bool(Host&)>& play) {
    Host host(requests);
    const bool played = play(host);
    const auto& first = requests.front();
    const std::size_t bars = first.array ? first.elements.size() : first.reads.size();
    if (!played || !host.last_error().empty() || host.reads.size() != bars) {
        std::cerr << "NOT COMPARED " << way << ": expected " << bars
                  << " chart bars without error, got " << host.reads.size() << ", error='"
                  << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto compare = [&](const Request& request, std::size_t bar, std::int64_t opening, double got,
                             const char* made) {
        const double want = expected(request, bar);
        if (got == want || (std::isnan(got) && std::isnan(want))) return;
        std::cerr << "FAIL " << way << ", " << request.timeframe << (request.ahead ? ", lookahead" : "")
                  << (request.gaps ? ", gaps" : "") << (request.heikinashi ? ", Heikin-Ashi" : "")
                  << (request.array ? ", array" : "") << made
                  << ", chart bar " << (opening - start) / minute << ": expected " << want
                  << ", got " << got << '\n';
        ok = false;
    };
    std::size_t bar = 0;
    for (const auto& entry : host.reads) {
        for (std::size_t i = 0; i < entry.second.size(); ++i) {
            const bool in_run = i >= requests.size();
            compare(requests[in_run ? host.in_run[i - requests.size()].request : i], bar, entry.first,
                    entry.second[i], in_run ? ", made during the run" : "");
        }
        ++bar;
    }
    for (const auto& one : host.chosen)
        compare(requests[one.request], one.bar, one.opening, one.value, ", by a choice on each chart bar");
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
    // It is the same where only the chart bar knows the timeframe (recorded with a list, a loop and a choice).
    for (auto& request : finer) request.chosen = true;

    bool ok = over_history(late, finer, held);
    const auto hours = bars_of(chart_rows, late);
    ok &= check(std::string("bars of the requested timeframes") + rows_name(late), finer, [&](Host& host) {
        for (const int width : {1, 2, 3}) {
            const auto bars = bars_of(width, late);
            if (!host.set_native_security_feed(std::to_string(15 * width), bars.data(), count(bars)))
                return false;
        }
        host.input = &hours;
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

    std::vector<Request> whole_hours;
    add(whole_hours, {"120", true, {{0, 7}, {0, 7}, {8, 15}, {8, 15}, {16, 23}, {16, 23}, {24, 31}, {24, 31}}});
    add(whole_hours, {"120", false, {none, {0, 7}, {0, 7}, {8, 15}, {8, 15}, {16, 23}, {16, 23}, {24, 31}}});
    add(whole_hours, {"240", true, {{0, 15}, {0, 15}, {0, 15}, {0, 15}, {16, 31}, {16, 31}, {16, 31}, {16, 31}}});
    add(whole_hours, {"240", false, {none, none, none, {0, 15}, {0, 15}, {0, 15}, {0, 15}, {16, 31}}});
    auto longer = whole_hours;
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
    // Here the chart's own bars are handed in, and the run's input lacks the two hours. They are
    // chart bars with the bar magnifier on (strategy_set_chart_bars in pineforge.h).
    ok &= check("the chart's own bars and a finer input that lacks two hours", longer, [&](Host& host) {
        host.input = &fine;
        if (!host.set_chart_bars(hours.data(), count(hours))) return false;
        host.run(fine.data(), count(fine), "15", "60", 1);
        return true;
    });
    // Of 15 minutes the run has only the exchange's own bars, and those have every hour.
    const auto quarters = bars_of(1, false);
    std::vector<Request> finer;
    add(finer, {"15", true, {{0, 0}, {4, 4}, {8, 8}, {12, 12}, {16, 16}, {20, 20}, {24, 24}, {28, 28}}});
    add(finer, {"15", false, {{3, 3}, {7, 7}, {11, 11}, {15, 15}, {19, 19}, {23, 23}, {27, 27}, {31, 31}}});
    ok &= check("bars of the requested timeframe, and an input that lacks two hours", finer, [&](Host& host) {
        host.input = &coarse;
        if (!host.set_chart_bars(hours.data(), count(hours))
            || !host.set_native_security_feed("15", quarters.data(), count(quarters))) return false;
        host.run(coarse.data(), count(coarse), "30", "60", 1);
        return true;
    });
    // The chart's bars have the prices, and the input only the way inside them. So a request that
    // whole hours fill doesn't hear that each row trades a quarter higher here.
    const auto higher = without_two(bars_of(1, false, 0.25));
    for (const int magnifier : {0, 1}) {
        // Without the magnifier an hour without a row is no chart bar, so there every hour has rows.
        const auto rows_given = magnifier ? higher : bars_of(1, false, 0.25);
        ok &= check(std::string("the chart's own bars and a finer input at other prices")
                        + (magnifier ? ", with the bar magnifier" : ""), whole_hours, [&](Host& host) {
            host.input = &rows_given;
            if (!host.set_chart_bars(hours.data(), count(hours))) return false;
            host.run(rows_given.data(), count(rows_given), "15", "60", magnifier);
            return true;
        });
    }
    return ok;
}

// The finer bars can begin later than the chart's. A day before them is one bar itself, too.
// So a week and a month read what they read on the chart's bars alone.
bool days_before_the_feed() {
    constexpr std::int64_t day = 1440 * minute, june = 151 * day;  // Monday, 1 June 1970
    bool ok = true;
    for (const bool week : {true, false}) {
        // Seven weeks, or June and July. The finer bars begin on the 39th day, inside a week
        // and a month.
        const int days = week ? 49 : 61;
        std::vector<Bar> chart, fine;
        for (int i = 0; i < days; ++i) {
            chart.push_back({price(i), price(i) + 1, price(i) - 1, price(i), 1, june + i * day});
            for (int part = 0; i >= 38 && part < 4; ++part) {
                fine.push_back(chart.back());
                fine.back().timestamp += part * day / 4;
            }
        }
        // Lookahead reads the period that runs, to its end. Without it the last one that is over.
        std::vector<Span> running, over;
        for (int i = 0; i < days; ++i) {
            const Span period = week ? Span{i - i % 7, i - i % 7 + 6} : i < 30 ? Span{0, 29} : Span{30, 60};
            running.push_back(period);
            Span last = none;
            if (period.last == i) last = period;
            else if (i > 0) last = over.back();
            over.push_back(last);
        }
        std::vector<Request> requests;
        add(requests, {week ? "W" : "M", true, running});
        add(requests, {week ? "W" : "M", false, over});
        ok &= check("the chart's days alone", requests, [&](Host& host) {
            host.run(chart.data(), count(chart), "1D", "1D");
            return true;
        });
        ok &= check("finer bars that begin later than the chart's days", requests, [&](Host& host) {
            if (!host.set_aux_security_feed(fine.data(), count(fine), "360")) return false;
            host.run(chart.data(), count(chart), "1D", "1D");
            return true;
        });
        ok &= check("the chart's own days and a finer input that begins later", requests, [&](Host& host) {
            host.input = &fine;
            if (!host.set_chart_bars(chart.data(), count(chart))) return false;
            host.run(fine.data(), count(fine), "360", "1D", 1);
            return true;
        });
    }
    return ok;
}

// An array of the chart's own timeframe holds one element, the chart bar itself. The empty
// text names the same timeframe.
bool own_timeframe_arrays(bool late) {
    const auto hours = bars_of(chart_rows, late);
    std::vector<Request> arrays{array_of(chart_rows), array_of(chart_rows)};
    arrays.back().timeframe.clear();
    bool ok = check(std::string("the chart's bars alone") + rows_name(late), arrays, [&](Host& host) {
        host.input = &hours;
        host.run(hours.data(), count(hours), "60", "60");
        return true;
    });
    ok &= over_history(late, arrays, arrays);
    return live(late, arrays) && ok;
}

// An array of a finer timeframe holds the bars that end in the chart bar, however many rows
// each of them has.
bool finer_arrays(bool late) {
    const std::vector<int> missing = late ? std::vector<int>{0, chart_rows} : std::vector<int>{};
    const std::vector<Request> held{array_of(1, missing), array_of(2, missing)};
    auto arrays = held;
    arrays.push_back(array_of(3, missing));
    const bool ok = over_history(late, arrays, held);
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

// These rows in bars of `width` minutes, counted from `start` on.
std::vector<Bar> joined(const std::vector<Bar>& list, int width) {
    std::vector<Bar> out;
    for (const Bar& row : list) {
        const auto opens = row.timestamp - (row.timestamp - start) % (width * minute);
        if (out.empty() || out.back().timestamp != opens) {
            out.push_back(row);
            out.back().timestamp = opens;
        }
        out.back().high = row.high;
        out.back().close = row.close;
    }
    return out;
}

// A chart that the run makes from rows, both in minutes. Its bars are counted from `start` on.
struct Joined {
    const char *rows, *chart;
    int width;  // of a chart bar
};
constexpr Joined hours_of_quarters{"15", "60", 60}, days_of_halves{"720", "D", 1440},
    weeks_of_halves{"720", "W", 7 * 1440};

// The first `known` rows at once and the others one by one. The caller says before each one
// that nothing traded up to it (docs/pages/streaming.md).
bool live_from_bars(Host& host, const Joined& form, const std::vector<Bar>& bars, std::size_t known) {
    bool taken = host.stream_begin(bars.data(), static_cast<int>(known), form.rows, form.chart);
    for (auto i = known; taken && i < bars.size(); ++i)
        taken = host.stream_advance_time(bars[i].timestamp) && host.stream_push_bar(bars[i]);
    return taken;
}

// The same with four trades for each row. The clock ends a chart bar, or the next trade does.
bool live_from_trades(Host& host, const Joined& form, const std::vector<Bar>& bars, std::size_t known,
                      bool clock) {
    std::uint64_t number = 0;
    bool taken = host.stream_begin(bars.data(), static_cast<int>(known), form.rows, form.chart);
    for (auto i = known; taken && i < bars.size(); ++i) {
        const Bar& row = bars[i];
        auto time = row.timestamp;
        for (const double paid : {row.open, row.high, row.low, row.close}) {
            taken = taken && host.stream_push_tick({time, ++number, paid, row.volume / 4});
            time += minute;
        }
        const auto width = form.width * minute;
        const auto ends = row.timestamp - (row.timestamp - start) % width + width;
        if (taken && (i + 1 == bars.size() || (clock && bars[i + 1].timestamp >= ends)))
            taken = host.stream_advance_time(ends);
    }
    return taken;
}

// Both ways, with the requests made during the run as well.
bool live_ways(const std::string& name, const Joined& form, const std::vector<Bar>& bars, std::size_t known,
               const std::vector<Request>& from_bars, const std::vector<Request>& from_trades) {
    bool ok = check("a live run from bars" + name, from_bars, [&](Host& host) {
        host.make_requests_live(bars);
        return live_from_bars(host, form, bars, known);
    });
    for (const bool clock : {false, true})
        ok &= check((clock ? "a live run from trades and the clock" : "a live run from trades") + name,
                    from_trades, [&](Host& host) {
            host.make_requests_live(bars);
            return live_from_trades(host, form, bars, known, clock);
        });
    return ok;
}

// Nothing has to trade at the end of a chart bar, so its last row can be missing. With
// lookahead off a chart bar still sees the last period that has ended by its end
// (docs/pages/mtf.md): no later row is needed to end that period.
bool last_rows_missing() {
    // Each of these rows is the last one of its hour. Two of them also end a bar of 120
    // minutes, and the last one ends a bar of 240 minutes. The second one lies inside a bar of 45
    // minutes, which ends in the next hour.
    const std::vector<int> missing{3, 7, 15};
    const auto fine = bars_without(missing, rows, 15, start), hours = joined(fine, 60);
    std::vector<Request> ended;
    add(ended, {"30", false, {{2, 2}, {6, 6}, {10, 11}, {14, 14}, {18, 19}, {22, 23}, {26, 27}, {30, 31}}});
    add(ended, {"120", false, {none, {0, 6}, {0, 6}, {8, 14}, {8, 14}, {16, 23}, {16, 23}, {24, 31}}});
    add(ended, {"240", false, {none, none, none, {0, 14}, {0, 14}, {0, 14}, {0, 14}, {16, 31}}});
    for (const int width : {2, 3}) ended.push_back(array_of(width, missing));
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
    // The first two hours are known before the live run begins. From bars, the next hour's
    // first row ends an hour without a last one. It isn't a row of that hour.
    auto own_rows = ended;
    add(own_rows, {"15", false, {{2, 2}, {6, 6}, {11, 11}, {14, 14}, {19, 19}, {23, 23}, {27, 27}, {31, 31}}});
    add(own_rows, {"15", true, {{0, 0}, {4, 4}, {8, 8}, {12, 12}, {16, 16}, {20, 20}, {24, 24}, {28, 28}}});
    ok &= live_ways(named, hours_of_quarters, fine, 2 * (chart_rows - 1), own_rows, ended);

    // Here the chart's own bars are handed in, and the second hour has no row at all. It is a
    // chart bar with the bar magnifier on (strategy_set_chart_bars in pineforge.h).
    const auto hole = bars_without({3, 4, 5, 6, 7}, rows, 15, start), whole = bars_of(chart_rows, false);
    // It is a bar of its own timeframe as well, and no half hour ends in it.
    std::vector<Request> without_rows{array_of(chart_rows)};
    add(without_rows, {"60", false, {{0, 3}, {4, 7}, {8, 11}, {12, 15}, {16, 19}, {20, 23}, {24, 27}, {28, 31}}});
    add(without_rows, {"30", false, {{2, 2}, {2, 2}, {10, 11}, {14, 15}, {18, 19}, {22, 23}, {26, 27}, {30, 31}}});
    ok &= check("the chart's own bars and an hour without a row", without_rows, [&](Host& host) {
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
    ok &= live_ways(", a day without its last row", hours_of_quarters, sunday, 2 * chart_rows, daily, daily);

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
    ok &= live_ways(", a week without its last row", days_of_halves, halves, 4, weekly, weekly);

    // Days on a chart of weeks, from bars of 720 minutes. The first week lacks its last one.
    const auto weeks = bars_without({13}, 14 * static_cast<int>(chart_bars), 720, start);
    std::vector<Span> last_days;
    Request each_day{"D", false, {}};
    each_day.array = true;
    for (int week = 0; week < static_cast<int>(chart_bars); ++week) {
        last_days.push_back({14 * week + 12, 14 * week + (week ? 13 : 12)});
        each_day.elements.emplace_back();
        for (int row = 14 * week + 1; row <= 14 * week + 11; row += 2) each_day.elements.back().push_back(row);
        each_day.elements.back().push_back(last_days.back().last);
    }
    std::vector<Request> days;
    add(days, {"D", false, last_days});
    days.push_back(each_day);
    ok &= check("weeks made of finer bars, the first one without its last row", days, [&](Host& host) {
        host.input = &weeks;
        host.run(weeks.data(), count(weeks), "720", "W");
        return true;
    });
    const auto own_weeks = joined(weeks, 7 * 1440);
    ok &= check("a feed beside the chart's weeks, the first one without its last row", days, [&](Host& host) {
        host.input = &own_weeks;
        if (!host.set_aux_security_feed(weeks.data(), count(weeks), "720")) return false;
        host.run(own_weeks.data(), count(own_weeks), "W", "W");
        return true;
    });
    // The same chart with every row, and the data end on a Wednesday at noon. The last week's array has
    // the days that have begun, the Wednesday with the one row that it has.
    const auto until_noon = bars_without({}, 14 * (static_cast<int>(chart_bars) - 1) + 5, 720, start);
    const auto weeks_until_noon = joined(until_noon, 7 * 1440);
    std::vector<Request> days_so_far{each_day};
    days_so_far.front().elements.front().back() = 13;
    days_so_far.front().elements.back() = {99, 101, 102};
    ok &= check("a feed beside the chart's weeks that ends inside the last one", days_so_far, [&](Host& host) {
        host.input = &weeks_until_noon;
        if (!host.set_aux_security_feed(until_noon.data(), count(until_noon), "720")) return false;
        host.run(weeks_until_noon.data(), count(weeks_until_noon), "W", "W");
        return true;
    });
    ok &= live_ways(", a chart of weeks, the first one without its last row", weeks_of_halves, weeks, 4,
                    days, days);

    // The fourth and the last week lack their last row. Each of them ends a longer request, also where
    // the data end with it. A day inside the chart bar is over once a later row shows it, so the last
    // week still shows Saturday.
    const auto holed = bars_without({55, 111}, 14 * static_cast<int>(chart_bars), 720, start);
    const auto holed_weeks = joined(holed, 7 * 1440);
    std::vector<Request> beside_weeks;
    add(beside_weeks,
        {"2W", false, {none, {0, 27}, {0, 27}, {28, 54}, {28, 54}, {56, 83}, {56, 83}, {84, 110}}});
    add(beside_weeks,
        {"4W", false, {none, none, none, {0, 54}, {0, 54}, {0, 54}, {0, 54}, {56, 110}}});
    add(beside_weeks,
        {"D", false, {{12, 13}, {26, 27}, {40, 41}, {54, 54}, {68, 69}, {82, 83}, {96, 97}, {108, 109}}});
    ok &= check("a feed beside the chart's weeks, the last one without its last row", beside_weeks, [&](Host& host) {
        host.set_syminfo_type("crypto");
        host.input = &holed_weeks;
        if (!host.set_aux_security_feed(holed.data(), count(holed), "720")) return false;
        host.run(holed_weeks.data(), count(holed_weeks), "W", "W");
        return true;
    });
    return ok;
}

// A chart of quarters that runs on its own bars. A request for months finds only the exchange's own
// ones there.
bool months_of_quarters() {
    std::vector<Bar> months, quarters;
    for (int month = 0; month < 12; ++month) {
        const std::int64_t opens = native_calendar::native_civil_days(1973, month + 1, 1) * 1440 * minute;
        months.push_back({price(month), price(month) + 1, price(month) - 1, price(month), 1, opens});
        if (month % 3 == 0) quarters.push_back(months.back());
        quarters.back().high = months.back().high;
        quarters.back().close = months.back().close;
    }
    std::vector<Request> requests;
    add(requests, {"M", true, {{0, 0}, {3, 3}, {6, 6}, {9, 9}}});
    add(requests, {"M", false, {{2, 2}, {5, 5}, {8, 8}, {11, 11}}});
    return check("the exchange's months beside a chart of quarters", requests, [&](Host& host) {
        host.input = &quarters;
        if (!host.set_native_security_feed("M", months.data(), count(months))) return false;
        host.run(quarters.data(), count(quarters), "3M", "3M");
        return true;
    });
}

// Chart bars of several days. A month can open inside a week, a week inside five days, and on a
// chart of quarters every second pair of months goes on into the next chart bar. With lookahead
// a chart bar reads the requested bar that holds its first day, live as over history. A live run
// knows that bar as far as its days have come (docs/pages/mtf.md).
bool periods_inside_a_chart_bar() {
    // A row for each day from Monday, 1 January 1973 on. That year counts its weeks from there.
    constexpr auto new_year = native_calendar::native_civil_days(1973, 1, 1);
    const auto month_opens = [&](int month) {
        return static_cast<int>(native_calendar::native_civil_days(1973, month + 1, 1) - new_year);
    };
    // The days of the bar of a timeframe that holds this one.
    const auto days_with = [&](const std::string& timeframe, int day) -> Span {
        const int units = std::max(1, std::atoi(timeframe.c_str()));
        if (timeframe.back() == 'M') {
            int month = 0;
            while (month_opens(month + units) <= day) month += units;
            return {month_opens(month), month_opens(month + units) - 1};
        }
        const int length = units * (timeframe.back() == 'W' ? 7 : 1), first = day - day % length;
        return {first, first + length - 1};
    };
    const struct {
        const char* chart;
        int days;  // of whole chart bars
        std::vector<std::string> requests;
        int begins = 0;  // the first day with a row
    } charts[]{
        {"W", 182, {"M", "3M", "2W"}},
        {"5D", 185, {"W", "M", "8D"}},
        {"2M", 181, {"3M"}},
        {"3M", 181, {"2M"}},
        // From the 8th on. What began before the data is left out, so the run's first month and its
        // first quarter open inside a week, too.
        {"W", 182, {"M", "3M", "2W"}, 7},
    };
    bool ok = true;
    for (const auto& row : charts) {
        const auto days = bars_without({}, row.days - row.begins, 1440, (new_year + row.begins) * 1440 * minute);
        const auto compare = [&](const std::string& way, int known, const std::function<bool(Host&)>& play) {
            std::vector<Request> requests;
            for (const auto& timeframe : row.requests) {
                std::vector<Span> reads;
                for (int day = row.begins; day < row.days; day = days_with(row.chart, day).last + 1) {
                    const Span read = days_with(timeframe, day);
                    const int last = std::min(read.last, std::max(known - 1, days_with(row.chart, day).last));
                    reads.push_back(read.first < row.begins ? none : Span{read.first - row.begins, last - row.begins});
                }
                add(requests, {timeframe, true, reads});
            }
            return check(way + ", days on a chart of " + row.chart
                             + (row.begins ? " from day " + std::to_string(row.begins) + " on" : ""), requests, play);
        };
        ok &= compare("one feed of finer bars", row.days, [&](Host& host) {
            host.input = &days;
            host.run(days.data(), count(days), "1D", row.chart);
            return true;
        });
        // The chart's own bars, with the days in a second feed beside them.
        std::vector<Bar> bars;
        for (int day = row.begins, last = 0; day < row.days; day = last + 1) {
            last = days_with(row.chart, day).last;
            bars.push_back(days[static_cast<std::size_t>(day - row.begins)]);
            for (int at = day; at <= last; ++at) {
                const Bar& one = days[static_cast<std::size_t>(at - row.begins)];
                bars.back().high = std::max(bars.back().high, one.high);
                bars.back().low = std::min(bars.back().low, one.low);
                bars.back().close = one.close;
            }
        }
        ok &= compare("a feed beside the chart's bars", row.days, [&](Host& host) {
            host.input = &bars;
            if (!host.set_aux_security_feed(days.data(), count(days), "1D")) return false;
            host.run(bars.data(), count(bars), row.chart, row.chart);
            return true;
        });
        // The live run begins in the third week, behind January, on 3 February and on 6 April.
        for (const int known : {14, 31, 33, 95}) {
            const auto name = ", live from day " + std::to_string(known);
            const int held = known - row.begins;  // the rows before that day
            ok &= compare("a live run from bars" + name, known, [&](Host& host) {
                host.input = &days;
                bool taken = host.stream_begin(days.data(), held, "1D", row.chart);
                for (int i = held; taken && i < count(days); ++i)
                    taken = host.stream_push_bar(days[static_cast<std::size_t>(i)]);
                return taken;
            });
            ok &= compare("a live run from trades" + name, known, [&](Host& host) {
                std::uint64_t number = 0;
                bool taken = host.stream_begin(days.data(), held, "1D", row.chart);
                for (int i = held; taken && i < count(days); ++i) {
                    const Bar& day = days[static_cast<std::size_t>(i)];
                    auto time = day.timestamp;
                    for (const double paid : {day.open, day.high, day.low, day.close}) {
                        taken = taken && host.stream_push_tick({time, ++number, paid, day.volume / 4});
                        time += minute;
                    }
                }
                return taken && host.stream_advance_time(days.back().timestamp + 1440 * minute);
            });
        }
    }
    return ok;
}

// A second market: 9:30 to 16:00 from Monday to Friday. The bars within a day begin anew each
// morning, and the short last one ends with the day (docs/pages/mtf.md). On Wednesday the
// market closes at 13:00, as the run's list says. A minute is counted from Monday, 0:00.
struct Period {
    int opens, ends;
};

// The bar of a timeframe that holds a minute. The short day is counted from Monday, and so is one
// that opens at 10:00. A bar that opens behind the short day's close ends by the usual hours. One
// that opens at the close itself holds only the closing print and ends there.
Period period(const std::string& timeframe, int at, int short_day = 2, int late_day = -1) {
    const int day = at - at % 1440, week = at - at % (7 * 1440);
    const auto closes = [&](int date) { return date + (date == short_day * 1440 ? 780 : 960); };
    const Period hours{day + (day == late_day * 1440 ? 600 : 570), closes(day)};
    if (timeframe == "W") return {week, closes(week + 4 * 1440)};
    if (timeframe == "D") return hours;
    if (timeframe == "2D") {  // Monday is the third day of its year that trades, and opens a pair
        const auto date = [](int place) { return (place / 5 * 7 + place % 5) * 1440; };
        const int pair = (week / (7 * 1440) * 5 + (day - week) / 1440) / 2 * 2;
        return {date(pair), closes(date(pair + 1))};
    }
    const int length = std::stoi(timeframe), opens = at - (at - hours.opens) % length;
    return {opens, std::min(opens + length, opens <= hours.ends ? hours.ends : day + 960)};
}

enum class Way { history, beside, bars, trades };

const char* name_of(Way way) {
    return way == Way::history ? "one feed of finer bars" : way == Way::beside ? "a feed beside the chart's bars"
        : way == Way::bars ? "a live run from bars" : "a live run from trades";
}

// The rows of one week there and of the Monday behind it.
struct Week {
    int width;               // of a row, in minutes
    bool whole;              // without it Tuesday and Wednesday lack their last row
    std::vector<int> prints; // the days with a closing print: one more row, at the close itself
    int short_day, late_day; // each Wednesday, or none
    std::vector<int> opens;  // the minute at which each row opens
    bool told = true;        // whether the run's list names the short day
    bool all_days = false;   // whether that list has all trading days, and not only the one that differs
    bool own_hours = true;   // whether the day that differs has hours of its own
    // The chart's timeframe, where the run joins its bars and the list of all days alone tells of the
    // late one. Then it counts them from 9:30 on every day (docs/pages/timeframes.md).
    std::string usual_chart{};
    // Whether the hours go on for a minute behind each close, as 0930-1600E0930-1601 do. A closing print
    // lies in that minute, and "the minute belongs to the bar before it" (docs/pages/mtf.md).
    bool goes_on = false;
    bool announced = true;   // whether the feed has said that it sends closing prints

    Week(int row_width, bool all_rows, std::vector<int> print_days = {}, int short_date = 2, int late_date = -1)
        : width(row_width), whole(all_rows), prints(std::move(print_days)), short_day(short_date),
          late_day(late_date) {
        for (const int day : {0, 1, 2, 3, 4, 7}) {
            const auto hours = period("D", day * 1440, short_day, late_day);
            for (int at = hours.opens; at < hours.ends; at += width)
                if (whole || at + width < hours.ends || (day != 1 && day != 2)) opens.push_back(at);
            if (std::count(prints.begin(), prints.end(), day)) opens.push_back(hours.ends);
        }
    }

    int size() const { return static_cast<int>(opens.size()); }

    int rows_before(int at) const {
        return static_cast<int>(std::lower_bound(opens.begin(), opens.end(), at) - opens.begin());
    }

    Period bar(const std::string& timeframe, int row) const {
        const int at = opens[static_cast<std::size_t>(row)];
        const bool behind = goes_on && at == period("D", at, short_day, late_day).ends;
        return period(timeframe, behind ? at - 1 : at, short_day, timeframe == usual_chart ? -1 : late_day);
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
    // last bar that is over by the chart bar's end. An array holds every bar that ends in it and
    // opens before the day's close, with all of its rows.
    // expectation corrected: a closing print was an element of its own in an array of 15 minutes
    // -> it is none, because of a recording: an hourly array on the daily chart of a share that
    // closed at 13:00 has the hour from 12:30 on with the prices up to 13:30, and none behind it.
    std::vector<Request> requests(const std::string& chart, const std::vector<std::string>& timeframes,
                                  const std::vector<std::string>& arrays, int known) const {
        std::vector<Span> bars;
        for (int row = 0; row < size(); row = bars.back().last + 1) bars.push_back(rows_with(chart, row));
        std::vector<Request> out;
        for (const auto& timeframe : timeframes)
            for (const bool ahead : {false, true}) {
                std::vector<Span> reads;
                for (const Span& own : bars) {
                    Span read = rows_with(timeframe, ahead ? own.first : own.last);
                    // A chart bar can open ahead of its day and then begins with that one. What holds its
                    // opening can be over before its first row: then it is the requested bar before.
                    const int day = period("D", opens[static_cast<std::size_t>(own.first)], short_day, late_day).opens;
                    if (ahead && bar(timeframe, own.first).opens > std::max(bar(chart, own.first).opens, day))
                        read = own.first > 0 ? rows_with(timeframe, own.first - 1) : none;
                    if (ahead) read.last = std::min(read.last, std::max(known - 1, own.last));
                    else if (bar(timeframe, read.first).ends > bar(chart, own.first).ends)
                        read = read.first > 0 ? rows_with(timeframe, read.first - 1) : none;
                    reads.push_back(read);
                }
                add(out, {timeframe, ahead, reads});
            }
        for (const auto& timeframe : arrays) {
            Request array{timeframe, false, {}};
            array.array = true;
            array.elements.resize(bars.size());
            std::size_t at = 0;
            for (int row = 0; row < size(); row = rows_with(timeframe, row).last + 1) {
                if (bar(timeframe, row).opens >= bar("D", row).ends) continue;
                while (bar(chart, bars[at].first).ends < bar(timeframe, row).ends) ++at;
                array.elements[at].push_back(rows_with(timeframe, row).last);
            }
            out.push_back(array);
        }
        return out;
    }

    // Where a day lacks its last row, the caller says at the close that nothing more traded
    // (docs/pages/streaming.md). With trades it says so every day. A feed that sends closing prints
    // announces them. Where the hours go on for a minute, a live run takes a print as a trade of the
    // day's last bar, or with that bar: no other bar can open in that minute.
    bool play(Host& host, const std::string& chart, Way way, int known) const {
        std::vector<Bar> fine;
        for (const int at : opens) {
            const double paid = price(count(fine));
            fine.push_back({paid, paid + 1, paid - 1, paid, 1, start + at * minute});
        }
        const std::string input = std::to_string(width);
        host.set_syminfo_session(goes_on ? "0930-1600E0930-1601" : "0930-1600");
        if (short_day >= 0 && told && own_hours
            && !host.add_session_correction(19700107, goes_on ? "0930-1300E0930-1301" : "0930-1300")) return false;
        // Without a list "the type of the symbol says whether an early end completes a requested bar"
        // (docs/pages/timeframes.md). It does for a share, and not for crypto, the type of a run that
        // names none.
        if (!told) host.set_syminfo_type("stock");
        if (late_day >= 0 && own_hours && !host.add_session_correction(19700107, "1000-1600")) return false;
        if (all_days) {
            SessionDates days;
            for (const int day : {0, 1, 2, 3, 4, 7}) {
                const auto hours = period("D", day * 1440, short_day, late_day);
                days.emplace_back(start + hours.opens * minute, start + hours.ends * minute);
            }
            if (!host.set_symbol_calendar(days)) return false;
        }
        if (!prints.empty() && announced) host.set_syminfo_metadata("closing_prints", 1);
        host.input = &fine;
        host.joins_prints = goes_on;
        if (way == Way::history) {
            host.run(fine.data(), size(), input, chart);
            host.input = nullptr;
            return true;
        }
        if (way == Way::beside) {
            std::vector<Bar> own;  // the chart's, each stamped with its opening
            for (int row = 0; row < size(); row = rows_with(chart, row).last + 1) {
                const double first = price(row), last = price(rows_with(chart, row).last);
                own.push_back({first, last + 1, first - 1, last, last - first + 1,
                               start + bar(chart, row).opens * minute});
            }
            if (!host.set_aux_security_feed(fine.data(), size(), input)) return false;
            host.input = &own;
            host.run(own.data(), count(own), chart, chart);
            host.input = nullptr;
            return true;
        }
        std::uint64_t number = 0;
        bool taken = host.stream_begin(fine.data(), known, input, chart);
        for (int i = known - 1; taken && i < size(); ++i) {
            Bar row = fine[static_cast<std::size_t>(i)];
            if (goes_on && i >= known && way == Way::bars) {
                const auto opening = bar(input, i).opens;
                row.timestamp = start + opening * minute;
                if (i + 1 < size() && bar(input, i + 1).opens == opening) {
                    const Bar& print = fine[static_cast<std::size_t>(++i)];
                    row = {row.open, print.high, row.low, print.close, row.volume + print.volume, row.timestamp};
                }
            }
            if (i >= known && way == Way::bars) {
                // Ahead of a row behind missing ones the caller says that nothing traded there. So it does
                // behind a short day that the list of all days alone tells of (docs/pages/timeframes.md).
                const int at = opens[static_cast<std::size_t>(i)];
                const int before = i > 0 ? opens[static_cast<std::size_t>(i) - 1] : -1;
                const bool missing = at != period("D", at, short_day, own_hours ? late_day : -1).opens
                    ? before < 0 || at != before + width
                    : !own_hours && short_day >= 0 && before / 1440 == short_day;
                if (missing) taken = host.stream_advance_time(row.timestamp);
                taken = taken && host.stream_push_bar(row);
            }
            if (i >= known && way == Way::trades) {
                auto time = row.timestamp;
                for (const double paid : {row.open, row.high, row.low, row.close}) {
                    taken = taken && host.stream_push_tick({time, ++number, paid, row.volume / 4});
                    time += goes_on ? minute / 6 : minute;  // a print has one minute for its trades there
                }
            }
            const auto close = start + bar("D", i).ends * minute, row_ends = row.timestamp + width * minute;
            const auto closes = std::max(close, row_ends) + (goes_on ? minute : 0);
            if (taken && (i + 1 == size() || fine[static_cast<std::size_t>(i) + 1].timestamp > closes)
                && (way == Way::trades || row_ends < close))
                taken = host.stream_advance_time(closes);
        }
        taken = taken && host.stream_end(false);
        host.input = nullptr;
        return taken;
    }
};

// Charts of an hour, of four hours and of a day. The close cuts the last bar of a day short on
// each of them: a live run calculates it because its trading is over, not at its full length.
// What it reads ends with its own rows all the same, "whichever way the finer bars come in".
// The last bar of a day also holds a closing print, "as in a run over all bars at once", and so does
// a requested bar that ends with it (docs/pages/streaming.md). On Thursday and on the last Monday
// none comes, although the feed has announced them.
//
// Where the hours go on for a minute behind the close, the print lies in that minute and belongs to the
// last bar of every timeframe, "0845-1345E0845-1346, the minute belongs to the bar before it"
// (docs/pages/mtf.md), also of one that is as long as the rows. Recorded on TradingView for a future with
// those hours: on 66 of 66 days the last of 15 elements of a minute closes where the chart bar of 13:30
// closes, and together they have its volume. On a day that lacks its last row that bar has the print alone.
bool market_with_hours() {
    const struct {
        std::string timeframe;
        std::vector<std::string> requests, arrays;
    } charts[] = {
        // These two only with hours that go on. The last chart bar has its full length ahead of the print, and
        // on one of them, with rows of 15 minutes, each row is a chart bar.
        {"15", {"30", "60", "D"}, {"15"}},
        {"30", {"15", "60", "D"}, {"15"}},
        {"60", {"15", "30", "120", "D", "W"}, {"15", "30", "45"}},
        {"240", {"15", "60", "D", "W"}, {"15", "45", "60"}},
        // Recorded on TradingView: a day from 9:30 to 16:00 has seven bars of an hour and two of
        // four hours, and one that ends at 13:00 has four of an hour.
        {"D", {"15", "60", "W"}, {"15", "45", "60", "240"}},
    };
    const auto needs_that_minute = [](const std::string& chart) { return chart == "15" || chart == "30"; };
    const std::vector<int> print_days{0, 1, 2, 4};
    // The list of all trading days alone tells of the short day. The run then joins its last bar by the
    // usual hours, but that has the same rows and ends with the day, too.
    Week listed(15, true), listed_less(15, false);
    for (Week* week : {&listed, &listed_less}) {
        week->all_days = true;
        week->own_hours = false;
    }
    std::vector<Week> weeks{Week(15, true), Week(15, false), Week(5, true), Week(5, false), listed, listed_less,
                            Week(15, true, print_days), Week(15, true, print_days, -1)};
    std::vector<Week> going_on{Week(15, true, print_days, -1), Week(15, true, print_days),
                               Week(15, false, print_days), Week(5, true, print_days, -1),
                               Week(15, true, print_days, -1)};
    going_on.back().announced = false;
    for (Week& week : going_on) {
        week.goes_on = true;
        weeks.push_back(week);
    }
    bool ok = true;
    for (const Week& week : weeks) {
        // The live run begins behind Monday, behind Tuesday and inside Wednesday's first bar. Also
        // with Monday's closing print, or behind it where its bar lasts for that minute, too, and behind
        // Thursday, which waits for one.
        std::vector<int> starts{1440, 2 * 1440, 2 * 1440 + 600};
        if (!week.prints.empty()) starts.insert(starts.end(), {week.goes_on ? 961 : 960, 4 * 1440});
        for (const auto& chart : charts) {
            if (!week.goes_on && needs_that_minute(chart.timeframe)) continue;
            const auto compare = [&](Way way, int from) {
                const int known = week.rows_before(from);
                const auto name = std::string(name_of(way)) + ", rows of " + std::to_string(week.width)
                    + " minutes from 9:30 to 16:00 on a chart of " + chart.timeframe
                    + (way == Way::bars || way == Way::trades ? ", live from minute " + std::to_string(from) : "")
                    + (week.whole ? "" : ", two days lack their last row")
                    + (week.prints.empty() ? "" : ", closing prints")
                    + (week.goes_on ? " in a minute that belongs to the hours" : "")
                    + (week.announced ? "" : ", not announced")
                    + (week.short_day < 0 ? ", no short day" : "") + (week.own_hours ? "" : ", by a list of all days");
                return check(name, week.requests(chart.timeframe, chart.requests, chart.arrays, known),
                             [&](Host& host) { return week.play(host, chart.timeframe, way, known); });
            };
            ok &= compare(Way::history, 14 * 1440);
            if (week.goes_on && chart.timeframe != std::to_string(week.width))
                ok &= compare(Way::beside, 14 * 1440);
            for (const int from : starts)
                for (const Way way : {Way::bars, Way::trades}) ok &= compare(way, from);
        }
    }
    // The data can end with a closing print, too: here with that of Friday.
    Week friday(15, true, {4}, -1);
    friday.opens.resize(static_cast<std::size_t>(friday.rows_before(5 * 1440)));
    for (const auto& chart : charts) {
        if (needs_that_minute(chart.timeframe)) continue;
        ok &= check("one feed of finer bars that ends with a closing print, on a chart of " + chart.timeframe,
                    friday.requests(chart.timeframe, chart.requests, chart.arrays, friday.size()),
                    [&](Host& host) { return friday.play(host, chart.timeframe, Way::history, friday.size()); });
    }
    return ok;
}

// A Wednesday that opens at 10:00, as hours of its own say, the list of all trading days, or both.
// Its bars count from there. One of 45 and one of 90 minutes can end inside a chart bar. With
// lookahead the rows behind that end then wait for the next chart bar, live as over history
// (docs/pages/mtf.md). Where nothing traded at 10:00, 12:00 and 12:15, the requested bars that hold
// those minutes open there all the same.
bool day_that_opens_late(bool all_days, bool own_hours) {
    const Week every_row(15, true, {}, -1, 2);
    Week quiet = every_row;
    for (const int at : {600, 720, 735}) quiet.opens.erase(quiet.opens.begin() + quiet.rows_before(2 * 1440 + at));
    bool ok = true;
    for (Week week : {every_row, quiet}) {
        week.all_days = all_days;
        week.own_hours = own_hours;
        const bool some_missing = week.size() < every_row.size();
        for (const std::string chart : {"60", "240", "D"}) {
            const auto compare = [&](Way way, int from) {
                week.usual_chart = own_hours || way == Way::beside ? "" : chart;
                // Where that list alone names the late day, the run joins a bar of 9:30 with half an
                // hour in it. A requested bar of 45 minutes would go on behind that one.
                const bool joined = !week.usual_chart.empty();
                const std::vector<std::string> asked = joined
                    ? std::vector<std::string>{"15", "30", "90"} : std::vector<std::string>{"45", "90"};
                const int known = week.rows_before(from);
                auto requests = week.requests(chart, asked, {"45"}, known);
                if (joined)  // that chart is asked with lookahead, and for an array where every row is there
                    requests.erase(std::remove_if(requests.begin(), requests.end(), [&](const Request& request) {
                        return request.array ? some_missing : !request.ahead;
                    }), requests.end());
                const bool live = way == Way::bars || way == Way::trades;
                return check(std::string(name_of(way)) + ", a day that opens at 10:00"
                                 + (own_hours ? " by its own hours" : "") + (own_hours && all_days ? " and" : "")
                                 + (all_days ? " by a list of all days" : "")
                                 + (some_missing ? ", some rows missing" : "") + ", on a chart of " + chart
                                 + (live ? ", live from minute " + std::to_string(from) : ""),
                             requests, [&](Host& host) { return week.play(host, chart, way, known); });
            };
            for (const Way way : {Way::history, Way::beside}) ok &= compare(way, 14 * 1440);
            // Live behind Monday, behind Tuesday and inside Wednesday's first bar of an hour and of 90 minutes.
            for (const int from : {1440, 2 * 1440, 2 * 1440 + 630, 2 * 1440 + 660})
                for (const Way way : {Way::bars, Way::trades}) ok &= compare(way, from);
        }
    }
    return ok;
}

// The chart's own bars can lie off the grid of the hours: here on the full hour, from 10:00 to 16:00,
// beside hours from 9:30 on. The periods of a request begin with the hours. "A chart bar belongs to the
// period in which it opens", with lookahead it sees "the period that holds the chart bar's start", and
// without it "the last period that has ended by the chart bar's end" (docs/pages/mtf.md). A chart bar
// opens at its own stamp, whatever bar the hours would have there.
bool bars_off_the_grid() {
    constexpr int opens = 570, closes = 960, first = 600, hours = 6, days = 2;  // in minutes, and so many bars a day
    bool ok = true;
    for (const int width : {60, 15}) {  // of the rows: the chart's bars alone, or a feed beside them
        const int in_day = hours * 60 / width, each = 60 / width;
        const auto opening = [&](int row) { return first + row % in_day * width; };
        const auto bars = [&](int rows_each) {
            std::vector<Bar> out;
            for (int row = 0; row < days * in_day; row += rows_each) {
                const int last = row + rows_each - 1;
                out.push_back({price(row), price(last) + 1, price(row) - 1, price(last),
                               static_cast<double>(rows_each), start + (row / in_day * 1440 + opening(row)) * minute});
            }
            return out;
        };
        const auto fine = bars(1), chart = bars(each);
        std::vector<Request> requests;
        // Whole chart bars fill 120 and 240 minutes, also where they go on behind the end of the period.
        for (const int length : each > 1 ? std::vector<int>{90, 150} : std::vector<int>{90, 120, 150, 240})
            for (const bool ahead : {true, false}) {
                const auto number = [&](int row) { return (opening(row) - opens) / length; };
                Request request{std::to_string(length), ahead, {}};
                for (int bar = 0; bar < days * hours; ++bar) {
                    const int end = opening(bar * each) + 60;
                    int row = ahead ? bar * each : bar * each + each - 1;
                    const auto over = [&] {  // the short last one ends with the day
                        return row / in_day < bar / hours
                            || std::min(opens + (number(row) + 1) * length, closes) <= end;
                    };
                    while (!ahead && row >= 0 && !over()) --row;
                    Span held{row, row};
                    const auto same = [&](int other) {
                        return other >= 0 && other / in_day == row / in_day && number(other) == number(row);
                    };
                    while (row >= 0 && same(held.first - 1)) --held.first;
                    while (row >= 0 && same(held.last + 1)) ++held.last;
                    request.reads.push_back(held);
                }
                add(requests, request);
            }
        ok &= check(width == 60 ? "the chart's bars alone, off the grid of the hours"
                                : "a feed beside the chart's bars, off the grid of the hours",
                    requests, [&](Host& host) {
            host.set_syminfo_session("0930-1600");
            host.input = &chart;
            if (each > 1 && !host.set_aux_security_feed(fine.data(), count(fine), std::to_string(width))) return false;
            host.run(chart.data(), count(chart), "60", "60");
            return true;
        });
    }
    return ok;
}

// The exchange's own bars of 90 minutes or of an hour stand beside the chart's hourly ones, and the chart has
// late bars, from 16:00 on. The file ends with the hours. So no late bar is in one of its bars or makes one,
// whichever way the request is made: the last bar of the day stays up to the next day's. "Within the day a bar
// counts as missing if others open at the same time on some other day: a file of the regular hours lacks no
// early bar" (docs/pages/mtf.md). On a day that the file doesn't have the chart's bars make the request's, and
// that day ends with the hours as well. Where the chart lacks the last bar of its hours and the file has it,
// the first late bar shows that one.
bool late_bars_beside_own_ones() {
    constexpr int in_day = 10, regular = 7, days = 3;
    const auto opens = [](int bar) { return bar < regular ? 570 + bar * 60 : 960 + (bar - regular) * 60; };
    const std::vector<Span> each{{0, 0}, {1, 1}, {2, 2}, {3, 3}, {4, 4}, {5, 5}, {6, 6}};
    const std::vector<int> itself{0, 1, 2, 3, 4, 5, 6, 6, 6, 6};
    // The bars of a day by the chart bars that open in them, and which of them each chart bar reads.
    const struct {
        int width, missing;  // in minutes, and the number of the bar that the chart lacks
        std::vector<Span> held;
        std::vector<int> with, without;  // lookahead
    } files[]{
        {90, -1, {{0, 1}, {2, 2}, {3, 4}, {5, 5}, {6, 6}}, {0, 0, 1, 2, 2, 3, 4, 4, 4, 4},
         {-1, 0, 1, 1, 2, 3, 4, 4, 4, 4}},
        {60, -1, each, itself, itself},
        {60, in_day + regular - 1, each, itself, itself}};
    bool ok = true;
    for (const auto& file : files) {
        const auto timeframe = std::to_string(file.width);
        std::vector<Bar> chart;
        for (int row = 0; row < days * in_day; ++row)
            if (row != file.missing)
                chart.push_back({price(row), price(row) + 1, price(row) - 1, price(row), 1,
                                 start + (row / in_day * 1440 + opens(row % in_day)) * minute});
        std::vector<Request> requests;
        for (const bool ahead : {true, false}) {
            Request request{timeframe, ahead, {}};
            for (int row = 0; row < days * in_day; ++row) {
                if (row == file.missing) continue;
                const int bar = (ahead ? file.with : file.without)[static_cast<std::size_t>(row % in_day)];
                const int from = (row / in_day - (bar < 0 ? 1 : 0)) * in_day;
                const Span span = bar < 0 ? file.held.back() : file.held[static_cast<std::size_t>(bar)];
                request.reads.push_back(from < 0 ? none : Span{from + span.first, from + span.last});
            }
            requests.push_back(request);
            request.gaps = true;
            requests.push_back(request);
        }
        for (const auto& [first, last] : {std::pair<int, int>{0, 2}, {0, 1}, {1, 2}}) {  // the days on file
            std::vector<Bar> own;
            for (int day = first; day <= last; ++day)
                for (std::size_t bar = 0; bar < file.held.size(); ++bar) {
                    const int from = day * in_day + file.held[bar].first, to = day * in_day + file.held[bar].last;
                    own.push_back({price(from), price(to) + 1, price(from) - 1, price(to), 1,
                                   start + (day * 1440 + 570 + static_cast<int>(bar) * file.width) * minute});
                }
            ok &= check("late bars beside the exchange's own bars, on file from day " + std::to_string(first)
                            + " to day " + std::to_string(last)
                            + (file.missing < 0 ? "" : ", the chart lacks a bar"), requests, [&](Host& host) {
                host.set_syminfo_session("0930-1600");
                host.input = &chart;
                if (!host.set_native_security_feed(timeframe, own.data(), count(own))) return false;
                host.run(chart.data(), count(chart), "60", "60");
                return true;
            });
        }
    }
    return ok;
}

// The short Wednesday, but nobody tells the run that it ends at 13:00. By the usual hours its last
// bar of an hour and of two would go on until 13:30, and the one of 20 minutes from 12:50 until
// 13:10. Without a list a requested bar that an early end cuts comes with the day's last bar
// (docs/pages/timeframes.md). So all three are over with Wednesday's last chart bar: for a request
// made before the run or during it, and as an element of an array.
bool short_day_that_nobody_tells() {
    bool ok = true;
    for (const bool whole : {true, false}) {
        Week week(5, whole);
        week.told = false;
        ok &= check(std::string("one feed of finer bars, a short day that nobody tells")
                        + (whole ? "" : ", two days lack their last row"),
                    week.requests("30", {"60", "120"}, {"20"}, week.size()),
                    [&](Host& host) { return week.play(host, "30", Way::history, week.size()); });
    }
    return ok;
}

// A requested bar can go on behind Friday's close: a pair of days that opens on Friday with Monday,
// and a week with a Saturday that trades, which the hours don't tell (recorded on TradingView, see
// test_request_weekend_date.cpp). With lookahead it stays one bar, also where a live run begins
// there. So with gaps on only its first chart bar has the value.
bool bars_that_go_on() {
    const Week pairs(15, true, {}, -1);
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
            auto requests = bar.week.requests("60", {bar.timeframe}, {}, known);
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

// The night before a weekend counts for Monday. The exchange has its bars of 40 minutes in it all the same, and
// here the chart has 15 minutes, of which none make up 40. "With lookahead off, a chart bar sees the last period
// that has ended by the chart bar's end. With lookahead on, it sees the period that holds the chart bar's start"
// (docs/pages/mtf.md), with the exchange's prices, here 1,000 above the chart's. That holds for a request made
// before the run or during it, whether the hours name their days, and beside the exchange's daily bars, too,
// which are stamped on the evening before. The count begins with the night and again with the day.
bool nights_before_a_weekend() {
    constexpr int step = 15, length = 40, above = 1000;
    const struct {
        int evening, date;
    } days[]{{3, 4}, {4, 7}, {7, 8}};  // Friday, Monday and Tuesday
    std::vector<Bar> chart, own, daily;
    Request asked[]{{std::to_string(length), true, {}}, {std::to_string(length), false, {}}};
    const auto flat = [](double level, int at) {
        return Bar{level, level + 1, level - 1, level, 1, start + at * minute};
    };
    for (const auto& day : days)
        for (const bool night : {true, false}) {
            const int opens = night ? day.evening * 1440 + 900 : day.date * 1440 + 525;
            const int closes = opens + (night ? 840 : 300);
            // The last one of a day is short.
            const int first = count(own), bars = (closes - opens + length - 1) / length;
            if (night) daily.push_back(flat(above, opens));
            for (int number = 0; number < bars; ++number)
                own.push_back(flat(price(above + first + number), opens + number * length));
            for (int at = opens; at < closes; at += step) {
                chart.push_back(flat(price(count(chart)), at));
                const int over = at + step < closes ? (at + step - opens) / length : bars;
                for (Request& request : asked) {
                    const int shown = first + (request.ahead ? (at - opens) / length : over - 1);
                    request.reads.push_back(shown < 0 ? none : Span{above + shown, above + shown});
                }
            }
        }
    std::vector<Request> requests;
    for (Request request : asked) {
        requests.push_back(request);
        request.gaps = true;
        requests.push_back(request);
    }
    bool ok = true;
    for (const char* hours : {"1500-0500,0845-1345", "1500-0500,0845-1345:23456"})
        for (const bool with_days : {false, true})
            ok &= check(std::string("own bars in the night before a weekend, ") + hours
                            + (with_days ? ", beside daily bars" : ""), requests, [&](Host& host) {
                host.set_syminfo_session(hours);
                host.input = &chart;
                if (!host.set_native_security_feed(std::to_string(length), own.data(), count(own))
                    || (with_days && !host.set_native_security_feed("1D", daily.data(), count(daily)))) return false;
                host.run(chart.data(), count(chart), std::to_string(step), std::to_string(step));
                return true;
            });
    return ok;
}

// The exchange's own daily bars lie beside the run's rows, stamped at midnight as a list of dates has
// them. On hours from 17:00 to 16:00 that is seven hours behind the day's opening. It ends no bar of
// minutes: those count from the opening, and one goes on over midnight. That holds for a request made
// before the run or during it, for a value as for an element of an array.
bool daily_bars_at_midnight() {
    constexpr int opens = 1020;  // 17:00, in minutes
    bool ok = true;
    for (const int width : {15, 60}) {
        // Two days of 23 hours, in rows, with an hour of rest between them.
        const int day = 1440 / width, traded = 1380 / width;
        std::vector<int> rest;
        for (int row = traded; row < day; ++row) rest.push_back(row);
        const auto list = bars_without(rest, day + traded, width, start + opens * minute);
        std::vector<Bar> daily;
        for (const int first : {0, day}) {
            const int last = first + traded - 1;
            daily.push_back({price(first), price(last) + 1, price(first) - 1, price(last),
                             static_cast<double>(traded), start + (1 + first / day) * 1440 * minute});
        }
        // The rows of the bar of so many minutes that holds this one. The day's last bar can be short.
        const auto bar_of = [&](int minutes, int row) {
            const int opening = row - row % day, count = minutes / width;
            const int first = row - (row - opening) % count;
            return Span{first, std::min(first + count, opening + traded) - 1};
        };
        for (const int chart : {60, 240}) {
            std::vector<Request> requests;
            for (const int asked : {45, 120, 480}) {
                if (asked % width) continue;
                const auto timeframe = std::to_string(asked);
                std::vector<Span> running, over;
                Request array{timeframe, false, {}};
                array.array = true;
                for (int row = 0; row < day + traded;) {
                    running.push_back(bar_of(asked, row));
                    over.push_back(over.empty() ? none : over.back());
                    array.elements.emplace_back();
                    for (const int last = bar_of(chart, row).last; row <= last; ++row) {
                        if (bar_of(asked, row).last != row) continue;
                        over.back() = bar_of(asked, row);
                        array.elements.back().push_back(row);
                    }
                    if (row % day == traded) row += day - traded;
                }
                add(requests, {timeframe, true, running});
                add(requests, {timeframe, false, over});
                if (asked < chart) requests.push_back(array);
            }
            ok &= check("daily bars at midnight, rows of " + std::to_string(width) + " minutes on a chart of "
                            + std::to_string(chart), requests, [&](Host& host) {
                host.set_syminfo_session("1700-1600");
                host.input = &list;
                if (!host.set_native_security_feed("D", daily.data(), count(daily))) return false;
                host.run(list.data(), count(list), std::to_string(width), std::to_string(chart));
                return true;
            });
        }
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

// The same market in a week whose Friday ends at 13:00, while its file goes on with a few rows. The
// chart takes them. The rule of docs/pages/timeframes.md, recorded on TradingView on charts of 60 and
// of 15 minutes: the chart bar that reaches the close ends every requested
// bar that opened before it, and the length of the bar says which of these rows it has. One of whole
// hours has all rows of its hours, and later ones follow, each over at the end of its hours. So do
// those of 15 minutes. A bar of 30 or 90 minutes, the day and the week have only the rows that
// opened before the close, and none of them follows.
// expectation corrected: a requested bar took the chart bar of 12:30 with all of its rows, and bars of
// 30 and 90 minutes followed -> this rule, because it is the recorded one. The day closes with the row
// of 12:45, not with the last one of that chart bar.
struct LateRows {
    static constexpr int friday = 4 * 1440, close = friday + 780;
    std::vector<int> opens;  // the minute at which each row of 15 minutes opens
    std::vector<Span> bars;  // the rows of each chart bar, an hour from 9:30 on
    bool split = true;       // the run has rows finer than the chart's bars, or its bars stay whole
    bool print = false;      // the row at the close is the closing print, which counts for the day

    // `late`: the rows behind the close, in minutes from Friday, 0:00.
    explicit LateRows(const std::vector<int>& late) {
        for (const int day : {0, 1, 2, 3, 4, 7}) {
            for (int at = 570; at < (day == 4 ? 780 : 960); at += 15) opens.push_back(day * 1440 + at);
            if (day == 4)
                for (const int at : late) opens.push_back(friday + at);
        }
        for (int row = 0; row < size(); ++row) {
            if (row == 0 || hour(row) != hour(row - 1)) bars.push_back({row, row});
            bars.back().last = row;
        }
    }

    int size() const { return static_cast<int>(opens.size()); }

    int rows_before(int at) const {
        return static_cast<int>(std::lower_bound(opens.begin(), opens.end(), at) - opens.begin());
    }

    // Where the bar of so many minutes opens that a row lies in, counted from 9:30 on.
    int cell(int width, int row) const {
        const int at = opens[static_cast<std::size_t>(row)];
        return at - (at % 1440 - 570) % width;
    }
    int hour(int row) const { return cell(60, row); }  // the row's chart bar

    // The bar of a timeframe that has a row, where one has it.
    std::optional<Period> asked(const std::string& timeframe, int row) const {
        const int at = opens[static_cast<std::size_t>(row)];
        if (at < close || at > friday + 960 || (print && at == close)) return period(timeframe, at, 4);
        const int width = std::atoi(timeframe.c_str());  // 0: a day or a week
        if (width == 15 || (width && width % 60 == 0)) {
            const int opening = cell(width, row);
            return Period{opening, opening < close ? close : opening + width};
        }
        // The chart's own bar that reaches the close can't be taken apart.
        if (!split && hour(row) < close) return period(timeframe, close - 15, 4);
        return std::nullopt;
    }

    // All rows of that bar.
    Span rows_of(const std::string& timeframe, int row) const {
        const int opening = asked(timeframe, row)->opens;
        const auto same = [&](int other) {
            const auto bar = asked(timeframe, other);
            return bar && bar->opens == opening;
        };
        Span out{row, row};
        while (out.first > 0 && same(out.first - 1)) --out.first;
        while (out.last + 1 < size() && same(out.last + 1)) ++out.last;
        return out;
    }

    // Requests with what each chart bar reads. With lookahead it is the last bar that opened by
    // the chart bar's opening. A live run knows it up to the chart bar's end, or as far as the
    // `known` rows went with which the run began. Without lookahead it is the last bar that is
    // over by the chart bar's end. What a bar shorter than the chart's has, and where one of 90
    // minutes ends, only finer rows show. Those also fill arrays: a bar that opens behind the
    // close is only in a chart bar that does so, too. Shorter ones with lookahead are in
    // test_requests_behind_an_early_close.cpp. Rows that lie in no chart bar count from the next
    // chart bar on.
    std::vector<Request> requests(int known) const {
        std::vector<Request> out;
        for (const char* timeframe : {"15", "30", "60", "90", "120", "D", "W"}) {
            const int width = std::atoi(timeframe);
            if (!split && width % 60 != 0) continue;
            for (const bool ahead : {false, true}) {
                if (ahead && width && width < 60) continue;
                std::vector<Span> reads;
                for (const Span& bar : bars) {
                    const Period chart = *asked("60", bar.first);
                    const auto shows = [&](int row) {
                        const auto its = asked(timeframe, row);
                        return its && (ahead ? its->opens <= chart.opens : its->ends <= chart.ends);
                    };
                    int row = ahead ? bar.first : bar.last;
                    while (row >= 0 && !shows(row)) --row;
                    Span read = row < 0 ? none : rows_of(timeframe, row);
                    read.last = std::min(read.last, ahead ? std::max(known - 1, bar.last) : bar.last);
                    reads.push_back(read);
                }
                add(out, {timeframe, ahead, reads});
            }
        }
        for (const char* timeframe : {"15", "30"}) {
            if (!split) break;
            Request array{timeframe, false, {}};
            array.array = true;
            for (const Span& bar : bars) {
                array.elements.emplace_back();
                const int ends = period("D", hour(bar.first), 4).ends;
                for (int row = bar.first; row <= bar.last; ++row) {
                    const auto its = asked(timeframe, row);
                    if (its && rows_of(timeframe, row).last == row
                        && (its->opens < ends || hour(bar.first) >= ends)) array.elements.back().push_back(row);
                }
            }
            out.push_back(array);
        }
        return out;
    }

    // How the run gets its bars: over history as rows, as the chart's own bars or with the rows
    // beside those, and live as rows, as trades, as the chart's own bars, or as trades with the time
    // told behind each row. `halves` are bars of the requested 30 minutes beside the chart's. With
    // `own` the rows are the run's input, and the chart's bars are handed in with them
    // (strategy_set_chart_bars in pineforge.h).
    enum class Fed { rows, hours, beside, live_rows, trades, live_hours, halves, own, timed };
    static bool finer(Fed fed) { return fed != Fed::hours && fed != Fed::live_hours && fed != Fed::halves; }
    static bool by_trades(Fed fed) { return fed == Fed::trades || fed == Fed::timed; }
    static bool is_live(Fed fed) { return by_trades(fed) || fed == Fed::live_rows || fed == Fed::live_hours; }

    // Who says that Friday ends at 13:00: hours of its own, the list of all trading days, or both.
    enum class Told { hours, list, both };

    // Whether a live run that begins at minute `from` takes the rows behind it. On a date with hours
    // of its own it takes each of them (docs/pages/streaming.md). With the list alone the usual hours
    // go on that day, and a bar of theirs that is missing stops the run. One that begins on Monday
    // misses only the bars behind Friday's last row. The time that is told ends nothing there.
    bool live(Fed fed, Told told, int from) const {
        if (told != Told::list) return true;
        const int last = friday + (fed == Fed::live_hours ? 930 : 945);  // the usual last bar opens here
        return fed != Fed::timed && (fed == Fed::trades
            || (from > friday + 960 && rows_before(friday + 960) > rows_before(last))
            || rows_before(friday + 960) - rows_before(friday + 780) == 12);
    }

    // Whether the row at the close is a closing print. Over history the rows behind it say that it
    // is none. A live run that knows no later one takes it as the print that its feed announces.
    bool takes_print(Fed fed, Told told, int known) const {
        const int behind = rows_before(close + 1);
        return is_live(fed) && finer(fed) && told != Told::list
            && behind > rows_before(close) && known <= behind;
    }

    // On a date with hours of its own a live run ends the chart bar that reaches the close with the
    // print that the feed has announced, or else as soon as it is told that time. What still comes for
    // this chart bar is in none. A bar tells the time of its own end, also the last of the `known` rows
    // with which the run began, and trades tell none. All of these rows are in the chart bar.
    void end_chart_bar(Fed fed, Told told, int known) {
        const int behind = rows_before(close + 1);
        const bool begins_there = known == behind && behind == rows_before(close);
        if (told == Told::list || (fed != Fed::live_rows && fed != Fed::timed
                                   && !(fed == Fed::trades && begins_there))) return;
        for (Span& bar : bars)
            if (hour(bar.first) == close - 30) bar.last = std::min(bar.last, std::max(behind, known) - 1);
    }

    // The first `known` rows begin a live run. One from trades says at 16:00 that a day is over.
    // A row at the close of a date with hours of its own is a closing print, and the feed announces
    // such prints (docs/pages/streaming.md).
    bool play(Host& host, Fed fed, int known, Told told) const {
        host.set_syminfo_session("0930-1600");
        if (told != Told::list && !host.add_session_correction(19700109, "0930-1300")) return false;
        if (told != Told::hours) {
            // The list goes on behind the last bar.
            SessionDates days;
            for (int day = 0; day < 19; ++day)
                if (day % 7 < 5)
                    days.emplace_back(start + (day * 1440 + 570) * minute,
                                      start + (day * 1440 + (day == 4 ? 780 : 960)) * minute);
            if (!host.set_symbol_calendar(days)) return false;
        }
        if (told != Told::list && std::binary_search(opens.begin(), opens.end(), friday + 780))
            host.set_syminfo_metadata("closing_prints", 1);
        std::vector<Bar> fine, hours;
        for (const int at : opens) {
            const double paid = price(count(fine));
            fine.push_back({paid, paid + 1, paid - 1, paid, 1, start + at * minute});
        }
        int hours_known = 0;
        for (const Span& bar : bars) {
            hours.push_back({price(bar.first), price(bar.last) + 1, price(bar.first) - 1, price(bar.last),
                             static_cast<double>(bar.last - bar.first + 1), start + hour(bar.first) * minute});
            hours_known += bar.first < known;
        }
        const bool whole = !finer(fed) || fed == Fed::beside;
        const auto& list = whole ? hours : fine;
        const std::string input = whole ? "60" : "15";
        host.input = fed == Fed::halves ? nullptr : &list;
        bool taken = true;
        if (!is_live(fed)) {
            std::vector<Bar> halves;
            for (int row = 0; row < size(); ++row) {
                const auto opening = start + cell(30, row) * minute;
                if (halves.empty() || halves.back().timestamp != opening) {
                    halves.push_back(fine[static_cast<std::size_t>(row)]);
                    halves.back().timestamp = opening;
                }
                halves.back().high = price(row) + 1;
                halves.back().close = price(row);
            }
            if (fed == Fed::beside) taken = host.set_aux_security_feed(fine.data(), count(fine), "15");
            if (fed == Fed::halves) taken = host.set_native_security_feed("30", halves.data(), count(halves));
            if (fed == Fed::own) taken = host.set_chart_bars(hours.data(), count(hours));
            if (taken) host.run(list.data(), count(list), input, "60");
            host.input = nullptr;
            return taken;
        }
        const int begun = whole ? hours_known : known;
        std::uint64_t number = 0;
        taken = host.stream_begin(list.data(), begun, input, "60");
        for (int i = begun - 1; taken && i < count(list); ++i) {
            const Bar& row = list[static_cast<std::size_t>(i)];
            if (i >= begun && !by_trades(fed)) taken = host.stream_push_bar(row);
            if (i >= begun && by_trades(fed)) {
                auto time = row.timestamp;
                for (const double paid : {row.open, row.high, row.low, row.close}) {
                    taken = taken && host.stream_push_tick({time, ++number, paid, row.volume / 4});
                    time += minute;
                }
            }
            const auto closes = row.timestamp - row.timestamp % (1440 * minute) + 960 * minute;
            if (taken && fed == Fed::trades
                && (i + 1 == count(list) || list[static_cast<std::size_t>(i) + 1].timestamp > closes))
                taken = host.stream_advance_time(closes);
            if (taken && fed == Fed::timed) taken = host.stream_advance_time(row.timestamp + 15 * minute);
        }
        taken = taken && host.stream_end(false);
        host.input = nullptr;
        return taken;
    }
};

const char* name_of(LateRows::Fed fed) {
    constexpr const char* names[]{"one feed of finer bars", "the chart's bars alone", "a feed beside the chart's bars",
                                  "a live run from bars", "a live run from trades", "a live run from the chart's bars",
                                  "bars of 30 minutes beside the chart's", "the chart's own bars and a finer input",
                                  "a live run from trades and times"};
    return names[static_cast<int>(fed)];
}

const char* name_of(LateRows::Told told) {
    constexpr const char* names[]{", which its own hours tell", ", which the list of all trading days tells",
                                  ", which its own hours and the list tell"};
    return names[static_cast<int>(told)];
}

bool rows_behind_a_close() {
    using Fed = LateRows::Fed;
    using Told = LateRows::Told;
    constexpr int friday = LateRows::friday, behind = 14 * 1440;
    bool ok = true;
    // A row at the close, one half an hour later and the last one of the usual hours. Then two whole
    // hours and the last row. Then no row in the chart bar that reaches the close, an hour without its
    // first row, and a last one without its last. Then none at the close, but one in that chart bar.
    // Then each row of the usual hours.
    const std::vector<std::vector<int>> files{
        {780, 810, 945},
        {780, 795, 810, 825, 840, 855, 945},
        {825, 930},
        {795, 825, 870, 945},
        {780, 795, 810, 825, 840, 855, 870, 885, 900, 915, 930, 945}};
    for (const auto& late : files) {
        const LateRows file(late);
        for (const Told told : {Told::hours, Told::list, Told::both}) {
            const auto compare = [&](Fed fed, int from) {
                const int known = file.rows_before(from);
                const auto name = std::string(name_of(fed)) + ", " + std::to_string(late.size())
                    + " rows behind Friday's close" + name_of(told)
                    + (from == behind ? "" : ", live from minute " + std::to_string(from));
                bool once = true;
                LateRows seen = file;
                seen.split = LateRows::finer(fed);
                seen.print = file.takes_print(fed, told, known);
                seen.end_chart_bar(fed, told, known);
                const auto requests = seen.requests(known);
                const bool same = check(name, requests, [&](Host& host) {
                    const bool played = file.play(host, fed, known, told);
                    for (std::size_t i = 0; i < requests.size(); ++i) {
                        if (!host.numbered[i].twice) continue;
                        std::cerr << "FAIL " << name << ", " << requests[i].timeframe
                                  << (requests[i].ahead ? ", lookahead" : "") << (requests[i].gaps ? ", gaps" : "")
                                  << (requests[i].heikinashi ? ", Heikin-Ashi" : "")
                                  << ": expected each requested bar once in the request's own history, got one twice\n";
                        once = false;
                    }
                    return played;
                });
                return same && once;
            };
            for (const Fed fed : {Fed::rows, Fed::hours, Fed::beside, Fed::own}) ok &= compare(fed, behind);
            // The live run begins with Friday, inside its second hour, with the row at the close, with
            // the hour behind it and with Monday. So Friday's rows are among the first ones, too.
            for (const int from : {friday, friday + 660, friday + 780, friday + 810, 7 * 1440})
                for (const Fed fed : {Fed::live_rows, Fed::trades, Fed::timed})
                    if (file.live(fed, told, from)) ok &= compare(fed, from);
            for (const int from : {friday, friday + 810, 7 * 1440})
                if (file.live(Fed::live_hours, told, from)) ok &= compare(Fed::live_hours, from);
        }
    }
    return ok;
}

// The first of these files in numbers. A price counts the rows from 100 on: Friday's row of 12:45
// has 217, the one at the close 218, and the two behind it 219 and 220. A script that makes no
// request during the run reads them, too: over the chart's bars alone its requests go another way.
bool values_behind_a_close(bool during, LateRows::Told told) {
    using Fed = LateRows::Fed;
    constexpr const char* timeframes[]{"60", "120", "D", "W", "30", "90"};
    constexpr double none_yet = std::numeric_limits<double>::quiet_NaN();
    constexpr int friday = LateRows::friday;
    // expectation corrected: behind the close 218 for a day, a week, 30 and 90 minutes, 219 and 220
    // for later bars of 30 and 90, and 220 for one of 120 on the chart bar of 15:30 -> these, because
    // of the recordings at LateRows. The bar of 120 minutes from 13:30 on is the last one over there.
    const struct {
        int opens;  // the chart bar
        double closes[6];
    } want[]{
        {friday + 630, {211, 211, 203, none_yet, 211, 209}},  // before the close: Thursday's last row has 203
        {friday + 750, {218, 218, 217, 217, 217, 217}},       // the chart bar that reaches the close
        {friday + 810, {219, 218, 217, 217, 217, 217}},       // the first late one is a bar of its own alone
        {friday + 930, {220, 219, 217, 217, 217, 217}},       // the hours from 15:30 on go on behind it
        {7 * 1440 + 570, {224, 220, 217, 217, 224, 217}},     // Monday's first one
    };
    // Bars of 30 minutes that are handed in are what they are.
    constexpr double halves[]{211, 217, 219, 220, 224};
    const LateRows file({780, 810, 945});
    bool ok = true;
    for (const Fed fed : {Fed::rows, Fed::hours, Fed::beside, Fed::live_rows, Fed::trades, Fed::live_hours,
                          Fed::halves, Fed::own, Fed::timed}) {
        if (LateRows::is_live(fed) && !file.live(fed, told, friday)) continue;
        // The chart's bars alone don't hold any of 30 minutes, and those don't tell where 90 end.
        const std::size_t asked = LateRows::finer(fed) ? 6 : fed == Fed::halves ? 5 : 4;
        std::vector<Request> requests;
        for (std::size_t i = 0; i < asked; ++i) requests.push_back({timeframes[i], false, {}});
        Host host(requests, during);
        const int known = file.rows_before(friday);
        const bool played = file.play(host, fed, known, told) && host.last_error().empty();
        for (std::size_t bar = 0; bar < std::size(want); ++bar) {
            const auto& row = want[bar];
            const auto read = host.reads.find(start + row.opens * minute);
            for (std::size_t i = 0; i < requests.size(); ++i) {
                double close = row.closes[i];
                // The closing print counts for every bar that ends at the close, and the chart's own
                // bar that reaches it is whole in a day and a week.
                if (close == 217 && (file.takes_print(fed, told, known) || (asked < 6 && i < 4))) close = 218;
                if (asked == 5 && i == 4) close = halves[bar];
                const double got = played && read != host.reads.end() ? read->second[i] : -1;
                if (got == close || (std::isnan(got) && std::isnan(close))) continue;
                std::cerr << "FAIL " << name_of(fed) << ", 3 rows behind Friday's close" << name_of(told)
                          << (during ? ", " : ", no request made during the run, ")
                          << timeframes[i] << ", chart bar " << row.opens << ": expected " << close
                          << ", got " << got << ", error='" << host.last_error() << "'\n";
                ok = false;
            }
        }
    }
    return ok;
}

// The same close on hours that begin at night. There the last whole slot of a day ends it, if no
// bar comes behind that one. To the engine's own series, which takes whole chart bars, the one that
// reaches the close still counts, with all its rows.
bool close_behind_a_night(bool listed) {
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = "1800-0200,0930-1600:23456";
    const auto at = [](int time) { return start + (LateRows::friday + time) * minute; };
    // Each day of the list begins in the evening before it, and the one behind it is Monday.
    const SessionDates days{{at(-2 * 1440 + 1080), at(-1440 + 960)}, {at(-1440 + 1080), at(780)},
                            {at(2 * 1440 + 1080), at(3 * 1440 + 960)}};
    if (!listed) symbol.session_corrections.emplace_back(19700109, "0930-1300");
    const internal::TradingCalendarScope dates(nullptr, listed ? &days : nullptr, &symbol);
    bool ok = true;
    for (const char* timeframe : {"D", "W"}) {
        const TimeframeAggregator requested(timeframe, "15", symbol.timezone, symbol.session,
                                            native_calendar::as_written);
        // The row at 13:00 lies in the chart bar of 12:30, and the one at 13:30 opens the next one.
        const bool reaches = requested.takes(at(780), at(750)), behind = requested.takes(at(810), at(810));
        if (reaches && !behind) continue;
        std::cerr << "FAIL hours that begin at night, " << (listed ? "a listed day, " : "") << timeframe
                  << ": expected the chart bar of 12:30 to count and that of 13:30 not to, got " << reaches
                  << " and " << behind << '\n';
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
    // An array of the chart's own timeframe has one element here, too.
    Request array = array_of(1), own = array_of(chart_rows);
    array.other = own.other = true;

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
    ok &= days_before_the_feed();
    ok &= own_timeframe_arrays(false);
    ok &= own_timeframe_arrays(true);
    ok &= finer_arrays(false);
    ok &= finer_arrays(true);
    ok &= last_rows_missing();
    ok &= months_of_quarters();
    ok &= periods_inside_a_chart_bar();
    ok &= market_with_hours();
    ok &= day_that_opens_late(false, true);
    for (const bool own_hours : {false, true}) ok &= day_that_opens_late(true, own_hours);
    ok &= bars_off_the_grid();
    ok &= late_bars_beside_own_ones();
    ok &= short_day_that_nobody_tells();
    ok &= bars_that_go_on();
    ok &= nights_before_a_weekend();
    ok &= daily_bars_at_midnight();
    ok &= trades_by_a_short_bar();
    ok &= rows_behind_a_close();
    for (const auto told : {LateRows::Told::hours, LateRows::Told::list, LateRows::Told::both})
        for (const bool during : {true, false}) ok &= values_behind_a_close(during, told);
    for (const bool listed : {false, true}) ok &= close_behind_a_night(listed);
    ok &= other_symbol_requests(false);
    ok &= other_symbol_requests(true);
    return ok ? 0 : 1;
}
