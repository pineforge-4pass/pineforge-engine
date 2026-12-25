#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// close[1] in a request with lookahead on is the last larger bar that is over. A converted script keeps a list of the
// request's bars for it and adds each bar when it is told that the bar is over. A trading day can end inside a larger
// bar, as 0930-1600 does with one of an hour, and the last row of a day can be missing. Where the history of a live run
// ends there, that bar is over, too, and stands in the list when the next one opens. So the live run reads what the run
// over all bars reads: the last bar, the one before it and an average of five, with gaps and on Heikin-Ashi bars, for a
// request that the run knows from its start and for one that the script makes during the run. Requests without lookahead
// are the control. test_live_run_is_its_backtest.cpp plays close[1] and the trades on more markets and with prints. The
// dates and the prices here are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t monday = native_calendar::native_civil_days(2025, 1, 6);
constexpr int weeks = 4;

struct Part { int opens, closes; };  // in minutes from midnight in UTC of the trading date
struct Market {
    const char *hours, *zone;
    std::vector<Part> parts;
};
const std::vector<Market> markets{
    {"0930-1600", "America/New_York", {{870, 1260}}},
    {"0930-1200,1300-1600", "Asia/Hong_Kong", {{90, 240}, {300, 480}}},
    {"1500-0500,0845-1345", "Asia/Taipei", {{-1020, -180}, {45, 345}}},
};

struct Rows {
    std::vector<Bar> bars;
    std::vector<int> days;  // the number of the trading day of each
};
// The trading day number `without` has no trade in its last quarter of an hour.
Rows rows_of(const Market& market, int without) {
    Rows rows;
    for (int k = 0; k < 5 * weeks; ++k) {
        for (const auto& part : market.parts) {
            // The night in front of a Monday is Friday's.
            const auto day = monday + k / 5 * 7 + k % 5 - (part.opens < 0 && k % 5 == 0 ? 2 : 0);
            const auto closes = part.closes - (k == without && &part == &market.parts.back() ? 15 : 0);
            for (auto at = part.opens; at < closes; at += 15) {
                const double price = 100 + static_cast<double>(rows.bars.size());
                rows.bars.push_back({price, price + 1, price - 1, price + 0.5, 1, (day * 1440 + at) * minute});
                rows.days.push_back(k);
            }
        }
    }
    return rows;
}

struct Request {
    std::string timeframe;
    bool ahead, gaps, candles;  // lookahead, gaps, Heikin-Ashi
    std::string words() const {
        return "\"" + timeframe + "\"" + (ahead ? ", lookahead" : "") + (gaps ? ", gaps" : "")
            + (candles ? ", Heikin-Ashi" : "");
    }
};
std::vector<Request> requests_on(int chart) {
    std::vector<Request> list;
    for (const int minutes : {30, 45, 60, 90, 120, 240}) {
        if (minutes <= chart) continue;
        const auto timeframe = std::to_string(minutes);
        list.push_back({timeframe, true, false, false});
        list.push_back({timeframe, true, true, false});
        list.push_back({timeframe, true, false, true});
        list.push_back({timeframe, false, false, false});
    }
    return list;
}

// What a converted script has of a request: the bars that are over, and what it read last.
constexpr const char* values[] = {"close[1]", "close[2]", "the average of five"};
struct Kept {
    std::vector<double> over;
    double read[3] = {none, none, none};

    void take(const Bar& bar, bool complete) {
        const auto count = over.size();
        read[0] = count > 0 ? over[count - 1] : none;
        read[1] = count > 1 ? over[count - 2] : none;
        read[2] = none;
        if (count > 4) {
            read[2] = 0;
            for (auto i = count - 5; i < count; ++i) read[2] += over[i] / 5;
        }
        if (complete) over.push_back(bar.close);
    }
    void clear() { std::fill(std::begin(read), std::end(read), none); }
};

struct Script final : source::PineStrategyHost {
    struct InRun {
        source::PineRuntimeSecurityCursor cursor;
        std::uint64_t next = 0;
        Kept kept{};
    };
    const std::vector<Request>& requests;
    std::vector<Kept> known;    // of the requests that the run knows from its start
    std::vector<InRun> in_run;  // the same ones, made on the first chart bar
    std::vector<Stamp> opens;
    std::vector<std::vector<double>> reads;  // on each chart bar: three values of each request, in both ways

