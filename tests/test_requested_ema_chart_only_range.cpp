// test_requested_ema_chart_only_range -- a ta.ema inside request.security
// warms up on a declared chart-only range window.
//
// A range run computed from the chart feed alone has no bar before its first
// chart bar, on TradingView as in the engine: the requested series starts
// there too. A ta.ema(x, length) inside the request then follows the built-in
// rule for the first bars of a series: na for length - 1 requested bars, then
// the simple average of the first length values, then the recursion. The
// first-value seed answers a number on bars where TradingView answers na.
//
// The run states that it is such a window with the syminfo metadata key
// "security_chart_only_range" (a value above 0). The adapter reads no feed bar
// to decide it. The rule holds only while no request feed is attached; a run
// with a request feed keeps the answer its feed gives it, whatever the key.
//
// The scripts the rows stand for, on a 15-minute chart with no request feed:
//   R1  e = request.security(syminfo.tickerid, "D", ta.ema(close, 3))
//   R2  c = request.security(syminfo.tickerid, "D", close)
//       longOk = c > e, shortOk = not (c > e)
//   R3  e = request.security(syminfo.tickerid, "60", ta.ema(close, 5)),
//       lookahead off; ok = e >= e[1] and e[1] >= e[2] on the chart's bars
//   R4  R1's request on a chart that trades round the clock, type forex
//   R5  consistency: R1's and R2's requests on the same bars with
//       series_origin_ms alone (equal to the first chart bar) vs with
//       security_chart_only_range; every requested value, comparison and
//       negation on every chart bar is equal between the two runs
//   R6  the first 5-minute bucket opens at the range start of the 15-minute
//       chart. With either security_chart_only_range or series_origin_ms,
//       the requested EMA of length 3 reads na, na, 64, 72, 60.
//   R7  finer request whose first bucket opened before the range start under
//       series_origin_ms alone: a "10" request inside ta.ema(close, 3) on a
//       15-minute 24x7 UTC chart fed by 5-minute bars starting at 00:15 UTC
//       with series_origin_ms equal to that first chart bar cuts the 00:10
//       bucket and warms up from the 00:20 bucket (unlike
//       security_chart_only_range, which keeps the 00:10 bucket and seeds
//       from its close)
//
// Invented bars. Every bar of one requested bar carries one price, so the
// requested close is that price.
//
// Controls, same bars (the range-start flag's own warm-up is pinned by
// test_security_range_start_na_warmup and has no row here):
//   the origin declared and the range-start flag written 0, the new key
//     absent (what the reference driver writes when a request feed is
//     attached or the feed does not start on the origin): the first-value seed
//   a request feed attached that starts three days after the first chart
//     bar, with the key on and off: the first-value seed both times
//   a 5-minute request with only 15-minute input: the same refusal with
//     the key on and off, so neither run has a requested value to compare

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <utility>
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
constexpr std::int64_t kQuarter = 15 * kMinute;
constexpr std::int64_t kDay = 1440 * kMinute;
constexpr int kSessionBars = 26;
constexpr const char* kRangeKey = "security_chart_only_range";
constexpr const char* kWarmUp = "na for length - 1 requested bars, then their simple average";
constexpr const char* kFirstValue = "seeded with the first requested close";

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

// Equal within the rounding of one EMA step: alpha = 1/3 is no exact double.
bool same_value(double a, double b) {
    if (is_na(a) || is_na(b)) return is_na(a) && is_na(b);
    return std::fabs(a - b) <= 1e-9;
}

using Keys = std::vector<std::pair<const char*, double>>;

struct Market {
    const char* timezone;
    const char* session;
    const char* type;
};

const Market kStock{"America/New_York", "0930-1600", "stock"};
const Market kForex{"America/New_York", "1700-1700", "forex"};
const Market kCrypto{"UTC", "24x7", "crypto"};

// One lookahead_off request, registered at run time as a generated strategy
// registers it. It reads every completed requested bar once (its open, its
// close and ta.ema(close, length)), keeps the closes of the bars still in
// progress, and notes on every script pass the last completed EMA value: what
// the chart's bar carries.
class RequestHost : public pineforge::source::PineStrategyHost {
public:
    RequestHost(const char* tf, int length) : tf_(tf), ema_(length) {}

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, tf_, input_tf_, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0) return;
        if (!is_complete) {
            partial_closes.push_back(bar.close);
            return;
        }
        if (!opens.empty() && opens.back() == bar.timestamp) return;
        opens.push_back(bar.timestamp);
        closes.push_back(bar.close);
        carried_close_ = bar.close;
        carried_ = ema_.compute(bar.close);
        emas.push_back(carried_);
    }
    void on_source_bar(const Bar& bar) override {
        chart_opens.push_back(bar.timestamp);
        close_on_chart.push_back(carried_close_);
        on_chart.push_back(carried_);
    }

    std::vector<std::int64_t> chart_opens;
    std::vector<std::int64_t> opens;
    std::vector<double> closes;
    std::vector<double> emas;
    std::vector<double> partial_closes;
    std::vector<double> close_on_chart;
    std::vector<double> on_chart;

