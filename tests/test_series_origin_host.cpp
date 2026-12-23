// Public synthetic expectations; no TradingView measurements or private data.
#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {
int failures = 0;
const char* row = "";
#define CHECK(expr) do {                                                        \
    if (!(expr)) {                                                              \
        std::printf("FAIL [%s] line %d: %s\n", row, __LINE__, #expr);            \
        ++failures;                                                            \
    }                                                                          \
} while (false)

constexpr int kLength = 3;
constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kHour = 60 * kMinute;

bool same(double a, double b) {
    return (std::isnan(a) && std::isnan(b)) || a == b;
}

std::vector<Bar> chart_feed() {
    std::vector<Bar> bars;
    // Nonlinear closes exercise the recursion after the SMA seed.
    for (const double close : {8.0, 14.0, 26.0, 18.0, 42.0, 30.0})
        bars.push_back(Bar{close, close, close, close, 1.0,
                           kHour + static_cast<std::int64_t>(bars.size()) * kMinute});
    return bars;
}

// Definition-only oracle: never reads an engine value.
std::vector<double> expected_ema(const std::vector<Bar>& bars) {
    std::vector<double> values(bars.size(), na<double>());
    const double weight = 2.0 / (kLength + 1);
    double previous = na<double>(), sum = 0.0;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (i < kLength) {
            sum += bars[i].close;
            if (i + 1 == kLength) previous = sum / kLength;
        } else {
            previous = weight * bars[i].close + (1.0 - weight) * previous;
        }
        values[i] = previous;
    }
    return values;
}

class ChartHost final : public source::PineStrategyHost {
public:
    ta::EMA ema{kLength};
    std::vector<double> values;
    double origin_metadata() const { return get_syminfo_metadata("series_origin_ms"); }
    void on_source_bar(const Bar& bar) override {
        values.push_back(ema.compute(bar.close));
    }
};

