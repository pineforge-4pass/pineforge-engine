// test_requested_ema_builtins -- the EMAs inside ta.macd, ta.kc and ta.tsi
// warm up from the first bar of the requested series when the built-in is
// evaluated inside request.security.
//
// Target (one): the requested-EMA rule reaches the EMA-based built-ins other
// than ta.ema. On a run whose request feed holds a bar before the run's first
// chart bar, the adapter gives every EMA of a request of the chart's
// timeframe or coarser TradingView's warm-up: na for length - 1 inputs, then
// the simple average of the first length inputs, then the recursion. ta.macd
// holds three EMAs, ta.kc two and ta.tsi four; each of them must follow the
// rule, as a plain ta.ema does.
//
// The script the row stands for, on a 15-minute chart with a 1-minute request
// feed, three request sites of timeframe "60", lookahead off:
//   [m, s, h] = request.security(syminfo.tickerid, "60", ta.macd(close, 3, 7, 3))
//   [b, u, l] = request.security(syminfo.tickerid, "60", ta.kc(close, 3, 2))
//   t         = request.security(syminfo.tickerid, "60", ta.tsi(close, 3, 3))
// Each site has its own evaluator and its own record here: one site's bars
// never answer for another's.
//
// Invented bars, a symbol that trades all day (UTC, type crypto). Every
// minute of requested bar n (n = 1, 2, ...) opens and closes at 10 * n, with
// a high of 11 * n and a low of 9 * n. The request feed also holds the day
// before the run's first chart bar at 999. No requested series sees that day,
// and the rule needs it: it is what shows the adapter that the run is a
// window inside longer history.
//
// Expected values on requested bars 1 .. 10, all exact doubles:
//
// ta.macd(close, 3, 7, 3). The fast EMA reads 10 * (n - 1) from bar 3 and the
// slow EMA 10 * n - 30 from bar 7 (its seed is (10 + .. + 70) / 7 = 40), so
// the line is 20 from bar 7. The signal EMA has its first input on bar 7: it
// is na on bars 7 and 8 and (20 + 20 + 20) / 3 = 20 from bar 9, where the
// histogram is 0.
//
// ta.kc(close, 3, 2), true range. The basis is ta.ema(close, 3): na, na, then
// 10 * (n - 1). The true range against the previous close is na on bar 1 and
// n + 10 on bars 2 .. 10 (the high is 11 * n and the previous close
// 10 * (n - 1)). Its EMA has its first input on bar 2: na on bars 2 and 3,
// (12 + 13 + 14) / 3 = 13 on bar 4, then n + 9. The bands exist from bar 4:
// upper 12 * n + 8, lower 8 * n - 28.
//
// ta.tsi(close, 3, 3). The change is na on bar 1 and 10 from bar 2. Its long
// EMA has three inputs on bar 4 and the short EMA over it three on bar 6, so
// the index is na on bars 1 .. 5 and 10 / 10 = 1 from bar 6.
//
// With the seed from the first requested value instead, the MACD line reads
// 14.81689453125 on bar 7, the upper band 57.75 on bar 4 and the index 1 on
// bar 2.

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
constexpr std::size_t kCheckedBars = 10;
constexpr int kRequestedHours = 12;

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

// Three lookahead_off evaluators on "60", one per built-in. Each reads every
// completed requested bar of its own site once and keeps its own record.
class RequestedBuiltinsHarness : public pineforge::source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, false, false);
        register_security_eval(1, "60", input_tf_, false, false);
        register_security_eval(2, "60", input_tf_, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (!is_complete) return;
        if (sec_id == 0) {
            evaluate_macd_site(bar);
        } else if (sec_id == 1) {
            evaluate_kc_site(bar);
        } else if (sec_id == 2) {
            evaluate_tsi_site(bar);
        } else {
            ++other_sites;
        }
    }
    void on_source_bar(const Bar&) override {}

    std::vector<std::int64_t> macd_opens;
    std::vector<ta::MACDResult> macd;
    std::vector<std::int64_t> kc_opens;
    std::vector<ta::KCResult> kc;
    std::vector<std::int64_t> tsi_opens;
    std::vector<double> tsi;
    long long other_sites = 0;

private:
    // request.security(syminfo.tickerid, "60", ta.macd(close, 3, 7, 3))
    void evaluate_macd_site(const Bar& bar) {
        if (!macd_opens.empty() && macd_opens.back() == bar.timestamp) return;
        macd_opens.push_back(bar.timestamp);
        macd.push_back(macd_.compute(bar.close));
    }
    // request.security(syminfo.tickerid, "60", ta.kc(close, 3, 2))
    void evaluate_kc_site(const Bar& bar) {
        if (!kc_opens.empty() && kc_opens.back() == bar.timestamp) return;
        kc_opens.push_back(bar.timestamp);
        kc.push_back(kc_.compute(bar.close, bar.high, bar.low, bar.close));
    }
    // request.security(syminfo.tickerid, "60", ta.tsi(close, 3, 3))
    void evaluate_tsi_site(const Bar& bar) {
        if (!tsi_opens.empty() && tsi_opens.back() == bar.timestamp) return;
        tsi_opens.push_back(bar.timestamp);
        tsi.push_back(tsi_.compute(bar.close));
    }

    ta::MACD macd_{3, 7, 3};
    ta::KC kc_{3, 2.0};
    ta::TSI tsi_{3, 3};
};