private:
    std::string tf_;
    ta::EMA ema_;
    double carried_close_ = na<double>();
    double carried_ = na<double>();
};

// Runs the chart with no request feed. Returns the run's error text, empty
// when it succeeded.
std::string run_chart_only(RequestHost& h, const std::vector<Bar>& chart, const Market& market,
                           const Keys& keys, const char* chart_tf = "15",
                           const char* input_tf = nullptr, bool magnified = false) {
    const auto s = static_cast<pf_strategy_t>(&h);
    strategy_set_syminfo_timezone(s, market.timezone);
    strategy_set_syminfo_session(s, market.session);
    strategy_set_syminfo_type(s, market.type);
    for (const auto& key : keys) strategy_set_syminfo_metadata(s, key.first, key.second);
    try {
        h.run(chart.data(), static_cast<int>(chart.size()), input_tf ? input_tf : chart_tf,
              chart_tf, magnified, 4, MagnifierDistribution::ENDPOINTS);
    } catch (const std::exception& error) {
        return std::string("exception: ") + error.what();
    }
    return h.last_error();
}

void expect_success(const std::string& error, const char* row) {
    CHECK(error.empty(), row, "the run succeeds");
    if (!error.empty()) std::printf("   engine error: %s\n", error.c_str());
}

void check_series(const RequestHost& h, const char* row, const double* want_close,
                  const double* want_ema, std::size_t count, const char* seeding) {
    CHECK(h.closes.size() >= count, row, "the requested bars complete");
    for (std::size_t i = 0; i < count && i < h.closes.size(); ++i) {
        CHECK(same_value(h.closes[i], want_close[i]), row,
              "a requested bar closes at its own price");
        if (!same_value(h.emas[i], want_ema[i])) {
            std::printf("FAIL: %s: requested bar %zu: ta.ema reads %g, want %g (%s)\n",
                        row, i + 1, h.emas[i], want_ema[i], seeding);
            ++failures;
        }
    }
}

// The 0930-1600 New York session is 13:30Z-20:00Z in June: 26 bars of 15
// minutes. Six sessions, Mon 2025-06-02 .. Fri 06-06 and Mon 06-09, one price
// per session. The sixth only completes the fifth and is never read.
const double kDailyClose[6] = {64.0, 96.0, 32.0, 80.0, 48.0, 112.0};

std::vector<Bar> daily_shape_chart() {
    const int day[6] = {2, 3, 4, 5, 6, 9};
    std::vector<Bar> bars;
    for (int s = 0; s < 6; ++s) {
        const std::int64_t open = utc_ms(2025, 6, day[s], 13, 30);
        const double px = kDailyClose[s];
        for (int b = 0; b < kSessionBars; ++b) {
            bars.push_back(Bar{px, px, px, px, 1.0, open + b * kQuarter});
        }
    }
    return bars;
}

// Requested daily closes 64, 96, 32, 80, 48 give ta.ema(close, 3), with
// alpha = 2 / (3 + 1) = 0.5 and every value an exact double:
//   warm-up            na, na, (64 + 96 + 32) / 3 = 64, 72, 60
//   first-value seed   64, 80, 56, 68, 58
const double kDailyWarmUp[5] = {na<double>(), na<double>(), 64.0, 72.0, 60.0};
const double kDailyFirstValue[5] = {64.0, 80.0, 56.0, 68.0, 58.0};

// R1. A daily request on a session-bound 15-minute chart.
void test_daily_request_warms_up() {
    const char* row = "R1 daily request";
    const int before = failures;
    // engine behaviour kept
    for (bool magnified : {false, true}) {
        RequestHost h("D", 3);
        expect_success(run_chart_only(h, daily_shape_chart(), kStock, {{kRangeKey, 1.0}},
                                      "15", nullptr, magnified), row);
        check_series(h, row, kDailyClose, kDailyWarmUp, 5, kWarmUp);
    }
    std::printf("test_daily_request_warms_up: %s\n", failures > before ? "FAIL" : "ok");
}

