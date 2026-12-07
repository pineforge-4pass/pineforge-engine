// test_requested_state_lookahead_on -- state inside a request.security with
// lookahead on advances once per requested bar.
//
// On TradingView, on historical bars, a request.security expression runs once
// per requested bar, on that bar's data. A `var` inside the request and the
// history a ta.* keeps inside it advance once per requested bar, whatever the
// lookahead, and a request of the chart's own timeframe reads, on each chart
// bar, that chart bar's value.
//
// The adapter evaluates a lookahead-on site more often than that. Fed from a
// 1-minute request feed, a 15-minute request is evaluated on every minute, on
// the requested bar as it stands so far; the fifteenth evaluation carries the
// completed bar. The first evaluation of a requested bar opens its state
// (security_series_slot_is_new answers true). Each of the other fourteen
// answers false, and the expression starts over from the state the previous
// requested bar left: a ta.* takes recompute() where it took compute(), and a
// `var` is set back to its value before the bar and then advanced. The script
// body of a chart bar runs after that bar's fifteen evaluations, so it reads
// the state of the completed bar.
//
// Target (one): on every chart bar, a `var` counter and a ta.ema inside a
// lookahead-on request of the chart's timeframe read the values that one
// evaluation per requested bar gives.
//
// The script the row stands for, on a 15-minute chart with a 1-minute request
// feed, both requests with lookahead on:
//   counter() =>
//       var int n = 0
//       n += 1
//       n
//   n = request.security(syminfo.tickerid, "15", counter())
//   e = request.security(syminfo.tickerid, "15", ta.ema(close, 3))
// Each request has its own site, its own evaluator and its own record here.
// The host keeps the two states the way generated code keeps them: by the
// answer of security_series_slot_is_new for its site.
//
// The same two requests with lookahead off are the control, in a run of their
// own: there each requested bar is evaluated once, completed, so nothing has
// to start over. Both runs must read the same values on every chart bar, and
// both must read the values worked out by hand below.
//
// Invented bars, a symbol that trades all day (UTC, type crypto): eight
// 15-minute chart bars from Mon 2025-06-02 00:00Z. Minute k (0 .. 14) of
// chart bar n (1 .. 8) trades at one price, 10 * n + 14 - k: a bar opens 14
// above its close and comes down by one each minute, so the requested bar in
// progress closes above the completed bar until its last minute. Chart bar n
// is exactly its fifteen minutes: open 10 * n + 14, high 10 * n + 14, low
// 10 * n, close 10 * n, volume 15. The request feed starts with the first
// chart bar, so the requested ta.ema warms up from its first three closes.
// That warm-up is an instance of the requested ta.ema warm-up measured on
// TradingView with owned scripts (2026-12-07): na until the length-th
// requested close, then their mean (see test_finer_request_ema_series_origin).
//
// Expected on chart bar n = 1 .. 8, in both runs:
//   counter          n:   1, 2, 3, 4, 5, 6, 7, 8
//   ta.ema(close, 3) alpha = 2 / (3 + 1) = 0.5, closes 10, 20, .. 80:
//     e1, e2 = na; e3 = (10 + 20 + 30) / 3 = 20
//     e4 = (20 + 40) / 2 = 30; each further close raises the EMA by 10.
// Every value is an exact double. State that advanced on every evaluation
// would read a counter of 15, 30, .. 120 and an average of all 15 * n prices.
//
// The count control, per site and chart bar: with lookahead on, fifteen
// evaluations, of which the first opens the state and the last, and only the
// last, carries the completed bar; with lookahead off, one evaluation, which
// does both.
//
// Each run ends with
//   summary lookahead=<on|off> chart_bars=.. counter_evaluations=..
//           ema_evaluations=.. counted=.. values=..
// after one line per chart bar:
//   values lookahead=<on|off> bar=<n> counter=.. ema=..
// counted is the number of site and chart bar pairs whose evaluations are as
// the count control says; values is the number of chart bars that read both
// expected values.

#include <pineforge/pineforge.h>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#ifndef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
#error "the requested-state lookahead-on test drives the auxiliary security feed"
#endif

