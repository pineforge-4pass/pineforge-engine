#include <pineforge/native_host.hpp>

#include <cstdint>
#include <cstdio>
#include <optional>
#include <vector>

namespace {
using namespace pineforge;

struct Host final : NativeStrategyHost {
    using BacktestEngine::aggregate_request_input;
    std::vector<NativeDecisionContext> opens, closes;
    void on_native_bar_open(const Bar&, const NativeDecisionContext& ctx) override {
        opens.push_back(ctx);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
        closes.push_back(ctx);
    }
};

Bar bar(std::int64_t at) { return {10, 10, 10, 10, 1, at}; }

NativeRunSpec spec() {
    NativeRunSpec s;
    s.identity = {"epoch", 1};
    s.input_tf = s.script_tf = "1";
    s.tickerid = "TEST:EPOCH";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 10000;
    s.point_value = s.account_fx = 1;
    return s;
}

bool lower_open() {
    Host host;
    auto s = spec();
    s.input_tf = s.script_tf = "60";
    s.session = "2330-0200";
    IntrabarPath::lower_tf path;
    path.tf = "1";
    path.bars = {bar(0)};
    s.intrabar.value = path;
    const auto chart = bar(-1800000);
    if (host.configure_native(s).status == NativeSetupStatus::Applied) host.run(&chart, 1);
    if (!host.last_error().empty() || host.opens.size() != 1 || host.closes.size() != 1) {
        std::fprintf(stderr, "NOT COMPARED lower: expected 1 open and 1 close, got %zu and %zu: %s\n",
                     host.opens.size(), host.closes.size(), host.last_error().c_str());
        return false;
    }
    return host.opens[0].sub_bar_open_ms == 0 && host.closes[0].sub_bar_open_ms == 0
        && host.closes[0].script_bar_open_ms == chart.timestamp;
}

bool print_time() {
    Host host;
    const auto warmup = bar(-60000);
    const TradeTick tick{0, 1, 10, 1};
    if (host.configure_native(spec()).status != NativeSetupStatus::Applied
        || !host.stream_begin(&warmup, 1, "1", "1")
        || !host.stream_push_ticks(&tick, 1) || !host.stream_advance_time(60000)
        || host.closes.size() != 2) {
        std::fprintf(stderr, "NOT COMPARED tick: expected 2 closes, got %zu: %s\n",
                     host.closes.size(), host.last_error().c_str());
        return false;
    }
    return host.closes.back().coordinate.source_price_time_ms == 0;
}

bool delayed_print() {
    Host host;
    auto s = spec();
    s.script_tf = "5";
    const auto warmup = bar(-60000);
    const TradeTick tick{60000, 1, 10, 1};
    if (host.configure_native(s).status != NativeSetupStatus::Applied
        || !host.stream_begin(&warmup, 1, "1", "5")) {
        std::fprintf(stderr, "NOT COMPARED delayed print: expected stream, got %s\n",
                     host.last_error().c_str());
        return false;
    }
    host.opens.clear();
    if (!host.stream_push_ticks(&tick, 1) || host.opens.size() != 1) {
        std::fprintf(stderr, "NOT COMPARED delayed print: expected 1 open, got %zu: %s\n",
                     host.opens.size(), host.last_error().c_str());
        return false;
    }
    return host.opens[0].script_bar_open_ms == 0 && host.opens[0].sub_bar_open_ms == 0;
}

bool eligible_open() {
    // The week starts on Monday but the only trading window opens on Thursday.
    Host host;
    auto s = spec();
    s.input_tf = s.script_tf = "W";
    s.session = "0000-0100:5";
    const auto input = bar(0);
    if (host.configure_native(s).status == NativeSetupStatus::Applied) host.run(&input, 1);
    if (!host.last_error().empty() || host.opens.size() != 1) {
        std::fprintf(stderr, "NOT COMPARED weekly: expected 1 open, got %zu: %s\n",
                     host.opens.size(), host.last_error().c_str());
        return false;
    }
    const auto& point = host.opens.front().coordinate;
    return point.open_ms == -259200000 && point.source_price_time_ms == 0;
}

bool dated_close() {
    Host host;
    TimeframeAggregator daily("D", "1");
    if (!host.aggregate_request_input(daily, bar(-120000), "1", "D", 60000, 0,
                                       true, {{-86400000, 0}}, "UTC", "24x7").is_complete)
        return false;
    // This day closes half a minute past zero, behind its bar of 23:59. The chart bar that reaches the
    // close ends it, unless the next bar is still to come at zero.
    // expectation corrected: closed -> open where the chart's bars end at zero, because "where the
    // chart's bars stop before that, the value comes with the first bar of the next trading day"
    // (docs/pages/timeframes.md).
    // expectation corrected: without a next bar closed -> open, because "a bar with no known
    // successor keeps the template's rule" (docs/pages/native-engine.md) and doesn't reach the close.
    const SessionDates dates{{-120000, 30000}};
    const auto closed = [&](std::optional<std::int64_t> next, std::optional<std::int64_t> chart_end) {
        TimeframeAggregator requested("D", "1");
        return host.aggregate_request_input(requested, bar(-60000), "1", "D", next, chart_end,
                                            true, dates, "UTC", "24x7").is_complete;
    };
    return closed(30000, 30000) && !closed(0, 30000) && !closed(30000, {}) && !closed({}, {});
}
}

int main() {
    const bool lower = lower_open(), tick = print_time(), dated = dated_close();
    const bool delayed = delayed_print(), eligible = eligible_open();
    if (!lower) std::fprintf(stderr, "FAIL lower bar open at zero\n");
    if (!tick) std::fprintf(stderr, "FAIL last print at zero\n");
    if (!dated) std::fprintf(stderr, "FAIL chart close at zero\n");
    if (!delayed) std::fprintf(stderr, "FAIL script open at zero\n");
    if (!eligible) std::fprintf(stderr, "FAIL first source time at zero\n");
    return lower && tick && dated && delayed && eligible ? 0 : 1;
}
