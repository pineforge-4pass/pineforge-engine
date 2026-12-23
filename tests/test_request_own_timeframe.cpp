#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

// For TradingView a request of the chart's own symbol and timeframe is the chart's own
// series: a chart bar reads itself there and, one bar back, the chart bar before it.
// TradingView doesn't know how the bars came in. So every way of a run over history reads
// the same, also where the finer bars close at another price than the chart's, and where
// one of them is missing.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t start = (4 * 24 + 2) * 60 * minute;  // Monday, 02:00 UTC
constexpr int chart_rows = 4;                               // of 15 minutes in a chart bar of 60
constexpr int rows = 6 * chart_rows;
constexpr double nothing = std::numeric_limits<double>::quiet_NaN();

// The bars of `width` rows each from row `first` on. Row i opens at 100 + i, goes up to
// 102 + i and down to 99 + i, and closes at 101 + i. The last row of the second chart bar
// is missing.
std::vector<Bar> bars_of(int width, int first = 0) {
    constexpr int missing = 2 * chart_rows - 1;
    std::vector<Bar> out;
    for (; first < rows; first += width) {
        const int last = first + width - 1 == missing ? missing - 1 : first + width - 1;
        if (last < first) continue;
        out.push_back({100. + first, 102. + last, 99. + first, 101. + last, last - first + 1.,
                       start + first * 15 * minute});
    }
    return out;
}

// The chart's bars as they are handed in: each closes a quarter below its last row.
std::vector<Bar> handed_in() {
    auto bars = bars_of(chart_rows);
    for (Bar& bar : bars) bar.close -= 0.25;
    return bars;
}

// A Heikin-Ashi bar closes at the mean of the four prices. It opens at the mean of the open
// and the close of the Heikin-Ashi bar before it, the first one at that of its own bar.
std::vector<Bar> heikin_ashi(std::vector<Bar> bars) {
    double open = 0, close = 0;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        Bar& bar = bars[i];
        open = i ? (open + close) / 2 : (bar.open + bar.close) / 2;
        close = (bar.open + bar.high + bar.low + bar.close) / 4;
        bar = {open, std::max({bar.high, open, close}), std::min({bar.low, open, close}), close,
               bar.volume, bar.timestamp};
    }
    return bars;
}

bool same_bar(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high && a.low == b.low
        && a.close == b.close && a.volume == b.volume;
}

std::string text(const Bar& bar) {
    std::string out;
    for (const double value : {bar.open, bar.high, bar.low, bar.close, bar.volume})
        out += std::to_string(value) + ' ';
    return out + "at " + std::to_string((bar.timestamp - start) / minute);
}

struct Request {
    std::string timeframe;
    bool ahead, gaps, heikinashi;
};

// What the script reads of a request: its bar, and the close one bar back.
struct Read {
    Bar bar{nothing, nothing, nothing, nothing, nothing, 0};
    double before = nothing;
    bool shown = false;
};

struct Host final : source::PineStrategyHost {
    // A request made during the run, as by a script that works its timeframe out.
    struct InRun {
        source::PineRuntimeSecurityCursor cursor;
        std::size_t next = 0;
    };
    const std::vector<Request>& requests;
    const std::vector<Bar>& input;  // the bars the run is fed with
    std::vector<InRun> in_run;
    std::vector<Read> current;      // the registered requests, then the same ones made during the run
    std::vector<Bar> chart;
    std::vector<std::vector<Read>> reads;  // by chart bar

    Host(const std::vector<Request>& list, const std::vector<Bar>& bars)
        : requests(list), input(bars), current(2 * list.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests.size(); ++i)
            register_security_eval(static_cast<int>(i), requests[i].timeframe, input_tf_, requests[i].ahead,
                                   requests[i].gaps, requests[i].heikinashi);
    }
    void take(std::size_t at, const Bar& bar) {
        Read& read = current[at];
        if (read.bar.timestamp != bar.timestamp) read.before = read.bar.close;
        read.bar = bar;
        read.shown = true;
    }
    void evaluate_security(int id, const Bar& bar, bool) override { take(static_cast<std::size_t>(id), bar); }
    void clear_security(int id) override { current[static_cast<std::size_t>(id)].shown = false; }
    void on_source_bar(const Bar& bar) override {
        if (in_run.empty()) {
            in_run.reserve(requests.size());
            for (const Request& request : requests)
                in_run.push_back({make_runtime_security_cursor(request.timeframe, request.ahead, request.gaps,
                                                               false, request.heikinashi)});
        }
        // Each one takes the bars of the run up to the chart bar's end.
        const auto end = chart_time_close();
        for (std::size_t i = 0; i < in_run.size(); ++i) {
            const std::size_t at = requests.size() + i;
            auto& next = in_run[i].next;
            for (; next < input.size() && input[next].timestamp < end; ++next) {
                const auto index = static_cast<std::uint64_t>(next);
                in_run[i].cursor.feed(
                    {input[next], index, index + 1}, [&](const Bar& value, bool) { take(at, value); },
                    [&] { if (requests[i].gaps) current[at].shown = false; });
            }
        }
        chart.push_back(bar);
        reads.push_back(current);
    }
};