void chart_row(const char* name,
               const std::vector<std::pair<std::string, double>>& metadata) {
    row = name;
    const int before = failures;
    const auto bars = chart_feed();
    const auto expected = expected_ema(bars);
    ChartHost host;
    for (const auto& item : metadata) {
        const double previous_origin = host.origin_metadata();
        host.set_syminfo_metadata(item.first, item.second);
        if (item.first == "series_origin_ms"
            && (!std::isfinite(item.second) || item.second <= 0.0))
            CHECK(same(host.origin_metadata(), previous_origin));
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    CHECK(host.last_error().empty());
    CHECK(host.values.size() == expected.size());
    for (std::size_t i = 0; i < host.values.size() && i < expected.size(); ++i)
        CHECK(same(host.values[i], expected[i]));
    std::printf("%s [%s]\n", failures == before ? "PASS" : "FAIL", row);
}

// A script that asks for the chart's last bars alone in its requests of the
// chart's own bars. The number in a script's declaration alone never comes
// here: such a script keeps 0 and runs on the whole chart.
class LastBarsHost final : public source::PineStrategyHost {
public:
    explicit LastBarsHost(int last) : last_(last) {
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }
    int last_chart_bars() const override { return last_; }
    void prepare_script_run(const Bar*, int, bool ahead) override { prepared_ahead = ahead; }
    void on_source_bar(const Bar& bar) override {
        closes.push_back(bar.close);
        values.push_back(ema.compute(bar.close));
        indices.push_back(pine_bar_index());
        last_indices.push_back(pine_last_bar_index());
        last_flags.push_back(barstate_islast_);
    }
    ta::EMA ema{kLength};
    bool prepared_ahead = false;
    std::vector<double> closes, values;
    std::vector<int> indices, last_indices;
    std::vector<bool> last_flags;

private:
    int last_;
};

struct LastBars {
    const char* name;
    int last;    // what the script asks for
    int inputs;  // how many bars of the feed it gets
    const char* input_tf;  // empty for a run without timeframes
    const char* script_tf;
    std::vector<double> closes;  // of the bars that it runs on
    int last_index;
    double origin_ms = 0.0;
    int horizon = 0;  // of a live tail
};

void last_bars_row(const LastBars& asked) {
    row = asked.name;
    const int before = failures;
    const auto bars = chart_feed();
    const bool plain = *asked.input_tf == '\0';
    LastBarsHost host(asked.last);
    if (asked.origin_ms > 0.0) host.set_syminfo_metadata("series_origin_ms", asked.origin_ms);
    if (asked.horizon > 0) host.set_realtime_tail(true, asked.horizon);
    if (plain) host.run(bars.data(), asked.inputs);
    else host.run(bars.data(), asked.inputs, asked.input_tf, asked.script_tf);
    CHECK(host.last_error().empty());
    CHECK(host.closes == asked.closes);
    // The indicator starts with the script: its first two values are missing.
    std::vector<Bar> seen;
    for (const double close : asked.closes) seen.push_back(Bar{close, close, close, close, 1.0, 0});
    const auto expected = expected_ema(seen);
    CHECK(host.values.size() == expected.size());
    for (std::size_t i = 0; i < host.values.size() && i < expected.size(); ++i) {
        CHECK(same(host.values[i], expected[i]));
        CHECK(host.indices[i] == static_cast<int>(i));
        CHECK(host.last_indices[i] == asked.last_index);
        CHECK(host.last_flags[i] == (host.indices[i] == asked.last_index));
    }
    // Only a run on the whole chart works its indicators out ahead of the bars.
    CHECK(host.prepared_ahead == (plain && asked.closes.size() == bars.size()));
    std::printf("%s [%s]\n", failures == before ? "PASS" : "FAIL", row);
}

// Such a script with one request of its own symbol.
class RequestingHost final : public source::PineStrategyHost {
public:
    RequestingHost(int last, const char* timeframe, bool lookahead) : last_(last) {
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        register_security_eval(0, timeframe, "1", lookahead, false);
    }
    int last_chart_bars() const override { return last_; }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        CHECK(complete);
        closes.push_back(bar.close);
        average = ema.compute(bar.close);
    }
    void on_source_bar(const Bar&) override {
        read.push_back(closes.empty() ? na<double>() : closes.back());
        averages.push_back(average);
    }
    ta::EMA ema{kLength};
    double average = na<double>();
    std::vector<double> closes, read, averages;

private:
    int last_;
};

struct Requested {
    const char* name;
    const char* timeframe;  // as the script writes it
    int last;               // what the script asks for
    const char* script_tf;  // of inputs of one minute
    std::vector<double> closes;  // that the request takes
    std::vector<double> read;    // its value on each bar of the script
    bool lookahead = false;
    bool rows = false;  // it has a feed of its own, a hundred above the chart
    bool before_1970 = false;  // the feed begins an hour before that year, so its times are negative
};

void requested_row(const Requested& asked) {
    row = asked.name;
    const int before = failures;
    auto bars = chart_feed();
    if (asked.before_1970)
        for (Bar& bar : bars) bar.timestamp -= 2 * kHour;
    RequestingHost host(asked.last, asked.timeframe, asked.lookahead);
    if (asked.rows) {
        std::vector<Bar> own;
        for (const Bar& bar : bars) {
            const double close = bar.close + 100.0;
            own.push_back(Bar{close, close, close, close, 1.0, bar.timestamp});
        }
        CHECK(host.set_native_security_feed(asked.timeframe, own.data(), static_cast<int>(own.size())));
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "1", asked.script_tf);
    CHECK(host.last_error().empty());
    CHECK(host.closes == asked.closes);
    CHECK(host.read == asked.read);
    // With one requested bar for each of the script's, their averages start together.
    if (asked.closes.size() == asked.read.size()) {
        std::vector<Bar> seen;
        for (const double close : asked.closes) seen.push_back(Bar{close, close, close, close, 1.0, 0});
        const auto expected = expected_ema(seen);
        CHECK(host.averages.size() == expected.size());
        for (std::size_t i = 0; i < host.averages.size() && i < expected.size(); ++i)
            CHECK(same(host.averages[i], expected[i]));
    }
    std::printf("%s [%s]\n", failures == before ? "PASS" : "FAIL", row);
}

