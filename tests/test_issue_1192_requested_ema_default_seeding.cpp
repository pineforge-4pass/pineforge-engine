// test_issue_1192_requested_ema_default_seeding -- on a chart-only run, an
// undeclared request.security ta.ema at the chart timeframe or coarser seeds
// like the chart EMA (na for length - 1 bars, then their simple average).
//
// Synthetic 15-minute -> 60-minute geometry (exact binary64 values):
//   - 21 bars from 2025-06-02 00:00 UTC through 05:00 UTC (UTC, 24x7, crypto).
//   - higherCenter = request.security(syminfo.tickerid, "60", ta.ema(close, 3),
//                                     gaps=barmerge.gaps_off,
//                                     lookahead=barmerge.lookahead_off)
//   - localCenter  = ta.ema(close, 3) (chart EMA, SimpleAverage by default)
//   - ta.crossover(localCenter, higherCenter) queues a next-bar-open long entry.
//
// Rows:
//   Row 1: undeclared chart-only run matches the chart EMA's seeding rule at
//          the same hourly bars ({na, na, 108, 104, 106.5}) and enters on
//          bar 18 (04:30 UTC) at open 108.0 (FAILS on 59f94dae, which seeds
//          from the first hourly close and enters 15 minutes late at 04:45 UTC
//          at open 109.0). The site stays kernel-routed: the running spec
//          names its one series and the kernel's series answers in a chart bar.
//   Row D: inside evaluate_security of that kernel-routed site,
//          ta::ema_na_warmup_flag() is on on an undeclared run and with
//          security_chart_only_range = 0 or security_range_start_na_warmup = 0
//          declared.
//   Row C: the chart's own ta.ema is what it was, with chart_ema_na_warmup
//          undeclared, 0 and 1.
//   Row T: a run whose evaluation throws leaves ta::ema_na_warmup_flag() at
//          the value it had before the run.
//   Row N: a run started inside a chart bar of another run leaves the
//          thread's value as it was once both have ended.
//   Row X: the same undeclared request as a strategy module
//          (issue_1192_requested_ema_strategy.cpp), created and run through
//          the module's exported C functions, seeds like the chart EMA. It is
//          its own ctest row, `--c-route <module>`, registered where the
//          module is built.
//   Row 2: control with NO ta.ema inside request.security (plain close and
//          3-bar SMA) produces byte-identical orders and fills across
//          undeclared, opt-out (security_chart_only_range = 0), and explicit
//          on (security_chart_only_range = 1) runs.
//   Row 3: security_chart_only_range = 0 gives the same hourly EMA as row 1
//          and the same entry on bar 18 at 108.
//
// The Row D and Row N flag rows whose expectation was corrected for #1380
// read ta::ema_na_warmup_flag(): no TradingView side, an internal flag. It
// turns on the requested ta.ema warm-up measured on TradingView with owned
// scripts (2026-12-07): na until the length-th requested close, then their
// mean (see test_finer_request_ema_series_origin).

#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// Row X loads a strategy module. tests/CMakeLists.txt defines this where it
// builds the module and registers the row.
#ifdef PF_ISSUE_1192_C_ROUTE
#include <dlfcn.h>
#endif

using namespace pineforge;

namespace {

int failures = 0;

bool exact_eq(double a, double b) {
    if (is_na(a) && is_na(b)) return true;
    if (is_na(a) || is_na(b)) return false;
    return a == b;
}

#define CHECK(cond, row, tag) do { \
    if (!(cond)) { \
        std::printf("FAIL: %s: %s (line %d)\n", (row), (tag), __LINE__); \
        ++failures; \
    } \
} while (0)

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kQuarter = 15 * kMinute;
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

// Pine ta.crossover / ta.crossunder semantics: na inputs are transparent and do
// not overwrite the last finite pair.
struct CrossTracker {
    double prev_a = na<double>();
    double prev_b = na<double>();

    bool crossover(double a, double b) {
        if (is_na(a) || is_na(b)) return false;
        const bool hit = !is_na(prev_a) && !is_na(prev_b)
            && (a > b) && (prev_a <= prev_b);
        prev_a = a;
        prev_b = b;
        return hit;
    }

    bool crossunder(double a, double b) {
        if (is_na(a) || is_na(b)) return false;
        const bool hit = !is_na(prev_a) && !is_na(prev_b)
            && (a < b) && (prev_a >= prev_b);
        prev_a = a;
        prev_b = b;
        return hit;
    }
};

struct OrderRecord {
    std::int64_t signal_bar_ms;
    std::int64_t side;  // +1 = long entry, -1 = long exit
};
static_assert(sizeof(OrderRecord) == 2 * sizeof(std::int64_t), "no padding");

struct FillRecord {
    std::int64_t signal_bar_ms;
    std::int64_t fill_bar_ms;
    double fill_price;
    std::int64_t side;
};
static_assert(sizeof(FillRecord) == 3 * sizeof(std::int64_t) + sizeof(double), "no padding");

