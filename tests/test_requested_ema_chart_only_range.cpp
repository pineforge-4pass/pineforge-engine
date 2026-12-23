// A fixed request's EMA warms up on its own closes, independent of the
// declared origin and the timing of any auxiliary bars.
//
// The rows whose expectation was corrected for #1380 are instances of the
// requested ta.ema warm-up measured on TradingView with owned scripts
// (2026-12-07): na until the length-th requested close, then their mean (see
// test_finer_request_ema_series_origin).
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
//       nothing declared; every requested value, comparison and negation on
//       every chart bar is equal between the two runs
//   R6  finer request under series_origin_ms alone: a "5" request inside
//       ta.ema(close, 3) on a 15-minute chart fed by 5-minute bars with
//       series_origin_ms equal to the first bar gives the same warm-up as
//       the same five-minute closes with nothing declared
//   R7  A 00:15 chart origin includes the 00:10 bucket of the same date.
//
// Invented bars. Every bar of one requested bar carries one price, so the
// requested close is that price.
//
// Controls, same bars:
//   the origin declared and the requests' start declared at the first bar
//     (what the reference driver writes when a request feed is attached or
//     the feed does not start on the origin): the same warm-up
//   a request feed attached that starts three days after the first chart
//     bar: three closes seed the series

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
constexpr const char* kWarmUp = "na for length - 1 requested bars, then their simple average";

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
    void on_source_bar(const Bar&) override {
        close_on_chart.push_back(carried_close_);
        on_chart.push_back(carried_);
    }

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
                           const char* input_tf = nullptr) {
    const auto s = static_cast<pf_strategy_t>(&h);
    strategy_set_syminfo_timezone(s, market.timezone);
    strategy_set_syminfo_session(s, market.session);
    strategy_set_syminfo_type(s, market.type);
    for (const auto& key : keys) strategy_set_syminfo_metadata(s, key.first, key.second);
    try {
        h.run(chart.data(), static_cast<int>(chart.size()), input_tf ? input_tf : chart_tf,
              chart_tf, false, 4, MagnifierDistribution::ENDPOINTS);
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
const double kDailyWarmUp[5] = {na<double>(), na<double>(), 64.0, 72.0, 60.0};

// R1. A daily request on a session-bound 15-minute chart.
void test_daily_request_warms_up() {
    const char* row = "R1 daily request";
    const int before = failures;
    RequestHost h("D", 3);
    expect_success(run_chart_only(h, daily_shape_chart(), kStock, {}), row);
    check_series(h, row, kDailyClose, kDailyWarmUp, 5, kWarmUp);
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
    expect_success(run_chart_only(h, daily_shape_chart(), kStock, {}), row);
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
    expect_success(run_chart_only(h, chart, kStock, {}), row);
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
// session in progress at the first chart bar gives no requested bar, so the
// first requested close is 64 and never 40. Over 64, 96, 32, 80:
//   warm-up            na, na, 64, 72
//   first-value seed   64, 80, 56, 68
void test_round_the_clock_daily_request_warms_up() {
    const char* row = "R4 round-the-clock daily request";
    const int before = failures;
    RequestHost h("D", 3);
    expect_success(run_chart_only(h, forex_shape_chart(), kForex, {}), row);
    check_series(h, row, kDailyClose, kDailyWarmUp, 4, kWarmUp);
    std::printf("test_round_the_clock_daily_request_warms_up: %s\n",
                failures > before ? "FAIL" : "ok");
}

// R5. Consistency: R1's and R2's requests on the same bars, run once with
// series_origin_ms alone (equal to the first chart bar) and once with nothing
// declared, as R1 and R2 run. Every requested value, every comparison and its
// negation, on every chart bar, must be equal between the two runs.
void test_origin_matches_no_declaration() {
    const char* row = "R5 origin consistency";
    const int before = failures;
    const auto chart = daily_shape_chart();
    RequestHost by_origin("D", 3);
    RequestHost undeclared("D", 3);
    expect_success(
        run_chart_only(by_origin, chart, kStock,
                       {{"series_origin_ms", static_cast<double>(chart.front().timestamp)}}),
        row);
    expect_success(run_chart_only(undeclared, chart, kStock, {}), row);

    CHECK(!by_origin.closes.empty(), row, "requested bars complete");
    CHECK(by_origin.opens.size() == undeclared.opens.size(), row,
          "same count of completed requested bars");
    CHECK(by_origin.closes.size() == undeclared.closes.size(), row,
          "same count of requested closes");
    CHECK(by_origin.emas.size() == undeclared.emas.size(), row,
          "same count of requested EMAs");
    for (std::size_t i = 0; i < by_origin.opens.size()
                            && i < undeclared.opens.size()
                            && i < by_origin.closes.size()
                            && i < undeclared.closes.size()
                            && i < by_origin.emas.size()
                            && i < undeclared.emas.size(); ++i) {
        CHECK(by_origin.opens[i] == undeclared.opens[i], row,
              "requested bar open matches between the two runs");
        CHECK(same_value(by_origin.closes[i], undeclared.closes[i]), row,
              "requested close matches between the two runs");
        CHECK(same_value(by_origin.emas[i], undeclared.emas[i]), row,
              "requested EMA matches between the two runs");
        const bool origin_above =
            !is_na(by_origin.closes[i]) && !is_na(by_origin.emas[i])
            && by_origin.closes[i] > by_origin.emas[i];
        const bool undeclared_above =
            !is_na(undeclared.closes[i]) && !is_na(undeclared.emas[i])
            && undeclared.closes[i] > undeclared.emas[i];
        CHECK(origin_above == undeclared_above, row,
              "requested comparison matches between the two runs");
        CHECK((!origin_above) == (!undeclared_above), row,
              "negated requested comparison matches between the two runs");
    }

    CHECK(by_origin.on_chart.size() == chart.size(), row,
          "origin run carries one EMA reading per chart bar");
    CHECK(undeclared.on_chart.size() == chart.size(), row,
          "undeclared run carries one EMA reading per chart bar");
    CHECK(by_origin.close_on_chart.size() == chart.size(), row,
          "origin run carries one close reading per chart bar");
    CHECK(undeclared.close_on_chart.size() == chart.size(), row,
          "undeclared run carries one close reading per chart bar");
    for (std::size_t k = 0; k < chart.size()
                            && k < by_origin.on_chart.size()
                            && k < undeclared.on_chart.size()
                            && k < by_origin.close_on_chart.size()
                            && k < undeclared.close_on_chart.size(); ++k) {
        CHECK(same_value(by_origin.close_on_chart[k], undeclared.close_on_chart[k]), row,
              "carried daily close matches on every chart bar");
        CHECK(same_value(by_origin.on_chart[k], undeclared.on_chart[k]), row,
              "carried daily EMA matches on every chart bar");
        const bool origin_above =
            !is_na(by_origin.close_on_chart[k]) && !is_na(by_origin.on_chart[k])
            && by_origin.close_on_chart[k] > by_origin.on_chart[k];
        const bool undeclared_above =
            !is_na(undeclared.close_on_chart[k]) && !is_na(undeclared.on_chart[k])
            && undeclared.close_on_chart[k] > undeclared.on_chart[k];
        CHECK(origin_above == undeclared_above, row,
              "carried comparison matches on every chart bar");
        CHECK((!origin_above) == (!undeclared_above), row,
              "negated carried comparison matches on every chart bar");
    }
    std::printf("test_origin_matches_no_declaration: %s\n",
                failures > before ? "FAIL" : "ok");
}

// R6. With the origin declared and without it the five-minute closes and the
// EMA seed are the same.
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
    RequestHost undeclared("5", 3);
    expect_success(
        run_chart_only(by_origin, bars, kStock,
                       {{"series_origin_ms", static_cast<double>(bars.front().timestamp)}},
                       "15", "5"),
        row);
    expect_success(run_chart_only(undeclared, bars, kStock, {}, "15", "5"), row);
    check_series(by_origin, row, kDailyClose, kDailyWarmUp, 5, kWarmUp);
    // expectation corrected: 64,80,56,68,58 -> na,na,64,72,60, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
    check_series(undeclared, row, kDailyClose, kDailyWarmUp, 5, kWarmUp);
    std::printf("test_origin_finer_request_warms_up: %s\n",
                failures > before ? "FAIL" : "ok");
}

// R7. The 00:10 bucket shares the origin's UTC date. Its one loaded
// child completes it and contributes to the first three-close seed.
void test_origin_finer_request_keeps_same_date_bucket() {
    const char* row = "R7 origin finer request on the same date";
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
    RequestHost undeclared("10", 3);
    expect_success(
        run_chart_only(by_origin, bars, kCrypto,
                       {{"series_origin_ms", static_cast<double>(bars.front().timestamp)}},
                       "15", "5"),
        row);
    expect_success(run_chart_only(undeclared, bars, kCrypto, {}, "15", "5"), row);

    // Derived, not measured. expectation corrected: 5 -> 6 closes and
    // first open 00:20 -> 00:10, because the origin rounds to midnight.
    CHECK(by_origin.opens.size() == 6u, row, "six completed ten-minute buckets");
    for (std::size_t i = 0; i < by_origin.opens.size(); ++i) {
        const std::int64_t want_open = first + (static_cast<std::int64_t>(i) * 10 - 5) * kMinute;
        CHECK(by_origin.opens[i] == want_open, row, "ten-minute opens from 00:10");
    }
    CHECK(by_origin.partial_closes == undeclared.partial_closes, row, "same partial closes");
    const double want_close[6] = {40.0, 64.0, 96.0, 32.0, 80.0, 48.0};
    // (40+64+96)/3 seeds the third bar. Each later step averages that EMA and the next close.
    // expectation corrected: 40,52,74,53,66.5,57.25 -> na,na,200/3,148/3,194/3,169/3, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
    const double want_ema[6] = {na<double>(), na<double>(), 200.0/3, 148.0/3, 194.0/3, 169.0/3};
    // expectation corrected: na,na,64,72,60 -> na,na,200/3,148/3,194/3,169/3,
    // because the first three closes are 40, 64 and 96.
    check_series(by_origin, row, want_close, want_ema, 6, kWarmUp);
    CHECK(undeclared.closes.size() == 6u, row, "both runs keep the same buckets");
    check_series(undeclared, row, want_close, want_ema, 6, kWarmUp);
    std::printf("test_origin_finer_request_keeps_same_date_bucket: %s\n",
                failures > before ? "FAIL" : "ok");
}

// Control. A declared start of the requests, beside the origin, does not change
// the requested EMA seed.
void test_declared_request_start_keeps_warmup() {
    const char* row = "control: origin and requests' start declared at the first bar";
    const int before = failures;
    const auto chart = daily_shape_chart();
    const auto first = static_cast<double>(chart.front().timestamp);
    RequestHost h("D", 3);
    expect_success(run_chart_only(
        h, chart, kStock,
        {{"series_origin_ms", first}, {"security_range_start_ms", first}}), row);
    // expectation corrected: 64,80,56,68,58 -> na,na,64,72,60, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
    check_series(h, row, kDailyClose, kDailyWarmUp, 5, kWarmUp);
    std::printf("test_declared_request_start_keeps_warmup: %s\n",
                failures > before ? "FAIL" : "ok");
}

// Control. A run with a request feed keeps its answer. A daily chart of five
// bars, 24x7, UTC, type crypto, closing at 64, 96, 32, 80, 48 from Mon
// 2025-06-02. The 1-minute request feed starts on the fourth chart bar, three
// days after the first: it holds the 1440 minutes of each of the last two
// chart bars. Every minute but the day's last carries the chart close plus 1
// (81, then 49), a price the chart never holds; the last minute carries the
// chart close.
// Expected: one requested close per chart bar; three closes seed the EMA.
// A reading of 81 or 49 on a bar still in progress can only come out of the
// request feed. When the run gives no such reading the row says NOT COMPARED
// for that part and does not count it.
void test_late_request_feed_keeps_warmup() {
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
    RequestHost h("1D", 3);
    const auto s = static_cast<pf_strategy_t>(&h);
    strategy_set_syminfo_timezone(s, kCrypto.timezone);
    strategy_set_syminfo_session(s, kCrypto.session);
    strategy_set_syminfo_type(s, kCrypto.type);
    CHECK(strategy_set_aux_security_feed(
              s, reinterpret_cast<const pf_bar_t*>(request_feed.data()),
              static_cast<int>(request_feed.size()), "1") == 0,
          row, "the 1-minute request feed is attached");
    h.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D", false, 4,
          MagnifierDistribution::ENDPOINTS);
    expect_success(h.last_error(), row);
    CHECK(h.closes.size() == chart.size(), row, "one requested bar per chart bar");
    // Derived, not measured. expectation corrected: 64,80,56,68,58 ->
    // na,na,64,72,60, because the fixed request waits for three closes.
    check_series(h, row, kDailyClose, kDailyWarmUp, 5, kWarmUp);
    std::size_t from_feed = 0;
    for (const double reading : h.partial_closes) {
        if (reading == 81.0 || reading == 49.0) ++from_feed;
    }
    if (from_feed == 0) {
        std::printf("NOT COMPARED: %s: no reading in progress at the request "
                    "feed's own price; readings in progress: %zu, at 81 or 49: %zu\n",
                    row, h.partial_closes.size(), from_feed);
    }
    std::printf("test_late_request_feed_keeps_warmup: %s\n", failures > before ? "FAIL" : "ok");
}

}  // namespace

int main() {
    test_daily_request_warms_up();
    test_daily_comparison_before_seed();
    test_hourly_request_warms_up();
    test_round_the_clock_daily_request_warms_up();
    test_origin_matches_no_declaration();
    test_origin_finer_request_warms_up();
    test_origin_finer_request_keeps_same_date_bucket();
    test_declared_request_start_keeps_warmup();
    test_late_request_feed_keeps_warmup();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_requested_ema_chart_only_range passed.\n");
    return 0;
}
