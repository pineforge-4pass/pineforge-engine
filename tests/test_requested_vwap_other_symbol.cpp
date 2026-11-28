// test_requested_vwap_other_symbol -- a default-anchored ta.vwap requested
// from another symbol keeps that symbol's own nominal day, on a chart that
// has a native daily partition.
//
// The chart's native daily partition is the chart's: it dates the chart's own
// symbol. A request of another symbol runs on that symbol's clock, and its
// ta.vwap restarts on that clock's nominal day whatever the chart's daily bars
// are.
//
// The script the row stands for, on a 15-minute chart:
//   o = request.security("TEST:OTHER", "60", ta.vwap)
//
// Invented bars. The chart is the futures-like symbol of
// test_requested_vwap_day_partition: session 1700-1600 America/Chicago, a
// full session A, a session B halted after 12 hours, the reopen session C and
// two hours of a session D, with a native daily feed in which B and C are one
// daily bar. The other symbol has no declared clock, so its day is the UTC
// day. Its feed holds four hourly bars inside the chart's session C, across a
// UTC midnight, each of volume 1:
//   Wed 2025-06-04 22:00Z  100
//   Wed 2025-06-04 23:00Z  100
//   Thu 2025-06-05 00:00Z  300
//   Thu 2025-06-05 01:00Z  300
//
// Expected numbers:
//   the other symbol's nominal day (UTC)      100, 100, 300, 300
//   the chart's daily bar, if it applied      100, 100, 166.67, 200
// The chart's daily bar holds all four hours, so a ta.vwap dated by it would
// not restart at the UTC midnight.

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

#define CHECK(cond, row, tag) do { \
    if (!(cond)) { \
        std::printf("FAIL: %s: %s (line %d)\n", (row), (tag), __LINE__); \
        ++failures; \
    } \
} while (0)

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kBar = 15 * kMinute;
constexpr std::int64_t kHour = 60 * kMinute;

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

// One lookahead_off "60" evaluator of another symbol holding a
// default-anchored ta.vwap. The site passes the clock of the symbol it runs
// for, as a generated strategy does: inside the request that is the other
// symbol's.
class OtherSymbolVwapHarness : public pineforge::source::PineStrategyHost {
public:
    OtherSymbolVwapHarness() {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "TEST:OTHER", "60", input_tf_, false, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!opens.empty() && opens.back() == bar.timestamp) return;
        opens.push_back(bar.timestamp);
        clock_is_the_charts = clock_is_the_charts
            || (syminfo_.timezone == chart_timezone && syminfo_.session == chart_session);
        values.push_back(vwap_.compute(
            (bar.high + bar.low + bar.close) / 3.0, bar.volume, bar.timestamp,
            syminfo_.timezone, syminfo_.session));
    }
    void on_source_bar(const Bar&) override {}

    std::string chart_timezone;
    std::string chart_session;
    bool clock_is_the_charts = false;
    std::vector<std::int64_t> opens;
    std::vector<double> values;

private:
    ta::VWAP vwap_;
};

void append_session(std::vector<Bar>& bars, std::int64_t open_ms, int hours, double close,
                    double high, double volume) {
    for (std::int64_t t = open_ms; t < open_ms + hours * kHour; t += kBar) {
        bars.push_back(Bar{close, high, close, close, volume, t});
    }
}

void test_other_symbol_keeps_its_nominal_day() {
    const char* row = "other symbol";
    const int before = failures;
    const std::int64_t open_a = utc_ms(2025, 6, 2, 22);
    const std::int64_t open_b = utc_ms(2025, 6, 3, 22);
    const std::int64_t open_c = utc_ms(2025, 6, 4, 22);
    const std::int64_t open_d = utc_ms(2025, 6, 5, 22);
    std::vector<Bar> chart;
    append_session(chart, open_a, 23, 100.0, 100.0, 1.0);
    append_session(chart, open_b, 12, 200.0, 200.0, 0.25);
    append_session(chart, open_c, 23, 290.0, 320.0, 1.0);
    append_session(chart, open_d, 2, 400.0, 400.0, 1.0);
    // B and C are one daily bar: no stamp at C's open.
    const std::vector<Bar> daily = {Bar{100.0, 100.0, 100.0, 100.0, 92.0, open_a},
                                    Bar{200.0, 320.0, 200.0, 290.0, 104.0, open_b},
                                    Bar{400.0, 400.0, 400.0, 400.0, 8.0, open_d}};
    const double price[4] = {100.0, 100.0, 300.0, 300.0};
    std::vector<Bar> other;
    std::vector<std::int64_t> other_ends;
    for (int i = 0; i < 4; ++i) {
        const std::int64_t open = open_c + i * kHour;
        other.push_back(Bar{price[i], price[i], price[i], price[i], 1.0, open});
        other_ends.push_back(open + kHour);
    }

    OtherSymbolVwapHarness h;
    h.chart_timezone = "America/Chicago";
    h.chart_session = "1700-1600";
    strategy_set_syminfo_timezone(static_cast<pf_strategy_t>(&h), "America/Chicago");
    strategy_set_syminfo_session(static_cast<pf_strategy_t>(&h), "1700-1600");
    strategy_set_syminfo_type(static_cast<pf_strategy_t>(&h), "futures");
    CHECK(h.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size())),
          row, "the native daily feed is attached");
    CHECK(h.set_symbol_feed("TEST:OTHER", "60", other.data(), other_ends.data(),
                            static_cast<int>(other.size())),
          row, "the other symbol's hourly feed is attached");
    h.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false, 4,
          MagnifierDistribution::ENDPOINTS);
    CHECK(h.last_error().empty(), row, "the run succeeds");
    if (!h.last_error().empty()) std::printf("   engine error: %s\n", h.last_error().c_str());
    CHECK(h.chart_day_partition_installed(), row, "the chart has a native daily partition");
    CHECK(!h.clock_is_the_charts, row,
          "the request runs on the other symbol's clock, not the chart's");

    if (h.values.size() != 4) {
        std::printf("FAIL: %s: C4 NOT COMPARED: %zu requested bars of the other symbol were "
                    "evaluated, want 4\n", row, h.values.size());
        ++failures;
    }
    for (std::size_t i = 0; i < 4 && i < h.values.size(); ++i) {
        if (h.opens[i] != other[i].timestamp || !(h.values[i] == price[i])) {
            std::printf("FAIL: %s: C4 requested ta.vwap of the other symbol, hour %zu: reads "
                        "%.17g on the bar opening at %lld, want %.17g on %lld\n",
                        row, i + 1, h.values[i], static_cast<long long>(h.opens[i]), price[i],
                        static_cast<long long>(other[i].timestamp));
            ++failures;
        }
    }
    std::printf("test_other_symbol_keeps_its_nominal_day: %s\n",
                failures > before ? "FAIL" : "ok");
}

}  // namespace

int main() {
    test_other_symbol_keeps_its_nominal_day();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_requested_vwap_other_symbol passed.\n");
    return 0;
}