// 21 synthetic 15-minute bars starting at 2025-06-02 00:00 UTC:
//   Hour 0 (bars  0.. 3): closes 104, 104, 104, 100 -> 60m close 100
//   Hour 1 (bars  4.. 7): closes 104, 104, 104, 100 -> 60m close 100
//   Hour 2 (bars  8..11): closes 124, 124, 124, 124 -> 60m close 124
//   Hour 3 (bars 12..15): closes 100, 100, 100, 100 -> 60m close 100
//   Hour 4 (bars 16..19): closes 104, 107, 109 (open 108), 109 -> 60m close 109
//   Hour 5 (bar  20)    : close  109
std::vector<Bar> make_synthetic_15m_feed() {
    const std::int64_t t0 = utc_ms(2025, 6, 2, 0, 0);
    const double closes[21] = {
        104.0, 104.0, 104.0, 100.0,
        104.0, 104.0, 104.0, 100.0,
        124.0, 124.0, 124.0, 124.0,
        100.0, 100.0, 100.0, 100.0,
        104.0, 107.0, 109.0, 109.0,
        109.0,
    };
    std::vector<Bar> bars;
    bars.reserve(21);
    for (int i = 0; i < 21; ++i) {
        const double c = closes[i];
        const double o = (i == 18) ? 108.0 : c;
        const double hi = (o > c) ? o : c;
        const double lo = (o < c) ? o : c;
        bars.push_back(Bar{o, hi, lo, c, 100.0, t0 + i * kQuarter});
    }
    return bars;
}

std::vector<Bar> make_completed_60m_feed() {
    const std::int64_t t0 = utc_ms(2025, 6, 2, 0, 0);
    const double hcloses[5] = {100.0, 100.0, 124.0, 100.0, 109.0};
    std::vector<Bar> bars;
    bars.reserve(5);
    for (int h = 0; h < 5; ++h) {
        const double c = hcloses[h];
        bars.push_back(Bar{c, c, c, c, 400.0, t0 + h * kHour});
    }
    return bars;
}

void configure_crypto_host(pineforge::source::PineStrategyHost& host,
                           const std::vector<std::pair<const char*, double>>& meta) {
    const auto s = static_cast<pf_strategy_t>(&host);
    strategy_set_syminfo_timezone(s, "UTC");
    strategy_set_syminfo_session(s, "24x7");
    strategy_set_syminfo_type(s, "crypto");
    for (const auto& kv : meta) {
        strategy_set_syminfo_metadata(s, kv.first, kv.second);
    }
}

// Reference chart-level ta.ema(close, 3) on the 60m bars (undeclared).
class ChartEmaRefHost final : public pineforge::source::PineStrategyHost {
public:
    ta::EMA chart_ema_{3};
    std::vector<double> chart_emas;

    void on_source_bar(const Bar& bar) override {
        chart_emas.push_back(chart_ema_.compute(bar.close));
    }
};

// Mirrors mtf-orbit-trend-01: 15m chart EMA(3) crossing over 60m requested
// ta.ema(close, 3) (gaps_off, lookahead_off), filling next-bar-open.
class RequestedEmaStrategyHost final : public pineforge::source::PineStrategyHost {
public:
    ta::EMA local_ema_{3};
    ta::EMA sec_ema_{3};
    CrossTracker entry_cross_;
    double carried_higher_ = na<double>();
    bool in_position_ = false;
    bool pending_long_ = false;
    std::int64_t pending_signal_ms_ = 0;

    std::vector<std::int64_t> htf_opens;
    std::vector<double> htf_closes;
    std::vector<double> htf_emas;
    std::vector<double> local_on_chart;
    std::vector<double> higher_on_chart;
    std::vector<OrderRecord> orders;
    std::vector<FillRecord> fills;
    // Did native_series_bar(0) ever answer during a chart bar? Only the
    // kernel's pump fills that accessor.
    bool series_seen = false;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        series_seen = false;
        register_security_eval(0, "60", input_tf_, /*lookahead_on=*/false,
                               /*gaps_on=*/false);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!htf_opens.empty() && htf_opens.back() == bar.timestamp) return;
        htf_opens.push_back(bar.timestamp);
        htf_closes.push_back(bar.close);
        carried_higher_ = sec_ema_.compute(bar.close);
        htf_emas.push_back(carried_higher_);
    }

    // The running (or completed) spec names the series the kernel stepped.
    bool kernel_routed() const {
        const auto view = native_state();
        return view.spec != nullptr && !view.spec->subscriptions.empty();
    }
    std::size_t kernel_series() const {
        const auto view = native_state();
        return view.spec != nullptr ? view.spec->subscriptions.size() : 0u;
    }

    void on_source_bar(const Bar& bar) override {
        if (native_series_bar(0).has_value()) series_seen = true;
        if (pending_long_ && !in_position_) {
            fills.push_back(FillRecord{pending_signal_ms_, bar.timestamp, bar.open, +1});
            in_position_ = true;
            pending_long_ = false;
        }
        const double local = local_ema_.compute(bar.close);
        local_on_chart.push_back(local);
        higher_on_chart.push_back(carried_higher_);
        if (entry_cross_.crossover(local, carried_higher_)
            && !in_position_ && !pending_long_) {
            orders.push_back(OrderRecord{bar.timestamp, +1});
            pending_long_ = true;
            pending_signal_ms_ = bar.timestamp;
        }
    }
};

// Control host: NO ta.ema inside request.security (evaluates 60m close and
// 3-bar SMA only; chart local EMA crosses 60m close to open and close).
class ControlNonEmaStrategyHost final : public pineforge::source::PineStrategyHost {
public:
    ta::EMA local_ema_{3};
    std::deque<double> sma_window_;
    CrossTracker entry_cross_;
    CrossTracker exit_cross_;
    double carried_close_ = na<double>();
    double carried_sma_ = na<double>();
    bool in_position_ = false;
    std::int64_t pending_side_ = 0;
    std::int64_t pending_signal_ms_ = 0;