// One requested hour after another from Mon 2025-06-02 00:00Z, the run's
// first chart bar: every bar of hour n opens and closes at 10 * n, with a
// high of 11 * n and a low of 9 * n. The request feed also holds the day
// before at 999.
std::vector<Bar> hourly_priced_bars(std::int64_t step_ms, bool with_earlier_day) {
    const std::int64_t first = utc_ms(2025, 6, 2);
    const std::int64_t begin = with_earlier_day ? first - 1440 * kMinute : first;
    const std::int64_t end = first + kRequestedHours * 60 * kMinute;
    std::vector<Bar> bars;
    for (std::int64_t t = begin; t < end; t += step_ms) {
        if (t < first) {
            bars.push_back(Bar{999.0, 999.0, 999.0, 999.0, 1.0, t});
            continue;
        }
        const double n = 1.0 + static_cast<double>((t - first) / (60 * kMinute));
        bars.push_back(Bar{10.0 * n, 11.0 * n, 9.0 * n, 10.0 * n, 1.0, t});
    }
    return bars;
}

void report(const char* built_in, std::size_t bar, const char* field, double got,
            double want) {
    std::printf("FAIL: %s: requested bar %zu: %s reads %.17g, want %g\n", built_in, bar,
                field, got, want);
    ++failures;
}

// Requested bar n of a site is the n-th hour of the run: its label says so.
void check_labels(const std::vector<std::int64_t>& opens, const char* built_in) {
    const std::int64_t first = utc_ms(2025, 6, 2);
    CHECK(opens.size() >= kCheckedBars, built_in);
    for (std::size_t i = 0; i < kCheckedBars && i < opens.size(); ++i) {
        if (opens[i] != first + static_cast<std::int64_t>(i) * 60 * kMinute) {
            std::printf("FAIL: %s: requested bar %zu is not hour %zu of the run\n", built_in,
                        i + 1, i + 1);
            ++failures;
        }
    }
}

void check_macd(const RequestedBuiltinsHarness& h) {
    const char* built_in = "ta.macd(close, 3, 7, 3)";
    const int before = failures;
    check_labels(h.macd_opens, built_in);
    for (std::size_t i = 0; i < kCheckedBars && i < h.macd.size(); ++i) {
        const std::size_t n = i + 1;
        const double want_line = n < 7 ? na<double>() : 20.0;
        const double want_signal = n < 9 ? na<double>() : 20.0;
        const double want_histogram = n < 9 ? na<double>() : 0.0;
        if (!same_value(h.macd[i].macd_line, want_line))
            report(built_in, n, "the line", h.macd[i].macd_line, want_line);
        if (!same_value(h.macd[i].signal_line, want_signal))
            report(built_in, n, "the signal", h.macd[i].signal_line, want_signal);
        if (!same_value(h.macd[i].histogram, want_histogram))
            report(built_in, n, "the histogram", h.macd[i].histogram, want_histogram);
    }
    std::printf("check_macd: %s\n", failures > before ? "FAIL" : "ok");
}

void check_kc(const RequestedBuiltinsHarness& h) {
    const char* built_in = "ta.kc(close, 3, 2)";
    const int before = failures;
    check_labels(h.kc_opens, built_in);
    for (std::size_t i = 0; i < kCheckedBars && i < h.kc.size(); ++i) {
        const std::size_t n = i + 1;
        const double bar = static_cast<double>(n);
        const double want_basis = n < 3 ? na<double>() : 10.0 * (bar - 1.0);
        const double want_upper = n < 4 ? na<double>() : 12.0 * bar + 8.0;
        const double want_lower = n < 4 ? na<double>() : 8.0 * bar - 28.0;
        if (!same_value(h.kc[i].middle, want_basis))
            report(built_in, n, "the basis", h.kc[i].middle, want_basis);
        if (!same_value(h.kc[i].upper, want_upper))
            report(built_in, n, "the upper band", h.kc[i].upper, want_upper);
        if (!same_value(h.kc[i].lower, want_lower))
            report(built_in, n, "the lower band", h.kc[i].lower, want_lower);
    }
    std::printf("check_kc: %s\n", failures > before ? "FAIL" : "ok");
}

void check_tsi(const RequestedBuiltinsHarness& h) {
    const char* built_in = "ta.tsi(close, 3, 3)";
    const int before = failures;
    check_labels(h.tsi_opens, built_in);
    for (std::size_t i = 0; i < kCheckedBars && i < h.tsi.size(); ++i) {
        const std::size_t n = i + 1;
        const double want = n < 6 ? na<double>() : 1.0;
        if (!same_value(h.tsi[i], want)) report(built_in, n, "the index", h.tsi[i], want);
    }
    std::printf("check_tsi: %s\n", failures > before ? "FAIL" : "ok");
}

}  // namespace

int main() {
    const auto chart = hourly_priced_bars(15 * kMinute, false);
    const auto request_feed = hourly_priced_bars(kMinute, true);
    // The evidence the rule asks for: feed bars before the first chart bar.
    CHECK(request_feed.front().timestamp < chart.front().timestamp,
          "the request feed holds bars before the run's first chart bar");

    RequestedBuiltinsHarness h;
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
    CHECK(h.other_sites == 0, "no other site is evaluated");

    check_macd(h);
    check_kc(h);
    check_tsi(h);
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_requested_ema_builtins passed.\n");
    return 0;
}