// R2. The filter built on R1's series: "requested daily close above requested
// daily EMA". A comparison with na is false, so before the seed the filter is
// false and its negation true. With the closes above:
//   warm-up            false, false, false (32 > 64), true (80 > 72), false
//   first-value seed   false (64 > 64), true (96 > 80), false, true, false
// The two differ on requested bar 2.
void test_daily_comparison_before_seed() {
    const char* row = "R2 daily comparison";
    const int before = failures;
    const bool want_above[5] = {false, false, false, true, false};
    RequestHost h("D", 3);
    expect_success(run_chart_only(h, daily_shape_chart(), kStock, {{kRangeKey, 1.0}}), row);
    CHECK(h.closes.size() >= 5, row, "the requested bars complete");
    for (std::size_t i = 0; i < 5 && i < h.closes.size(); ++i) {
        const bool above = !is_na(h.emas[i]) && h.closes[i] > h.emas[i];
        if (above != want_above[i]) {
            std::printf("FAIL: %s: requested bar %zu: close above EMA reads %s, want %s\n",
                        row, i + 1, above ? "true" : "false", want_above[i] ? "true" : "false");
            ++failures;
        }
        if (i < 2) {
            CHECK(is_na(h.emas[i]), row, "the EMA has no value before the seed");
            CHECK(!above, row, "the negated filter is true before the seed");
        }
    }
    std::printf("test_daily_comparison_before_seed: %s\n", failures > before ? "FAIL" : "ok");
}

// Two sessions, Mon 2025-06-02 and Tue 06-03, one price per hour counted from
// the session open (the session's seventh hour is 30 minutes long): 10 .. 70,
// then 80 .. 140. Requested bar n closes at 10 * n.
std::vector<Bar> hourly_shape_chart() {
    const int day[2] = {2, 3};
    std::vector<Bar> bars;
    for (int s = 0; s < 2; ++s) {
        const std::int64_t open = utc_ms(2025, 6, day[s], 13, 30);
        for (int b = 0; b < kSessionBars; ++b) {
            const double px = 10.0 * (1 + s * 7 + b / 4);
            bars.push_back(Bar{px, px, px, px, 1.0, open + b * kQuarter});
        }
    }
    return bars;
}

// R3. An hourly request with lookahead off, and a check that its value did
// not fall over three chart bars. ta.ema(close, 5), alpha = 2 / (5 + 1):
//   bars 1 .. 4   na
//   bar 5         (10 + 20 + 30 + 40 + 50) / 5 = 30
//   bar n > 5     10 * (n - 3) + (10 * n - 10 * (n - 3)) / 3 = 10 * (n - 2)
// The first-value seed reads 10 on bar 1 and a number on every bar after it.
// The fifth requested bar is chart bars 17 .. 20 of the run. Its value
// reaches the script on chart bar 20 or on the bar after it, so the first
// chart bar that carries a value is bar 20 or 21 (index 19 or 20), and the
// three-bar check is first true two chart bars later. Under the first-value
// seed the first carrying bar is bar 4 or 5.
void test_hourly_request_warms_up() {
    const char* row = "R3 hourly request";
    const int before = failures;
    double want_close[10];
    double want_ema[10];
    for (int n = 1; n <= 10; ++n) {
        want_close[n - 1] = 10.0 * n;
        want_ema[n - 1] = n < 5 ? na<double>() : 10.0 * (n - 2);
    }
    const auto chart = hourly_shape_chart();
    RequestHost h("60", 5);
    expect_success(run_chart_only(h, chart, kStock, {{kRangeKey, 1.0}}), row);
    check_series(h, row, want_close, want_ema, 10, kWarmUp);

    CHECK(h.on_chart.size() == chart.size(), row, "one script pass per chart bar");
    std::size_t first = h.on_chart.size();
    for (std::size_t k = 0; k < h.on_chart.size(); ++k) {
        if (!is_na(h.on_chart[k])) {
            first = k;
            break;
        }
    }
    if (first != 19 && first != 20) {
        std::printf("FAIL: %s: the first chart bar that carries a value is index %zu, "
                    "want 19 or 20 (where the fifth requested bar completes)\n", row, first);
        ++failures;
    }
    if (first < h.on_chart.size()) {
        CHECK(same_value(h.on_chart[first], 30.0), row,
              "the first carried value is the simple average of five requested closes");
    }
    std::size_t first_true = h.on_chart.size();
    for (std::size_t k = 2; k < h.on_chart.size(); ++k) {
        const double a = h.on_chart[k - 2];
        const double b = h.on_chart[k - 1];
        const double c = h.on_chart[k];
        if (!is_na(a) && !is_na(b) && !is_na(c) && c >= b && b >= a) {
            first_true = k;
            break;
        }
    }
    CHECK(first_true == first + 2, row,
          "the three-bar check is first true on the third chart bar that carries a value");
    std::printf("test_hourly_request_warms_up: %s\n", failures > before ? "FAIL" : "ok");
}