    std::vector<std::int64_t> htf_opens;
    std::vector<double> htf_closes;
    std::vector<double> htf_smas;
    std::vector<double> carried_close_on_chart;
    std::vector<double> carried_sma_on_chart;
    std::vector<OrderRecord> orders;
    std::vector<FillRecord> fills;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, /*lookahead_on=*/false,
                               /*gaps_on=*/false);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!htf_opens.empty() && htf_opens.back() == bar.timestamp) return;
        htf_opens.push_back(bar.timestamp);
        htf_closes.push_back(bar.close);
        sma_window_.push_back(bar.close);
        if (sma_window_.size() > 3) sma_window_.pop_front();
        double sma = na<double>();
        if (sma_window_.size() == 3) {
            sma = (sma_window_[0] + sma_window_[1] + sma_window_[2]) / 3.0;
        }
        htf_smas.push_back(sma);
        carried_close_ = bar.close;
        carried_sma_ = sma;
    }

    void on_source_bar(const Bar& bar) override {
        if (pending_side_ != 0) {
            fills.push_back(FillRecord{pending_signal_ms_, bar.timestamp, bar.open, pending_side_});
            in_position_ = (pending_side_ > 0);
            pending_side_ = 0;
        }
        const double local = local_ema_.compute(bar.close);
        carried_close_on_chart.push_back(carried_close_);
        carried_sma_on_chart.push_back(carried_sma_);
        const bool want_enter = entry_cross_.crossover(local, carried_close_);
        const bool want_exit = exit_cross_.crossunder(local, carried_close_);
        if (want_enter && !in_position_ && pending_side_ == 0) {
            orders.push_back(OrderRecord{bar.timestamp, +1});
            pending_side_ = +1;
            pending_signal_ms_ = bar.timestamp;
        } else if (want_exit && in_position_ && pending_side_ == 0) {
            orders.push_back(OrderRecord{bar.timestamp, -1});
            pending_side_ = -1;
            pending_signal_ms_ = bar.timestamp;
        }
    }
};

// The same request with what rows D, T and N read back: the seeding default
// inside each evaluation and inside each chart bar, an evaluation that throws,
// and a call made from inside one chart bar.
class SeedingProbeHost final : public pineforge::source::PineStrategyHost {
public:
    ta::EMA sec_ema_{3};
    std::vector<std::int64_t> htf_opens;
    std::vector<double> htf_emas;
    std::vector<int> eval_flags;   // ta::ema_na_warmup_flag() inside each evaluation
    std::vector<int> chart_flags;  // the same inside each chart bar
    bool series_seen = false;
    int throw_at_evaluation = -1;  // Row T: the evaluation that throws (0-based)
    int call_at_bar = -1;          // Row N: the chart bar that calls in_chart_bar
    std::function<void()> in_chart_bar;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        series_seen = false;
        register_security_eval(0, "60", input_tf_, /*lookahead_on=*/false,
                               /*gaps_on=*/false);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!htf_opens.empty() && htf_opens.back() == bar.timestamp) return;
        htf_opens.push_back(bar.timestamp);
        eval_flags.push_back(ta::ema_na_warmup_flag() ? 1 : 0);
        if (static_cast<int>(eval_flags.size()) - 1 == throw_at_evaluation)
            throw std::runtime_error("issue 1192 row T: the evaluation throws");
        htf_emas.push_back(sec_ema_.compute(bar.close));
    }

    void on_source_bar(const Bar&) override {
        const int chart_bar = static_cast<int>(chart_flags.size());
        chart_flags.push_back(ta::ema_na_warmup_flag() ? 1 : 0);
        if (native_series_bar(0).has_value()) series_seen = true;
        if (chart_bar == call_at_bar && in_chart_bar) in_chart_bar();
    }

    // The running (or completed) spec names the series the kernel stepped.
    bool kernel_routed() const {
        const auto view = native_state();
        return view.spec != nullptr && !view.spec->subscriptions.empty();
    }
};

std::size_t count_flags(const std::vector<int>& flags, int value) {
    std::size_t count = 0;
    for (const int flag : flags)
        if (flag == value) ++count;
    return count;
}

// The definition of ta.ema(close, 3), alpha = 2 / (3 + 1). sma_seed: na for
// two inputs, then the simple average of the first three, then the recursion;
// otherwise the first input seeds the recursion. Every value this feed gives
// is an exact binary64 number whichever way the recursion's terms are grouped.
std::vector<double> definition_ema3(const std::vector<double>& inputs, bool sma_seed) {
    std::vector<double> values(inputs.size(), na<double>());
    double previous = na<double>();
    double sum = 0.0;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        if (sma_seed && i < 3u) {
            sum += inputs[i];
            if (i == 2u) previous = sum / 3.0;
        } else if (!sma_seed && i == 0u) {
            previous = inputs[i];
        } else {
            previous = previous + 0.5 * (inputs[i] - previous);
        }
        values[i] = previous;
    }
    return values;
}

template <typename T>
bool bytes_equal(const std::vector<T>& a, const std::vector<T>& b) {
    if (a.size() != b.size()) return false;
    if (a.empty()) return true;
    return std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0;
}

bool double_vec_exact_equal(const std::vector<double>& a,
                            const std::vector<double>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!exact_eq(a[i], b[i])) return false;
    }
    return true;
}

