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
//          at open 109.0).
//   Row 2: control with NO ta.ema inside request.security (plain close and
//          3-bar SMA) produces byte-identical orders and fills across
//          undeclared, opt-out (security_chart_only_range = 0), and explicit
//          on (security_chart_only_range = 1) runs.
//   Row 3: explicit opt-out (security_chart_only_range = 0) retains the
//          first-value seed ({100, 100, 112, 106, 107.5}) and enters at bar 19
//          (04:45 UTC) at open 109.0.

#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <utility>
#include <vector>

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
        carried_higher_ = sec_ema_.compute(bar.close);
        htf_emas.push_back(carried_higher_);
    }

    void on_source_bar(const Bar& bar) override {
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

// Row 3: explicit opt-out (security_chart_only_range = 0) still gives the
// first-value seed for requested ta.ema while leaving chart ta.ema unchanged.
void test_row3_explicit_opt_out_first_value_seed() {
    const char* row = "Row 3 explicit opt-out first-value seed";
    const int before = failures;
    const auto bars = make_synthetic_15m_feed();
    const std::int64_t t0 = bars.front().timestamp;

    RequestedEmaStrategyHost strat;
    configure_crypto_host(strat, {{"security_chart_only_range", 0.0}});
    strat.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    CHECK(strat.last_error().empty(), row, "explicit opt-out run succeeds");

    const double want_first_value[5] = {100.0, 100.0, 112.0, 106.0, 107.5};
    CHECK(strat.htf_emas.size() == 5u, row, "5 completed hourly bars under opt-out");
    for (std::size_t i = 0; i < 5u && i < strat.htf_emas.size(); ++i) {
        CHECK(exact_eq(strat.htf_emas[i], want_first_value[i]), row,
              "explicit opt-out retains first-value seed sequence");
    }

    CHECK(strat.local_on_chart.size() == 21u, row, "21 chart local EMA values recorded");
    CHECK(strat.higher_on_chart.size() == 21u, row, "21 chart carried values recorded");
    if (strat.local_on_chart.size() >= 3u) {
        CHECK(is_na(strat.local_on_chart[0]) && is_na(strat.local_on_chart[1])
              && exact_eq(strat.local_on_chart[2], 104.0),
              row, "chart EMA keeps SimpleAverage seeding under security opt-out");
    }
    for (std::size_t b = 15; b <= 18 && b < strat.higher_on_chart.size(); ++b) {
        CHECK(exact_eq(strat.higher_on_chart[b], 106.0), row,
              "Hour 3 first-value EMA (106.0) carried across 03:45..04:30");
    }
    CHECK(strat.orders.size() == 1u, row, "exactly one long entry order queued");
    CHECK(strat.fills.size() == 1u, row, "exactly one long entry fill executed");
    if (!strat.orders.empty()) {
        CHECK(strat.orders[0].signal_bar_ms == t0 + 18 * kQuarter, row,
              "under first-value seed crossover fires on bar 18 (04:30 UTC)");
    }
    if (!strat.fills.empty()) {
        CHECK(strat.fills[0].fill_bar_ms == t0 + 19 * kQuarter, row,
              "under first-value seed entry fills on bar 19 (04:45 UTC)");
        CHECK(exact_eq(strat.fills[0].fill_price, 109.0), row,
              "under first-value seed entry fills at bar 19 open price 109.0");
    }
    std::printf("test_row3_explicit_opt_out_first_value_seed: %s\n",
                failures > before ? "FAIL" : "ok");
}

}  // namespace

int main() {
    test_row1_undeclared_matches_chart_ema_seeding();
    test_row2_control_non_ema_byte_identical();
    test_row3_explicit_opt_out_first_value_seed();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_issue_1192_requested_ema_default_seeding passed.\n");
    return 0;
}
