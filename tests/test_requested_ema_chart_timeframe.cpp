// test_requested_ema_chart_timeframe -- a ta.ema inside a request.security of
// the chart's own timeframe warms up from the first bar of the requested
// series.
//
// Target (one): the edge of the requested-EMA rule at the chart's timeframe.
// On a run whose request feed holds a bar before the run's first chart bar,
// the adapter gives a requested ta.ema TradingView's warm-up when the
// requested timeframe is the chart's or coarser: na for length - 1 requested
// bars, then the simple average of the first length values, then the
// recursion. "The chart's or coarser" includes the chart's own timeframe: a
// request equal to the chart's is inside the rule, not outside it.
//
// The script the row stands for, on a 15-minute chart with a 1-minute request
// feed, both requests with lookahead off:
//   c = request.security(syminfo.tickerid, "15", close)
//   e = request.security(syminfo.tickerid, "15", ta.ema(close, 3))
//
// Invented bars, a symbol that trades all day (UTC, type crypto). Every
// minute of one 15-minute bar carries one price, so requested bar n closes at
// 10 * n. The request feed also holds the day before the run's first chart
// bar at 999. The requested series must not see that day, and the rule needs
// it: it is what shows the adapter that the run is a window inside longer
// history. A request feed that starts at the first chart bar keeps the seed
// from the first requested value.
//
// Expected ta.ema(close, 3): na, na, 20, then 10 * (n - 1) on bar n. The seed
// from the first requested value would read 10, 15, 22.5, 31.25, ... instead.

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

int failures = 0;

#define CHECK(cond, tag) do { \
    if (!(cond)) { \
        std::printf("FAIL: %s (line %d)\n", (tag), __LINE__); \
        ++failures; \
    } \
} while (0)

constexpr std::int64_t kMinute = 60'000;
constexpr std::size_t kRequestedBars = 32;

// Unix ms of a UTC civil date-time (days_from_civil).
std::int64_t utc_ms(int y, int m, int d, int h = 0, int mi = 0) {
    y -= (m <= 2);
    const long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2) / 5
        + static_cast<unsigned>(d) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097L + static_cast<long>(doe) - 719468L;
    return (static_cast<std::int64_t>(days) * 86400 + h * 3600 + mi * 60) * 1000;
}

bool same_value(double a, double b) {
    if (is_na(a) || is_na(b)) return is_na(a) && is_na(b);
    return a == b;
}

// One lookahead_off evaluator on the chart's own timeframe. It reads every
// completed requested bar once: its open, its close and ta.ema(close, 3).
class ChartTimeframeEmaHarness : public pineforge::source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "15", input_tf_, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!opens.empty() && opens.back() == bar.timestamp) return;
        opens.push_back(bar.timestamp);
        closes.push_back(bar.close);
        emas.push_back(ema_.compute(bar.close));
    }
    void on_source_bar(const Bar&) override { ++chart_bars; }

    std::vector<std::int64_t> opens;
    std::vector<double> closes;
    std::vector<double> emas;
    std::size_t chart_bars = 0;

private:
    ta::EMA ema_{3};
};

// One price per 15 minutes counted from Mon 2025-06-02 00:00Z, the run's
// first chart bar: bar n carries 10 * n. The request feed also holds the day
// before at 999.
std::vector<Bar> quarter_hour_priced_bars(std::int64_t step_ms, bool with_earlier_day) {
    const std::int64_t first = utc_ms(2025, 6, 2);
    const std::int64_t begin = with_earlier_day ? first - 1440 * kMinute : first;
    const std::int64_t end = first
        + static_cast<std::int64_t>(kRequestedBars) * 15 * kMinute;
    std::vector<Bar> bars;
    for (std::int64_t t = begin; t < end; t += step_ms) {
        const double px = t < first
            ? 999.0 : 10.0 * (1 + static_cast<int>((t - first) / (15 * kMinute)));
        bars.push_back(Bar{px, px, px, px, 1.0, t});
    }
    return bars;
}

void test_chart_timeframe_15() {
    const auto chart = quarter_hour_priced_bars(15 * kMinute, false);
    const auto request_feed = quarter_hour_priced_bars(kMinute, true);
    CHECK(chart.size() == kRequestedBars, "the chart holds one bar per requested bar");
    // The evidence the rule asks for: feed bars before the first chart bar.
    CHECK(request_feed.front().timestamp < chart.front().timestamp,
          "the request feed holds bars before the run's first chart bar");

    ChartTimeframeEmaHarness h;
    strategy_set_syminfo_timezone(static_cast<pf_strategy_t>(&h), "UTC");
    strategy_set_syminfo_session(static_cast<pf_strategy_t>(&h), "24x7");
    strategy_set_syminfo_type(static_cast<pf_strategy_t>(&h), "crypto");
    CHECK(strategy_set_aux_security_feed(
              static_cast<pf_strategy_t>(&h),
              reinterpret_cast<const pf_bar_t*>(request_feed.data()),
              static_cast<int>(request_feed.size()), "1") == 0,
          "the 1-minute request feed is attached");
    h.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false, 4,
          MagnifierDistribution::ENDPOINTS);
    CHECK(h.last_error().empty(), "the run succeeds");
    if (!h.last_error().empty()) std::printf("   engine error: %s\n", h.last_error().c_str());
    CHECK(h.chart_bars == kRequestedBars, "every chart bar ran");

    // One requested bar per chart bar, each the chart bar itself.
    CHECK(h.closes.size() == kRequestedBars, "one requested bar per chart bar");
    for (std::size_t i = 0; i < kRequestedBars && i < h.closes.size(); ++i) {
        const double want_close = 10.0 * static_cast<double>(i + 1);
        // na for 2 requested bars, 20 on the third, then alpha = 0.5 over
        // closes that rise by 10: 10 * (n - 1) on bar n, every value exact.
        const double want_ema = i < 2 ? na<double>() : 10.0 * static_cast<double>(i);
        CHECK(h.opens[i] == chart[i].timestamp, "requested bar n is chart bar n");
        // The first requested close is the run's own, never the 999 of the
        // feed bars before the run's first chart bar.
        CHECK(same_value(h.closes[i], want_close),
              "the requested series starts at the run's first chart bar");
        if (!same_value(h.emas[i], want_ema)) {
            std::printf("FAIL: chart timeframe 15: requested bar %zu: ta.ema(close, 3) reads "
                        "%.17g, want %g (na for 2 requested bars, then their simple average)\n",
                        i + 1, h.emas[i], want_ema);
            ++failures;
        }
    }
}

}  // namespace

int main() {
    test_chart_timeframe_15();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_requested_ema_chart_timeframe passed.\n");
    return 0;
}