// Row 1 (RED on 59f94dae): undeclared chart-only 15m -> 60m request.security
// ta.ema(close, 3) matches the chart EMA's SimpleAverage seeding rule at the
// same hourly bars and enters at Bar 18 (04:30 UTC, open 108.0).
void test_row1_undeclared_matches_chart_ema_seeding() {
    const char* row = "Row 1 undeclared chart-only requested EMA";
    const int before = failures;
    const auto bars_15m = make_synthetic_15m_feed();
    const auto bars_60m = make_completed_60m_feed();
    const std::int64_t t0 = bars_15m.front().timestamp;

    ChartEmaRefHost ref;
    configure_crypto_host(ref, {});
    ref.run(bars_60m.data(), static_cast<int>(bars_60m.size()), "60", "60");
    CHECK(ref.last_error().empty(), row, "reference 60m chart run succeeds");

    RequestedEmaStrategyHost strat;
    configure_crypto_host(strat, {});
    strat.run(bars_15m.data(), static_cast<int>(bars_15m.size()), "15", "15");
    CHECK(strat.last_error().empty(), row, "undeclared 15m->60m run succeeds");
    CHECK(strat.kernel_routed(), row, "the undeclared site stays kernel-routed");
    CHECK(strat.series_seen, row, "the kernel's series answered in a chart bar");
    CHECK(strat.kernel_series() == 1u, row, "the running spec names one series");

    const double want_ema[5] = {na<double>(), na<double>(), 108.0, 104.0, 106.5};
    CHECK(ref.chart_emas.size() == 5u, row, "reference 60m chart emits 5 EMA values");
    CHECK(strat.htf_emas.size() == 5u, row, "requested 60m series completes 5 hourly bars");
    for (std::size_t i = 0; i < 5u && i < strat.htf_emas.size() && i < ref.chart_emas.size(); ++i) {
        CHECK(exact_eq(ref.chart_emas[i], want_ema[i]), row,
              "reference 60m chart EMA matches exact SimpleAverage sequence");
        CHECK(exact_eq(strat.htf_emas[i], ref.chart_emas[i]), row,
              "undeclared requested 60m EMA equals chart EMA at the same hourly bar");
        CHECK(exact_eq(strat.htf_emas[i], want_ema[i]), row,
              "undeclared requested 60m EMA matches SimpleAverage seed");
    }

    CHECK(strat.higher_on_chart.size() == 21u, row, "21 chart bars processed");
    for (std::size_t b = 11; b <= 14 && b < strat.higher_on_chart.size(); ++b) {
        CHECK(exact_eq(strat.higher_on_chart[b], 108.0), row,
              "Hour 2 EMA (108.0) carried across 02:45..03:30 under lookahead_off");
    }
    for (std::size_t b = 15; b <= 18 && b < strat.higher_on_chart.size(); ++b) {
        CHECK(exact_eq(strat.higher_on_chart[b], 104.0), row,
              "Hour 3 EMA (104.0) carried across 03:45..04:30 under lookahead_off");
    }
    if (strat.higher_on_chart.size() > 19u) {
        CHECK(exact_eq(strat.higher_on_chart[19], 106.5), row,
              "Hour 4 EMA (106.5) exposed on 04:45 close");
    }

    CHECK(strat.orders.size() == 1u, row, "exactly one long entry order queued");
    CHECK(strat.fills.size() == 1u, row, "exactly one long entry fill executed");
    if (!strat.orders.empty()) {
        CHECK(strat.orders[0].signal_bar_ms == t0 + 17 * kQuarter, row,
              "crossover signal fires on bar 17 (04:15 UTC)");
    }
    if (!strat.fills.empty()) {
        CHECK(strat.fills[0].fill_bar_ms == t0 + 18 * kQuarter, row,
              "entry fills on bar 18 (04:30 UTC), not 15 minutes late");
        CHECK(exact_eq(strat.fills[0].fill_price, 108.0), row,
              "entry fills at bar 18 open price 108.0");
    }
    std::printf("test_row1_undeclared_matches_chart_ema_seeding: %s\n",
                failures > before ? "FAIL" : "ok");
}

// Row D (RED before the fix): the seeding default in force while the kernel's
// own step evaluates the request. It is on with or without either range key.
void test_rowD_evaluation_reads_the_seeding_default() {
    const char* row = "Row D seeding default inside the evaluation";
    const int before = failures;
    const auto bars = make_synthetic_15m_feed();
    ta::ema_na_warmup_flag() = false;

    SeedingProbeHost undeclared;
    configure_crypto_host(undeclared, {});
    undeclared.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    CHECK(undeclared.last_error().empty(), row, "undeclared run succeeds");
    CHECK(undeclared.kernel_routed() && undeclared.series_seen, row,
          "undeclared: the site is kernel-routed");
    CHECK(undeclared.eval_flags.size() == 5u, row, "undeclared: five hourly evaluations");
    CHECK(count_flags(undeclared.eval_flags, 1) == undeclared.eval_flags.size(), row,
          "undeclared: ta::ema_na_warmup_flag() is on inside every evaluation");

    SeedingProbeHost chart_only_off;
    configure_crypto_host(chart_only_off, {{"security_chart_only_range", 0.0}});
    chart_only_off.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    CHECK(chart_only_off.last_error().empty(), row,
          "security_chart_only_range = 0: run succeeds");
    CHECK(chart_only_off.kernel_routed() && chart_only_off.series_seen, row,
          "security_chart_only_range = 0: the site is kernel-routed");
    CHECK(chart_only_off.eval_flags.size() == 5u, row,
          "security_chart_only_range = 0: five hourly evaluations");
    // expectation corrected: 0 -> 1, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
    CHECK(count_flags(chart_only_off.eval_flags, 1) == chart_only_off.eval_flags.size(), row,
          "security_chart_only_range = 0: requested warm-up is on inside every evaluation");

    SeedingProbeHost range_start_off;
    configure_crypto_host(range_start_off, {{"security_range_start_na_warmup", 0.0}});
    range_start_off.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    CHECK(range_start_off.last_error().empty(), row,
          "security_range_start_na_warmup = 0: run succeeds");
    CHECK(range_start_off.kernel_routed() && range_start_off.series_seen, row,
          "security_range_start_na_warmup = 0: the site is kernel-routed");
    CHECK(range_start_off.eval_flags.size() == 5u, row,
          "security_range_start_na_warmup = 0: five hourly evaluations");
    // expectation corrected: 0 -> 1, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
    CHECK(count_flags(range_start_off.eval_flags, 1) == range_start_off.eval_flags.size(), row,
          "security_range_start_na_warmup = 0: requested warm-up is on inside every evaluation");

    CHECK(!ta::ema_na_warmup_flag(), row, "the thread's value is as it was after the runs");
    std::printf("test_rowD_evaluation_reads_the_seeding_default: %s\n",
                failures > before ? "FAIL" : "ok");
}