namespace {

using namespace pineforge;

int failures = 0;
long long checks = 0;

// `where` names the run, so a failing line says which lookahead it is.
#define CHECK(where, condition) do {                                            \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        ++failures;                                                            \
        std::printf("FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, (where),       \
                    #condition);                                               \
    }                                                                          \
} while (0)

constexpr std::int64_t kMinute = 60'000;
constexpr int kMinutesPerChartBar = 15;
constexpr int kChartBars = 8;

// Worked out by hand in the header of this file.
const long long kWantCounter[kChartBars] = {1, 2, 3, 4, 5, 6, 7, 8};
// expectation corrected: 10,15,22.5,31.25,40.625,50.3125,60.15625,70.078125 -> na,na,20,30,40,50,60,70, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
const double kWantEma[kChartBars] = {na<double>(), na<double>(), 20, 30, 40, 50, 60, 70};
bool same_ema(double a, double b) { return a == b || (is_na(a) && is_na(b)); }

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

// The price of minute k (0 .. 14) of chart bar n (1 .. 8).
double minute_price(int n, int k) {
    return 10.0 * static_cast<double>(n) + 14.0 - static_cast<double>(k);
}

// The request feed: the fifteen 1-minute bars of each chart bar, from the
// first chart bar on and nothing earlier.
std::vector<Bar> make_request_feed() {
    const std::int64_t first = utc_ms(2025, 6, 2);
    std::vector<Bar> minutes;
    for (int n = 1; n <= kChartBars; ++n) {
        for (int k = 0; k < kMinutesPerChartBar; ++k) {
            const double px = minute_price(n, k);
            const std::int64_t open_ms = first
                + (static_cast<std::int64_t>(n - 1) * kMinutesPerChartBar + k) * kMinute;
            minutes.push_back(Bar{px, px, px, px, 1.0, open_ms});
        }
    }
    return minutes;
}

// The chart: each bar exactly its fifteen minutes.
std::vector<Bar> make_chart() {
    const std::int64_t first = utc_ms(2025, 6, 2);
    std::vector<Bar> chart;
    for (int n = 1; n <= kChartBars; ++n) {
        const double open = minute_price(n, 0);
        const double close = minute_price(n, kMinutesPerChartBar - 1);
        const std::int64_t open_ms = first
            + static_cast<std::int64_t>(n - 1) * kMinutesPerChartBar * kMinute;
        chart.push_back(Bar{open, open, close, close,
                            static_cast<double>(kMinutesPerChartBar), open_ms});
    }
    return chart;
}

// Two request sites of the chart's timeframe, registered the way generated
// code registers them, each with its own evaluator and its own state. Every
// evaluation is kept with the chart bar it arrived on, and each chart bar's
// body keeps what the script reads there: the value each site last gave.
class RequestedStateHost final : public source::PineStrategyHost {
public:
    struct Evaluation {
        long long chart_index = 0;
        bool complete = false;
        bool opens_state = false;
    };
    struct Read {
        long long counter = 0;
        double ema = 0.0;
        // Whether each site's last evaluation carried a completed bar.
        bool counter_complete = false;
        bool ema_complete = false;
    };

    explicit RequestedStateHost(bool lookahead_on) : lookahead_on_(lookahead_on) {}

    std::vector<Evaluation> counter_evaluations;
    std::vector<Evaluation> ema_evaluations;
    // The close of every completed requested bar the ta.ema site was given.
    std::vector<double> ema_completed_closes;
    std::vector<Read> reads;
    long long other_sites = 0;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "15", input_tf_, lookahead_on_, false);
        register_security_eval(1, "15", input_tf_, lookahead_on_, false);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id == 0) {
            evaluate_counter_site(is_complete);
        } else if (sec_id == 1) {
            evaluate_ema_site(bar, is_complete);
        } else {
            ++other_sites;
        }
    }

    // request.security(syminfo.tickerid, "15", counter()), where counter()
    // holds `var int n = 0` and runs `n += 1`. The first evaluation of a
    // requested bar keeps the value the bar before it left; every evaluation
    // advances from that value.
    void evaluate_counter_site(bool is_complete) {
        const bool opens_state = security_series_slot_is_new(0);
        if (opens_state) counter_before_bar_ = counter_;
        counter_ = counter_before_bar_ + 1;
        counter_complete_ = is_complete;
        Evaluation evaluation;
        evaluation.chart_index = bars_seen_;
        evaluation.complete = is_complete;
        evaluation.opens_state = opens_state;
        counter_evaluations.push_back(evaluation);
    }

    // request.security(syminfo.tickerid, "15", ta.ema(close, 3)). The first
    // evaluation of a requested bar computes; each one after it recomputes.
    void evaluate_ema_site(const Bar& bar, bool is_complete) {
        const bool opens_state = security_series_slot_is_new(1);
        ema_value_ = opens_state ? ema_.compute(bar.close) : ema_.recompute(bar.close);
        ema_complete_ = is_complete;
        if (is_complete) ema_completed_closes.push_back(bar.close);
        Evaluation evaluation;
        evaluation.chart_index = bars_seen_;
        evaluation.complete = is_complete;
        evaluation.opens_state = opens_state;
        ema_evaluations.push_back(evaluation);
    }

    void clear_security(int) override {}

    // A request's evaluations arrive before the body of the chart bar they
    // belong to: bars_seen_ is that chart bar's index.
    void on_source_bar(const Bar&) override {
        Read seen;
        seen.counter = counter_;
        seen.ema = ema_value_;
        seen.counter_complete = counter_complete_;
        seen.ema_complete = ema_complete_;
        reads.push_back(seen);
        ++bars_seen_;
    }

    bool lookahead_on_;
    long long bars_seen_ = 0;
    long long counter_ = 0;
    long long counter_before_bar_ = 0;
    bool counter_complete_ = false;
    ta::EMA ema_{3};
    double ema_value_ = 0.0;
    bool ema_complete_ = false;
};

