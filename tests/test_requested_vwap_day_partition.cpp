// test_requested_vwap_day_partition -- a default-anchored ta.vwap inside
// request.security of the chart's own symbol restarts where the chart's own
// ta.vwap restarts.
//
// On an intraday chart with a native daily feed, the chart's day is the trade
// day of that feed's bars: a session a holiday halted and the reopen after it
// are one daily bar, so the chart's ta.vwap keeps accumulating across the
// reopen. A ta.vwap read through request.security(syminfo.tickerid, "60", ...)
// has the same anchor on TradingView. Reading the nominal session day there
// restarts it at the reopen, alone.
//
// The script each row stands for, on a 15-minute chart:
//   v    = ta.vwap
//   vH1  = request.security(syminfo.tickerid, "60", ta.vwap)
//   bias = not na(vH1) and close > vH1
//
// Invented bars of a futures-like symbol, session 1700-1600 America/Chicago
// (22:00Z to 21:00Z in June). Four sessions:
//   A  Mon 2025-06-02 22:00Z, 23 hours    every price 100, volume 1 a bar
//   B  Tue 06-03 22:00Z, halted after 12  every price 200, volume 0.25 a bar
//   C  Wed 06-04 22:00Z, 23 hours         close 290, high 320, low 290
//                                         (hlc3 = 300), volume 1 a bar
//   D  Thu 06-05 22:00Z, 2 hours          every price 400, volume 1 a bar
// The native daily feed holds three bars, stamped at the opens of A, B and D:
// B and C are one daily bar.
//
// Expected numbers. B holds 48 chart bars: sum(price * volume) = 48 * 50 =
// 2400 over a volume of 12. Each hour of C adds 4 * 300 = 1200 over 4.
//   one day across B and C (the rule)    hour 1 of C: 3600 / 16 = 225
//                                        hour 2 of C: 4800 / 20 = 240
//                                        hour 3 of C: 6000 / 24 = 250
//   a restart at C's open (nominal day)  300 on every hour of C
// Every value is an exact double. The close of C, 290, lies between the two
// candidates, so "close > vH1" is true under the rule and false on a restart.
//
// Rows:
//   R1  the requested ta.vwap reads 225, 240, 250 on the first hours of C
//   R2  the bias is true on the chart bars of C that carry those values
//   C1  the chart's own ta.vwap reads 225, 240, 250 on the same bars
//   C2  the boundary between A and B, two separate daily bars, restarts both
//   C3  a symbol trading around the clock, no daily feed: both contexts
//       restart at UTC midnight
//   C5  the same four sessions with no daily feed: both contexts restart at
//       C's open
// A request of another symbol is test_requested_vwap_other_symbol's target.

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

// One lookahead_off "60" evaluator of the chart's own symbol holding a
// default-anchored ta.vwap, and the chart's own ta.vwap beside it. Both sites
// pass the symbol's clock, as a generated strategy does.
class RequestedVwapHarness : public pineforge::source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!requested_opens.empty() && requested_opens.back() == bar.timestamp) return;
        requested_opens.push_back(bar.timestamp);
        requested.push_back(requested_vwap_.compute(
            (bar.high + bar.low + bar.close) / 3.0, bar.volume, bar.timestamp,
            syminfo_.timezone, syminfo_.session));
        latest_ = requested.back();
    }
    void on_source_bar(const Bar& bar) override {
        chart_opens.push_back(bar.timestamp);
        chart.push_back(chart_vwap_.compute(
            (bar.high + bar.low + bar.close) / 3.0, bar.volume, bar.timestamp,
            syminfo_.timezone, syminfo_.session));
        bias.push_back(!is_na(latest_) && bar.close > latest_);
    }

    std::vector<std::int64_t> requested_opens;
    std::vector<double> requested;
    std::vector<std::int64_t> chart_opens;
    std::vector<double> chart;
    std::vector<bool> bias;

private:
    ta::VWAP requested_vwap_;
    ta::VWAP chart_vwap_;
    double latest_ = na<double>();
};

void append_session(std::vector<Bar>& bars, std::int64_t open_ms, int hours, double close,
                    double high, double volume) {
    for (std::int64_t t = open_ms; t < open_ms + hours * kHour; t += kBar) {
        bars.push_back(Bar{close, high, close, close, volume, t});
    }
}