// Row C (CONTROL): the chart's own ta.ema(close, 3) beside the undeclared
// request is what the chart flag alone makes it, before and after the change:
// na, na, then the simple average with chart_ema_na_warmup undeclared or 1,
// the first close with chart_ema_na_warmup = 0.
void test_rowC_chart_ema_unchanged() {
    const char* row = "Row C chart EMA unchanged";
    const int before = failures;
    const auto bars = make_synthetic_15m_feed();
    std::vector<double> closes;
    for (const Bar& bar : bars) closes.push_back(bar.close);

    struct Leg {
        const char* name;
        std::vector<std::pair<const char*, double>> meta;
        bool sma_seed;
    };
    const Leg legs[] = {
        {"chart_ema_na_warmup undeclared", {}, true},
        {"chart_ema_na_warmup = 0", {{"chart_ema_na_warmup", 0.0}}, false},
        {"chart_ema_na_warmup = 1", {{"chart_ema_na_warmup", 1.0}}, true},
    };
    for (const Leg& leg : legs) {
        const std::string name(leg.name);
        RequestedEmaStrategyHost strat;
        configure_crypto_host(strat, leg.meta);
        strat.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        CHECK(strat.last_error().empty(), row, (name + ": run succeeds").c_str());
        const std::vector<double>& got = strat.local_on_chart;
        CHECK(got.size() == 21u, row, (name + ": 21 chart EMA values").c_str());
        CHECK(double_vec_exact_equal(got, definition_ema3(closes, leg.sma_seed)), row,
              (name + ": the chart EMA equals its definition on every bar").c_str());
        if (got.size() == 21u) {
            // The definition's own values, by hand: the seed, the first two
            // steps of the recursion and the last bar.
            if (leg.sma_seed) {
                CHECK(is_na(got[0]) && is_na(got[1]), row,
                      (name + ": na on the first two bars").c_str());
            } else {
                CHECK(exact_eq(got[0], 104.0) && exact_eq(got[1], 104.0), row,
                      (name + ": the first close seeds the first two bars").c_str());
            }
            CHECK(exact_eq(got[2], 104.0) && exact_eq(got[3], 102.0) && exact_eq(got[4], 103.0),
                  row, (name + ": 104, 102, 103 on bars 2 to 4").c_str());
            CHECK(exact_eq(got[20], 108.4816741943359375), row,
                  (name + ": 108.4816741943359375 on the last bar").c_str());
        }
    }
    std::printf("test_rowC_chart_ema_unchanged: %s\n", failures > before ? "FAIL" : "ok");
}

// Row T (CONTROL): an evaluation that throws inside the kernel's step leaves
// the thread's seeding default at the value it had before the run, whether
// that value was off or on.
void test_rowT_throwing_evaluation_restores_the_default() {
    const char* row = "Row T throwing evaluation";
    const int before = failures;
    const auto bars = make_synthetic_15m_feed();

    for (const bool prior : {false, true}) {
        ta::ema_na_warmup_flag() = prior;
        SeedingProbeHost strat;
        configure_crypto_host(strat, {});
        strat.throw_at_evaluation = 1;
        strat.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        CHECK(!strat.last_error().empty(), row, "the run records the thrown error");
        CHECK(strat.eval_flags.size() == 2u, row, "the run reached the evaluation that throws");
        CHECK(ta::ema_na_warmup_flag() == prior, row,
              "ta::ema_na_warmup_flag() is at its prior value after the run");
        // Not a check: the value the evaluation that threw was running under.
        std::printf("OBS: %s: prior=%d, inside the evaluation that threw=%d\n", row,
                    prior ? 1 : 0, strat.eval_flags.empty() ? -1 : strat.eval_flags.back());
    }
    ta::ema_na_warmup_flag() = false;
    std::printf("test_rowT_throwing_evaluation_restores_the_default: %s\n",
                failures > before ? "FAIL" : "ok");
}

// One nested pair for Row N: `inner` runs from inside chart bar 10 of `outer`.
// Answers the seeding default the outer chart bar read just before and just
// after the inner run (-1: the bar never ran it).
struct NestedObservation {
    int before_inner = -1;
    int after_inner = -1;
};
NestedObservation run_nested(SeedingProbeHost& outer, SeedingProbeHost& inner,
                             const std::vector<Bar>& bars) {
    NestedObservation seen;
    outer.call_at_bar = 10;
    outer.in_chart_bar = [&] {
        seen.before_inner = ta::ema_na_warmup_flag() ? 1 : 0;
        inner.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        seen.after_inner = ta::ema_na_warmup_flag() ? 1 : 0;
    };
    outer.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    outer.in_chart_bar = nullptr;
    return seen;
}

