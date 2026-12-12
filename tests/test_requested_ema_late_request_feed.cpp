// test_requested_ema_late_request_feed -- a ta.ema inside request.security
// keeps the seed from its first requested value when the request feed holds
// no bar before the run's first chart bar.
//
// The adapter warms a requested ta.ema up as TradingView does (na for
// length - 1 requested bars, then their simple average) when the run is a
// window inside longer history: the requested series then starts at the
// run's first chart bar and has no bar before its first one. What shows the
// longer history is the request feed, by holding bars before the first chart
// bar. It is the evidence the adapter already asks for before it leaves a
// requested bar out at the start of a run. That warm-up applies on 15-minute
// and 5-minute charts; see the last paragraph of this comment.
//
// A request feed that starts after the first chart bar shows no such history.
// The adapter then keeps every requested bar, and the EMA over them has to
// keep the seed it had before the warm-up rule: its first requested value.
//
// The script the row stands for, on a 1D chart with a 60-minute request feed:
//   c = request.security(syminfo.tickerid, "1D", close)
//   e = request.security(syminfo.tickerid, "1D", ta.ema(close, 3))
//
// Invented bars, 24x7, UTC, type crypto. Six daily chart bars from Mon
// 2025-06-02 close at 64, 96, 32, 80, 48, 112. The request feed starts on
// Thu 06-05, the fourth chart bar: it holds the 24 hours of each of the last
// three chart bars at that bar's price, and nothing earlier.
//
// Expected: one requested bar per chart bar, all six, and ta.ema(close, 3)
// seeded with the first close (alpha = 2 / (3 + 1) = 0.5):
//   64, 80, 56, 68, 58, 85
// The warm-up would read na, na, (64 + 96 + 32) / 3 = 64, 72, 60, 86.
//
// No TradingView side: a value no one measured. The chart is daily, and the
// request chart-start rules, the requested ta.ema warm-up among them, were
// measured on 15-minute and 5-minute charts only (chart_takes_pre_chart_rules).
// A daily chart keeps the earlier feed-layout seed, and no dated capture covers it.

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pineforge;

namespace {

int failures = 0;

#define CHECK(cond, tag) do { \
    if (!(cond)) { \
        std::printf("FAIL: late request feed: %s (line %d)\n", (tag), __LINE__); \
        ++failures; \
    } \
} while (0)

constexpr std::int64_t kHour = 3'600'000;
constexpr std::int64_t kDay = 24 * kHour;
constexpr int kChartBars = 6;
constexpr int kFirstFedChartBar = 3;

// Unix ms of a UTC civil date at 00:00 (days_from_civil).
std::int64_t utc_day_ms(int y, int m, int d) {
    y -= (m <= 2);
    const long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2) / 5
        + static_cast<unsigned>(d) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097L + static_cast<long>(doe) - 719468L;
    return static_cast<std::int64_t>(days) * kDay;
}

bool same_value(double a, double b) {
    if (is_na(a) || is_na(b)) return is_na(a) && is_na(b);
    return a == b;
}

// One request of the chart's own timeframe, registered at run time as a
// generated strategy registers it. It reads every completed requested bar
// once: its open, its close and ta.ema(close, 3).
class ChartTimeframeEmaHost : public pineforge::source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1D", input_tf_, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!opens.empty() && opens.back() == bar.timestamp) return;
        opens.push_back(bar.timestamp);
        closes.push_back(bar.close);
        emas.push_back(ema_.compute(bar.close));
    }
    void on_source_bar(const Bar&) override {}

    std::vector<std::int64_t> opens;
    std::vector<double> closes;
    std::vector<double> emas;

private:
    ta::EMA ema_{3};
};

void test_late_request_feed() {
    const double chart_close[kChartBars] = {64.0, 96.0, 32.0, 80.0, 48.0, 112.0};
    // e1 = 64, then e = (e + close) / 2: every value an exact double.
    const double want_ema[kChartBars] = {64.0, 80.0, 56.0, 68.0, 58.0, 85.0};
    const std::int64_t first = utc_day_ms(2025, 6, 2);

    std::vector<Bar> chart;
    for (int d = 0; d < kChartBars; ++d) {
        const double px = chart_close[d];
        chart.push_back(Bar{px, px, px, px, 1.0, first + d * kDay});
    }
    std::vector<Bar> request_feed;
    for (int d = kFirstFedChartBar; d < kChartBars; ++d) {
        const double px = chart_close[d];
        for (int h = 0; h < 24; ++h) {
            request_feed.push_back(Bar{px, px, px, px, 1.0, first + d * kDay + h * kHour});
        }
    }
    CHECK(request_feed.front().timestamp > chart.front().timestamp,
          "the request feed starts after the first chart bar");

    ChartTimeframeEmaHost h;
    strategy_set_syminfo_timezone(static_cast<pf_strategy_t>(&h), "UTC");
    strategy_set_syminfo_session(static_cast<pf_strategy_t>(&h), "24x7");
    strategy_set_syminfo_type(static_cast<pf_strategy_t>(&h), "crypto");
    CHECK(strategy_set_aux_security_feed(
              static_cast<pf_strategy_t>(&h),
              reinterpret_cast<const pf_bar_t*>(request_feed.data()),
              static_cast<int>(request_feed.size()), "60") == 0,
          "the 60-minute request feed is attached");
    h.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D", false, 4,
          MagnifierDistribution::ENDPOINTS);
    CHECK(h.last_error().empty(), "the run succeeds");
    if (!h.last_error().empty()) std::printf("   engine error: %s\n", h.last_error().c_str());

    // Every chart bar is kept: the requested series is the chart's own, from
    // its first bar, three bars before the request feed has one.
    CHECK(h.closes.size() == chart.size(), "one requested bar per chart bar");
    for (std::size_t i = 0; i < chart.size() && i < h.closes.size(); ++i) {
        CHECK(h.opens[i] == chart[i].timestamp, "a requested bar opens with its chart bar");
        CHECK(same_value(h.closes[i], chart_close[i]),
              "a requested bar closes at its chart bar's close");
        if (!same_value(h.emas[i], want_ema[i])) {
            std::printf("FAIL: late request feed: requested bar %zu: ta.ema(close, 3) reads %g, "
                        "want %g (seeded with the first requested close)\n",
                        i + 1, h.emas[i], want_ema[i]);
            ++failures;
        }
    }
    std::printf("test_late_request_feed: %s\n", failures ? "FAIL" : "ok");
}

}  // namespace

int main() {
    test_late_request_feed();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_requested_ema_late_request_feed passed.\n");
    return 0;
}