    Script(const Market& market, const std::vector<Request>& list) : requests(list), known(list.size()) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests.size(); ++i)
            register_security_eval(static_cast<int>(i), requests[i].timeframe, input_tf_, requests[i].ahead,
                                   requests[i].gaps, requests[i].candles);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        known[static_cast<std::size_t>(site)].take(bar, complete);
    }
    void clear_security(int site) override { known[static_cast<std::size_t>(site)].clear(); }
    void on_source_bar(const Bar& bar) override {
        if (in_run.empty()) {
            in_run.reserve(requests.size());
            for (const auto& request : requests)
                in_run.push_back({make_runtime_security_cursor(request.timeframe, request.ahead, request.gaps, false,
                                                               request.candles)});
        }
        // Each one takes the rows that the run gives this chart bar, as in a converted script.
        const auto given = runtime_security_frontier();
        for (std::size_t i = 0; i < in_run.size(); ++i) {
            auto& one = in_run[i];
            const auto take = [&](const Bar& value, bool complete) { one.kept.take(value, complete); };
            const auto begin = [&] { if (requests[i].gaps) one.kept.clear(); };
            for (; one.next < given; ++one.next)
                one.cursor.feed({runtime_contexts().row(one.next).value(), one.next, one.next + 1}, take, begin);
            one.cursor.feed({{}, given, given, false}, take, begin);
        }
        opens.push_back(bar.timestamp);
        reads.emplace_back();
        for (const auto& kept : known) reads.back().insert(reads.back().end(), std::begin(kept.read), std::end(kept.read));
        for (const auto& one : in_run)
            reads.back().insert(reads.back().end(), std::begin(one.kept.read), std::end(one.kept.read));
    }
};

// Live from the first bar of the trading day number `from` on. The day before it has its last row or lacks it.
bool live_like_history(const Market& market, int chart, int from, bool last_row) {
    const auto rows = rows_of(market, last_row ? -1 : from - 1);
    const auto known = static_cast<std::size_t>(
        std::find(rows.days.begin(), rows.days.end(), from) - rows.days.begin());
    const auto name = std::string(market.hours) + ", chart " + std::to_string(chart) + ", live from day "
        + std::to_string(from) + (last_row ? "" : " behind a missing row");
    const auto requests = requests_on(chart);
    Script history(market, requests), live(market, requests);
    history.run(rows.bars.data(), static_cast<int>(rows.bars.size()), "15", std::to_string(chart));
    bool taken = live.stream_begin(rows.bars.data(), static_cast<int>(known), "15", std::to_string(chart));
    // Without the last row of the day before, the run is told that nothing traded up to the first live bar. A bar would
    // be missing there otherwise, and the run would stop.
    if (taken && !last_row) taken = live.stream_advance_time(rows.bars[known].timestamp);
    for (auto i = known; taken && i < rows.bars.size(); ++i) taken = live.stream_push_bar(rows.bars[i]);
    // The bars can end inside the last one. The run over history can show that one all the same.
    const auto count = live.reads.size();
    if (!taken || !history.last_error().empty() || !count
        || (history.reads.size() != count && history.reads.size() != count + 1)) {
        std::cerr << name << ": NOT COMPARED: history " << history.reads.size() << " bars '" << history.last_error()
                  << "', live " << count << " bars '" << live.last_error() << "'\n";
        return false;
    }
    // A request without lookahead shows its bar on the last chart bar that opens in it. Where the day before lacks a whole
    // chart bar at its end, the run over all bars knows on the one in front of it that no other follows. The history of
    // the live run ends there, so it can't know. That one bar isn't asked for.
    const auto unknown = last_row || chart > 15 ? count : static_cast<std::size_t>(
        std::upper_bound(live.opens.begin(), live.opens.end(), rows.bars[known - 1].timestamp) - live.opens.begin()) - 1;
    bool ok = true;
    for (std::size_t value = 0; value < live.reads[0].size(); ++value) {
        std::size_t wrong = 0, first = count;
        for (std::size_t bar = 0; bar < count; ++bar) {
            if (bar == unknown && !requests[value / std::size(values) % requests.size()].ahead) continue;
            const double one = history.reads[bar][value], other = live.reads[bar][value];
            if (one == other || (std::isnan(one) && std::isnan(other))) continue;
            if (!wrong++) first = bar;
        }
        if (!wrong) continue;
        const auto request = value / std::size(values);
        std::cerr << "FAIL " << name << ", " << requests[request % requests.size()].words()
                  << (request < requests.size() ? "" : ", made during the run") << ", " << values[value % std::size(values)]
                  << ": wrong on " << wrong << " chart bars, first on the one that opens " << live.opens[first]
                  << ": history " << history.reads[first][value] << ", live " << live.reads[first][value] << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    int failed = 0, runs = 0;
    for (const auto& market : markets)
        for (const int chart : {15, 30, 60})
            for (const int from : {11, 14, 15})  // a Tuesday, a Friday and a Monday
                for (const bool last_row : {true, false}) {
                    ++runs;
                    failed += !live_like_history(market, chart, from, last_row);
                }
    std::cerr << failed << " of " << runs << " runs failed\n";
    return failed ? 1 : 0;
}