// Row N (CONTROL): a run started inside a chart bar of another run. Once both
// have ended the thread's seeding default is the value it had before, and the
// outer run's own callbacks read their own value on both sides of the inner
// run. An inner run started inside a chart bar starts from the outer chart's
// value, so "the inner run's own value" is asserted only where it is on
// (leg 1); leg 2 runs the inner run under an outer value that is off and
// asserts what the outer run and the thread read.
void test_rowN_nested_run_restores_the_default() {
    const char* row = "Row N nested run";
    const int before = failures;
    const auto bars = make_synthetic_15m_feed();
    ta::ema_na_warmup_flag() = false;

    {
        // Leg 1: the outer chart bar holds the chart's default, on.
        SeedingProbeHost outer;
        configure_crypto_host(outer, {});
        SeedingProbeHost inner;
        configure_crypto_host(inner, {});
        const NestedObservation seen = run_nested(outer, inner, bars);
        CHECK(outer.last_error().empty(), row, "leg 1: the outer run succeeds");
        CHECK(inner.last_error().empty(), row, "leg 1: the inner run succeeds");
        CHECK(inner.kernel_routed() && inner.series_seen, row,
              "leg 1: the inner site is kernel-routed");
        CHECK(inner.eval_flags.size() == 5u && count_flags(inner.eval_flags, 1) == 5u, row,
              "leg 1: the inner run's evaluations read on, its own run value");
        CHECK(seen.before_inner == 1 && seen.after_inner == 1, row,
              "leg 1: the outer chart bar reads its own value before and after the inner run");
        CHECK(outer.chart_flags.size() == 21u && count_flags(outer.chart_flags, 1) == 21u, row,
              "leg 1: every outer chart bar reads the outer chart's value");
        CHECK(!ta::ema_na_warmup_flag(), row,
              "leg 1: after both runs the thread's value is the prior value");
    }
    {
        // Leg 2: both range and chart keys are zero in the outer run.
        SeedingProbeHost outer;
        configure_crypto_host(outer, {{"chart_ema_na_warmup", 0.0},
                                      {"security_chart_only_range", 0.0}});
        SeedingProbeHost inner;
        configure_crypto_host(inner, {});
        const NestedObservation seen = run_nested(outer, inner, bars);
        CHECK(outer.last_error().empty(), row, "leg 2: the outer run succeeds");
        CHECK(inner.last_error().empty(), row, "leg 2: the inner run succeeds");
        CHECK(inner.kernel_routed() && inner.series_seen, row,
              "leg 2: the inner site is kernel-routed");
        CHECK(inner.eval_flags.size() == 5u, row, "leg 2: the inner run evaluates five hourly bars");
        CHECK(seen.before_inner == 0 && seen.after_inner == 0, row,
              "leg 2: the outer chart bar reads its own value before and after the inner run");
        CHECK(outer.chart_flags.size() == 21u && count_flags(outer.chart_flags, 0) == 21u, row,
              "leg 2: every outer chart bar reads the outer chart's value");
        // expectation corrected: 0 -> 1, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
        // The inner run's evaluations read on as well, so this check cannot catch the inner
        // value leaking out; it covers only that all five outer evaluations read on. The
        // chart-bar reads above (off before and after the inner run) are what catch a leak.
        CHECK(outer.eval_flags.size() == 5u && count_flags(outer.eval_flags, 1) == 5u, row,
              "leg 2: the outer request reads on on both sides of the inner run");
        CHECK(!ta::ema_na_warmup_flag(), row,
              "leg 2: after both runs the thread's value is the prior value");
        // Not a check: what the inner run's evaluations read under an outer
        // value that is off.
        std::printf("OBS: %s: leg 2: inner evaluations reading on=%zu of %zu\n", row,
                    count_flags(inner.eval_flags, 1), inner.eval_flags.size());
    }
    std::printf("test_rowN_nested_run_restores_the_default: %s\n",
                failures > before ? "FAIL" : "ok");
}

#ifdef PF_ISSUE_1192_C_ROUTE
// The exports of tests/issue_1192_requested_ema_strategy.cpp.
using ModuleCreateFn = pf_strategy_t (*)(const char*);
using ModuleFreeFn = void (*)(pf_strategy_t);
using ModuleRunFullFn = void (*)(pf_strategy_t, Bar*, int, const char*, const char*, int, int,
                                 int, ReportC*);
using ModuleValuesFn = int (*)(pf_strategy_t, double*, int);
using ModuleCountFn = int (*)(pf_strategy_t);
using ModuleTextFn = const char* (*)(pf_strategy_t);

template <typename Fn>
Fn module_symbol(void* module, const char* name) {
    void* const address = dlsym(module, name);
    if (address == nullptr) {
        std::printf("FAIL: Row X C route: the module exports no %s\n", name);
        ++failures;
    }
    return reinterpret_cast<Fn>(address);
}