// The number of chart bars on which one site's evaluations are as the count
// control says: `per_bar` of them, the first one opening the state and no
// other, the last one carrying the completed bar and no other.
std::size_t counted_bars(const std::vector<RequestedStateHost::Evaluation>& evaluations,
                         int per_bar) {
    std::vector<int> count(kChartBars, 0);
    std::vector<int> first_opens(kChartBars, 0);
    std::vector<int> later_opens(kChartBars, 0);
    std::vector<int> completed(kChartBars, 0);
    std::vector<int> last_completed(kChartBars, 0);
    for (const RequestedStateHost::Evaluation& evaluation : evaluations) {
        if (evaluation.chart_index < 0 || evaluation.chart_index >= kChartBars) continue;
        const std::size_t i = static_cast<std::size_t>(evaluation.chart_index);
        if (count[i] == 0) {
            first_opens[i] = evaluation.opens_state ? 1 : 0;
        } else if (evaluation.opens_state) {
            ++later_opens[i];
        }
        ++count[i];
        if (evaluation.complete) ++completed[i];
        last_completed[i] = evaluation.complete ? 1 : 0;
    }
    std::size_t counted = 0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(kChartBars); ++i) {
        if (count[i] == per_bar && first_opens[i] == 1 && later_opens[i] == 0
            && completed[i] == 1 && last_completed[i] == 1) {
            ++counted;
        }
    }
    return counted;
}