// 15-minute bars round the clock, Mon 2025-06-02 00:00Z .. Fri 06-06 23:45Z.
// The New York day turns at 17:00, which is 21:00Z in June. The first chart
// bar lies inside the session that opened on Sunday; its bars carry 40. The
// four whole sessions after it carry 64, 96, 32, 80, and the hours after
// Friday 21:00Z carry 48: they only complete the fourth and are never read.
std::vector<Bar> forex_shape_chart() {
    const std::int64_t first = utc_ms(2025, 6, 2);
    const std::int64_t first_whole = utc_ms(2025, 6, 2, 21);
    std::vector<Bar> bars;
    for (std::int64_t t = first; t < first + 5 * kDay; t += kQuarter) {
        const double px = t < first_whole ? 40.0 : kDailyClose[(t - first_whole) / kDay];
        bars.push_back(Bar{px, px, px, px, 1.0, t});
    }
    return bars;
}

// R4. A daily request on a chart that trades round the clock, type forex. The
// session in progress at the first chart bar gives no requested bar, with the
// key or without it, so the first requested close is 64 and never 40. Over
// 64, 96, 32, 80:
//   warm-up            na, na, 64, 72
//   first-value seed   64, 80, 56, 68
void test_round_the_clock_daily_request_warms_up() {
    const char* row = "R4 round-the-clock daily request";
    const int before = failures;
    RequestHost h("D", 3);
    expect_success(run_chart_only(h, forex_shape_chart(), kForex, {{kRangeKey, 1.0}}), row);
    check_series(h, row, kDailyClose, kDailyWarmUp, 4, kWarmUp);
    std::printf("test_round_the_clock_daily_request_warms_up: %s\n",
                failures > before ? "FAIL" : "ok");
}

// R5. Consistency: R1's and R2's requests on the same bars, run once with
// series_origin_ms alone (equal to the first chart bar) and once with the
// key R1 and R2 already use. Every requested value, every comparison and its
// negation, on every chart bar, must be equal between the two runs.
void test_origin_matches_chart_only_key() {
    const char* row = "R5 origin consistency";
    const int before = failures;
    const auto chart = daily_shape_chart();
    RequestHost by_origin("D", 3);
    RequestHost by_key("D", 3);
    expect_success(
        run_chart_only(by_origin, chart, kStock,
                       {{"series_origin_ms", static_cast<double>(chart.front().timestamp)}}),
        row);
    expect_success(
        run_chart_only(by_key, chart, kStock, {{kRangeKey, 1.0}}),
        row);

    CHECK(!by_origin.closes.empty(), row, "requested bars complete");
    CHECK(by_origin.opens.size() == by_key.opens.size(), row,
          "same count of completed requested bars");
    CHECK(by_origin.closes.size() == by_key.closes.size(), row,
          "same count of requested closes");
    CHECK(by_origin.emas.size() == by_key.emas.size(), row,
          "same count of requested EMAs");
    for (std::size_t i = 0; i < by_origin.opens.size()
                            && i < by_key.opens.size()
                            && i < by_origin.closes.size()
                            && i < by_key.closes.size()
                            && i < by_origin.emas.size()
                            && i < by_key.emas.size(); ++i) {
        CHECK(by_origin.opens[i] == by_key.opens[i], row,
              "requested bar open matches between origin and key runs");
        CHECK(same_value(by_origin.closes[i], by_key.closes[i]), row,
              "requested close matches between origin and key runs");
        CHECK(same_value(by_origin.emas[i], by_key.emas[i]), row,
              "requested EMA matches between origin and key runs");
        const bool origin_above =
            !is_na(by_origin.closes[i]) && !is_na(by_origin.emas[i])
            && by_origin.closes[i] > by_origin.emas[i];
        const bool key_above =
            !is_na(by_key.closes[i]) && !is_na(by_key.emas[i])
            && by_key.closes[i] > by_key.emas[i];
        CHECK(origin_above == key_above, row,
              "requested comparison matches between origin and key runs");
        CHECK((!origin_above) == (!key_above), row,
              "negated requested comparison matches between origin and key runs");
    }

    CHECK(by_origin.on_chart.size() == chart.size(), row,
          "origin run carries one EMA reading per chart bar");
    CHECK(by_key.on_chart.size() == chart.size(), row,
          "key run carries one EMA reading per chart bar");
    CHECK(by_origin.close_on_chart.size() == chart.size(), row,
          "origin run carries one close reading per chart bar");
    CHECK(by_key.close_on_chart.size() == chart.size(), row,
          "key run carries one close reading per chart bar");
    for (std::size_t k = 0; k < chart.size()
                            && k < by_origin.on_chart.size()
                            && k < by_key.on_chart.size()
                            && k < by_origin.close_on_chart.size()
                            && k < by_key.close_on_chart.size(); ++k) {
        CHECK(same_value(by_origin.close_on_chart[k], by_key.close_on_chart[k]), row,
              "carried daily close matches on every chart bar");
        CHECK(same_value(by_origin.on_chart[k], by_key.on_chart[k]), row,
              "carried daily EMA matches on every chart bar");
        const bool origin_above =
            !is_na(by_origin.close_on_chart[k]) && !is_na(by_origin.on_chart[k])
            && by_origin.close_on_chart[k] > by_origin.on_chart[k];
        const bool key_above =
            !is_na(by_key.close_on_chart[k]) && !is_na(by_key.on_chart[k])
            && by_key.close_on_chart[k] > by_key.on_chart[k];
        CHECK(origin_above == key_above, row,
              "carried comparison matches on every chart bar");
        CHECK((!origin_above) == (!key_above), row,
              "negated carried comparison matches on every chart bar");
    }
    std::printf("test_origin_matches_chart_only_key: %s\n",
                failures > before ? "FAIL" : "ok");
}