// A script whose number of bars comes from its requests and its declaration.
using BarsAsked = source::PineStrategyHost::BarsAsked;

class AskingHost final : public source::PineStrategyHost {
public:
    AskingHost(std::vector<BarsAsked> requests, int declared)
        : requests_(std::move(requests)), declared_(declared) {
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }
    int last_chart_bars() const override { return chart_bars_asked_for(requests_, declared_); }
    void on_source_bar(const Bar&) override { ++bars; }
    int bars = 0;

private:
    std::vector<BarsAsked> requests_;
    int declared_;
};

struct Asked {
    const char* name;
    std::vector<BarsAsked> requests;
    int declared;  // 0 for a declaration without a number
    int bars;      // that the script runs on, of six of one minute
    std::string refused = {};  // the number that stops the run
};

void asked_row(const Asked& asked) {
    row = asked.name;
    const int before = failures;
    const auto bars = chart_feed();
    AskingHost host(asked.requests, asked.declared);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    CHECK(host.bars == asked.bars);
    CHECK(host.last_error() == (asked.refused.empty() ? std::string()
        : "Error before the first bar: Invalid value of the 'calc_bars_count' argument (" + asked.refused
            + ") in the 'request.security' function. It must be > 0."));
    std::printf("%s [%s]\n", failures == before ? "PASS" : "FAIL", row);
}

class SecurityHost final : public source::PineStrategyHost {
public:
    ta::EMA chart{kLength}, security{kLength};
    double plain = na<double>();
    std::vector<double> chart_values, plain_values, completed_closes, security_values;
    std::vector<std::int64_t> completed_opens;
    std::vector<bool> security_flags;