void run_row(RequestedVwapHarness& h, const char* row, const std::vector<Bar>& chart,
             const std::vector<Bar>& daily, const char* tz, const char* session,
             const char* type) {
    strategy_set_syminfo_timezone(static_cast<pf_strategy_t>(&h), tz);
    strategy_set_syminfo_session(static_cast<pf_strategy_t>(&h), session);
    strategy_set_syminfo_type(static_cast<pf_strategy_t>(&h), type);
    if (!daily.empty()) {
        CHECK(h.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size())),
              row, "the native daily feed is attached");
    }
    h.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false, 4,
          MagnifierDistribution::ENDPOINTS);
    CHECK(h.last_error().empty(), row, "the run succeeds");
    if (!h.last_error().empty()) std::printf("   engine error: %s\n", h.last_error().c_str());
    CHECK(h.chart_day_partition_installed() == !daily.empty(), row,
          "the run has a native daily partition exactly when a daily feed is attached");
}

// The value a series holds on the bar that opens at `open_ms`. A bar that is
// absent is a failed precondition, reported as such and never as a match.
void check_at(const char* row, const char* what, const std::vector<std::int64_t>& opens,
              const std::vector<double>& values, std::int64_t open_ms, double want) {
    for (std::size_t i = 0; i < opens.size() && i < values.size(); ++i) {
        if (opens[i] != open_ms) continue;
        if (!(values[i] == want)) {
            std::printf("FAIL: %s: %s reads %.17g, want %.17g\n", row, what, values[i], want);
            ++failures;
        }
        return;
    }
    std::printf("FAIL: %s: %s NOT COMPARED: no bar opens at %lld (%zu bars read), want %.17g\n",
                row, what, static_cast<long long>(open_ms), opens.size(), want);
    ++failures;
}

void check_bias(const RequestedVwapHarness& h, const char* row, const char* what,
                std::int64_t from_ms, std::int64_t to_ms, bool want) {
    int compared = 0;
    for (std::size_t i = 0; i < h.chart_opens.size() && i < h.bias.size(); ++i) {
        if (h.chart_opens[i] < from_ms || h.chart_opens[i] > to_ms) continue;
        ++compared;
        if (h.bias[i] != want) {
            std::printf("FAIL: %s: %s is %s on the chart bar %d minutes after the reopen, "
                        "want %s\n", row, what, h.bias[i] ? "true" : "false",
                        static_cast<int>((h.chart_opens[i] - (from_ms - kHour)) / kMinute),
                        want ? "true" : "false");
            ++failures;
        }
    }
    if (compared != 7) {
        std::printf("FAIL: %s: %s NOT COMPARED: %d chart bars in the window, want 7\n",
                    row, what, compared);
        ++failures;
    }
}

const std::int64_t kOpenA = utc_ms(2025, 6, 2, 22);
const std::int64_t kOpenB = utc_ms(2025, 6, 3, 22);
const std::int64_t kOpenC = utc_ms(2025, 6, 4, 22);
const std::int64_t kOpenD = utc_ms(2025, 6, 5, 22);

std::vector<Bar> futures_chart() {
    std::vector<Bar> bars;
    append_session(bars, kOpenA, 23, 100.0, 100.0, 1.0);
    append_session(bars, kOpenB, 12, 200.0, 200.0, 0.25);
    append_session(bars, kOpenC, 23, 290.0, 320.0, 1.0);
    append_session(bars, kOpenD, 2, 400.0, 400.0, 1.0);
    return bars;
}

// B and C are one daily bar: no stamp at C's open.
std::vector<Bar> futures_daily() {
    return {Bar{100.0, 100.0, 100.0, 100.0, 92.0, kOpenA},
            Bar{200.0, 320.0, 200.0, 290.0, 104.0, kOpenB},
            Bar{400.0, 400.0, 400.0, 400.0, 8.0, kOpenD}};
}