// R6. A finer "5" request inside ta.ema(close, 3) on a 15-minute chart fed by
// 5-minute bars (chart-only, no request feed) with series_origin_ms equal to
// the first bar:
//   - PineStrategyHost::set_syminfo_metadata (src/source/pine_strategy_host.cpp)
//     turns on security_range_start_na_warmup_ and sets
//     security_range_start_ms_ to the origin;
//   - PineStrategyHost::security_input_precedes_range_start
//     (src/source/pine_security_eval.cpp; runtime cursor in
//     PineRuntimeSecurityCursor::feed in src/source/pine_strategy_host.cpp)
//     cuts input bars whose requested bucket opened before the origin (here
//     every 5-minute bar opens at or after the origin, so none are cut);
//   - PineStrategyHost::security_ema_na_warmup
//     (src/source/pine_security_eval.cpp) returns true for every request
//     evaluator under security_range_start_na_warmup_, finer requests
//     included, so ta.ema(close, 3) over 64, 96, 32, 80, 48 reads na, na, 64,
//     72, 60;
//   - with the chart-only key or the origin, the first 5-minute bucket opens
//     at the range start and the requested EMA reads na, na, 64, 72, 60.
// measured on TradingView with owned scripts (2026-12-05)
void test_origin_finer_request_warms_up() {
    const char* row = "R6 origin finer request";
    const int before = failures;
    const std::int64_t first = utc_ms(2025, 6, 2, 13, 30);
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) {
        const double px = kDailyClose[i];
        bars.push_back(Bar{px, px, px, px, 1.0, first + i * 5 * kMinute});
    }
    RequestHost by_origin("5", 3);
    RequestHost by_key("5", 3);
    expect_success(
        run_chart_only(by_origin, bars, kStock,
                       {{"series_origin_ms", static_cast<double>(bars.front().timestamp)}},
                       "15", "5"),
        row);
    expect_success(
        run_chart_only(by_key, bars, kStock, {{kRangeKey, 1.0}}, "15", "5"),
        row);
    check_series(by_origin, row, kDailyClose, kDailyWarmUp, 5, kWarmUp);
    check_series(by_key, row, kDailyClose, kDailyWarmUp, 5, kWarmUp);
    std::printf("test_origin_finer_request_warms_up: %s\n",
                failures > before ? "FAIL" : "ok");
}