    SecurityHost() {
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        register_security_eval(0, "60", "15", false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        CHECK(id == 0);
        CHECK(complete);
        plain = bar.close;  // the plain request.security(close), gaps_off latch
        completed_opens.push_back(bar.timestamp);
        completed_closes.push_back(bar.close);
        security_flags.push_back(ta::ema_na_warmup_flag());
        security_values.push_back(security.compute(bar.close));
    }
    void on_source_bar(const Bar& bar) override {
        chart_values.push_back(chart.compute(bar.close));
        plain_values.push_back(plain);
    }
};

void security_row() {
    row = "d EXPECTATION: engine behaviour, not a TradingView measurement";
    const int before = failures;
    std::vector<Bar> bars;
    // The chart starts at 01:15; the requested series includes 01:00.
    for (int quarter = 4; quarter < 24; ++quarter) {
        const double close = 2.0 * quarter + 10.0;
        bars.push_back(Bar{close, close, close, close, 1.0,
                           quarter * 15 * kMinute});
    }
    const std::int64_t origin = bars.front().timestamp + 15 * kMinute;
    // expectation corrected: 02:00 -> 01:00, because the origin's date
    // includes every loaded hour from midnight.
    const std::int64_t first_whole = bars.front().timestamp;
    // expectation corrected: all chart bars -> bars from the declared origin, because
    // the script now begins there. Keep the full feed and the same requested buckets.
    const std::vector<Bar> chart_bars(bars.begin() + 1, bars.end());
    SecurityHost host;
    host.set_syminfo_metadata("series_origin_ms", static_cast<double>(origin));
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    CHECK(host.last_error().empty());
    CHECK(host.plain_values.size() == chart_bars.size());
    std::vector<Bar> expected_htf;
    // Independent whole-bucket OHLC close construction from synthetic inputs.
    for (std::int64_t open = first_whole;
         open + kHour <= bars.back().timestamp + 15 * kMinute; open += kHour) {
        const auto index = static_cast<std::size_t>(
            (open + kHour - 15 * kMinute - bars.front().timestamp) / (15 * kMinute));
        expected_htf.push_back(Bar{0, 0, 0, bars[index].close, 0, open});
    }
    const auto expected_security = expected_ema(expected_htf);
    CHECK(host.completed_opens.size() == expected_htf.size());
    CHECK(host.security_values.size() == expected_security.size());
    CHECK(host.completed_closes.size() == expected_htf.size());
    CHECK(host.security_flags.size() == expected_htf.size());
    for (std::size_t i = 0; i < host.completed_opens.size() && i < expected_htf.size(); ++i) {
        CHECK(host.completed_opens[i] == expected_htf[i].timestamp);
        CHECK(host.completed_closes[i] == expected_htf[i].close);
        CHECK(host.security_flags[i]);
        CHECK(same(host.security_values[i], expected_security[i]));
    }
    // The first close reaches the chart on the last child of the 01:00 hour.
    double expected_plain = na<double>();
    for (std::size_t i = 0; i < host.plain_values.size() && i < chart_bars.size(); ++i) {
        const auto close_time = chart_bars[i].timestamp + 15 * kMinute;
        if (close_time >= first_whole + kHour && close_time % kHour == 0)
            expected_plain = chart_bars[i].close;
        CHECK(same(host.plain_values[i], expected_plain));
    }
    const auto expected_chart = expected_ema(chart_bars);
    CHECK(host.chart_values.size() == expected_chart.size());
    for (std::size_t i = 0; i < host.chart_values.size() && i < expected_chart.size(); ++i)
        CHECK(same(host.chart_values[i], expected_chart[i]));
    std::printf("%s [%s]\n", failures == before ? "PASS" : "FAIL", row);
}
}  // namespace