bool check(const char* way, const std::vector<Bar>& chart, const std::vector<Bar>& input,
           const std::function<bool(Host&)>& play) {
    std::vector<Request> requests;
    for (const char* timeframe : {"60", ""})  // an empty timeframe is the chart's
        for (const bool ahead : {false, true})
            for (const bool gaps : {false, true})
                for (const bool heikinashi : {false, true})
                    requests.push_back({timeframe, ahead, gaps, heikinashi});
    Host host(requests, input);
    const bool played = play(host);
    if (!played || !host.last_error().empty()
        || !std::equal(chart.begin(), chart.end(), host.chart.begin(), host.chart.end(), same_bar)) {
        std::cerr << "NOT COMPARED " << way << ": expected " << chart.size()
                  << " chart bars, each as given, without error, got " << host.chart.size() << ", error='"
                  << host.last_error() << "'\n";
        return false;
    }
    const auto candles = heikin_ashi(chart);
    bool ok = true;
    for (std::size_t bar = 0; bar < chart.size(); ++bar) {
        for (std::size_t i = 0; i < host.reads[bar].size(); ++i) {
            const Request& request = requests[i % requests.size()];
            const auto& series = request.heikinashi ? candles : chart;
            const Read& read = host.reads[bar][i];
            const double before = bar ? series[bar - 1].close : nothing;
            if (read.shown && same_bar(read.bar, series[bar])
                && (read.before == before || (std::isnan(read.before) && std::isnan(before)))) continue;
            std::cerr << "FAIL " << way << ", timeframe \"" << request.timeframe << '"'
                      << (request.ahead ? ", lookahead" : "") << (request.gaps ? ", gaps" : "")
                      << (request.heikinashi ? ", Heikin-Ashi" : "")
                      << (i < requests.size() ? "" : ", made during the run") << ", chart bar " << bar
                      << ": expected " << text(series[bar]) << " after " << before << ", got "
                      << (read.shown ? text(read.bar) : "nothing") << " after " << read.before << '\n';
            ok = false;
        }
    }
    return ok;
}

int count(const std::vector<Bar>& list) { return static_cast<int>(list.size()); }
}  // namespace

int main() {
    const auto fine = bars_of(1), halves = bars_of(2), given = handed_in();
    // The feed beside the chart's bars begins an hour before them.
    const auto beside = bars_of(1, -chart_rows);

    bool ok = check("the chart's bars alone", given, given, [&](Host& host) {
        host.run(given.data(), count(given), "60", "60");
        return true;
    });
    // The chart's bars are cut from the rows here, so they close with their last ones.
    ok &= check("one feed of finer bars", bars_of(chart_rows), fine, [&](Host& host) {
        host.run(fine.data(), count(fine), "15", "60");
        return true;
    });
    ok &= check("one feed of finer bars, with the chart's bars given", given, fine, [&](Host& host) {
        if (!host.set_chart_bars(given.data(), count(given))) return false;
        host.run(fine.data(), count(fine), "15", "60");
        return true;
    });
    ok &= check("a feed beside the chart's bars", given, given, [&](Host& host) {
        if (!host.set_aux_security_feed(beside.data(), count(beside), "15")) return false;
        host.run(given.data(), count(given), "60", "60");
        return true;
    });
    // The same, with the orders filled on bars of 30 minutes.
    ok &= check("a feed beside the chart's bars and a finer input", given, halves, [&](Host& host) {
        if (!host.set_chart_bars(given.data(), count(given))
            || !host.set_aux_security_feed(beside.data(), count(beside), "15")) return false;
        host.run(halves.data(), count(halves), "30", "60");
        return true;
    });
    return ok ? 0 : 1;
}