std::vector<RequestedStateHost::Read> run_case(bool lookahead_on) {
    const char* where = lookahead_on ? "lookahead on" : "lookahead off";
    const char* label = lookahead_on ? "on" : "off";
    const std::vector<Bar> chart = make_chart();
    const std::vector<Bar> request_feed = make_request_feed();
    const std::size_t bars = chart.size();
    // Not vacuous: whole chart bars, each with its fifteen minutes, and a
    // request feed that starts with the first chart bar.
    CHECK(where, bars == static_cast<std::size_t>(kChartBars));
    CHECK(where, request_feed.size() == bars * static_cast<std::size_t>(kMinutesPerChartBar));
    CHECK(where, request_feed.front().timestamp == chart.front().timestamp);

    RequestedStateHost host(lookahead_on);
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.set_syminfo_type("crypto");
    CHECK(where, host.set_aux_security_feed(request_feed.data(),
                                            static_cast<int>(request_feed.size()), "1"));
    host.run(chart.data(), static_cast<int>(bars), "15", "15");
    CHECK(where, host.last_error().empty());
    if (!host.last_error().empty()) {
        std::printf("  run failed: %s\n", host.last_error().c_str());
    }
    CHECK(where, host.other_sites == 0);
    CHECK(where, host.reads.size() == bars);

    // The count control: the evaluations of each requested bar, per site.
    const int per_bar = lookahead_on ? kMinutesPerChartBar : 1;
    const std::size_t want_evaluations = bars * static_cast<std::size_t>(per_bar);
    const std::size_t counter_counted = counted_bars(host.counter_evaluations, per_bar);
    const std::size_t ema_counted = counted_bars(host.ema_evaluations, per_bar);
    CHECK(where, host.counter_evaluations.size() == want_evaluations);
    CHECK(where, host.ema_evaluations.size() == want_evaluations);
    CHECK(where, counter_counted == bars);
    CHECK(where, ema_counted == bars);

    // The completed requested bar n is chart bar n: it closes at 10 * n.
    CHECK(where, host.ema_completed_closes.size() == bars);
    std::size_t completed_closes = 0;
    for (std::size_t i = 0; i < bars && i < host.ema_completed_closes.size(); ++i) {
        if (host.ema_completed_closes[i] == 10.0 * static_cast<double>(i + 1)) {
            ++completed_closes;
        }
    }
    CHECK(where, completed_closes == bars);

    // The values: what each chart bar's body reads from the two requests.
    std::size_t values = 0;
    for (std::size_t i = 0; i < bars && i < host.reads.size(); ++i) {
        const RequestedStateHost::Read& seen = host.reads[i];
        std::printf("values lookahead=%s bar=%zu counter=%lld ema=%.17g\n", label, i + 1,
                    seen.counter, seen.ema);
        // Each body reads the state of its completed requested bar.
        CHECK(where, seen.counter_complete);
        CHECK(where, seen.ema_complete);
        const bool counter_right = seen.counter == kWantCounter[i];
        const bool ema_right = same_ema(seen.ema, kWantEma[i]);
        if (!counter_right) {
            ++failures;
            std::printf("FAIL %s: chart bar %zu: the `var` counter reads %lld, want %lld "
                        "(one step per requested bar)\n", where, i + 1, seen.counter,
                        kWantCounter[i]);
        }
        if (!ema_right) {
            ++failures;
            std::printf("FAIL %s: chart bar %zu: ta.ema(close, 3) reads %.17g, want %.17g "
                        "(one step per requested bar)\n", where, i + 1, seen.ema, kWantEma[i]);
        }
        checks += 2;
        if (counter_right && ema_right) ++values;
    }
    std::printf("summary lookahead=%s chart_bars=%zu counter_evaluations=%zu "
                "ema_evaluations=%zu counted=%zu values=%zu\n", label, bars,
                host.counter_evaluations.size(), host.ema_evaluations.size(),
                counter_counted + ema_counted, values);
    CHECK(where, values == bars);
    return host.reads;
}

// Lookahead on and lookahead off read the same state on every chart bar.
void compare_runs(const std::vector<RequestedStateHost::Read>& on,
                  const std::vector<RequestedStateHost::Read>& off) {
    const char* where = "lookahead on against lookahead off";
    CHECK(where, on.size() == off.size());
    std::size_t same = 0;
    for (std::size_t i = 0; i < on.size() && i < off.size(); ++i) {
        if (on[i].counter == off[i].counter && same_ema(on[i].ema, off[i].ema)) ++same;
    }
    CHECK(where, same == static_cast<std::size_t>(kChartBars));
    std::printf("compare chart_bars_on=%zu chart_bars_off=%zu same_values=%zu\n", on.size(),
                off.size(), same);
}

}  // namespace

int main() {
    // The control first: lookahead off, one evaluation per requested bar.
    const std::vector<RequestedStateHost::Read> off = run_case(false);
    const std::vector<RequestedStateHost::Read> on = run_case(true);
    compare_runs(on, off);
    std::printf("test_requested_state_lookahead_on: 2 runs, %lld checks, %d failed\n", checks,
                failures);
    return failures == 0 ? 0 : 1;
}