// R7. A finer "10" request inside ta.ema(close, 3) on a 15-minute 24x7 UTC
// chart fed by 5-minute bars (chart-only, no request feed), starting at
// Mon 2025-06-02 00:15 UTC with series_origin_ms equal to that first chart
// bar:
//   - the first 15-minute chart bar opens at 00:15 UTC, which lies inside the
//     10-minute UTC bucket that opened at 00:10 UTC (before 00:15 UTC);
//   - PineStrategyHost::security_input_precedes_range_start
//     (src/source/pine_security_eval.cpp) cuts every input bar whose
//     requested bucket opened before security_range_start_ms_ (pinned in
//     tests/test_security_range_start_bucket_gating.cpp:299-325 and
//     tests/test_security_range_start_bucket_gating.cpp:331-355), so the
//     00:15 UTC bar carrying 40 is left out and the first completed "10"
//     bucket opens at 00:20 UTC with close 64;
//   - PineStrategyHost::security_ema_na_warmup
//     (src/source/pine_security_eval.cpp) warms the kept series (64, 96, 32,
//     80, 48) as na, na, 64, 72, 60;
//   - with the chart-only key, the first 10-minute bucket opened at 00:10,
//     before the first chart bar at 00:15. The finer-request warm-up does not
//     apply: every requested bar is kept and the EMA seeds from the first close.
void test_origin_finer_request_cuts_first_bucket() {
    const char* row = "R7 origin finer request bucket cut";
    const int before = failures;
    const std::int64_t first = utc_ms(2025, 6, 2, 0, 15);
    // 12 five-minute bars (four complete 15-minute chart bars: 00:15 .. 01:00):
    //   00:15           -> 00:10 bucket (straddles 00:15 origin), price 40
    //   00:20, 00:25    -> 00:20 bucket, price 64
    //   00:30, 00:35    -> 00:30 bucket, price 96
    //   00:40, 00:45    -> 00:40 bucket, price 32
    //   00:50, 00:55    -> 00:50 bucket, price 80
    //   01:00, 01:05    -> 01:00 bucket, price 48
    //   01:10           -> 01:10 bucket (incomplete, 1 of 2 bars), price 112
    const double bucket_price[12] = {
        40.0,
        64.0, 64.0,
        96.0, 96.0,
        32.0, 32.0,
        80.0, 80.0,
        48.0, 48.0,
        112.0,
    };
    std::vector<Bar> bars;
    bars.reserve(12);
    for (int i = 0; i < 12; ++i) {
        const double px = bucket_price[i];
        bars.push_back(Bar{px, px, px, px, 1.0, first + i * 5 * kMinute});
    }
    RequestHost by_origin("10", 3);
    RequestHost by_key("10", 3);
    expect_success(
        run_chart_only(by_origin, bars, kCrypto,
                       {{"series_origin_ms", static_cast<double>(bars.front().timestamp)}},
                       "15", "5"),
        row);
    expect_success(
        run_chart_only(by_key, bars, kCrypto, {{kRangeKey, 1.0}}, "15", "5"),
        row);

    CHECK(by_origin.opens.size() == 5u, row,
          "five whole 10-minute buckets complete after the cut first bucket");
    for (std::size_t i = 0; i < 5u && i < by_origin.opens.size(); ++i) {
        const std::int64_t want_open = first + (5 + static_cast<std::int64_t>(i) * 10) * kMinute;
        CHECK(by_origin.opens[i] == want_open, row,
              "first completed bucket opens at 00:20 UTC, then every 10 minutes");
    }
    check_series(by_origin, row, kDailyClose, kDailyWarmUp, 5, kWarmUp);
    for (const double close : by_origin.closes) {
        CHECK(!same_value(close, 40.0), row,
              "cut bucket close 40 is absent from completed requested closes");
    }
    for (const double partial : by_origin.partial_closes) {
        CHECK(!same_value(partial, 40.0), row,
              "cut bucket close 40 is absent from partial requested closes");
    }

    const double want_key_close[6] = {40.0, 64.0, 96.0, 32.0, 80.0, 48.0};
    const double want_key_ema[6] = {40.0, 52.0, 74.0, 53.0, 66.5, 57.25};
    CHECK(by_key.closes.size() == 6u, row,
          "without series_origin_ms the straddling 00:10 bucket also completes");
    check_series(by_key, row, want_key_close, want_key_ema, 6, kFirstValue);
    std::printf("test_origin_finer_request_cuts_first_bucket: %s\n",
                failures > before ? "FAIL" : "ok");
}

// Control. Explicit opt-out of the chart-only requested EMA default: the
// series origin, the range-start flag as 0, and security_chart_only_range as 0.
// The requested EMA keeps the first-value seed.
void test_undeclared_run_keeps_first_value_seed() {
    const char* row = "control: origin declared, flag written 0, chart-only opt-out 0";
    const int before = failures;
    const auto chart = daily_shape_chart();
    RequestHost h("D", 3);
    expect_success(run_chart_only(
        h, chart, kStock,
        {{"series_origin_ms", static_cast<double>(chart.front().timestamp)},
         {"security_range_start_na_warmup", 0.0},
         {kRangeKey, 0.0}}), row);
    check_series(h, row, kDailyClose, kDailyFirstValue, 5, kFirstValue);
    std::printf("test_undeclared_run_keeps_first_value_seed: %s\n",
                failures > before ? "FAIL" : "ok");
}