// Row X (RED before the fix): the same undeclared request as a strategy
// module, created and run through the module's exported C functions. The
// module enters the run on the kernel type and declares nothing about the
// request's seeding.
void test_rowX_c_route_seeds_like_the_chart_ema(const char* module_path) {
    const char* row = "Row X C route";
    const int before = failures;
    void* const module = dlopen(module_path, RTLD_NOW | RTLD_LOCAL);
    if (module == nullptr) {
        const char* const why = dlerror();
        std::printf("FAIL: %s: the module %s does not load: %s\n", row, module_path,
                    why != nullptr ? why : "(no reason given)");
        ++failures;
    } else {
        const auto create = module_symbol<ModuleCreateFn>(module, "strategy_create");
        const auto destroy = module_symbol<ModuleFreeFn>(module, "strategy_free");
        const auto run_full = module_symbol<ModuleRunFullFn>(module, "run_backtest_full");
        const auto emas = module_symbol<ModuleValuesFn>(module, "issue_1192_requested_emas");
        const auto kernel_series =
            module_symbol<ModuleCountFn>(module, "issue_1192_kernel_series");
        const auto series_seen = module_symbol<ModuleCountFn>(module, "issue_1192_series_seen");
        const auto last_error = module_symbol<ModuleTextFn>(module, "issue_1192_last_error");
        const pf_strategy_t strategy =
            (create && destroy && run_full && emas && kernel_series && series_seen && last_error)
                ? create(nullptr) : nullptr;
        CHECK(strategy != nullptr, row, "strategy_create answers a handle");
        if (strategy != nullptr) {
            std::vector<Bar> bars = make_synthetic_15m_feed();
            run_full(strategy, bars.data(), static_cast<int>(bars.size()), "15", "15", 0, 4,
                     PF_MAGNIFIER_ENDPOINTS, nullptr);
            const char* const error = last_error(strategy);
            CHECK(error != nullptr && error[0] == '\0', row,
                  "the run through run_backtest_full succeeds");
            if (error != nullptr && error[0] != '\0') std::printf("  error: %s\n", error);
            CHECK(kernel_series(strategy) == 1, row, "the running spec names one series");
            CHECK(series_seen(strategy) == 1, row, "the kernel's series answered in a chart bar");

            double got[8] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
            const int count = emas(strategy, got, 8);
            const double want_ema[5] = {na<double>(), na<double>(), 108.0, 104.0, 106.5};
            CHECK(count == 5, row, "the requested 60m series completes 5 hourly bars");
            for (int i = 0; i < 5 && i < count; ++i) {
                CHECK(exact_eq(got[i], want_ema[i]), row,
                      "the requested 60m EMA matches the chart EMA's SimpleAverage seed");
            }
            destroy(strategy);
        }
        // The module stays loaded: the process ends with the row.
    }
    std::printf("test_rowX_c_route_seeds_like_the_chart_ema: %s\n",
                failures > before ? "FAIL" : "ok");
}
#endif  // PF_ISSUE_1192_C_ROUTE

// Row 2 (CONTROL): a script with NO ta.ema inside request.security (60m close
// and 3-bar SMA) gives byte-identical orders and fills before and after the
// default change (undeclared vs security_chart_only_range = 0 vs = 1).
void test_row2_control_non_ema_byte_identical() {
    const char* row = "Row 2 control non-EMA request.security";
    const int before = failures;
    const auto bars = make_synthetic_15m_feed();
    const std::int64_t t0 = bars.front().timestamp;

    ControlNonEmaStrategyHost undeclared;
    configure_crypto_host(undeclared, {});
    undeclared.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    CHECK(undeclared.last_error().empty(), row, "undeclared control run succeeds");

    ControlNonEmaStrategyHost opt_out;
    configure_crypto_host(opt_out, {{"security_chart_only_range", 0.0}});
    opt_out.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    CHECK(opt_out.last_error().empty(), row, "opt-out control run succeeds");

    ControlNonEmaStrategyHost explicit_on;
    configure_crypto_host(explicit_on, {{"security_chart_only_range", 1.0}});
    explicit_on.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    CHECK(explicit_on.last_error().empty(), row, "explicit-on control run succeeds");

    const double want_close[5] = {100.0, 100.0, 124.0, 100.0, 109.0};
    const double want_sma[5] = {na<double>(), na<double>(), 108.0, 108.0, 111.0};
    CHECK(undeclared.htf_closes.size() == 5u, row, "5 completed 60m closes");
    CHECK(undeclared.htf_smas.size() == 5u, row, "5 completed 60m SMAs");
    for (std::size_t i = 0;
         i < 5u && i < undeclared.htf_closes.size() && i < undeclared.htf_smas.size(); ++i) {
        CHECK(exact_eq(undeclared.htf_closes[i], want_close[i]), row,
              "requested 60m close matches exact hourly close");
        CHECK(exact_eq(undeclared.htf_smas[i], want_sma[i]), row,
              "requested 60m SMA(3) matches exact simple average");
    }

    CHECK(undeclared.orders.size() == 2u, row, "control emits entry + exit orders");
    CHECK(undeclared.fills.size() == 2u, row, "control emits entry + exit fills");
    if (undeclared.fills.size() == 2u) {
        CHECK(undeclared.fills[0].signal_bar_ms == t0 + 15 * kQuarter
              && undeclared.fills[0].fill_bar_ms == t0 + 16 * kQuarter
              && exact_eq(undeclared.fills[0].fill_price, 104.0)
              && undeclared.fills[0].side == 1,
              row, "control entry fills on bar 16 (04:00 UTC) at 104.0");
        CHECK(undeclared.fills[1].signal_bar_ms == t0 + 19 * kQuarter
              && undeclared.fills[1].fill_bar_ms == t0 + 20 * kQuarter
              && exact_eq(undeclared.fills[1].fill_price, 109.0)
              && undeclared.fills[1].side == -1,
              row, "control exit fills on bar 20 (05:00 UTC) at 109.0");
    }

    CHECK(bytes_equal(undeclared.orders, opt_out.orders), row,
          "undeclared orders byte-identical to opt-out (old default)");
    CHECK(bytes_equal(undeclared.fills, opt_out.fills), row,
          "undeclared fills byte-identical to opt-out (old default)");
    CHECK(bytes_equal(undeclared.orders, explicit_on.orders), row,
          "undeclared orders byte-identical to explicit-on");
    CHECK(bytes_equal(undeclared.fills, explicit_on.fills), row,
          "undeclared fills byte-identical to explicit-on");
    CHECK(double_vec_exact_equal(undeclared.carried_close_on_chart,
                                 opt_out.carried_close_on_chart),
          row, "carried 60m close identical across routing modes");
    CHECK(double_vec_exact_equal(undeclared.carried_sma_on_chart,
                                 opt_out.carried_sma_on_chart),
          row, "carried 60m SMA identical across routing modes");
    std::printf("test_row2_control_non_ema_byte_identical: %s\n",
                failures > before ? "FAIL" : "ok");
}