// R1, R2, C1 and C2: the run with the native daily partition.
void test_one_day_across_the_reopen() {
    const char* row = "daily partition";
    const int before = failures;
    RequestedVwapHarness h;
    run_row(h, row, futures_chart(), futures_daily(), "America/Chicago", "1700-1600", "futures");

    // R1: the requested ta.vwap accumulates from B's open on the hours of C.
    check_at(row, "R1 requested ta.vwap, hour 1 of the reopen session",
             h.requested_opens, h.requested, kOpenC, 225.0);
    check_at(row, "R1 requested ta.vwap, hour 2 of the reopen session",
             h.requested_opens, h.requested, kOpenC + kHour, 240.0);
    check_at(row, "R1 requested ta.vwap, hour 3 of the reopen session",
             h.requested_opens, h.requested, kOpenC + 2 * kHour, 250.0);

    // R2: close 290 above the requested value on the chart bars that carry
    // hour 1 and hour 2 of C: the seven bars from one hour after the reopen.
    check_bias(h, row, "R2 close > requested ta.vwap", kOpenC + kHour,
               kOpenC + kHour + 6 * kBar, true);

    // C1: the chart's own ta.vwap on the last chart bar of the same hours.
    check_at(row, "C1 chart ta.vwap, last bar of hour 1 of the reopen session",
             h.chart_opens, h.chart, kOpenC + 3 * kBar, 225.0);
    check_at(row, "C1 chart ta.vwap, last bar of hour 2 of the reopen session",
             h.chart_opens, h.chart, kOpenC + 7 * kBar, 240.0);
    check_at(row, "C1 chart ta.vwap, last bar of hour 3 of the reopen session",
             h.chart_opens, h.chart, kOpenC + 11 * kBar, 250.0);

    // C2: A and B are two daily bars, so both contexts restart at B's open.
    check_at(row, "C2 requested ta.vwap, last hour of the first session",
             h.requested_opens, h.requested, kOpenA + 22 * kHour, 100.0);
    check_at(row, "C2 requested ta.vwap, hour 1 of the halted session",
             h.requested_opens, h.requested, kOpenB, 200.0);
    check_at(row, "C2 chart ta.vwap, first bar of the halted session",
             h.chart_opens, h.chart, kOpenB, 200.0);
    std::printf("test_one_day_across_the_reopen: %s\n", failures > before ? "FAIL" : "ok");
}

// C5: the same sessions, no daily feed. The day is the nominal session day in
// both contexts, so both restart at C's open.
void test_no_daily_feed() {
    const char* row = "no daily feed";
    const int before = failures;
    RequestedVwapHarness h;
    run_row(h, row, futures_chart(), {}, "America/Chicago", "1700-1600", "futures");
    check_at(row, "C5 requested ta.vwap, hour 1 of the halted session",
             h.requested_opens, h.requested, kOpenB, 200.0);
    check_at(row, "C5 requested ta.vwap, hour 1 of the reopen session",
             h.requested_opens, h.requested, kOpenC, 300.0);
    check_at(row, "C5 requested ta.vwap, hour 3 of the reopen session",
             h.requested_opens, h.requested, kOpenC + 2 * kHour, 300.0);
    check_at(row, "C5 chart ta.vwap, last bar of hour 1 of the reopen session",
             h.chart_opens, h.chart, kOpenC + 3 * kBar, 300.0);
    check_bias(h, row, "C5 close > requested ta.vwap", kOpenC + kHour,
               kOpenC + kHour + 6 * kBar, false);
    std::printf("test_no_daily_feed: %s\n", failures > before ? "FAIL" : "ok");
}

// C3: 24x7, UTC, no daily feed. Mon 2025-06-02 at 100, then six hours of
// Tue 06-03 at 300: both contexts restart at UTC midnight.
void test_all_day_symbol() {
    const char* row = "24x7";
    const int before = failures;
    const std::int64_t first = utc_ms(2025, 6, 2);
    const std::int64_t second = utc_ms(2025, 6, 3);
    std::vector<Bar> chart;
    append_session(chart, first, 24, 100.0, 100.0, 1.0);
    append_session(chart, second, 6, 300.0, 300.0, 1.0);
    RequestedVwapHarness h;
    run_row(h, row, chart, {}, "UTC", "24x7", "crypto");
    check_at(row, "C3 requested ta.vwap, last hour of the first day",
             h.requested_opens, h.requested, first + 23 * kHour, 100.0);
    check_at(row, "C3 requested ta.vwap, hour 1 of the second day",
             h.requested_opens, h.requested, second, 300.0);
    check_at(row, "C3 chart ta.vwap, first bar of the second day",
             h.chart_opens, h.chart, second, 300.0);
    std::printf("test_all_day_symbol: %s\n", failures > before ? "FAIL" : "ok");
}

}  // namespace

int main() {
    test_one_day_across_the_reopen();
    test_no_daily_feed();
    test_all_day_symbol();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_requested_vwap_day_partition passed.\n");
    return 0;
}