// Control. A run with a request feed keeps its answer, with the key on and
// off. A daily chart of five bars, 24x7, UTC, type crypto, closing at 64, 96,
// 32, 80, 48 from Mon 2025-06-02. The 1-minute request feed starts on the
// fourth chart bar, three days after the first: it holds the 1440 minutes of
// each of the last two chart bars. Every minute but the day's last carries
// the chart close plus 1 (81, then 49), a price the chart never holds; the
// last minute carries the chart close.
// Expected: one requested bar per chart bar, and ta.ema(close, 3) seeded with
// the first requested close: 64, 80, 56, 68, 58.
// A reading of 81 or 49 on a bar still in progress can only come out of the
// request feed. When the run gives no such reading the row says NOT COMPARED
// for that part and does not count it.
void test_request_feed_ignores_key() {
    const char* row = "control: late request feed";
    const int before = failures;
    const std::int64_t first = utc_ms(2025, 6, 2);
    std::vector<Bar> chart;
    for (int d = 0; d < 5; ++d) {
        const double px = kDailyClose[d];
        chart.push_back(Bar{px, px, px, px, 1.0, first + d * kDay});
    }
    std::vector<Bar> request_feed;
    for (int d = 3; d < 5; ++d) {
        for (int m = 0; m < 1440; ++m) {
            const double px = m == 1439 ? kDailyClose[d] : kDailyClose[d] + 1.0;
            request_feed.push_back(Bar{px, px, px, px, 1.0, first + d * kDay + m * kMinute});
        }
    }
    CHECK(request_feed.front().timestamp == chart.front().timestamp + 3 * kDay, row,
          "the request feed starts three days after the first chart bar");
    for (const double key_value : {0.0, 1.0}) {
        RequestHost h("1D", 3);
        const auto s = static_cast<pf_strategy_t>(&h);
        strategy_set_syminfo_timezone(s, kCrypto.timezone);
        strategy_set_syminfo_session(s, kCrypto.session);
        strategy_set_syminfo_type(s, kCrypto.type);
        strategy_set_syminfo_metadata(s, kRangeKey, key_value);
        CHECK(strategy_set_aux_security_feed(
                  s, reinterpret_cast<const pf_bar_t*>(request_feed.data()),
                  static_cast<int>(request_feed.size()), "1") == 0,
              row, "the 1-minute request feed is attached");
        h.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D", false, 4,
              MagnifierDistribution::ENDPOINTS);
        expect_success(h.last_error(), row);
        CHECK(h.closes.size() == chart.size(), row, "one requested bar per chart bar");
        check_series(h, row, kDailyClose, kDailyFirstValue, 5, kFirstValue);
        std::size_t from_feed = 0;
        for (const double reading : h.partial_closes) {
            if (reading == 81.0 || reading == 49.0) ++from_feed;
        }
        if (from_feed == 0) {
            std::printf("NOT COMPARED: %s (key %g): no reading in progress at the request "
                        "feed's own price; readings in progress: %zu, at 81 or 49: %zu\n",
                        row, key_value, h.partial_closes.size(), from_feed);
        }
    }
    std::printf("test_request_feed_ignores_key: %s\n", failures > before ? "FAIL" : "ok");
}

// Control. With no finer input, the request is refused with the key on or off.
// When neither run completes a requested bar the row says NOT COMPARED.
void test_finer_request_unmoved() {
    const char* row = "control: finer request";
    const int before = failures;
    const auto chart = daily_shape_chart();
    RequestHost off("5", 3);
    RequestHost on("5", 3);
    const std::string off_error = run_chart_only(off, chart, kStock, {{kRangeKey, 0.0}});
    const std::string on_error = run_chart_only(on, chart, kStock, {{kRangeKey, 1.0}});
    CHECK(off_error == on_error, row, "the same error text with the key off and on");
    CHECK(off.emas.size() == on.emas.size(), row, "the same number of requested bars");
    if (off.emas.empty() && on.emas.empty()) {
        std::printf("NOT COMPARED: %s: no requested bar completed; key off: %zu (error \"%s\"), "
                    "key on: %zu (error \"%s\")\n", row, off.emas.size(), off_error.c_str(),
                    on.emas.size(), on_error.c_str());
    }
    for (std::size_t i = 0; i < off.emas.size() && i < on.emas.size(); ++i) {
        if (!same_value(off.emas[i], on.emas[i]) || !same_value(off.closes[i], on.closes[i])) {
            std::printf("FAIL: %s: requested bar %zu: ta.ema reads %g with the key on, "
                        "%g with it off\n", row, i + 1, on.emas[i], off.emas[i]);
            ++failures;
        }
    }
    std::printf("test_finer_request_unmoved: %s\n", failures > before ? "FAIL" : "ok");
}