// Row 3: explicitly clearing the range key gives the same EMA and crossover as row 1.
void test_row3_zero_range_key() {
    const char* row = "Row 3 zero range key";
    const int before = failures;
    const auto bars = make_synthetic_15m_feed();
    const std::int64_t t0 = bars.front().timestamp;

    RequestedEmaStrategyHost strat;
    configure_crypto_host(strat, {{"security_chart_only_range", 0.0}});
    strat.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    CHECK(strat.last_error().empty(), row, "zero range key run succeeds");

    // expectation corrected: 100,100,112,106,107.5 -> na,na,108,104,106.5, because #1380: the requested ta.ema warm-up measured on TradingView with owned scripts (2026-12-07, 15-minute and 5-minute charts).
    // The range key set above is an engine key with no TradingView side; it does not move these values.
    const double want_ema[5] = {na<double>(), na<double>(), 108.0, 104.0, 106.5};
    CHECK(strat.htf_emas.size() == 5u, row, "five completed hourly bars with the range key at zero");
    for (std::size_t i = 0; i < 5u && i < strat.htf_emas.size(); ++i) {
        CHECK(exact_eq(strat.htf_emas[i], want_ema[i]), row,
              "the zero range key retains the requested warm-up sequence");
    }

    CHECK(strat.local_on_chart.size() == 21u, row, "21 chart local EMA values recorded");
    CHECK(strat.higher_on_chart.size() == 21u, row, "21 chart carried values recorded");
    if (strat.local_on_chart.size() >= 3u) {
        CHECK(is_na(strat.local_on_chart[0]) && is_na(strat.local_on_chart[1])
              && exact_eq(strat.local_on_chart[2], 104.0),
              row, "chart EMA keeps its own simple-average seed");
    }
    for (std::size_t b = 15; b <= 18 && b < strat.higher_on_chart.size(); ++b) {
        // expectation corrected: 106 -> 104, because #1380: follows from the measured warm-up values above.
        CHECK(exact_eq(strat.higher_on_chart[b], 104.0), row,
              "the fourth hourly value is carried across chart bars 15 through 18");
    }
    CHECK(strat.orders.size() == 1u, row, "exactly one long entry order queued");
    CHECK(strat.fills.size() == 1u, row, "exactly one long entry fill executed");
    if (!strat.orders.empty()) {
        // expectation corrected: signal bar 18 -> 17, because #1380: follows from the measured warm-up values above; this order was not measured itself.
        CHECK(strat.orders[0].signal_bar_ms == t0 + 17 * kQuarter, row,
              "the crossover fires on chart bar 17");
    }
    if (!strat.fills.empty()) {
        // expectation corrected: fill bar 19 -> 18, because #1380: follows from the signal bar above; this fill was not measured itself.
        CHECK(strat.fills[0].fill_bar_ms == t0 + 18 * kQuarter, row,
              "the order fills on chart bar 18");
        // expectation corrected: fill price 109 -> 108, because #1380: follows from the fill bar above; this fill was not measured itself.
        CHECK(exact_eq(strat.fills[0].fill_price, 108.0), row,
              "the entry uses the open of chart bar 18");
    }
    std::printf("test_row3_zero_range_key: %s\n",
                failures > before ? "FAIL" : "ok");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
#ifdef PF_ISSUE_1192_C_ROUTE
        if (argc == 3 && std::strcmp(argv[1], "--c-route") == 0) {
            test_rowX_c_route_seeds_like_the_chart_ema(argv[2]);
            if (failures) {
                std::printf("%d check(s) FAILED\n", failures);
                return 1;
            }
            std::printf("test_issue_1192_requested_ema_default_seeding --c-route passed.\n");
            return 0;
        }
#endif
        std::printf("usage: %s [--c-route <strategy module>] (the --c-route row exists only "
                    "where the build has the module)\n", argv[0]);
        return 2;
    }
    test_row1_undeclared_matches_chart_ema_seeding();
    test_rowD_evaluation_reads_the_seeding_default();
    test_rowC_chart_ema_unchanged();
    test_rowT_throwing_evaluation_restores_the_default();
    test_rowN_nested_run_restores_the_default();
    test_row2_control_non_ema_byte_identical();
    test_row3_zero_range_key();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_issue_1192_requested_ema_default_seeding passed.\n");
    return 0;
}
