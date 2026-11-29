// test_finer_request_without_request_feed -- a request.security finer than
// the chart, on a run with no request feed attached, is served from the
// run's own input bars and its ta.ema keeps the seed from its first value.
//
// Target (one): what a plain request.security whose timeframe is finer than
// the chart's does today when the host attaches no request feed and the run's
// input is finer than the chart: the requested bars it is evaluated on and
// the seed of a ta.ema inside it.
//
// The requested-EMA rule gives a requested ta.ema TradingView's warm-up (na
// for length - 1 requested bars, then their simple average) only where the
// adapter starts the requested series itself: a request feed is attached and
// holds a bar before the run's first chart bar, and the requested timeframe
// is the chart's or coarser. This run has no request feed and its request is
// finer than the chart, so the row pins the other side of the rule: every
// requested bar is evaluated, from the input's first bar, and the EMA reads a
// number from the first requested bar on.
//
// The script the row stands for, on a 15-minute chart built by the engine
// from a 1-minute input, with nothing else attached, both requests with
// lookahead off:
//   c = request.security(syminfo.tickerid, "5", close)
//   e = request.security(syminfo.tickerid, "5", ta.ema(close, 3))
//
// The other shape of "no request feed" is a chart fed alone (input timeframe
// equal to the chart's): there the engine refuses a finer request and asks
// for finer bars. tests/test_security_finer_than_feed.cpp states that shape
// (test_chart_without_intrabar_bars_still_refuses); it is not repeated here.
//
// Invented bars, a symbol that trades all day (UTC, type crypto): two hours
// of 1-minute bars from Mon 2025-06-02 00:00Z. Every minute of one 5-minute
// bar carries one price, so requested bar n closes at 10 * n.
//
// Expected, on requested bars 1 .. 12: bar n opens 5 * (n - 1) minutes after
// the input's first bar and closes at 10 * n, and ta.ema(close, 3) is the
// first close on bar 1 and halfway between the close and the previous value
// after it (alpha = 2 / (3 + 1) = 0.5): 10, 15, 22.5, 31.25, 40.625, ...
// Every value is an exact double. The warm-up would read na, na, 20, 30, ...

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
constexpr int kInputMinutes = 120;
constexpr std::size_t kCheckedBars = 12;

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

// One lookahead_off evaluator on "5", finer than the 15-minute chart. It
// reads every completed requested bar once: its open, its close and
// ta.ema(close, 3). The host attaches no request feed.
class FinerRequestHarness : public pineforge::source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "5", input_tf_, false, false);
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

// One price per 5 minutes counted from Mon 2025-06-02 00:00Z: every minute of
// requested bar n carries 10 * n.
std::vector<Bar> minute_input() {
    const std::int64_t first = utc_ms(2025, 6, 2);
    std::vector<Bar> bars;
    for (int g = 0; g < kInputMinutes; ++g) {
        const double px = 10.0 * (1 + g / 5);
        bars.push_back(Bar{px, px, px, px, 1.0, first + g * kMinute});
    }
    return bars;
}

void test_finer_request_on_minute_input() {
    const std::int64_t first = utc_ms(2025, 6, 2);
    const auto input = minute_input();

    FinerRequestHarness h;
    strategy_set_syminfo_timezone(static_cast<pf_strategy_t>(&h), "UTC");
    strategy_set_syminfo_session(static_cast<pf_strategy_t>(&h), "24x7");
    strategy_set_syminfo_type(static_cast<pf_strategy_t>(&h), "crypto");
    // No request feed: the 1-minute input is all the run is given, and the
    // engine builds the 15-minute chart from it.
    h.run(input.data(), static_cast<int>(input.size()), "1", "15", false, 4,
          MagnifierDistribution::ENDPOINTS);
    CHECK(h.last_error().empty(), "the run succeeds");
    if (!h.last_error().empty()) std::printf("   engine error: %s\n", h.last_error().c_str());
    CHECK(h.chart_bars == static_cast<std::size_t>(kInputMinutes / 15),
          "the 15-minute chart has one bar per fifteen input minutes");

    CHECK(h.closes.size() >= kCheckedBars, "twelve requested bars complete");
    double want_ema = 0.0;
    for (std::size_t i = 0; i < kCheckedBars && i < h.closes.size(); ++i) {
        const double want_close = 10.0 * static_cast<double>(i + 1);
        // The first requested close, then halfway to each later close.
        want_ema = i == 0 ? want_close : want_ema + 0.5 * (want_close - want_ema);
        // The requested series is every 5-minute bar from the input's first
        // bar: none is left out and none is held back to a chart bar.
        CHECK(h.opens[i] == first + static_cast<std::int64_t>(i) * 5 * kMinute,
              "requested bar n opens 5 * (n - 1) minutes after the input's first bar");
        CHECK(same_value(h.closes[i], want_close),
              "requested bar n closes at 10 * n");
        if (!same_value(h.emas[i], want_ema)) {
            std::printf("FAIL: finer request, no request feed: requested bar %zu: "
                        "ta.ema(close, 3) reads %.17g, want %.17g (the first requested close, "
                        "then the recursion)\n", i + 1, h.emas[i], want_ema);
            ++failures;
        }
    }
}

}  // namespace

int main() {
    test_finer_request_on_minute_input();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_finer_request_without_request_feed passed.\n");
    return 0;
}