int main() {
    // expectation corrected: an undeclared chart EMA read 8 11 18.5 18.25 30.125
    // 30.0625 (first value) -> na na 16 17 29.5 29.75 (SMA seed), because the
    // chart ta.ema default is now the SMA seed with nothing declared.
    chart_row("a undeclared SMA-seed definition", {});
    chart_row("b declared SMA-seed definition", {{"series_origin_ms", kHour}});
    // Earlier origins are accepted; they do not invent missing chart inputs.
    chart_row("b earlier declared origin", {{"series_origin_ms", kHour - 1}});
    for (double invalid : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(),
                           -std::numeric_limits<double>::infinity()}) {
        chart_row("c invalid origin leaves default", {{"series_origin_ms", invalid}});
        chart_row("c invalid origin leaves declaration",
                  {{"series_origin_ms", kHour}, {"series_origin_ms", invalid}});
    }
    // The feed closes at 8, 14, 26, 18, 42 and 30. Bars of two minutes close at 14, 18 and 30.
    constexpr double kSecond = kHour + kMinute, kFifth = kHour + 4 * kMinute;
    const std::vector<LastBars> asked{
        {"e nothing asked", 0, 6, "1", "1", {8, 14, 26, 18, 42, 30}, 5},
        {"e nothing asked, no timeframes", 0, 6, "", "", {8, 14, 26, 18, 42, 30}, 5},
        {"e all that there are", 6, 6, "", "", {8, 14, 26, 18, 42, 30}, 5},
        {"e more than there are", 7, 6, "1", "1", {8, 14, 26, 18, 42, 30}, 5},
        {"e the last four", 4, 6, "1", "1", {26, 18, 42, 30}, 3},
        {"e the last four, no timeframes", 4, 6, "", "", {26, 18, 42, 30}, 3},
        {"e chart bars count, not input bars", 2, 6, "1", "2", {18, 30}, 1},
        {"e an unfinished bar does not count", 1, 5, "1", "2", {18}, 0},
        {"e an origin before the last four", 4, 6, "1", "1", {26, 18, 42, 30}, 3, kSecond},
        {"e an origin within the last four", 4, 6, "1", "1", {42, 30}, 1, kFifth},
        {"e a live tail that ends here", 4, 6, "1", "1", {26, 18, 42, 30}, 3, 0.0, 6},
        {"e a live tail that ends later", 4, 6, "1", "1", {26, 18, 42, 30}, 7, 0.0, 10},
    };
    for (const LastBars& each : asked) last_bars_row(each);
    // A request of the chart's own bars has no bar before the script's first one.
    const std::vector<Requested> requested{
        {"f the chart's own bars", "1", 4, "1", {26, 18, 42, 30}, {26, 18, 42, 30}},
        {"f an empty text is the chart's timeframe", "", 4, "1", {26, 18, 42, 30}, {26, 18, 42, 30}},
        {"f the same length in other words", "60S", 4, "1", {26, 18, 42, 30}, {26, 18, 42, 30}},
        {"f with lookahead", "1", 4, "1", {26, 18, 42, 30}, {26, 18, 42, 30}, true},
        {"f before 1970", "1", 4, "1", {26, 18, 42, 30}, {26, 18, 42, 30}, false, false, true},
        {"f before 1970, with lookahead", "1", 4, "1", {26, 18, 42, 30}, {26, 18, 42, 30}, true, false, true},
        {"f chart bars of two inputs", "2", 2, "2", {18, 30}, {18, 30}},
        {"f a feed of its own", "1", 4, "1", {126, 118, 142, 130}, {126, 118, 142, 130}, false, true},
        {"f a feed of its own, with lookahead", "1", 4, "1",
         {126, 118, 142, 130}, {126, 118, 142, 130}, true, true},
        {"f a longer timeframe keeps the bars before", "2", 4, "1", {14, 18, 30}, {14, 18, 18, 30}},
        {"f nothing asked", "1", 0, "1", {8, 14, 26, 18, 42, 30}, {8, 14, 26, 18, 42, 30}},
    };
    for (const Requested& each : requested) requested_row(each);
    const std::vector<Asked> numbers{
        {"g the declaration alone", {}, 4, 6},
        {"g the larger of two requests", {{true, "1", 2}, {true, "1", 4}}, 0, 4},
        {"g more than the declaration", {{true, "1", 4}}, 2, 4},
        {"g less than the declaration", {{true, "1", 2}}, 4, 6},
        {"g the same in both", {{true, "1", 4}}, 4, 4},
        {"g more bars than any chart has", {{true, "1", 5000000000}}, 0, 6},
        {"g a second request without a number", {{true, "1", 4}, {true, "1", std::nullopt}}, 0, 6},
        {"g a first request without a number", {{true, "1", std::nullopt}, {true, "1", 4}}, 0, 6},
        {"g an empty text is the chart's timeframe", {{true, "", 4}}, 0, 4},
        {"g the same length in other words", {{true, "60S", 4}}, 0, 4},
        {"g a longer timeframe", {{true, "2", 4}}, 0, 6},
        {"g a longer timeframe needs no number", {{true, "2", std::nullopt}, {true, "1", 4}}, 0, 4},
        {"g another symbol", {{false, "1", 4}}, 0, 6},
        {"g another symbol needs no number", {{false, "1", std::nullopt}, {true, "1", 4}}, 0, 4},
        {"g no bars at all", {{true, "1", 0}}, 0, 0, "0"},
        {"g fewer than none", {{true, "1", -1}}, 0, 0, "-1"},
        {"g no bars at all beside a good number", {{true, "1", 4}, {true, "2", 0}}, 0, 0, "0"},
    };
    for (const Asked& each : numbers) asked_row(each);
    security_row();
    std::printf("series-origin host: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