void check_native_daily_pair(const char* row, int length, int earlier_days) {
    const int before = failures;
    const auto first = utc_ms(2025, 6, 2);
    std::vector<Bar> daily, chart;
    for (int day = -earlier_days; day < 49; ++day) {
        const auto stamp = first + day * kDay;
        const double px = 200.0 + day;
        daily.push_back({px, px, px, px, 1.0, stamp});
        if (day >= 0) chart.push_back({px - 50, px - 50, px - 50, px - 50, 1.0, stamp});
    }
    for (bool magnified : {false, true}) {
        RequestHost without("W", length), with("W", length);
        with.set_syminfo_metadata(kRangeKey, 1.0);
        for (auto* run : {&without, &with}) {
            // Hold the independent range-start declaration fixed in both runs.
            run->set_syminfo_metadata("security_range_start_na_warmup", 0.0);
            const auto s = static_cast<pf_strategy_t>(run);
            strategy_set_syminfo_timezone(s, kCrypto.timezone);
            strategy_set_syminfo_session(s, kCrypto.session);
            strategy_set_syminfo_type(s, kCrypto.type);
            if (!run->set_native_security_feed("D", daily.data(), static_cast<int>(daily.size()))) {
                std::printf("NOT COMPARED: %s: expected %zu daily bars, feed refused: %s\n",
                            row, daily.size(), run->last_error().c_str());
                ++failures;
                return;
            }
            run->run(chart.data(), static_cast<int>(chart.size()), "1D", "1D", magnified);
            if (!run->last_error().empty() || run->on_chart.size() != chart.size()
                || run->native_security_substitutions() == 0) {
                std::printf("NOT COMPARED: %s: expected %zu chart bars and native data, "
                            "got %zu bars, %lld substitutions, error '%s'\n", row, chart.size(),
                            run->on_chart.size(), static_cast<long long>(run->native_security_substitutions()),
                            run->last_error().c_str());
                ++failures;
                return;
            }
        }
        // same run without the key
        const auto native_subscription = [](const RequestHost& run) {
            const auto* spec = run.native_state().spec;
            return spec && spec->subscriptions.size() == 1;
        };
        const bool reference = native_subscription(without);
        if (!magnified && !reference) {
            std::printf("NOT COMPARED: %s: expected a native subscription without the key, got none\n", row);
            ++failures;
            return;
        }
        CHECK(native_subscription(with) == reference, row, "same native routing with the key");
        CHECK(!without.emas.empty() && std::isfinite(without.emas.front())
              && std::isfinite(without.on_chart.back()), row, "the native EMA reaches the chart");
        for (std::size_t i = 0; i < chart.size(); ++i) {
            if (without.chart_opens[i] != chart[i].timestamp || with.chart_opens[i] != chart[i].timestamp) {
                std::printf("NOT COMPARED: %s: expected chart open %lld, without %lld, with %lld\n",
                            row, static_cast<long long>(chart[i].timestamp),
                            static_cast<long long>(without.chart_opens[i]),
                            static_cast<long long>(with.chart_opens[i]));
                ++failures;
                return;
            }
            const double a = without.on_chart[i], b = with.on_chart[i];
            if (a != b && !(is_na(a) && is_na(b))) {
                std::printf("FAIL: %s: chart bar %zu, magnified %d: EMA without %g, with %g\n",
                            row, i, magnified, a, b);
                ++failures;
                break;
            }
        }
    }
    std::printf("%s: %s\n", row, failures > before ? "FAIL" : "ok");
}

// keeps the behaviour before the request-source rule: a chart-only key with
// a native daily feed still uses the chart-only requested EMA warm-up.
void test_chart_only_key_with_native_daily_feed() {
    const char* row = "chart-only key with native daily feed";
    const int before = failures;
    const auto chart = daily_shape_chart();
    const int day[5] = {2, 3, 4, 5, 6};
    std::vector<Bar> daily;
    for (int i = 0; i < 5; ++i) {
        const auto stamp = utc_ms(2025, 6, day[i], 13, 30);
        const double px = kDailyClose[i];
        daily.push_back({px, px, px, px, 1.0, stamp});
    }
    RequestHost h("D", 3);
    const auto s = static_cast<pf_strategy_t>(&h);
    strategy_set_syminfo_timezone(s, kStock.timezone);
    strategy_set_syminfo_session(s, kStock.session);
    strategy_set_syminfo_type(s, kStock.type);
    h.set_syminfo_metadata(kRangeKey, 1.0);
    if (!h.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size()))) {
        std::printf("NOT COMPARED: %s: daily feed refused: %s\n",
                    row, h.last_error().c_str());
        ++failures;
        return;
    }
    h.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false, 4,
          MagnifierDistribution::ENDPOINTS);
    expect_success(h.last_error(), row);
    check_series(h, row, kDailyClose, kDailyWarmUp, 5, kWarmUp);
    std::printf("test_chart_only_key_with_native_daily_feed: %s\n",
                failures > before ? "FAIL" : "ok");
}

}  // namespace

int main() {
    test_daily_request_warms_up();
    test_daily_comparison_before_seed();
    test_hourly_request_warms_up();
    test_round_the_clock_daily_request_warms_up();
    test_origin_matches_chart_only_key();
    test_origin_finer_request_warms_up();
    test_origin_finer_request_cuts_first_bucket();
    test_undeclared_run_keeps_first_value_seed();
    test_request_feed_ignores_key();
    test_finer_request_unmoved();
    // same run without the key
    check_native_daily_pair("native daily feed, weekly EMA", 3, 14);
    // same run without the key
    check_native_daily_pair("native daily feed, longer weekly EMA", 5, 35);
    test_chart_only_key_with_native_daily_feed();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_requested_ema_chart_only_range passed.\n");
    return 0;
}
